// DLSS Neural Rendering calls, isolated in a module the snippet will accept as a caller.
//
// The snippet resolves the module owning its return address and requires that module's path to contain
// "nvngx.dll" (the driver core is _nvngx.dll), rejecting anything else with FAIL_PlatformError before it
// inspects a single argument. Neither a ReShade add-on nor OptiScaler is named anything like that, so the
// calls are made from here instead and reached through the exports below.
//
// The parameter block is the core's capability block rather than a fresh one: it carries the snippet and
// preset callbacks a feature expects at create time. The core exports no Set/Get helpers (they are
// static-library inlines), so it is driven through its vtable. NVSDK_NGX_Parameter declares eight Set
// overloads then eight Get overloads, in this order: ULL, float, double, uint, int, ID3D11Resource*,
// ID3D12Resource*, void*.

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d12.h>
#include <algorithm>
#include <atomic>
#include <cwctype>
#include <cstdint>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <new>

#include "kernel_weights_pick.h"
#include "weights_convert.h"
#include "kernel_regs_worker.h"
#include "../DlssNr_WeightsUnpack.h"

// Model weights selector. The model reads its weights when a feature is
// created: FindResourceA(module, "WEIGHTS_...", RT_RCDATA), LoadResource, LockResource, SizeofResource. Only this
// module's import table is patched (no global hook); when the host has selected a weight set folder, a resource
// is answered from <folder>\<name>.<CRC32 of the stock resource, 8 hex>.bin. The CRC ties a file to the exact
// stock data it was made from (some modified DLSS-NR DLLs keep the names but store the records in another layout), and
// the file must be the stock size. When there is no usable .bin, a <name>.<CRC>.diff is tried: only what the set
// changed, added in memory to the resource of the DLL being read (DlssNr_WeightsDiff.h). Anything else -> the stock
// weights and a log line; the last outcome per model is kept for the menu (dlssnr_weights_outcome). The DLL on disk is
// never changed.
// The patch is on the loaded module: in a game that loads the same nvngx_dlssnr.dll for its own Neural Rendering,
// features the game creates after a set is chosen get the set too.
#ifdef KSET_FAULT_INJECTION
// Test builds only: the bench sets KSET_FAIL between steps to make one chosen step fail
static bool KsetFail(const char* what)
{
    char v[32] = {};
    return GetEnvironmentVariableA("KSET_FAIL", v, sizeof(v)) && strcmp(v, what) == 0;
}
#endif

namespace nrweights
{

std::mutex g_mutex;
std::wstring g_dirA; // Model A (WEIGHTS_HT or WEIGHTS_PL), empty = stock
std::wstring g_dirB; // Model B (WEIGHTS_CC_SMALL_FP8*), empty = stock
std::string g_log;   // taken by the host (dlssnr_weights_take_log)
std::unordered_set<HMODULE> g_patched;
std::map<std::pair<HMODULE, std::string>, unsigned> g_stockCrc;
// Served copies, keyed by file path, so a set is read once. The model may keep the pointer it locked (the stock one is
// in the image and never goes away), so they stay alive for the process, except where ksetpick::MayFree knows better
// (freeOldCopies).
std::map<std::wstring, std::vector<unsigned char>> g_files;
std::map<const unsigned char*, std::chrono::steady_clock::time_point> g_lockedAt; // when the model last took each one
const unsigned char* g_current[2] = {}; // the copy served last for Model A and B, null = the DLL's own weights
bool g_otherApi = false;                // a D3D11 or Vulkan model was built in this process
std::unordered_map<HGLOBAL, const unsigned char*> g_served; // the model's LoadResource handle -> our copy
unsigned g_reads = 0;
// What the last read of each model's set got (A, B), for dlssnr_weights_outcome
// atomic: the menu asks from its own thread while a read may be unpacking
std::atomic<int> g_outcome[2] {};
// Preset B sets already reported as unusable on a DLL without a Preset B model, once per module and folder
std::set<std::pair<HMODULE, std::wstring>> g_noModelLogged;

// Live kernel sets (see nrkset below). While a set is applied around a create, the weights it comes with are served
// instead of the model's own, and SizeofResource is answered with their size (the plain records are larger).
struct KernelWeights
{
    std::string name;
    const unsigned char* modelA = nullptr; // Model A
    DWORD modelASize = 0;
    const unsigned char* modelB = nullptr; // Model B
    DWORD modelBSize = 0;
    unsigned crcA = 0; // the manifest CRC32 of each (checked when the set was read): names a chosen set's file
    unsigned crcB = 0;
    // A set without weights files: they are made from Base's by these maps (modelA / modelB are null then)
    const ksetconvert::Map* mapA = nullptr;
    const ksetconvert::Map* mapB = nullptr;
};
// What a set with maps serves in this create, made before the model DLL is touched (nrkset::makeWeights)
struct Made
{
    const std::vector<unsigned char>* data = nullptr; // null = not made in this create
    int served = 0;                                   // as g_kernelServed
};
Made g_made[2];
bool makeWeights(HMODULE module, const KernelWeights& kw, bool isA, std::string& why);
const KernelWeights* g_kernel = nullptr; // set while a kernel set is applied
int g_kernelServed[2] = { 0, 0 }; // per model under the applied set: 0 not read, 1 the set's own weights, 2 a chosen
                                  // weights set, 3 own because the chosen set has no usable file
bool g_kernelChosen = false;      // the host chose a kernel set
bool g_hostKernels = false;  // the chosen set runs the model DLL's own kernels (host_kernels): its weights are Base's
bool g_createWindow = false; // a create with a kernel set chosen is running (applied or not)
std::unordered_map<HRSRC, DWORD> g_servedSize; // the model's resource handle -> size of our copy
std::unordered_set<HMODULE> g_sizeofHooked;
std::unordered_set<HMODULE> g_sizeofTried; // a failed patch is logged once

using PFN_FindResourceA = HRSRC(WINAPI*)(HMODULE, LPCSTR, LPCSTR);
using PFN_LockResource = LPVOID(WINAPI*)(HGLOBAL);

void log(const std::string& line)
{
    if (g_log.size() < 64 * 1024)
        g_log += line + "\n";
}

unsigned crc32(const unsigned char* data, size_t size) { return DlssNr::WeightsDiff::Crc32(data, size); }

std::string narrow(const std::wstring& w)
{
    std::string s;
    for (wchar_t c : w)
        s += c < 128 ? (char) c : '?';
    return s;
}

enum class Read
{
    Ok,
    Missing, // the file is not there (file or path not found, and only that)
    WrongSize,
    Failed
};

using OutcomeKind = DlssNr::WeightsOutcome::Kind;

// A file closed when it goes out of scope, whichever way the function leaves
struct FileHandle
{
    HANDLE h = INVALID_HANDLE_VALUE;
    FileHandle() = default;
    FileHandle(const FileHandle&) = delete;
    FileHandle& operator=(const FileHandle&) = delete;
    ~FileHandle()
    {
        if (h != INVALID_HANDLE_VALUE)
            CloseHandle(h);
    }
};

// What one try at one file came to. `osError` is the Windows error when there was one.
struct Attempt
{
    Read result = Read::Missing;
    OutcomeKind kind = OutcomeKind::NoFile;
    std::string why; // after the file's path in the log line
    long long onDisk = -1;
    DWORD osError = 0;
    bool cached = false; // answered from memory: nothing was read or rebuilt
    long long ms = 0;    // time to rebuild, when it was
};

std::string withError(const std::string& why, DWORD osError)
{
    return osError != 0 ? why + " (Windows error " + std::to_string(osError) + ")" : why;
}

// Only a missing file counts as missing: a file that is there but cannot be opened (sharing, access) is a failure
bool openFile(const std::wstring& path, FileHandle& file, Attempt& a)
{
    file.h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (file.h != INVALID_HANDLE_VALUE)
        return true;
    a.osError = GetLastError();
    const bool missing = a.osError == ERROR_FILE_NOT_FOUND || a.osError == ERROR_PATH_NOT_FOUND;
    a.result = missing ? Read::Missing : Read::Failed;
    a.kind = missing ? OutcomeKind::NoFile : OutcomeKind::Unreadable;
    a.why = withError("could not be opened", missing ? 0 : a.osError);
    return false;
}

bool readExactly(HANDLE file, unsigned char* to, size_t size, DWORD& osError)
{
    DWORD got = 0;
    if (ReadFile(file, to, (DWORD) size, &got, nullptr) && got == size)
        return true;
    osError = GetLastError();
    return false;
}

// Only a file of the stock size is read and kept (a wrong one is left on disk and asked again next time).
const std::vector<unsigned char>* readFile(const std::wstring& path, DWORD expected, Attempt& a)
{
    auto found = g_files.find(path);
    if (found != g_files.end())
    {
        a.result = Read::Ok;
        a.cached = true;
        return &found->second;
    }
    FileHandle file;
    if (!openFile(path, file, a))
        return nullptr;
    LARGE_INTEGER size {};
    if (!GetFileSizeEx(file.h, &size))
    {
        a.osError = GetLastError();
        a.result = Read::Failed;
        a.kind = OutcomeKind::Unreadable;
        a.why = withError("could not be read", a.osError);
        return nullptr;
    }
    a.onDisk = size.QuadPart;
    if (size.QuadPart != (long long) expected)
    {
        a.result = Read::WrongSize;
        a.kind = OutcomeKind::OtherDll;
        return nullptr;
    }
    std::vector<unsigned char> data;
    try
    {
#ifdef KSET_FAULT_INJECTION
        if (KsetFail("readalloc"))
            throw std::bad_alloc();
#endif
        data.resize((size_t) size.QuadPart);
    }
    catch (const std::bad_alloc&)
    {
        a.result = Read::Failed;
        a.kind = OutcomeKind::OutOfMemory;
        a.why = "could not be loaded, not enough memory";
        return nullptr;
    }
    if (!readExactly(file.h, data.data(), data.size(), a.osError))
    {
        a.result = Read::Failed;
        a.kind = OutcomeKind::Unreadable;
        a.why = withError("could not be read", a.osError);
        return nullptr;
    }
    a.result = Read::Ok;
    return &(g_files[path] = std::move(data));
}

// A difference file that failed, remembered by path, size and last write time: the next create does not unpack it
// again, and a replaced file (other size or time) is tried afresh. Out-of-memory and read errors are not remembered,
// they may pass.
struct KnownBad
{
    long long size = 0;
    unsigned long long written = 0;
    OutcomeKind kind = OutcomeKind::Damaged;
    std::string why;
};
std::map<std::wstring, KnownBad> g_knownBad;

// A difference file: read, checked and added to the model's own weights. Same contract as readFile (kept for the
// process, keyed by path).
const std::vector<unsigned char>* readDiff(const std::wstring& path, const unsigned char* stock, DWORD size,
                                           unsigned stockCrc, Attempt& a)
{
    namespace WD = DlssNr::WeightsDiff;
    auto found = g_files.find(path);
    if (found != g_files.end())
    {
        a.result = Read::Ok;
        a.cached = true;
        return &found->second;
    }
    FileHandle file;
    if (!openFile(path, file, a))
        return nullptr;
    a.result = Read::Failed;
    BY_HANDLE_FILE_INFORMATION info {};
    if (!GetFileInformationByHandle(file.h, &info))
    {
        a.osError = GetLastError();
        a.kind = OutcomeKind::Unreadable;
        a.why = withError("could not be read", a.osError);
        return nullptr;
    }
    const long long onDisk = ((long long) info.nFileSizeHigh << 32) | info.nFileSizeLow;
    const unsigned long long written =
        ((unsigned long long) info.ftLastWriteTime.dwHighDateTime << 32) | info.ftLastWriteTime.dwLowDateTime;
    a.onDisk = onDisk;
    const auto bad = g_knownBad.find(path);
    if (bad != g_knownBad.end() && bad->second.size == onDisk && bad->second.written == written)
    {
        a.cached = true;
        a.kind = bad->second.kind;
        a.why = bad->second.why + "; checked before, not read again";
        return nullptr;
    }
    const auto fail = [&](OutcomeKind kind, const std::string& why, bool remember)
    {
        a.kind = kind;
        a.why = why;
        if (remember)
            g_knownBad[path] = { onDisk, written, kind, why };
        return nullptr;
    };

    // The size is bounded by the model's real resource, and the header checked, before the payload is read
    if ((unsigned long long) onDisk > WD::MaxFileSize(size))
        return fail(OutcomeKind::OtherDll, "is too large for the model's weights", true);
    unsigned char header[WD::kHeaderSize] {};
    if (onDisk >= (long long) WD::kHeaderSize && !readExactly(file.h, header, sizeof(header), a.osError))
        return fail(OutcomeKind::Unreadable, withError("could not be read", a.osError), false);
    const auto headerStatus = WD::CheckHeader(header, (unsigned long long) onDisk, size, stockCrc);
    if (headerStatus != WD::Status::Ok)
        return fail(WD::OutcomeOf(headerStatus), WD::Reason(headerStatus), true);

    try
    {
        std::vector<unsigned char> packed((size_t) onDisk);
        memcpy(packed.data(), header, sizeof(header));
        if (!readExactly(file.h, packed.data() + sizeof(header), packed.size() - sizeof(header), a.osError))
            return fail(OutcomeKind::Unreadable, withError("could not be read", a.osError), false);
        std::vector<unsigned char> rebuilt;
        unsigned long unpackError = 0;
        const auto started = std::chrono::steady_clock::now();
        const auto status =
            WD::Rebuild(packed.data(), packed.size(), stock, size, stockCrc, WD::UnpackLzms, rebuilt, &unpackError);
        if (status != WD::Status::Ok)
        {
            a.osError = unpackError;
            return fail(WD::OutcomeOf(status), withError(WD::Reason(status), unpackError),
                        status != WD::Status::OutOfMemory);
        }
        a.ms =
            std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started).count();
        a.result = Read::Ok;
        return &(g_files[path] = std::move(rebuilt));
    }
    catch (const std::bad_alloc&)
    {
        return fail(OutcomeKind::OutOfMemory, "could not be loaded, not enough memory", false);
    }
}

HRSRC hookFindResource(HMODULE module, LPCSTR name, LPCSTR type);

int modelIndex(LPCSTR name) { return strcmp(name, "WEIGHTS_CC_SMALL_FP8") == 0 ? 1 : 0; }

// No exception may leave this hook: it runs inside the model DLL's own frames. Out of memory while reading or
// rebuilding a set (or anything else unexpected) means the model's own weights and a log line.
// A failure on the way: the model's own weights, the outcome and one log line (itself guarded, it may need memory)
void failedRead(HMODULE module, LPCSTR name, OutcomeKind kind, const char* what)
{
    try
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        const HRSRC own = FindResourceA(module, name, MAKEINTRESOURCEA(10));
        HGLOBAL handle = LoadResource(module, own);
        g_served.erase(handle);
        g_servedSize.erase(own);
        // Under an applied kernel set the "own" weights are the set's, not the DLL's: the kernels run are the set's
        // and only its weights match them
        bool kernelOwn = false;
        if (g_kernel != nullptr && !IS_INTRESOURCE(name))
        {
            const bool isA = strcmp(name, "WEIGHTS_HT") == 0 || strcmp(name, "WEIGHTS_PL") == 0;
            const bool isB = strcmp(name, "WEIGHTS_CC_SMALL_FP8") == 0;
            if ((isA || isB) && (isA ? g_kernel->modelA : g_kernel->modelB) != nullptr)
            {
                g_served[handle] = isA ? g_kernel->modelA : g_kernel->modelB;
                g_servedSize[own] = isA ? g_kernel->modelASize : g_kernel->modelBSize;
                g_kernelServed[isA ? 0 : 1] = 3;
                kernelOwn = true;
            }
        }
        if (!IS_INTRESOURCE(name))
            g_outcome[modelIndex(name)] = (int) kind;
        log(std::string("weights, read ") + (IS_INTRESOURCE(name) ? "?" : name) +
            (kernelOwn ? ": the kernel set's own weights (" : ": stock (") + what + ")");
    }
    catch (...)
    {
    }
}

bool mappedCreate(LPCSTR name)
{
    std::lock_guard<std::mutex> lock(g_mutex);
    return g_kernel != nullptr && !IS_INTRESOURCE(name) && strncmp(name, "WEIGHTS_", 8) == 0 &&
           (modelIndex(name) == 1 ? g_kernel->mapB : g_kernel->mapA) != nullptr;
}

HRSRC WINAPI hkFindResourceA(HMODULE module, LPCSTR name, LPCSTR type)
{
    try
    {
        const HRSRC resource = hookFindResource(module, name, type);
        if (resource != nullptr && type == MAKEINTRESOURCEA(10) && !IS_INTRESOURCE(name) &&
            strncmp(name, "WEIGHTS_", 8) == 0)
        {
            std::lock_guard<std::mutex> lock(g_mutex);
            const auto served = g_served.find(LoadResource(module, resource));
            g_current[modelIndex(name)] = served == g_served.end() ? nullptr : served->second;
            if (served != g_served.end())
                g_lockedAt[served->second] = std::chrono::steady_clock::now(); // it is about to
        }
        return resource;
    }
    catch (const std::bad_alloc&)
    {
        failedRead(module, name, OutcomeKind::OutOfMemory, "not enough memory to read the set");
    }
    catch (...)
    {
        failedRead(module, name, OutcomeKind::Unreadable, "an unexpected error while reading the set");
    }
    // The kernels of a set with maps cannot read the DLL's own weights: no weights at all, so the create fails
    if (mappedCreate(name))
        return nullptr;
    return FindResourceA(module, name, type);
}

HRSRC hookFindResource(HMODULE module, LPCSTR name, LPCSTR type)
{
    HRSRC resource = FindResourceA(module, name, type);
    if (resource == nullptr || IS_INTRESOURCE(name) || type != MAKEINTRESOURCEA(10) ||
        strncmp(name, "WEIGHTS_", 8) != 0)
        return resource;

    std::lock_guard<std::mutex> lock(g_mutex);
    HGLOBAL handle = LoadResource(module, resource); // the same handle the model's own LoadResource gets
    g_served.erase(handle);
    g_servedSize.erase(resource);
    // The resource name exactly (a set's files are <name>.<CRC32>.bin or .diff, which is what OptiScaler lists them by)
    // WEIGHTS_PL is Model A under that name in some modified DLSS-NR DLLs
    const bool isA = strcmp(name, "WEIGHTS_HT") == 0 || strcmp(name, "WEIGHTS_PL") == 0;
    const bool isB = strcmp(name, "WEIGHTS_CC_SMALL_FP8") == 0;
    const std::wstring& setDir = isA ? g_dirA : g_dirB;
    if (!isA && !isB) // a resource that belongs to neither model: always the DLL's own
    {
        if (!g_dirA.empty() || !g_dirB.empty())
            log("read " + std::string(name) + ": stock (not a Model A or Model B weights resource)");
        return resource;
    }
    // A Preset B set on a DLL that has no Preset B model: the model reads only Model A's weights, so this read is the
    // one place to say the set is not in use. Once per DLL and folder.
    if (isA && !g_dirB.empty() && FindResourceA(module, "WEIGHTS_CC_SMALL_FP8", MAKEINTRESOURCEA(10)) == nullptr)
    {
        g_outcome[1] = (int) OutcomeKind::NoModel;
        if (g_noModelLogged.insert({ module, g_dirB }).second)
            log("Model B weights: stock (this model DLL has no WEIGHTS_CC_SMALL_FP8, so no Preset B model; the set "
                "in " +
                narrow(g_dirB) + " is not used)");
    }
    if (g_kernel !=
        nullptr) // a kernel set is applied around this create: its own weights, or a chosen set's file for them
    {
        g_reads++;
        const unsigned char* own = isA ? g_kernel->modelA : g_kernel->modelB;
        const DWORD ownSize = isA ? g_kernel->modelASize : g_kernel->modelBSize;
        const unsigned ownCrc = isA ? g_kernel->crcA : g_kernel->crcB;
        const std::string head = std::string(isA ? "Model A" : "Model B") + " weights, read " + std::string(name) +
                                 " #" + std::to_string(g_reads) + ": ";
        int& served = g_kernelServed[isA ? 0 : 1];
        if ((isA ? g_kernel->mapA : g_kernel->mapB) != nullptr)
        {
            // Made before the create for the model its preset runs. Another one is made here; if that fails there is
            // nothing these kernels can read, so the model gets no weights and the create fails.
            Made& made = g_made[isA ? 0 : 1];
            std::string why;
            if (made.data == nullptr && !makeWeights(module, *g_kernel, isA, why))
            {
                log(head + "kernel set " + g_kernel->name + " has none: " + why);
                return nullptr;
            }
            served = made.served;
            g_served[handle] = made.data->data();
            g_servedSize[resource] = (DWORD) made.data->size();
            log(head + "kernel set " + g_kernel->name + " (" + std::to_string(made.data->size()) +
                " bytes, converted)");
            return resource;
        }
        served = 1;
        g_served[handle] = own;
        g_servedSize[resource] = ownSize;
        if (setDir.empty())
        {
            log(head + "kernel set " + g_kernel->name + " (" + std::to_string(ownSize) + " bytes)");
            return resource;
        }
        // The layout is the kernel set's: its files carry the CRC of the kernel set's own weights, not the base DLL's.
        // A full file first, then a difference file made against those weights.
        const std::string file = ksetpick::FileName(name, ownCrc);
        const std::wstring path = setDir + L"\\" + std::wstring(file.begin(), file.end());
        Attempt bin;
        const auto* data = readFile(path, ownSize, bin);
        const auto outcome = ksetpick::Decide(bin.result != Read::Missing, bin.result == Read::Failed,
                                              bin.result == Read::Ok ? (long long) ownSize : bin.onDisk, ownSize);
        if (outcome == ksetpick::Outcome::Chosen && data != nullptr)
        {
            g_served[handle] = data->data();
            served = 2;
            g_outcome[isA ? 0 : 1] = (int) OutcomeKind::Served;
            log(head + "kernel set " + g_kernel->name + " with " + narrow(path));
            return resource;
        }
        char diffName[96];
        snprintf(diffName, sizeof(diffName), "%s.%08X.diff", name, ownCrc);
        const std::wstring diffPath = setDir + L"\\" + std::wstring(diffName, diffName + strlen(diffName));
        Attempt diff;
        if (const auto* rebuilt = readDiff(diffPath, own, ownSize, ownCrc, diff); rebuilt != nullptr)
        {
            g_served[handle] = rebuilt->data();
            served = 2;
            g_outcome[isA ? 0 : 1] = (int) OutcomeKind::Served;
            log(head + "kernel set " + g_kernel->name + " with " + narrow(diffPath) +
                (diff.cached ? " (already rebuilt)"
                             : " (rebuilt from the kernel set's own weights, " + std::to_string(diff.ms) + " ms)"));
            return resource;
        }
        served = 3;
        const bool diffTried = diff.result != Read::Missing;
        g_outcome[isA ? 0 : 1] = (int) (diffTried ? diff.kind : bin.kind);
        log(head + "kernel set " + g_kernel->name + "'s own weights: " +
            (diffTried                                 ? narrow(diffPath) + " " + diff.why
             : outcome == ksetpick::Outcome::NoFile    ? "no " + narrow(path) + " and no " + narrow(diffPath)
             : outcome == ksetpick::Outcome::WrongSize ? narrow(path) + " is " + std::to_string(bin.onDisk) +
                                                             " bytes, the kernel set's is " + std::to_string(ownSize)
                                                       : narrow(path) + " could not be read"));
        return resource;
    }
    if (g_kernelChosen && !g_hostKernels && !g_createWindow)
        log("read " + std::string(name) + " outside a create with a kernel set chosen: not the set's weights");
    if (setDir.empty()) // the DLL's own weights: nothing to say, most players never pick a set
        return resource;
    const auto setOutcome = [&](OutcomeKind kind) { g_outcome[isA ? 0 : 1] = (int) kind; };
    g_reads++;
    const std::string head = std::string(isA ? "Model A" : "Model B") + " weights, read " + std::string(name) + " #" +
                             std::to_string(g_reads) + ": ";

    const auto* stock = (const unsigned char*) LockResource(handle);
    const DWORD size = SizeofResource(module, resource);
    if (stock == nullptr || size == 0)
    {
        setOutcome(OutcomeKind::Unreadable);
        log(head + "stock (the model's own resource could not be read)");
        return resource;
    }
    // Keyed by module: the forwarder never unloads the model DLL, so a module handle names one DLL for the process
    auto key = std::make_pair(module, std::string(name));
    auto crc = g_stockCrc.find(key);
    if (crc == g_stockCrc.end())
        crc = g_stockCrc.emplace(key, crc32(stock, size)).first;

    const auto pathFor = [&](const char* extension)
    {
        char file[96];
        snprintf(file, sizeof(file), "%s.%08X.%s", name, crc->second, extension);
        return setDir + L"\\" + std::wstring(file, file + strlen(file));
    };
    const std::wstring binPath = pathFor("bin");
    const std::wstring diffPath = pathFor("diff");

    // A full file first; when it is missing, wrong or unreadable, a difference file for the same resource and DLL
    Attempt bin;
    if (const auto* data = readFile(binPath, size, bin); data != nullptr)
    {
        g_served[handle] = data->data();
        setOutcome(OutcomeKind::Served);
        log(head + "served " + narrow(binPath));
        return resource;
    }
    Attempt diff;
    if (const auto* rebuilt = readDiff(diffPath, stock, size, crc->second, diff); rebuilt != nullptr)
    {
        g_served[handle] = rebuilt->data();
        setOutcome(OutcomeKind::Served);
        std::string line =
            head + "served " + narrow(diffPath) +
            (diff.cached ? " (already rebuilt)"
                         : " (rebuilt from the model's own weights, " + std::to_string(diff.ms) + " ms)");
        if (bin.result != Read::Missing)
            line += "; " + narrow(binPath) + " was not used";
        log(line);
        return resource;
    }

    // Stock. The difference file's account when there is one, else the full file's.
    if (diff.result == Read::Missing && bin.result == Read::Missing)
    {
        setOutcome(OutcomeKind::NoFile);
        log(head + "stock (no " + narrow(binPath) + " and no " + narrow(diffPath) + ")");
    }
    else if (diff.result != Read::Missing)
    {
        setOutcome(diff.kind);
        std::string line = head + "stock (" + narrow(diffPath) + " " + diff.why;
        if (bin.result == Read::WrongSize)
            line += "; " + narrow(binPath) + " is " + std::to_string(bin.onDisk) + " bytes, the model's is " +
                    std::to_string(size);
        else if (bin.result != Read::Missing)
            line += "; " + narrow(binPath) + " " + bin.why;
        log(line + ")");
    }
    else
    {
        setOutcome(bin.kind);
        if (bin.result == Read::WrongSize)
            log(head + "stock (" + narrow(binPath) + " is " + std::to_string(bin.onDisk) + " bytes, the model's is " +
                std::to_string(size) + ")");
        else
            log(head + "stock (" + narrow(binPath) + " " + bin.why + ")");
    }
    return resource;
}

LPVOID WINAPI hkLockResource(HGLOBAL handle)
{
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        auto found = g_served.find(handle);
        if (found != g_served.end())
        {
            try
            {
                g_lockedAt[found->second] = std::chrono::steady_clock::now();
            }
            catch (const std::bad_alloc&)
            {
                g_otherApi = true; // the time is not known: nothing is freed any more
            }
            return (LPVOID) found->second;
        }
    }
    return LockResource(handle);
}

// After a D3D12 create returned: the copies of weights sets tried earlier go (up to 290 MB each). Under g_mutex.
void freeOldCopies(bool testedDll)
{
    g_made[0] = g_made[1] = {};
    const auto now = std::chrono::steady_clock::now();
    for (auto file = g_files.begin(); file != g_files.end();)
    {
        const unsigned char* data = file->second.data();
        const auto at = g_lockedAt.find(data);
        // One never taken (made for a create that then failed) has no model that could read it
        const double since = at == g_lockedAt.end() ? 1e9 : std::chrono::duration<double>(now - at->second).count();
        if (!ksetpick::MayFree(testedDll, g_otherApi, data == g_current[0] || data == g_current[1], since))
        {
            ++file;
            continue;
        }
        for (auto served = g_served.begin(); served != g_served.end();)
            served = served->second == data ? g_served.erase(served) : std::next(served);
        if (at != g_lockedAt.end())
            g_lockedAt.erase(at);
        file = g_files.erase(file);
    }
}

DWORD WINAPI hkSizeofResource(HMODULE module, HRSRC resource)
{
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        auto found = g_servedSize.find(resource);
        if (found != g_servedSize.end())
            return found->second;
    }
    return SizeofResource(module, resource);
}

bool patchImport(HMODULE module, const char* importName, void* detour)
{
    auto* base = (unsigned char*) module;
    auto* dos = (IMAGE_DOS_HEADER*) base;
    if (dos->e_magic != IMAGE_DOS_SIGNATURE)
        return false;
    auto* nt = (IMAGE_NT_HEADERS*) (base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE)
        return false;
    const auto& dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    if (dir.VirtualAddress == 0)
        return false;
    bool patched = false;
    for (auto* desc = (IMAGE_IMPORT_DESCRIPTOR*) (base + dir.VirtualAddress); desc->Name != 0; ++desc)
    {
        if (desc->OriginalFirstThunk == 0)
            continue;
        auto* names = (IMAGE_THUNK_DATA*) (base + desc->OriginalFirstThunk);
        auto* iat = (IMAGE_THUNK_DATA*) (base + desc->FirstThunk);
        for (size_t i = 0; iat[i].u1.Function != 0; ++i)
        {
            if (names[i].u1.Ordinal & IMAGE_ORDINAL_FLAG)
                continue;
            auto* byName = (IMAGE_IMPORT_BY_NAME*) (base + names[i].u1.AddressOfData);
            if (strcmp((const char*) byName->Name, importName) != 0)
                continue;
            DWORD old = 0;
            if (!VirtualProtect(&iat[i].u1.Function, sizeof(void*), PAGE_READWRITE, &old))
                continue;
            iat[i].u1.Function = (ULONG_PTR) detour;
            VirtualProtect(&iat[i].u1.Function, sizeof(void*), old, &old);
            patched = true;
        }
    }
    return patched;
}

// Called right after the model DLL is loaded, before any feature is created.
void watch(HMODULE module)
{
    if (module == nullptr)
        return;
    std::lock_guard<std::mutex> lock(g_mutex);
    if (!g_patched.insert(module).second)
        return;
    const bool find = patchImport(module, "FindResourceA", (void*) &hkFindResourceA);
    const bool lockRes = patchImport(module, "LockResource", (void*) &hkLockResource);
    // SizeofResource is only answered for a kernel set's own weights: it is patched when a set is first applied
    // (ensureSizeofHook), so a player without a set has one import patched less and no log line about it
    log(find && lockRes ? "weights selector ready on the model DLL"
                        : "weights selector NOT available: the model DLL does not import FindResourceA/LockResource");
}

// The SizeofResource patch of a kernel set (see watch). True when the model DLL has it.
bool ensureSizeofHook(HMODULE module)
{
    // The log text is kept under the same lock (log() appends to a shared buffer)
    std::lock_guard<std::mutex> lock(g_mutex);
    if (g_sizeofHooked.count(module) != 0)
        return true;
    const bool firstTry = g_sizeofTried.insert(module).second;
    const bool hooked = patchImport(module, "SizeofResource", (void*) &hkSizeofResource);
    if (hooked)
        g_sizeofHooked.insert(module);
    else if (firstTry)
        log("kernel-set weights NOT available: the model DLL does not import SizeofResource");
    return hooked;
}

// A folder as the host gives it, without a trailing separator
std::wstring trimDir(const wchar_t* dir)
{
    std::wstring d = dir ? dir : L"";
    while (!d.empty() && (d.back() == L'\\' || d.back() == L'/'))
        d.pop_back();
    return d;
}

} // namespace nrweights

// ---------------------------------------------------------------------------------------------
// Live kernel sets.
//
// The plain FP16 DLL this forwarder loads can run another build's GPU kernels and weights, chosen while the
// process runs. The DLL on disk is never changed. A set (made by the set packing tool) is the 7 big
// kernel containers of that build plus its weights. Around a feature that WE create, and only then, three things
// in the loaded base DLL are changed and put back as soon as the create returns, so features the game creates
// itself are never affected:
//   - the two fp8 renaming passes in the descriptor builder are skipped (the plain build runs plain kernel names),
//   - the 7 `lea r8,[container]` that hand the containers to the module registration point at the set's copies,
//   - the 7 container sizes the registration is given are the set's.
// The registration keeps the pointers it was given, so the set's copies stay alive for the process. Weights: the
// plain records are larger than the stock resources, so the weights hook also answers SizeofResource.
// Nothing is changed unless the loaded module is exactly the known base and every byte to be changed holds the
// expected value; any failure leaves the process on Base and is logged.
// ---------------------------------------------------------------------------------------------
namespace nrkset
{

constexpr int kModules = 7;
struct Site
{
    DWORD lea; // RVA of `lea r8,[rip+disp32]`; the same in every model DLL build the sets know (the container each one
               // points at, and its size, are in the host table of kernel_regs.h)
};
constexpr Site kSites[kModules] = { { 0x605f3 }, { 0x6060b }, { 0x60626 }, { 0x60641 },
                                    { 0x6065c }, { 0x60677 }, { 0x60692 } };
constexpr DWORD kRenameCall = 0x60370; // call of the fp8 renaming pass, Model A config
constexpr DWORD kSmallCall = 0x603aa;  // the same for Model B
constexpr DWORD kFp8Pass = 0x572f0;
constexpr DWORD kSizeTable = 0x470540; // 7 qwords
constexpr DWORD kBaseSizeOfImage = 276271104;
constexpr DWORD kBaseTimeStamp = 1790318716;
constexpr DWORD kBaseCheckSum = 0;

bool isKnownBase(const unsigned char* module)
{
    const auto* nt = (const IMAGE_NT_HEADERS*) (module + ((const IMAGE_DOS_HEADER*) module)->e_lfanew);
    return nt->OptionalHeader.SizeOfImage == kBaseSizeOfImage && nt->FileHeader.TimeDateStamp == kBaseTimeStamp &&
           nt->OptionalHeader.CheckSum == kBaseCheckSum;
}

// The model DLL's row in the host table (kernel_regs.h: the ShortFuse compat build, or the signed NVIDIA 310.9.16 for
// Base only), null when it is neither
const ksetregs::HostImage* hostOf(const unsigned char* module)
{
    const auto* nt = (const IMAGE_NT_HEADERS*) (module + ((const IMAGE_DOS_HEADER*) module)->e_lfanew);
    return ksetregs::FindHostImage(nt->OptionalHeader.SizeOfImage, nt->FileHeader.TimeDateStamp,
                                   nt->OptionalHeader.CheckSum);
}

// What one create changed and what it must be put back to
struct Patch
{
    unsigned char* at = nullptr;
    std::vector<unsigned char> was, now;
};

struct Set
{
    std::string name;
    unsigned char* region = nullptr;  // this set's own memory: its containers, in reach of the module's code
    size_t offset[kModules] {};       // of each container in `region` (an edited set holds only the modules it changed)
    unsigned char* addr[kModules] {}; // where each container is: in `region`, or in the parent set's own
    size_t size[kModules] {};
    bool hostKernels = false; // host_kernels: the containers are the model DLL's own, there are no weights of its own
    std::vector<int> sms;     // GPU architectures every module has code for
    const std::vector<unsigned char>*wA = nullptr, *wB = nullptr; // in g_weightFiles
    nrweights::KernelWeights kw;
};

// Under nrweights::g_mutex
std::wstring g_dir;
int g_state =
    0; // last create: 0 = Base (no set chosen), 1 = set applied, -1 = set refused (Base ran), -2 = left patched
std::string g_reason;                          // why the last create ran Base, empty otherwise (dlssnr_kernels_reason)
std::map<std::wstring, std::string> g_refused; // a set folder that failed to load, and why; select() forgets it

// A folder compared the way Windows does
std::wstring lowered(std::wstring s)
{
    for (wchar_t& c : s)
        c = (wchar_t) towlower(c);
    return s;
}

// Under nrweights::g_mutex too
int g_lastSm = 0;        // the architecture of the last GPU a set was asked about (0 = not asked yet)
std::string g_apiLogged; // the unsupported API already logged for the chosen set

// Under g_snippetMutex (create path only)
// Weights are kept once per file content (CRC32 + size, both from a manifest that was checked), so two sets of one
// weights family share one copy however their folders are spelled.
std::map<std::pair<unsigned, unsigned long long>, std::vector<unsigned char>> g_weightFiles;
std::map<std::pair<unsigned, unsigned long long>, ksetconvert::Map> g_weightMaps; // the same for the maps
std::map<std::wstring, Set> g_loaded;                                             // key: lower-cased folder
// Edits that could not be put back. While any are left no create runs (the model DLL is not the base any more), and
// every create starts by trying again.
std::vector<Patch> g_unrestored;

// Slicing-by-8 CRC32: the packs are hundreds of MB and are checked once per process
unsigned crcFast(const unsigned char* p, size_t n)
{
    static unsigned t[8][256];
    static std::once_flag once;
    std::call_once(once,
                   []
                   {
                       for (unsigned i = 0; i < 256; i++)
                       {
                           unsigned c = i;
                           for (int k = 0; k < 8; k++)
                               c = c & 1 ? 0xEDB88320u ^ (c >> 1) : c >> 1;
                           t[0][i] = c;
                       }
                       for (unsigned i = 0; i < 256; i++)
                           for (int s = 1; s < 8; s++)
                               t[s][i] = (t[s - 1][i] >> 8) ^ t[0][t[s - 1][i] & 0xFF];
                   });
    unsigned c = 0xFFFFFFFFu;
    while (n >= 8)
    {
        unsigned a, b;
        memcpy(&a, p, 4);
        memcpy(&b, p + 4, 4);
        a ^= c;
        c = t[7][a & 0xFF] ^ t[6][(a >> 8) & 0xFF] ^ t[5][(a >> 16) & 0xFF] ^ t[4][a >> 24] ^ t[3][b & 0xFF] ^
            t[2][(b >> 8) & 0xFF] ^ t[1][(b >> 16) & 0xFF] ^ t[0][b >> 24];
        p += 8;
        n -= 8;
    }
    while (n--)
        c = t[0][(c ^ *p++) & 0xFF] ^ (c >> 8);
    return c ^ 0xFFFFFFFFu;
}

bool plainName(const std::string& s)
{
    return !s.empty() && s.find_first_of("\\/:") == std::string::npos && s.find("..") == std::string::npos;
}

std::string fileOf(const std::wstring& path)
{
    const size_t at = path.find_last_of(L"\\/");
    return nrweights::narrow(at == std::wstring::npos ? path : path.substr(at + 1));
}

struct FileHandle
{
    HANDLE h;
    ~FileHandle()
    {
        if (h != INVALID_HANDLE_VALUE)
            CloseHandle(h);
    }
};

// A whole file that must have exactly this size and CRC32. The reason names the file, not the folder.
bool readChecked(const std::wstring& path, unsigned long long size, unsigned crc, std::vector<unsigned char>& out,
                 std::string& why)
{
    FileHandle file { CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr) };
    if (file.h == INVALID_HANDLE_VALUE)
    {
        why = fileOf(path) + " is missing";
        return false;
    }
    LARGE_INTEGER onDisk {};
    if (!GetFileSizeEx(file.h, &onDisk) || (unsigned long long) onDisk.QuadPart != size || size == 0 ||
        size > 0x7fffffffull)
    {
        why = fileOf(path) + " has the wrong size";
        return false;
    }
    out.resize((size_t) size);
    DWORD got = 0;
    if (!ReadFile(file.h, out.data(), (DWORD) size, &got, nullptr) || got != size)
    {
        why = fileOf(path) + " could not be read";
        return false;
    }
    if (crcFast(out.data(), out.size()) != crc)
    {
        why = fileOf(path) + " is damaged (CRC32 does not match its manifest)";
        return false;
    }
    return true;
}

// One weights file, read once per content
const std::vector<unsigned char>* weightFile(const std::wstring& path, unsigned long long size, unsigned crc,
                                             std::string& why)
{
    const auto key = std::make_pair(crc, size);
    auto found = g_weightFiles.find(key);
    if (found != g_weightFiles.end())
        return &found->second;
    std::vector<unsigned char> data;
    if (!readChecked(path, size, crc, data, why))
        return nullptr;
    return &(g_weightFiles[key] = std::move(data));
}

// One weights map, read and checked once per content
const ksetconvert::Map* weightMap(const std::wstring& path, unsigned long long size, unsigned crc,
                                  unsigned long long toSize, unsigned toCrc, std::string& why)
{
    const auto key = std::make_pair(crc, size);
    auto found = g_weightMaps.find(key);
    if (found == g_weightMaps.end())
    {
        std::vector<unsigned char> data;
        if (!readChecked(path, size, crc, data, why))
            return nullptr;
        ksetconvert::Map map;
        if (!ksetconvert::Parse(data.data(), data.size(), map, why))
        {
            why = fileOf(path) + " " + why;
            return nullptr;
        }
        found = g_weightMaps.emplace(key, std::move(map)).first;
    }
    if (found->second.head.toSize != toSize || found->second.head.toCrc != toCrc)
    {
        why = fileOf(path) + " is for other weights than set.txt names";
        return nullptr;
    }
    return &found->second;
}

std::vector<std::string> split(const std::string& s, char c)
{
    std::vector<std::string> v;
    size_t a = 0;
    for (;;)
    {
        const size_t b = s.find(c, a);
        v.push_back(s.substr(a, b == std::string::npos ? std::string::npos : b - a));
        if (b == std::string::npos)
            return v;
        a = b + 1;
    }
}

// Free memory within 2 GB of the module (every `lea` reaches +-2 GB): above the image first, then below it. Regions are
// walked from a start address forward, because VirtualQuery reports the page it was asked about, not where its region
// begins.
unsigned char* allocNear(const unsigned char* module, size_t imageSize, size_t total)
{
    SYSTEM_INFO si {};
    GetSystemInfo(&si);
    const uintptr_t gran = si.dwAllocationGranularity;
    const uintptr_t lo = (uintptr_t) module, hi = lo + imageSize;
    constexpr uintptr_t kReach = 0x7ff00000;
    auto up = [&](uintptr_t x) { return (x + gran - 1) / gran * gran; };
    for (uintptr_t a = up(hi); a + total < lo + kReach;)
    {
        MEMORY_BASIC_INFORMATION mbi {};
        if (!VirtualQuery((void*) a, &mbi, sizeof(mbi)))
            break;
        const uintptr_t end = (uintptr_t) mbi.BaseAddress + mbi.RegionSize;
        if (mbi.State == MEM_FREE && a + total <= end)
            if (void* p = VirtualAlloc((void*) a, total, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE))
                return (unsigned char*) p;
        a = up(end);
    }
    // Below: the free blocks between the lowest reachable address and the image, the one nearest the image first
    struct Block
    {
        uintptr_t start, end;
    };
    std::vector<Block> below;
    const uintptr_t floorAt = lo > kReach ? lo - kReach : (uintptr_t) si.lpMinimumApplicationAddress;
    for (uintptr_t a = (std::max<uintptr_t>) (floorAt, (uintptr_t) si.lpMinimumApplicationAddress); a < lo;)
    {
        MEMORY_BASIC_INFORMATION mbi {};
        if (!VirtualQuery((void*) a, &mbi, sizeof(mbi)))
            break;
        const uintptr_t start = (uintptr_t) mbi.BaseAddress;
        const uintptr_t end = start + mbi.RegionSize;
        if (end <= a)
            break;
        if (mbi.State == MEM_FREE)
            below.push_back({ (std::max) (start, floorAt), (std::min) (end, lo) });
        a = end;
    }
    for (size_t i = below.size(); i-- > 0;)
    {
        const uintptr_t first = up(below[i].start);
        if (below[i].end < total || below[i].end - total < first)
            continue;
        const uintptr_t at = (below[i].end - total) / gran * gran;
        if (at >= first)
            if (void* p = VirtualAlloc((void*) at, total, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE))
                return (unsigned char*) p;
    }
    return nullptr;
}

// The CUDA compute capability of the adapter the D3D12 device is on, as 10 * major + minor (89 = Ada). Asked
// through the driver's own API with the adapter's LUID, which is the way to tell a hybrid laptop's GPUs apart.
int gpuSm(ID3D12Device* device, std::string& why)
{
    static std::map<unsigned long long, int> cache;
    LUID luid = device ? device->GetAdapterLuid() : LUID {};
    const unsigned long long key = ((unsigned long long) luid.HighPart << 32) | luid.LowPart;
    auto found = cache.find(key);
    if (found != cache.end())
        return found->second;
    HMODULE cuda = LoadLibraryExW(L"nvcuda.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    using PFN_Init = int(WINAPI*)(unsigned);
    using PFN_Count = int(WINAPI*)(int*);
    using PFN_Get = int(WINAPI*)(int*, int);
    using PFN_Luid = int(WINAPI*)(char*, unsigned*, int);
    using PFN_Attr = int(WINAPI*)(int*, int, int);
    auto init = cuda ? (PFN_Init) GetProcAddress(cuda, "cuInit") : nullptr;
    auto count = cuda ? (PFN_Count) GetProcAddress(cuda, "cuDeviceGetCount") : nullptr;
    auto get = cuda ? (PFN_Get) GetProcAddress(cuda, "cuDeviceGet") : nullptr;
    auto getLuid = cuda ? (PFN_Luid) GetProcAddress(cuda, "cuDeviceGetLuid") : nullptr;
    auto attr = cuda ? (PFN_Attr) GetProcAddress(cuda, "cuDeviceGetAttribute") : nullptr;
    int n = 0;
    if (!init || !count || !get || !getLuid || !attr || init(0) != 0 || count(&n) != 0 || n <= 0)
    {
        why = "the CUDA driver cannot tell this GPU's architecture";
        return 0;
    }
    for (int i = 0; i < n; i++)
    {
        int dev = 0;
        char l[8] {};
        unsigned mask = 0;
        if (get(&dev, i) != 0 || getLuid(l, &mask, dev) != 0 || memcmp(l, &luid, 8) != 0)
            continue;
        int major = 0, minor = 0;
        if (attr(&major, 75, dev) != 0 || attr(&minor, 76, dev) != 0)
            break;
        return cache[key] = major * 10 + minor;
    }
    why = "this adapter is not a CUDA device";
    return 0;
}

// Reads a set folder: manifest, the 7 containers (copied next to the module) and the family's weights.
// The folder that holds the sets (nr_kernels), from the path of one set folder
std::wstring setRoot(const std::wstring& dir)
{
    const size_t at = dir.find_last_of(L"\\/");
    return at == std::wstring::npos ? std::wstring() : dir.substr(0, at);
}

// The architectures a container has code (ELF entries) for
std::vector<int> containerSms(const unsigned char* c, size_t n)
{
    std::vector<int> have;
    for (size_t q = 0x10; q + 0x40 <= n;)
    {
        unsigned short kind = 0;
        DWORD headerSize = 0, arch = 0;
        unsigned long long payload = 0;
        memcpy(&kind, c + q, 2);
        memcpy(&headerSize, c + q + 4, 4);
        memcpy(&payload, c + q + 8, 8);
        memcpy(&arch, c + q + 0x1c, 4);
        if (headerSize < 0x20 || headerSize > n - q || payload > n - q - headerSize)
            break;
        if (kind == 2)
            have.push_back((int) arch);
        q += headerSize + (size_t) payload;
    }
    return have;
}

// The architectures every module has code for: the first module's, then only those the next ones have too
void intersectSms(std::vector<int>& sms, bool first, const std::vector<int>& have)
{
    if (first)
    {
        sms = have;
        return;
    }
    std::vector<int> both;
    for (int sm : sms)
        if (std::find(have.begin(), have.end(), sm) != have.end())
            both.push_back(sm);
    sms = both;
}

} // namespace nrkset

namespace nrweights
{
// The weights one model gets under a kernel set with maps, into g_made: the chosen set's file for the kernel set's
// layout, else its file for Base's layout (.bin, then .diff) converted, else the DLL's own weights converted. False
// with the reason when not even those can be made. Under g_mutex.
bool makeWeights(HMODULE module, const KernelWeights& kw, bool isA, std::string& why)
{
    const int m = isA ? 0 : 1;
    const char* name = isA ? "WEIGHTS_HT" : "WEIGHTS_CC_SMALL_FP8";
    const ksetconvert::Map& map = isA ? *kw.mapA : *kw.mapB;
    const std::wstring& setDir = isA ? g_dirA : g_dirB;
    const std::string head = std::string(isA ? "Model A" : "Model B") + " weights for kernel set " + kw.name + ": ";
    g_made[m] = {};

    const HRSRC resource = FindResourceA(module, name, MAKEINTRESOURCEA(10));
    const HGLOBAL handle = resource ? LoadResource(module, resource) : nullptr;
    const auto* stock = handle ? (const unsigned char*) LockResource(handle) : nullptr;
    const DWORD size = resource ? SizeofResource(module, resource) : 0;
    if (stock == nullptr || size != map.head.fromSize)
    {
        why = "the model DLL's " + std::string(name) + " is not what the map was made from";
        return false;
    }
    // Keyed as in the hook: one CRC per module and resource for the process
    const auto key = std::make_pair(module, std::string(name));
    auto crc = g_stockCrc.find(key);
    if (crc == g_stockCrc.end())
        crc = g_stockCrc.emplace(key, nrkset::crcFast(stock, size)).first;
    if (crc->second != map.head.fromCrc)
    {
        why = "the model DLL's " + std::string(name) + " is not what the map was made from";
        return false;
    }

    // The converted copy of one source, kept like every served copy. `checkCrc`: the result is known.
    const auto convert = [&](const std::wstring& source, const unsigned char* from,
                             bool checkCrc) -> const std::vector<unsigned char>*
    {
#ifdef KSET_FAULT_INJECTION
        if (KsetFail("convert"))
            throw std::bad_alloc();
#endif
        const auto started = std::chrono::steady_clock::now();
        std::vector<unsigned char> made = ksetconvert::Convert(map, from, ksetconvert::Threads());
        if (checkCrc && nrkset::crcFast(made.data(), made.size()) != map.head.toCrc)
            return nullptr;
        log(head + "converted from " + (checkCrc ? std::string("the model's own") : narrow(source)) + " in " +
            std::to_string(
                std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started)
                    .count()) +
            " ms");
        return &(g_files[source] = std::move(made));
    };
    wchar_t layout[16];
    swprintf(layout, 16, L">%08X", map.head.toCrc);

    int served = 1;
    if (!setDir.empty())
    {
        const auto pathFor = [&](unsigned layoutCrc, const char* extension)
        {
            char file[96];
            snprintf(file, sizeof(file), "%s.%08X.%s", name, layoutCrc, extension);
            return setDir + L"\\" + std::wstring(file, file + strlen(file));
        };
        const auto use = [&](const std::vector<unsigned char>* data)
        {
            g_made[m] = { data, 2 };
            g_outcome[m] = (int) OutcomeKind::Served;
            return true;
        };
        try
        {
            Attempt ready, bin, diff;
            const std::wstring readyPath = pathFor(map.head.toCrc, "bin");
            if (const auto* data = readFile(readyPath, (DWORD) map.head.toSize, ready); data != nullptr)
            {
                log(head + narrow(readyPath));
                return use(data);
            }
            // Base's file is only needed while it is converted: dropped again unless a Base feature was served it
            const std::wstring binPath = pathFor(map.head.fromCrc, "bin"), diffPath = pathFor(map.head.fromCrc, "diff");
            for (const bool full : { true, false })
            {
                const std::wstring& path = full ? binPath : diffPath;
                if (auto have = g_files.find(path + layout); have != g_files.end())
                    return use(&have->second);
                const bool kept = g_files.count(path) != 0;
                const auto* from = full ? readFile(path, size, bin) : readDiff(path, stock, size, crc->second, diff);
                if (from == nullptr)
                    continue;
                struct Drop
                {
                    const std::wstring& path;
                    bool kept;
                    ~Drop()
                    {
                        if (!kept)
                            g_files.erase(path);
                    }
                } drop { path, kept };
                return use(convert(path + layout, from->data(), false));
            }
            const bool diffTried = diff.result != Read::Missing;
            g_outcome[m] = (int) (diffTried ? diff.kind : bin.kind);
            log(head + "the set's own: " +
                (diffTried                       ? narrow(diffPath) + " " + diff.why
                 : bin.result == Read::Missing   ? "no " + narrow(binPath) + " and no " + narrow(diffPath)
                 : bin.result == Read::WrongSize ? narrow(binPath) + " has the wrong size"
                                                 : narrow(binPath) + " " + bin.why));
        }
        catch (const std::bad_alloc&)
        {
            g_outcome[m] = (int) OutcomeKind::OutOfMemory;
            log(head + "the set's own: not enough memory for the chosen weights set");
        }
        served = 3;
    }
    const std::wstring own = L"own:" + std::wstring(name, name + strlen(name)) + layout;
    const std::vector<unsigned char>* data = nullptr;
    if (auto have = g_files.find(own); have != g_files.end())
        data = &have->second;
    else if (data = convert(own, stock, true); data == nullptr)
    {
        why = "the converted " + std::string(name) + " is not what it should be (damaged map)";
        return false;
    }
    g_made[m] = { data, served };
    return true;
}
} // namespace nrweights

namespace nrkset
{

bool readable(const void* p, size_t n);

// A host_kernels set (the pack called Base): no module files and no weights, the containers are the loaded model DLL's
// own (where the base's `lea` points) and its weights stay the DLL's. A recipe on top of it replaces only the modules
// it edits. The caller has checked that this is the known base DLL.
const Set* loadHost(const unsigned char* module, const std::wstring& key, const std::string& text, std::string& why)
{
    // Its containers are in the loaded model DLL: another load of the DLL (another address) is another set
    wchar_t moduleHex[24];
    swprintf(moduleHex, 24, L"@%llx", (unsigned long long) (uintptr_t) module);
    const std::wstring hostKey = key + moduleHex;
    if (auto have = g_loaded.find(hostKey); have != g_loaded.end())
        return &have->second;
    unsigned wantCrc[7] = {};
    if (!ksetregs::ParseContainerCrcs(text, wantCrc))
    {
        why = "set.txt is not a usable manifest (no check of the model DLL's kernels)";
        return nullptr;
    }
    // A pack is for the one model DLL build it was made from: the containers of the compat build and of the signed
    // NVIDIA build differ, so a pack never runs on the other
    const ksetregs::HostImage* host = hostOf(module);
    std::string name;
    bool format = false;
    for (const std::string& line : split(text, '\n'))
    {
        const size_t eq = line.find('=');
        if (eq == std::string::npos)
            continue;
        const std::string k = line.substr(0, eq);
        std::string val = line.substr(eq + 1);
        while (!val.empty() && (val.back() == '\r' || val.back() == ' '))
            val.pop_back();
        if (k == "format")
            format = val == "1";
        else if (k == "name")
            name = val;
    }
    // The same rule as the Kernels page (kernel_regs.h): the pack names the model DLL build it was made from
    const ksetregs::PackFit fit =
        host ? ksetregs::PackFitsModel(ksetregs::ParseBaseId(text), ksetregs::HostBaseId(*host))
             : ksetregs::PackFit::OtherDll;
    if (fit == ksetregs::PackFit::NoIdentity)
    {
        why = "this Base pack does not say which model DLL it was made from; make it again with the Kernels kit";
        return nullptr;
    }
    if (fit != ksetregs::PackFit::Fits)
    {
        why = "this set was made for another model DLL build";
        return nullptr;
    }
    if (!format || name.empty())
    {
        why = "set.txt is not a usable manifest";
        return nullptr;
    }
    Set set;
    set.name = name;
    set.hostKernels = true;
    for (int k = 0; k < kModules; k++)
    {
        unsigned char* at = const_cast<unsigned char*>(module) + host->sites[k].target;
        const size_t size = (size_t) host->sites[k].size;
        unsigned magic = 0;
        unsigned long long len = 0;
        // These are the model DLL's bytes, not the pack's: a mismatch is another model DLL build, never a damaged pack
        if (!readable(at, size))
        {
            why = "module " + std::to_string(k) +
                  " of the loaded model DLL is not a kernel container (another model DLL build)";
            return nullptr;
        }
        memcpy(&magic, at, 4);
        memcpy(&len, at + 8, 8);
        if (magic != 0xBA55ED50u || len + 0x10 != size || crcFast(at, size) != wantCrc[k])
        {
            why = "module " + std::to_string(k) +
                  " of the loaded model DLL is not what the pack was made from (another model DLL build)";
            return nullptr;
        }
        set.addr[k] = at;
        set.size[k] = size;
        intersectSms(set.sms, k == 0, containerSms(at, size));
    }
    set.kw.name = name;
    return &(g_loaded[hostKey] = std::move(set));
}

const Set* load(const unsigned char* module, const std::wstring& dir, std::string& why, int depth = 0)
{
    const std::wstring key = lowered(dir);
    auto have = g_loaded.find(key);
    if (have != g_loaded.end())
        return &have->second;

    const std::wstring manifestPath = dir + L"\\set.txt";
    HANDLE f = CreateFileW(manifestPath.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE)
    {
        why = "no set.txt in " + nrweights::narrow(dir);
        return nullptr;
    }
    std::string text(64 * 1024, '\0');
    DWORD got = 0;
    ReadFile(f, text.data(), (DWORD) text.size(), &got, nullptr);
    CloseHandle(f);
    text.resize(got);

    // A custom set (register edits, see kernel_regs.h) runs the set it is based on until its own kernels are built;
    // resolveEdits() puts them on top once they are
    if (const ksetregs::Recipe recipe = ksetregs::ParseRecipe(text); recipe.ok && recipe.hostKernels)
        return loadHost(module, key, text, why);
    else if (recipe.ok && !recipe.basedOn.empty())
    {
        if (depth > 0)
        {
            why = "the set it is based on is itself a custom set";
            return nullptr;
        }
        return load(module, setRoot(dir) + L"\\" + std::wstring(recipe.basedOn.begin(), recipe.basedOn.end()), why, 1);
    }

    struct Mod
    {
        std::string file;
        unsigned long long size = 0;
        unsigned crc = 0;
        std::vector<int> sms;
    };
    Mod mods[kModules];
    struct W
    {
        std::string file;
        unsigned long long size = 0;
        unsigned crc = 0;
    } wHt, wSmall, mapHt, mapSmall; // the map lines: no weights files, they are made from Base's
    std::string name, weightsDir;
    bool format = false, base = true;
    int seen = 0;
    for (const std::string& line : split(text, '\n'))
    {
        const size_t eq = line.find('=');
        if (eq == std::string::npos)
            continue;
        std::string key = line.substr(0, eq), val = line.substr(eq + 1);
        while (!val.empty() && (val.back() == '\r' || val.back() == ' '))
            val.pop_back();
        const auto parts = split(val, '|');
        if (key == "format")
            format = val == "1";
        else if (key == "name")
            name = val;
        else if (key == "base_size_of_image")
            base = base && strtoull(val.c_str(), nullptr, 10) == kBaseSizeOfImage;
        else if (key == "base_time_date_stamp")
            base = base && strtoull(val.c_str(), nullptr, 10) == kBaseTimeStamp;
        else if (key == "base_checksum")
            base = base && strtoull(val.c_str(), nullptr, 10) == kBaseCheckSum;
        else if (key == "weights_dir")
            weightsDir = val;
        else if (key.rfind("module.", 0) == 0 && parts.size() == 4)
        {
            const int k = atoi(key.c_str() + 7);
            if (k < 0 || k >= kModules)
                continue;
            mods[k].file = parts[0];
            mods[k].size = strtoull(parts[1].c_str(), nullptr, 10);
            mods[k].crc = (unsigned) strtoul(parts[2].c_str(), nullptr, 16);
            for (const std::string& s : split(parts[3], ','))
                mods[k].sms.push_back(atoi(s.c_str()));
            seen++;
        }
        else if ((key == "weights.WEIGHTS_HT" || key == "weights.WEIGHTS_CC_SMALL_FP8") && parts.size() == 3)
        {
            W& w = key == "weights.WEIGHTS_HT" ? wHt : wSmall;
            w.file = parts[0];
            w.size = strtoull(parts[1].c_str(), nullptr, 10);
            w.crc = (unsigned) strtoul(parts[2].c_str(), nullptr, 16);
        }
        else if ((key == "weights_map.WEIGHTS_HT" || key == "weights_map.WEIGHTS_CC_SMALL_FP8") && parts.size() == 3)
        {
            W& w = key == "weights_map.WEIGHTS_HT" ? mapHt : mapSmall;
            w.file = parts[0];
            w.size = strtoull(parts[1].c_str(), nullptr, 10);
            w.crc = (unsigned) strtoul(parts[2].c_str(), nullptr, 16);
        }
    }
    // module files were made from the compat build's containers; they do not fit the signed NVIDIA build
    if (const ksetregs::HostImage* host = hostOf(module); host && !host->shippedSets && base)
    {
        why = "this set was made for another model DLL build: it needs the ShortFuse compat FP16 model DLL (the signed "
              "NVIDIA DLL runs the Base kernels only)";
        return nullptr;
    }
    if (!base || !hostOf(module))
    {
        why = "this set was made for another model DLL build";
        return nullptr;
    }
    if (!format || seen != kModules || name.empty() || wHt.file.empty() || wSmall.file.empty() || wHt.size == 0 ||
        wSmall.size == 0 || mapHt.file.empty() != mapSmall.file.empty())
    {
        why = "set.txt is not a usable manifest";
        return nullptr;
    }
    if (weightsDir.rfind("..\\", 0) != 0 || !plainName(weightsDir.substr(3)) || !plainName(wHt.file) ||
        !plainName(wSmall.file) || (!mapHt.file.empty() && (!plainName(mapHt.file) || !plainName(mapSmall.file))))
    {
        why = "set.txt names a path outside the pack";
        return nullptr;
    }

    Set set;
    set.name = name;
    size_t total = 0;
    for (int k = 0; k < kModules; k++)
    {
        if (!plainName(mods[k].file) || mods[k].size < 0x20 || mods[k].size > 64ull * 1024 * 1024)
        {
            why = "set.txt: module " + std::to_string(k) + " entry is not usable";
            return nullptr;
        }
        total = (total + 0x1f) & ~(size_t) 0x1f;
        set.offset[k] = total;
        set.size[k] = (size_t) mods[k].size;
        total += set.size[k];
    }
    std::vector<std::vector<unsigned char>> data(kModules);
    for (int k = 0; k < kModules; k++)
        if (!readChecked(dir + L"\\" + std::wstring(mods[k].file.begin(), mods[k].file.end()), mods[k].size,
                         mods[k].crc, data[k], why))
            return nullptr;
    for (int k = 0; k < kModules; k++) // a fat binary starts with its magic and says how long it is
    {
        unsigned magic = 0;
        unsigned long long len = 0;
        memcpy(&magic, data[k].data(), 4);
        memcpy(&len, data[k].data() + 8, 8);
        if (magic != 0xBA55ED50u || len > data[k].size() || len + 0x10 != data[k].size())
        {
            why = "module " + std::to_string(k) + " is not a kernel container";
            return nullptr;
        }
    }
    // The architectures a set can run on are read from the containers' own entries, not from the manifest
    for (int k = 0; k < kModules; k++)
        intersectSms(set.sms, k == 0, containerSms(data[k].data(), data[k].size()));

    const std::wstring wdir = dir + L"\\" + std::wstring(weightsDir.begin(), weightsDir.end());
    if (!mapHt.file.empty())
    {
        set.kw.mapA = weightMap(wdir + L"\\" + std::wstring(mapHt.file.begin(), mapHt.file.end()), mapHt.size,
                                mapHt.crc, wHt.size, wHt.crc, why);
        if (!set.kw.mapA)
            return nullptr;
        set.kw.mapB = weightMap(wdir + L"\\" + std::wstring(mapSmall.file.begin(), mapSmall.file.end()), mapSmall.size,
                                mapSmall.crc, wSmall.size, wSmall.crc, why);
        if (!set.kw.mapB)
            return nullptr;
    }
    else
    {
        set.wA = weightFile(wdir + L"\\" + std::wstring(wHt.file.begin(), wHt.file.end()), wHt.size, wHt.crc, why);
        if (!set.wA)
            return nullptr;
        set.wB = weightFile(wdir + L"\\" + std::wstring(wSmall.file.begin(), wSmall.file.end()), wSmall.size,
                            wSmall.crc, why);
        if (!set.wB)
            return nullptr;
        set.kw.modelA = set.wA->data();
        set.kw.modelASize = (DWORD) set.wA->size();
        set.kw.modelB = set.wB->data();
        set.kw.modelBSize = (DWORD) set.wB->size();
    }

    const auto* nt = (const IMAGE_NT_HEADERS*) (module + ((const IMAGE_DOS_HEADER*) module)->e_lfanew);
    set.region = allocNear(module, nt->OptionalHeader.SizeOfImage, total);
    if (!set.region)
    {
        why = "no free memory within 2 GB of the model DLL";
        return nullptr;
    }
    for (int k = 0; k < kModules; k++)
    {
        set.addr[k] = set.region + set.offset[k];
        memcpy(set.addr[k], data[k].data(), set.size[k]);
    }
    set.kw.name = name;
    set.kw.crcA = wHt.crc;
    set.kw.crcB = wSmall.crc;
    return &(g_loaded[key] = std::move(set));
}

// Register edits (kernel_regs.h). `parent` is what load() gave for the custom set: the set it is based on. Returns
// a copy with every edited module that is already compiled (cache) put in; a module still being compiled keeps the
// parent's kernels for now (the compile is queued on the worker thread, the page says what is going on, and the host
// builds again when the batch is done). With nothing compiled and nothing refused it returns `parent`. Never compiles
// here.
std::map<std::string, Set> g_edited; // by custom folder + the cache keys of its modules, under g_snippetMutex
std::string g_regsNote;              // why the last create kept the old kernels (not a compile failure), under g_mutex
bool g_regsInUse = false;            // the last create ran a custom set's own edited kernels, under g_mutex
bool g_regsRetry = false; // ... and a retry could change what g_regsNote says (a file, memory), under g_mutex
std::atomic<bool> g_regsWaiting { false }; // ... or ran some of the parent's kernels while a compile is still going
void(__cdecl* g_armHook)(const char*) = nullptr; // the host's safe start (DlssNr_KernelRegs.h), under g_mutex

bool readSmall(const std::wstring& path, size_t maxBytes, std::string& out)
{
    std::vector<unsigned char> bytes;
    if (!nrkregs::ReadFileChecked(path, maxBytes, bytes))
        return false;
    out.assign((const char*) bytes.data(), bytes.size());
    return true;
}

void noteRegs(const std::string& line)
{
    std::lock_guard<std::mutex> lock(nrweights::g_mutex);
    nrweights::log(line);
}

// "Swin 64 and ViT": the parts a module's job changes (module 0 holds two rows)
std::string partsOf(const ksetregs::ModuleJob& job)
{
    std::string text;
    for (size_t i = 0; i < job.editedParts.size(); i++)
        text += (i ? (i + 1 == job.editedParts.size() ? " and " : ", ") : "") +
                std::string(ksetregs::kPartDefs[job.editedParts[i]].label);
    return text;
}

// An edited set's memory is never freed while the game runs: the model DLL may still read the kernels of a feature
// built with it after the create returned (it keeps pointers into the containers it was patched with), and the cost of
// keeping them is one set of changed modules per distinct recipe tried in a session.

const Set* resolveEdits(const unsigned char* module, const std::wstring& dir, const Set* parent, int sm,
                        std::string& note, bool& retryHelps)
{
    std::string text;
    if (!readSmall(dir + L"\\set.txt", ksetregs::kMaxRecipeBytes, text))
    {
        nrkregs::ClearFailures();
        return parent;
    }
    const ksetregs::Recipe recipe = ksetregs::ParseRecipe(text);
    if (!recipe.ok || recipe.basedOn.empty() || !recipe.HasEdits())
    {
        nrkregs::DropQueuedExcept({});
        nrkregs::ClearFailures(); // no edits: no note from the set that was left
        return parent;
    }
    const std::wstring root = setRoot(dir);
    const std::wstring parentDir = root + L"\\" + std::wstring(recipe.basedOn.begin(), recipe.basedOn.end());

    std::string parentText, reportText;
    std::vector<ksetregs::KernelInfo> infos;
    ksetregs::PtxRefs refs;
    if (!readSmall(parentDir + L"\\set.txt", ksetregs::kMaxRecipeBytes, parentText) ||
        !readSmall(parentDir + L"\\report.txt", ksetregs::kMaxReportBytes, reportText) ||
        !ksetregs::ParseReport(reportText, infos) || !ksetregs::ParsePtxRefs(parentText, refs))
    {
        note = "Kept the old value: " + recipe.basedOn + " has no kernel list to edit";
        return parent;
    }
    if (!ksetregs::EditableArch(sm))
    {
        note = "Kept the old value: kernels cannot be edited on this GPU (sm_" + std::to_string(sm) + ")";
        return parent;
    }
    if (std::none_of(infos.begin(), infos.end(), [&](const ksetregs::KernelInfo& k) { return k.arch == sm; }))
    {
        note = ksetregs::NoKernelsNote(parent->hostKernels, sm);
        return parent;
    }
    const std::string compiler = nrkregs::CompilerId(root);
    if (compiler == "none")
    {
        // No compiler in the pack: nothing can be built, so say that instead of a failed compile per part
        note = ksetregs::CompilerMissingNote();
        retryHelps = true; // running the kit again and choosing the set again can fix it
        return parent;
    }
    std::vector<int> noPtx;
    const auto jobs = ksetregs::PlanJobs(
        infos, recipe.regs, recipe.src, sm, compiler,
        [&](int m) { return refs.dir.empty()        ? 0u
                            : refs.For(m, sm).Has() ? refs.For(m, sm).crc
                                                    : 0u; }, &noPtx,
        parent->hostKernels);
    // A part without a source keeps the kernels it has; the other parts of the recipe still apply
    const std::string noSource = noPtx.empty() ? std::string() : ksetregs::NoSourceNote(noPtx);
    note = noSource;
    {
        std::set<std::string> needed;
        for (const auto& job : jobs)
            needed.insert(job.key);
        nrkregs::DropQueuedExcept(needed); // compiles of an older recipe nobody waits for any more
    }
    if (jobs.empty())
        return parent; // every part already has the value asked for

    char moduleHex[24];
    snprintf(moduleHex, sizeof(moduleHex), "@%llx", (unsigned long long) (uintptr_t) module);
    std::string editKey = nrweights::narrow(lowered(dir)) + moduleHex;
    std::vector<std::vector<unsigned char>> cubins(jobs.size());
    std::vector<nrkregs::Task> toBuild;
    std::string failedText;
    // What each module is: in the cache (applies now), failed (this session or an earlier one: left out, the others
    // still apply) or still to build / being built (never holds the others back)
    std::vector<ksetregs::JobStatus> status(jobs.size(), ksetregs::JobStatus::Unknown);
    std::vector<std::string> whyFailed(jobs.size()), labels(jobs.size());
    for (size_t i = 0; i < jobs.size(); i++)
    {
        const auto& job = jobs[i];
        std::string report;
        if (nrkregs::CacheRead(root, job.key, report, cubins[i]))
        {
            status[i] = ksetregs::JobStatus::Cached;
            continue;
        }
        labels[i] = partsOf(job);
        const int asked = recipe.regs[job.editedParts.front()];
        labels[i] += asked ? " did not compile at " + std::to_string(asked) + " registers"
                           : std::string(" did not compile with the limits asked");
        std::string why;
        auto state = nrkregs::StateOf(job.key, &why);
        if (state == nrkregs::JobState::Done)
        {
            // It compiled but its file is gone (deleted, or never written): forget the answer and build it again
            nrkregs::Forget(job.key);
            state = nrkregs::JobState::Unknown;
        }
        // Failed in an earlier session: not tried again until Try again or another recipe (the key differs)
        if (state == nrkregs::JobState::Unknown && nrkregs::FailureRead(root, job.key, why))
            state = nrkregs::JobState::Failed;
        if (state == nrkregs::JobState::Failed)
        {
            status[i] = ksetregs::JobStatus::FailedBefore;
            whyFailed[i] = why;
        }
        else if (state == nrkregs::JobState::Pending)
            status[i] = ksetregs::JobStatus::Pending;
    }
    const ksetregs::ApplyPlan plan = ksetregs::PlanApply(status);
    for (size_t i : plan.failed)
        failedText += (failedText.empty() ? "" : "; ") + labels[i] + " (" + whyFailed[i] + ")";
    for (size_t i : plan.build)
    {
        const auto& job = jobs[i];
        nrkregs::Task task;
        task.root = root;
        task.ptx = refs.For(job.module, sm);
        task.ptxPath = root + L"\\" + std::wstring(refs.dir.begin(), refs.dir.end()) + L"\\" +
                       std::wstring(task.ptx.file.begin(), task.ptx.file.end());
        task.job = job;
        task.label = labels[i];
        toBuild.push_back(std::move(task));
    }
    const std::vector<size_t>& use = plan.use; // the jobs whose compiled kernels are in the cache
    if (!toBuild.empty())
    {
        std::string names;
        for (const auto& task : toBuild)
            names +=
                (names.empty() ? "" : ", ") + partsOf(task.job) + " (module " + std::to_string(task.job.module) + ")";
        if (nrkregs::EnqueueBatch(std::move(toBuild)) > 0)
            noteRegs("kernel set " + recipe.name + ": building " + names + " in the background, " + recipe.basedOn +
                     " runs until it is done");
    }
    // Modules still compiling: what is in the cache applies now, and the host builds again when the batch is done
    if (plan.pending)
        g_regsWaiting = true;
    if (!failedText.empty())
    {
        note = "Kept the old value: " + failedText;
        if (!noSource.empty())
            note += "; " + noSource.substr(std::string("Kept the old value: ").size());
        retryHelps = true; // the compile can be tried again
    }
    if (use.empty())
        return parent;

    for (size_t i : use)
        editKey += "|" + jobs[i].key;
    auto have = g_edited.find(editKey);
    if (have != g_edited.end())
        return &have->second;
    // Every module is in the cache: the changed containers are the parent's with the compiled cubins put in; the others
    // stay where the parent has them
    std::vector<std::vector<unsigned char>> mods(kModules);
    for (size_t i : use)
    {
        const int k = jobs[i].module;
        mods[k].assign(parent->addr[k], parent->addr[k] + parent->size[k]);
        std::vector<unsigned char> out;
        std::string why;
        if (!ksetregs::ReplaceElfEntry(mods[k].data(), mods[k].size(), sm, cubins[i].data(), cubins[i].size(), out,
                                       why))
        {
            note = "Kept the old value: the compiled kernels could not be put into the set (" + why + ")";
            retryHelps = true;
            noteRegs("kernel set " + recipe.name + ": " + why);
            return parent;
        }
        mods[k] = std::move(out);
        cubins[i].clear();
        cubins[i].shrink_to_fit();
    }
    Set edited = *parent;
    edited.name = recipe.name;
    edited.kw.name = recipe.name;
    edited.region = nullptr;
    size_t total = 0;
    for (int k = 0; k < kModules; k++)
    {
        if (mods[k].empty())
            continue;
        total = (total + 0x1f) & ~(size_t) 0x1f;
        edited.offset[k] = total;
        edited.size[k] = mods[k].size();
        total += mods[k].size();
    }
    const auto* nt = (const IMAGE_NT_HEADERS*) (module + ((const IMAGE_DOS_HEADER*) module)->e_lfanew);
    edited.region = allocNear(module, nt->OptionalHeader.SizeOfImage, total);
    if (!edited.region)
    {
        note = "Kept the old value: no free memory near the model DLL";
        retryHelps = true;
        return parent;
    }
    for (int k = 0; k < kModules; k++)
        if (!mods[k].empty())
        {
            edited.addr[k] = edited.region + edited.offset[k];
            memcpy(edited.addr[k], mods[k].data(), mods[k].size());
        }
    noteRegs("kernel set " + recipe.name + ": the edited kernels are in (sm_" + std::to_string(sm) + ")");
    return &(g_edited[editKey] = std::move(edited));
}

// A kernel set is not applied on the other APIs yet: say so (once per chosen set), and run Base
void refuseApi(const char* api)
{
    std::lock_guard<std::mutex> lock(nrweights::g_mutex);
    nrweights::g_otherApi = true;
    if (g_dir.empty())
        return;
    g_state = -1;
    g_reason = std::string(api) + " is not supported yet";
    if (g_apiLogged == api)
        return;
    g_apiLogged = api;
    nrweights::log(std::string("kernel set ") + nrweights::narrow(g_dir) + ": not applied on " + api +
                   " yet, running Base");
}

// `restoring`: this write puts the base's own bytes back (a test build can make it fail)
bool writeBytes(unsigned char* at, const std::vector<unsigned char>& bytes, bool restoring = false)
{
#ifdef KSET_FAULT_INJECTION
    if (restoring)
    {
        if (KsetFail("restore"))
            return false;
    }
#endif
    (void) restoring;
    DWORD old = 0, ignored = 0;
    if (!VirtualProtect(at, bytes.size(), PAGE_EXECUTE_READWRITE, &old))
        return false;
    memcpy(at, bytes.data(), bytes.size());
    if (!VirtualProtect(at, bytes.size(), old, &ignored))
    {
        std::lock_guard<std::mutex> lock(nrweights::g_mutex);
        nrweights::log("kernel set: could not put the page protection back after a write (error " +
                       std::to_string(GetLastError()) + ")");
    }
    FlushInstructionCache(GetCurrentProcess(), at, bytes.size());
    return true;
}

// Tries again to put back what an earlier create could not; what still cannot be written stays listed
void retryRestore()
{
    for (size_t i = g_unrestored.size(); i-- > 0;)
    {
        const Patch& p = g_unrestored[i];
        if (writeBytes(p.at, p.was, true) && memcmp(p.at, p.was.data(), p.was.size()) == 0)
            g_unrestored.erase(g_unrestored.begin() + (ptrdiff_t) i);
    }
}

bool readable(const void* p, size_t n)
{
    // The walk over the regions a range covers is in kernel_regs.h (RangeReadable, host tested)
    return ksetregs::RangeReadable(p, n,
                                   [](const unsigned char* at, ksetregs::MemRegion& r)
                                   {
                                       MEMORY_BASIC_INFORMATION mbi {};
                                       if (!VirtualQuery(at, &mbi, sizeof(mbi)))
                                           return false;
                                       r.base = (const unsigned char*) mbi.BaseAddress;
                                       r.size = mbi.RegionSize;
                                       r.readable =
                                           mbi.State == MEM_COMMIT && !(mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD));
                                       return true;
                                   });
}

std::vector<unsigned char> le(unsigned long long v, int n)
{
    std::vector<unsigned char> b(n);
    memcpy(b.data(), &v, n);
    return b;
}

// The edits for this set, each with the bytes the base must hold there. Empty with `why` set if the set cannot
// be reached from the module's code.
bool plan(unsigned char* module, const Set& set, std::vector<Patch>& out, std::string& why)
{
    auto rel32 = [](long long from, long long to) { return le((unsigned long long) (unsigned) (int) (to - from), 4); };
    const ksetregs::HostImage* host = hostOf(module);
    if (!host)
    {
        why = "the loaded model DLL is not one the sets were made for";
        return false;
    }
    // What is written is the rule's list (kernel_regs.h): a set that runs the DLL's own kernels keeps the fp8 renaming
    // pass (its weights are the fp8 ones) and patches only the modules it replaced
    bool replaced[kModules];
    for (int k = 0; k < kModules; k++)
        replaced[k] = !(set.hostKernels && set.addr[k] == module + host->sites[k].target);
    const ksetregs::PatchSites sites = ksetregs::PlanPatchSites(set.hostKernels, replaced);
    const DWORD renameCalls[] = { kRenameCall, kSmallCall };
    for (int i = 0; i < sites.renameCalls; i++)
    {
        const DWORD call = renameCalls[i];
        Patch p;
        p.at = module + call;
        p.was = { 0xE8 };
        for (unsigned char c : rel32(call + 5, kFp8Pass))
            p.was.push_back(c);
        p.now = std::vector<unsigned char>(5, 0x90);
        out.push_back(p);
    }
    for (const ksetregs::PatchSite& site : sites.sites)
    {
        const int k = site.module;
        Patch p;
        if (site.lea)
        {
            const long long next = (long long) (uintptr_t) module + kSites[k].lea + 7;
            const long long to = (long long) (uintptr_t) set.addr[k];
            const long long reach = to - next;
            if (reach > 0x7fffffffll || reach < -0x80000000ll)
            {
                why = "the set's memory is out of reach of the model's code";
                return false;
            }
            p.at = module + kSites[k].lea;
            p.was = { 0x4C, 0x8D, 0x05 };
            for (unsigned char c : rel32(kSites[k].lea + 7, host->sites[k].target))
                p.was.push_back(c);
            p.now = { 0x4C, 0x8D, 0x05 };
            for (unsigned char c : rel32(next, to))
                p.now.push_back(c);
        }
        else
        {
            p.at = module + kSizeTable + 8 * k;
            p.was = le(host->sites[k].size, 8);
            p.now = le(set.size[k], 8);
        }
        out.push_back(p);
    }
    return true;
}

// Applies one set around a create and puts everything back in the destructor. Nothing here lets an exception out: the
// create is NVIDIA's code and the caller is the game's thread. Whatever fails leaves the base running and says why.
class Window
{
  public:
    Window(HMODULE moduleHandle, ID3D12Device* device, int preset) noexcept : m_preset(preset)
    {
        try
        {
            start((unsigned char*) moduleHandle, device);
        }
        catch (const std::bad_alloc&)
        {
            abandon("not enough memory for this set");
        }
        catch (...)
        {
            abandon("the set could not be loaded (unexpected error)");
        }
    }

    ~Window() noexcept
    {
        if (!m_open && !m_blocked)
            return;
        bool left = false;
        if (m_open)
            left = restoreApplied();
        std::lock_guard<std::mutex> lock(nrweights::g_mutex);
        nrweights::g_kernel = nullptr;
        nrweights::g_createWindow = false;
        if (left || !g_unrestored.empty())
        {
            g_state = -2;
            logSafe("kernel set: COULD NOT PUT THE MODEL DLL BACK; no create runs until it is restored");
        }
        else if (m_wasApplied)
            g_state = 1;
    }

    Window(const Window&) = delete;
    Window& operator=(const Window&) = delete;

    // The model DLL still carries an earlier set's edits: this create must not run
    bool blocked() const { return m_blocked; }

  private:
    static void logSafe(const std::string& line) noexcept
    {
        try
        {
            nrweights::log(line);
        }
        catch (...)
        {
        }
    }

    void start(unsigned char* module, ID3D12Device* device)
    {
#ifdef KSET_FAULT_INJECTION
        if (KsetFail("alloc"))
            throw std::bad_alloc();
#endif
        retryRestore(); // every create, Base included
        std::wstring dir;
        {
            std::lock_guard<std::mutex> lock(nrweights::g_mutex);
            g_reason.clear();
            nrweights::g_hostKernels = false;
            if (!g_unrestored.empty())
            {
                m_blocked = true;
                g_state = -2;
                g_reason = "the model DLL could not be put back after an earlier create";
                nrweights::log("kernel set: the model DLL still carries an earlier set; this create is refused");
                return;
            }
            // What an earlier create said about edited kernels is not an answer for this one (Base after "My Base")
            g_regsNote.clear();
            g_regsInUse = false;
            g_regsRetry = false;
            dir = g_dir;
            if (dir.empty())
            {
                g_state = 0;
                return;
            }
            nrweights::g_createWindow = true;
            m_open = true;
        }
        std::string why;
        if (!apply(module, device, dir, why))
        {
            std::lock_guard<std::mutex> lock(nrweights::g_mutex);
            g_state = m_cached ? -3 : -1;
            g_reason = why;
            nrweights::log("kernel set " + nrweights::narrow(dir) + ": refused, running Base: " + why);
        }
    }

    // A failure that came as an exception: undo what was written and run Base
    void abandon(const char* why) noexcept
    {
        restoreApplied();
        m_wasApplied = false;
        try
        {
            std::lock_guard<std::mutex> lock(nrweights::g_mutex);
            nrweights::g_kernel = nullptr;
            g_state = -1;
            g_reason = why;
            nrweights::log(std::string("kernel set: refused, running Base: ") + why);
        }
        catch (...)
        {
        }
    }

    // Puts every applied edit back, last first. What cannot be written is listed in g_unrestored (its room was reserved
    // before the first write) and true is returned.
    bool restoreApplied() noexcept
    {
        bool left = false;
        for (size_t i = m_applied.size(); i-- > 0;)
        {
            bool ok = false;
            for (int attempt = 0; attempt < 3 && !ok; attempt++)
                ok = writeBytes(m_applied[i].at, m_applied[i].was, true) &&
                     memcmp(m_applied[i].at, m_applied[i].was.data(), m_applied[i].was.size()) == 0;
            if (!ok)
            {
                g_unrestored.push_back(m_applied[i]);
                left = true;
            }
        }
        m_applied.clear();
        return left;
    }

    bool apply(unsigned char* module, ID3D12Device* device, const std::wstring& dir, std::string& why)
    {
        const std::wstring key = lowered(dir);
        {
            std::lock_guard<std::mutex> lock(nrweights::g_mutex);
            auto refused = g_refused.find(key);
            if (refused != g_refused.end())
            {
                why = refused->second;
                m_cached = true;
                return false;
            }
        }
        auto fail = [&](const std::string& reason)
        {
            std::lock_guard<std::mutex> lock(nrweights::g_mutex);
            g_refused[key] = reason;
            why = reason;
            return false;
        };
        if (!module)
        {
            why = "no model module";
            return false;
        }
        if (!nrweights::ensureSizeofHook((HMODULE) module))
        {
            why = "the weights hook could not be put on the model DLL (SizeofResource)";
            return false;
        }
        if (!hostOf(module))
        {
            why = "the loaded model DLL is not the known base";
            return false;
        }
        const Set* set = load(module, dir, why);
        if (!set)
            return fail(why);
        std::string smWhy;
        const int sm = gpuSm(device, smWhy);
        {
            std::lock_guard<std::mutex> lock(nrweights::g_mutex);
            g_lastSm = sm;
        }
        if (sm == 0)
        {
            why = smWhy;
            return false;
        }
        if (std::find(set->sms.begin(), set->sms.end(), sm) == set->sms.end())
        {
            std::string have;
            for (int s : set->sms)
                have += (have.empty() ? "sm_" : ", sm_") + std::to_string(s);
            why = "set " + set->name + " has no code for this GPU (sm_" + std::to_string(sm) + "; it has " + have + ")";
            return false;
        }
        {
            // Register edits of a custom set: its own kernels when they are built, the set it is based on until then
            std::string note;
            const Set* parentSet = set;
            {
                std::lock_guard<std::mutex> lock(nrweights::g_mutex);
                g_regsWaiting = false;
            }
            bool retryHelps = false;
            set = resolveEdits(module, dir, set, sm, note, retryHelps);
            void(__cdecl * hook)(const char*) = nullptr;
            {
                std::lock_guard<std::mutex> lock(nrweights::g_mutex);
                g_regsNote = note;
                g_regsRetry = retryHelps;
                g_regsInUse = set != parentSet;
                hook = set != parentSet ? g_armHook : nullptr;
            }
            // The host's safe start: written BEFORE the create that runs edited kernels, so a crash inside it is marked
            if (hook)
            {
                const size_t at = dir.find_last_of(L"\\/");
                const std::wstring leaf = at == std::wstring::npos ? dir : dir.substr(at + 1);
                hook(nrweights::narrow(leaf).c_str());
            }
        }
        if (set->kw.mapA != nullptr)
        {
            // The weights are made before a byte of the model DLL is changed, only for the model this create runs
            // (Preset A: Model A; Default and Preset B: Model B). A preset not known here makes both.
            std::lock_guard<std::mutex> lock(nrweights::g_mutex);
            nrweights::g_made[0] = nrweights::g_made[1] = {};
            for (const bool isA : { true, false })
                if ((isA ? m_preset != 0 && m_preset != 2 : m_preset != 1) &&
                    !nrweights::makeWeights((HMODULE) module, set->kw, isA, why))
                    return false;
        }
        std::vector<Patch> patches;
        if (!plan(module, *set, patches, why))
            return false;
        for (const Patch& p : patches) // nothing is written unless every byte is as expected
            if (!readable(p.at, p.was.size()) || memcmp(p.at, p.was.data(), p.was.size()) != 0)
            {
                char at[32];
                snprintf(at, sizeof(at), "0x%llx", (unsigned long long) (p.at - module));
                why = std::string("unexpected bytes at RVA ") + at + ": the model DLL is not the known base";
                return false;
            }
        // Room for everything that may have to be remembered, taken before the first write
        m_applied.reserve(patches.size());
        g_unrestored.reserve(g_unrestored.size() + patches.size());
        for (const Patch& p : patches)
        {
            if (!writeBytes(p.at, p.now))
            {
                why = "could not make the model DLL's code writable";
                restoreApplied();
                return false;
            }
            m_applied.push_back(p);
        }
        {
            std::lock_guard<std::mutex> lock(nrweights::g_mutex);
            // The set's own weights go with its own kernels; one that runs the DLL's kernels reads the DLL's weights
            nrweights::g_hostKernels = set->hostKernels;
            nrweights::g_kernel = set->hostKernels ? nullptr : &set->kw;
            const long long delta = (long long) (uintptr_t) set->region - (long long) (uintptr_t) module;
            m_wasApplied = true;
            std::string where = ", the DLL's own kernels";
            if (set->region != nullptr)
            {
                char hex[24];
                snprintf(hex, sizeof(hex), "%llx", (unsigned long long) (delta < 0 ? -delta : delta));
                where = std::string(", set memory at module ") + (delta < 0 ? "-" : "+") + "0x" + hex;
            }
            nrweights::log("kernel set " + set->name + ": applied around this create (sm_" + std::to_string(sm) +
                           where + ")");
        }
        return true;
    }

    int m_preset = 0; // the create's
    bool m_open = false;
    bool m_blocked = false;
    bool m_cached = false; // refused from the list of earlier refusals, not read again
    bool m_wasApplied = false;
    std::vector<Patch> m_applied;
};

} // namespace nrkset

namespace {

// Slot indices confirmed by round-tripping values through the live block: a setter at N is read back by
// the getter at N+8. The unsigned setter is slot 3 (a feature create driven through it succeeds) and the
// resource getter answers at slot 8, so resources are written through slot 0 -- the 64-bit setter, which
// is what a resource handle is. Writing them through the typed D3D12 setter left them unset.
constexpr int VT_SET_ULL = 0;
// Where the float setter actually lives. The public header declares it at slot 1, and this block --
// the driver's own, not the header's implementation -- does not keep a float there: every float written
// to slot 1 reads back as FAIL_UnsupportedParameter while every uint lands. The host discovers the real
// slot by round-tripping a value and sets it here before anything else is written.
int g_floatSlot = 1;
constexpr int VT_SET_UINT = 3;

using PFN_SetULL = void(__thiscall *)(void *, const char *, unsigned long long);
using PFN_SetFloat = void(__thiscall *)(void *, const char *, float);
using PFN_SetUInt = void(__thiscall *)(void *, const char *, unsigned int);

void setUInt(void *params, const char *name, unsigned int v) {
    void **vt = *reinterpret_cast<void ***>(params);
    reinterpret_cast<PFN_SetUInt>(vt[VT_SET_UINT])(params, name, v);
}

void setFloat(void *params, const char *name, float v) {
    void **vt = *reinterpret_cast<void ***>(params);
    reinterpret_cast<PFN_SetFloat>(vt[g_floatSlot])(params, name, v);
}

void setResourcePtr(void *params, const char *name, void *v) {
    void **vt = *reinterpret_cast<void ***>(params);
    reinterpret_cast<PFN_SetULL>(vt[VT_SET_ULL])(params, name, (unsigned long long) v);
}

void setResource(void *params, const char *name, ID3D12Resource *v) {
    void **vt = *reinterpret_cast<void ***>(params);
    reinterpret_cast<PFN_SetULL>(vt[VT_SET_ULL])(params, name, (unsigned long long) v);
}

using PFN_NrInitExt = int(__cdecl *)(unsigned long long, const wchar_t *, ID3D12Device *, int,
                                     const void *);
// An explicit ControlMask takes precedence over the runtime's automatic mask.
// We do not supply one; clear it on the reusable parameter block instead of
// allowing another feature's stale mask/resource to silently override this toggle.
void setAutomaticMask(void *params, int enabled) {
    setResourcePtr(params, "DLSSNR.ControlMask", nullptr);
    setUInt(params, "DLSSNR.UseAutoMask", enabled != 0 ? 1u : 0u);
}
using PFN_NrCreate = int(__cdecl *)(ID3D12GraphicsCommandList *, int, const void *, void **);
using PFN_NrEvaluate = int(__cdecl *)(ID3D12GraphicsCommandList *, const void *, const void *, void *);
using PFN_NrRelease = int(__cdecl *)(void *);

struct Snippet {
    HMODULE module = nullptr;
    PFN_NrInitExt init = nullptr;
    PFN_NrCreate create = nullptr;
    PFN_NrEvaluate evaluate = nullptr;
    PFN_NrRelease release = nullptr;
    std::unordered_set<ID3D12Device*> initialisedDevices;

};

std::recursive_mutex g_snippetMutex;

// A ControlMask texture the host handed over for the evaluates that follow (dlssnr_call_set_control_mask); null = none,
// which is also what setAutomaticMask writes. Guarded by g_snippetMutex.
ID3D12Resource* g_controlMask = nullptr;
std::map<std::wstring, Snippet> g_snippets;
std::unordered_map<void*, Snippet*> g_featureOwners;
thread_local std::string g_modelError;

void recordModelError(Snippet* snippet, const char* fallback) {
    auto message = snippet && snippet->module
        ? (const char*(*)())GetProcAddress(snippet->module, "NVFP4_GetLastError") : nullptr;
    const char* detail = message ? message() : nullptr;
    g_modelError = detail && *detail ? detail : fallback;
}

Snippet* loadSnippet(const wchar_t *path) {
    std::lock_guard<std::recursive_mutex> lock(g_snippetMutex);
    if (!path || !*path) return nullptr;
    auto& snippet = g_snippets[path];
    if (snippet.module) {
        return snippet.create && snippet.evaluate && snippet.release ? &snippet : nullptr;
    }
    snippet.module = LoadLibraryExW(path, nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
    if (!snippet.module) {
        return nullptr;
    }
    nrweights::watch(snippet.module);
    snippet.init = (PFN_NrInitExt) GetProcAddress(snippet.module, "NVSDK_NGX_D3D12_Init_Ext");
    snippet.create = (PFN_NrCreate) GetProcAddress(snippet.module, "NVSDK_NGX_D3D12_CreateFeature");
    snippet.evaluate = (PFN_NrEvaluate) GetProcAddress(snippet.module, "NVSDK_NGX_D3D12_EvaluateFeature");
    snippet.release = (PFN_NrRelease) GetProcAddress(snippet.module, "NVSDK_NGX_D3D12_ReleaseFeature");


    return snippet.create && snippet.evaluate && snippet.release ? &snippet : nullptr;
}


} // namespace

extern "C" {

// Called once, after the host has worked out which slot this block keeps floats in.
__declspec(dllexport) void dlssnr_call_set_float_slot(int slot) {
    if (slot >= 0 && slot < 8) {
        g_floatSlot = slot;
    }
}

// Writes a float through an arbitrary slot, so the host can find the right one by testing.
__declspec(dllexport) void dlssnr_call_probe_float(void *params, const char *name, float value,
                                                   int slot) {
    if (!params || slot < 0 || slot >= 8) {
        return;
    }
    void **vt = *reinterpret_cast<void ***>(params);
    reinterpret_cast<PFN_SetFloat>(vt[slot])(params, name, value);
}

// Last init and create results, so the add-on can log why a feature never appeared.
__declspec(dllexport) int dlssnr_call_last_init = 0;
__declspec(dllexport) int dlssnr_call_last_create = 0;
__declspec(dllexport) const char* dlssnr_call_error() { return g_modelError.c_str(); }

// ---------------------------------------------------------------------------------------------
// Vulkan.
//
// The model ships a complete native Vulkan surface -- fourteen entry points against D3D12's ten --
// so a Vulkan game does not need the D3D12 bridge the pass currently reaches it through. It needs
// this: the same caller gate, because the snippet checks its caller's module path whichever API is
// being used, and only this DLL has a name that satisfies it.
//
// Handles are passed as void*. Every Vulkan handle this touches -- instance, physical device,
// device, command buffer -- is a dispatchable handle, which is a pointer on every 64-bit platform,
// and taking them opaquely keeps the forwarder free of a Vulkan dependency it would otherwise carry
// only to name types it never dereferences.
//
// Resources are the caller's problem for the same reason: NGX wants a pointer to an
// NVSDK_NGX_Resource_VK, the host builds it, and this passes the pointer through the same 64-bit
// parameter setter the D3D12 path uses for ID3D12Resource*.
// ---------------------------------------------------------------------------------------------

// nvsdk_ngx_vk.h: NVSDK_NGX_VULKAN_Init_Ext(ApplicationId, ApplicationDataPath, VkInstance, VkPhysicalDevice,
// VkDevice, NVSDK_NGX_Version InSDKVersion, const NVSDK_NGX_FeatureCommonInfo* InFeatureInfo) -- the version comes
// before the feature info. (It was declared the other way round here once, which handed NGX version 0 and a
// "pointer" of 0x15.)
using PFN_NrVkInitExt = int(__cdecl *)(unsigned long long, const wchar_t *, void *, void *, void *, int,
                                       const void *);
using PFN_NrVkCreate = int(__cdecl *)(void *, int, const void *, void **);
using PFN_NrVkEvaluate = int(__cdecl *)(void *, const void *, const void *, void *);
using PFN_NrVkShutdown1 = int(__cdecl *)(void *);

struct VkSnippet {
    HMODULE module = nullptr;
    PFN_NrVkInitExt init = nullptr;
    PFN_NrVkCreate create = nullptr;
    PFN_NrVkEvaluate evaluate = nullptr;
    PFN_NrRelease release = nullptr;
    PFN_NrVkShutdown1 shutdown = nullptr;
    // The device NGX is initialised on. A new device needs its own init; a dead one is forgotten, not shut down.
    void *initialisedDevice = nullptr;
};

VkSnippet g_vk;

bool loadVkSnippet(const wchar_t *path) {
    if (g_vk.module) {
        return g_vk.create != nullptr;
    }

    g_vk.module = LoadLibraryExW(path, nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);

    if (!g_vk.module) {
        return false;
    }
    nrweights::watch(g_vk.module);

    g_vk.init = (PFN_NrVkInitExt) GetProcAddress(g_vk.module, "NVSDK_NGX_VULKAN_Init_Ext");
    g_vk.create = (PFN_NrVkCreate) GetProcAddress(g_vk.module, "NVSDK_NGX_VULKAN_CreateFeature");
    g_vk.evaluate = (PFN_NrVkEvaluate) GetProcAddress(g_vk.module, "NVSDK_NGX_VULKAN_EvaluateFeature");
    g_vk.release = (PFN_NrRelease) GetProcAddress(g_vk.module, "NVSDK_NGX_VULKAN_ReleaseFeature");
    g_vk.shutdown = (PFN_NrVkShutdown1) GetProcAddress(g_vk.module, "NVSDK_NGX_VULKAN_Shutdown1");

    return g_vk.create != nullptr && g_vk.evaluate != nullptr;
}

// ---------------------------------------------------------------------------------------------
// The model's own scaling ratio, asked for the way NVIDIA asks for it.
//
// The snippet publishes callbacks into a parameter block through PopulateParameters_Impl -- the same
// mechanism DLSS uses for DLSSOptimalSettingsCallback. The strings in nvngx_dlssnr.dll spell the
// contract out in order: DLSSNRComputeScalingRatioCallback, ComputeScalingRatioCommon,
// PerfQualityValue, then the two failures "missing PerfQualityValue for DLSSNR scaling ratio
// computation" and "unsupported PerfQualityValue %u ...", then DLSSNR.ScalingRatio itself.
//
// So: populate a block, read the callback out of it, set PerfQualityValue, call it, read the ratio
// back. Read-only -- it creates no feature and changes no feature state, which is exactly why it is
// worth doing before anything is built on the answer.
//
// It lives here rather than in the host because PopulateParameters_Impl is the snippet's own export
// and the snippet resolves its caller's module path.
// ---------------------------------------------------------------------------------------------

using PFN_NrPopulate = int(__cdecl *)(void *);
using PFN_NrRatioCallback = int(__cdecl *)(void *);

// Getters mirror setters eight slots up -- the same rule that put the resource getter at 8 opposite
// the 64-bit setter at 0. A pointer published into the block is written as a 64-bit value, so it comes
// back through slot 8; a float comes back through the discovered float slot plus eight.
constexpr int VT_GET_ULL = VT_SET_ULL + 8;

using PFN_GetULL = int(__thiscall *)(void *, const char *, unsigned long long *);
using PFN_GetFloat = int(__thiscall *)(void *, const char *, float *);

__declspec(dllexport) int dlssnr_last_ratio_result = 0;
__declspec(dllexport) int dlssnr_last_ratio_stage = 0;

// Asks the model what resolution it wants for a given quality level.
//
// perfQuality is NVSDK_NGX_PerfQuality_Value: 0 MaxPerf, 1 Balanced, 2 MaxQuality, 3 UltraPerformance,
// 4 UltraQuality, 5 DLAA. Returns 1 and writes outRatio on success. 0 means the callback was never
// published, so the mechanism is not live in this snippet; -1 means it was published and refused, which
// for this callback means the quality value is not one it supports. dlssnr_last_ratio_stage says how
// far it got, so a zero can be told apart from a snippet that would not load at all.
__declspec(dllexport) int dlssnr_query_scaling_ratio(const wchar_t *snippetPath, void *capabilityParams,
                                                     unsigned int perfQuality, float *outRatio) {
    dlssnr_last_ratio_stage = 0;

    auto* snippet = loadSnippet(snippetPath);
    if (!snippet || !capabilityParams || !outRatio) {
        return 0;
    }

    dlssnr_last_ratio_stage = 1;

    // Publishing is what puts the callback in the block. Harmless if it has already happened.
    auto populate = (PFN_NrPopulate) GetProcAddress(snippet->module, "NVSDK_NGX_D3D12_PopulateParameters_Impl");

    if (populate != nullptr) {
        volatile int populated = populate(capabilityParams);
        (void) populated;
        dlssnr_last_ratio_stage = 2;
    }

    void **vt = *reinterpret_cast<void ***>(capabilityParams);
    unsigned long long raw = 0;

    if (reinterpret_cast<PFN_GetULL>(vt[VT_GET_ULL])(capabilityParams, "DLSSNRComputeScalingRatioCallback",
                                                     &raw) != 1 ||
        raw == 0) {
        return 0;
    }

    dlssnr_last_ratio_stage = 3;

    setUInt(capabilityParams, "PerfQualityValue", perfQuality);

    // Cleared first so a callback that writes nothing cannot be mistaken for one that wrote zero.
    setFloat(capabilityParams, "DLSSNR.ScalingRatio", -1.0f);

    // Assigned rather than returned, for the same reason every other call through this module is.
    volatile int result = reinterpret_cast<PFN_NrRatioCallback>((void *) raw)(capabilityParams);
    dlssnr_last_ratio_result = (int) result;

    if (result != 1) {
        return -1;
    }

    dlssnr_last_ratio_stage = 4;

    float ratio = -1.0f;

    if (reinterpret_cast<PFN_GetFloat>(vt[g_floatSlot + 8])(capabilityParams, "DLSSNR.ScalingRatio",
                                                            &ratio) != 1) {
        return -1;
    }

    dlssnr_last_ratio_stage = 5;
    *outRatio = ratio;
    return 1;
}

// ---------------------------------------------------------------------------------------------
// Native Direct3D 11.
//
// The claim this tests is one nobody ever tested. "The model refuses to run on DX11, it answers
// FeatureNotSupported" has been in the notes and the release text for a long time, and this forwarder
// resolves no D3D11 entry point at all -- so whatever returned FeatureNotSupported, it was not the
// snippet's own D3D11 path, because that path has never been called.
//
// The binary says it should exist. nvngx_dlssnr.dll exports ten D3D11 entry points, implemented in
// source/features/dlssnr/ngx_d3d11.cpp, and its CreateFeature, EvaluateFeature and ReleaseFeature go
// through the same CreateFeatureCommon / EvaluateFeatureCommon / ReleaseFeatureCommon in
// ngx_templates.h that the D3D12 path uses. That is a real implementation sharing the same core, not
// a stub.
//
// If it works, a D3D11 game does not need the bridge -- which is what currently forces those games to
// give up DLSS as their upscaler, the biggest caveat in the whole feature.
//
// Probe first, exactly as the Vulkan path did: resolve the entry points and report which answer,
// before anything is created.
// ---------------------------------------------------------------------------------------------

// The _Ext variant puts the version BEFORE the feature info. That is the entire difference between
// NVSDK_NGX_D3D11_Init and NVSDK_NGX_D3D11_Init_Ext, and getting it backwards is not a wrong answer,
// it is a fault: NGX would take the version as a pointer and dereference 0x15 to read PathListInfo.
// The correct order is in this repo already, at proxies/NVNGX_Proxy.h.
using PFN_NrD3D11Init = int(__cdecl *)(unsigned long long, const wchar_t *, void *, int, const void *);
using PFN_NrD3D11Create = int(__cdecl *)(void *, int, const void *, void **);
using PFN_NrD3D11Evaluate = int(__cdecl *)(void *, const void *, const void *, void *);

struct D3D11Snippet {
    HMODULE module = nullptr;
    PFN_NrD3D11Init init = nullptr;
    PFN_NrD3D11Create create = nullptr;
    PFN_NrD3D11Evaluate evaluate = nullptr;
    PFN_NrRelease release = nullptr;
    bool initialised = false;
};

D3D11Snippet g_d3d11;

bool loadD3D11Snippet(const wchar_t *path) {
    if (g_d3d11.module) {
        return g_d3d11.create != nullptr;
    }

    // Loading the same path twice does not give two modules -- Windows returns the same HMODULE with
    // the reference count raised. So this would share one snippet's global NGX core with the D3D12
    // path: one device pointer, one set of caches, two independent "initialised" flags over the top.
    // Initialising it for D3D11 could then leave the D3D12 core holding a D3D11 device, which is a
    // device removal rather than a wrong answer.
    //
    // A probe must not be able to break the thing it is probing, so it takes its own copy under a
    // different name and the two cores never meet. If the copy cannot be made, the probe declines
    // rather than falling back to the shared module.
    wchar_t probeCopy[MAX_PATH] = {};
    wchar_t probeDir[MAX_PATH] = {};

    if (GetTempPathW(MAX_PATH, probeDir) == 0) {
        return false;
    }

    wcscpy_s(probeCopy, probeDir);
    wcscat_s(probeCopy, L"nvngx.dll_dlssnr_d3d11probe.dll");

    if (!CopyFileW(path, probeCopy, FALSE)) {
        return false;
    }

    g_d3d11.module = LoadLibraryExW(probeCopy, nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);

    if (!g_d3d11.module) {
        return false;
    }
    nrweights::watch(g_d3d11.module);

    g_d3d11.init = (PFN_NrD3D11Init) GetProcAddress(g_d3d11.module, "NVSDK_NGX_D3D11_Init_Ext");
    g_d3d11.create = (PFN_NrD3D11Create) GetProcAddress(g_d3d11.module, "NVSDK_NGX_D3D11_CreateFeature");
    g_d3d11.evaluate = (PFN_NrD3D11Evaluate) GetProcAddress(g_d3d11.module, "NVSDK_NGX_D3D11_EvaluateFeature");
    g_d3d11.release = (PFN_NrRelease) GetProcAddress(g_d3d11.module, "NVSDK_NGX_D3D11_ReleaseFeature");

    return g_d3d11.create != nullptr && g_d3d11.evaluate != nullptr;
}

// Ask the feature what it needs, rather than asking the device to start it.
//
// GetFeatureRequirements is the query NGX provides for exactly this question, and unlike Init it
// creates nothing and touches no device. A feature that genuinely does not run on an API answers here,
// and it answers without our having to interpret a failure that might have been ours.
//
// Worth asking because the first attempt proved less than it looked. Init_Ext returned
// FAIL_FeatureNotSupported, but the same process shows the driver's own NGX core initialising on
// D3D11 successfully -- so D3D11 NGX works here, and it was specifically the snippet's own init,
// called directly by us, that declined. The snippet carries the string "Error: Not called from NGX
// runtime", which is a check we may simply be failing rather than a statement about the platform.
using PFN_NrD3D11Requirements = int(__cdecl *)(const void *, const void *, void *);

__declspec(dllexport) int dlssnr_d3d11_requirements(const wchar_t *snippetPath, void *adapter,
                                                    unsigned int *outFlags, unsigned int *outArch,
                                                    unsigned int *outOsVersion) {
    if (!loadD3D11Snippet(snippetPath)) {
        return -2;
    }

    auto req = (PFN_NrD3D11Requirements) GetProcAddress(g_d3d11.module,
                                                        "NVSDK_NGX_D3D11_GetFeatureRequirements");

    if (req == nullptr) {
        return -1;
    }

    // NVSDK_NGX_FeatureDiscoveryInfo: SDK version, feature id, application identifier, log level,
    // feature-specific info. Only the first two matter for the answer.
    struct {
        int sdkVersion;
        int featureId;
        struct { int idType; unsigned long long appId; } identifier;
        const wchar_t *dataPath;
        const void *loggingInfo;
        const void *featureInfo;
    } discovery {};

    discovery.sdkVersion = 0x0000015;
    discovery.featureId = 18;
    discovery.identifier.idType = 0;
    discovery.identifier.appId = 0x24480451ull;
    discovery.dataPath = L".";

    // NVSDK_NGX_FeatureRequirement: the outputs. Generous so a longer struct cannot overrun.
    unsigned char requirement[512] = {};

    // The adapter is not optional. Passing null the first time produced AdapterUnsupported, which
    // reads like an answer about the hardware and is actually an answer about the question.
    volatile int result = req(adapter, &discovery, requirement);

    const unsigned int *out = reinterpret_cast<const unsigned int *>(requirement);

    // NVSDK_NGX_FeatureRequirement: FeatureSupported bit field, then the minimum architecture, then
    // the minimum OS version. The last two are worth having -- they say what it wanted, not just that
    // it was unhappy.
    if (outFlags != nullptr) {
        *outFlags = out[0];
    }

    if (outArch != nullptr) {
        *outArch = out[1];
    }

    if (outOsVersion != nullptr) {
        *outOsVersion = out[2];
    }

    return (int) result;
}

__declspec(dllexport) int dlssnr_d3d11_last_init = 0;
__declspec(dllexport) int dlssnr_d3d11_last_create = 0;

// Which entry points resolved, as a bit field: init 1, create 2, evaluate 4, release 8. Fifteen means
// the model's D3D11 surface is entirely reachable. Answered without creating anything.
__declspec(dllexport) int dlssnr_d3d11_probe(const wchar_t *snippetPath) {
    loadD3D11Snippet(snippetPath);

    int bits = 0;
    bits |= g_d3d11.init != nullptr ? 1 : 0;
    bits |= g_d3d11.create != nullptr ? 2 : 0;
    bits |= g_d3d11.evaluate != nullptr ? 4 : 0;
    bits |= g_d3d11.release != nullptr ? 8 : 0;

    return bits;
}

// The non-_Ext init. Different export, and it puts the feature info before the version -- the reverse
// of _Ext, which is the whole reason the two exist.
using PFN_NrD3D11InitPlain = int(__cdecl *)(unsigned long long, const wchar_t *, void *, const void *, int);

// Initialises NGX on a D3D11 device, four ways, reporting each.
//
// The feature itself says D3D11 is supported -- GetFeatureRequirements answers 0x0 with a minimum
// architecture of Blackwell, which is the card this runs on. So a refusal from Init is about the
// call, not the platform, and the candidates are few enough to try in one run:
//
//   1  _Ext on our own private copy of the snippet
//   2  plain Init on that copy
//   3  _Ext on the shared module the D3D12 path already initialised
//   4  plain Init on that shared module
//
// Three and four use the module the D3D12 path owns. That is what the review warned against, because
// one snippet keeps one global core and a D3D11 init could leave it holding a D3D11 device. They run
// last, after D3D12 has had its turn, and only behind the flag -- but they are also the variants most
// likely to work, since the snippet may expect to be reached through a core that is already up.
//
// Returns the first result that succeeds, or the last failure. attemptOut says which one answered.
__declspec(dllexport) int dlssnr_d3d11_init(const wchar_t *snippetPath, const wchar_t *dataPath,
                                            void *device, int sdkVersion, int *attemptOut,
                                            int *resultsOut) {
    if (device == nullptr) {
        return -1;
    }

    if (g_d3d11.initialised) {
        if (attemptOut != nullptr) *attemptOut = 0;
        return 1;
    }

    const bool haveCopy = loadD3D11Snippet(snippetPath);
    auto* shared = loadSnippet(snippetPath);

    struct Attempt { HMODULE module; bool ext; };

    const Attempt attempts[4] = {
        { haveCopy ? g_d3d11.module : nullptr, true },
        { haveCopy ? g_d3d11.module : nullptr, false },
        { shared ? shared->module : nullptr, true },
        { shared ? shared->module : nullptr, false },
    };

    int last = -1;

    for (int i = 0; i < 4; ++i) {
        if (attempts[i].module == nullptr) {
            if (resultsOut != nullptr) resultsOut[i] = -2;
            continue;
        }

        volatile int result = 0;

        if (attempts[i].ext) {
            auto fn = (PFN_NrD3D11Init) GetProcAddress(attempts[i].module, "NVSDK_NGX_D3D11_Init_Ext");

            if (fn == nullptr) {
                if (resultsOut != nullptr) resultsOut[i] = -3;
                continue;
            }

            result = fn(0x24480451ull, dataPath, device, sdkVersion, nullptr);
        } else {
            auto fn = (PFN_NrD3D11InitPlain) GetProcAddress(attempts[i].module, "NVSDK_NGX_D3D11_Init");

            if (fn == nullptr) {
                if (resultsOut != nullptr) resultsOut[i] = -3;
                continue;
            }

            result = fn(0x24480451ull, dataPath, device, nullptr, sdkVersion);
        }

        last = (int) result;

        if (resultsOut != nullptr) resultsOut[i] = last;

        if (last == 1) {
            g_d3d11.module = attempts[i].module;
            g_d3d11.create = (PFN_NrD3D11Create) GetProcAddress(attempts[i].module,
                                                                "NVSDK_NGX_D3D11_CreateFeature");
            g_d3d11.evaluate = (PFN_NrD3D11Evaluate) GetProcAddress(attempts[i].module,
                                                                    "NVSDK_NGX_D3D11_EvaluateFeature");
            g_d3d11.release = (PFN_NrRelease) GetProcAddress(attempts[i].module,
                                                             "NVSDK_NGX_D3D11_ReleaseFeature");
            g_d3d11.initialised = true;

            if (attemptOut != nullptr) *attemptOut = i + 1;

            dlssnr_d3d11_last_init = last;
            return last;
        }
    }

    if (attemptOut != nullptr) *attemptOut = 0;

    dlssnr_d3d11_last_init = last;
    return last;
}

// Creates the feature on a D3D11 device context. Tuning is set here for the same reason it is on the
// other two paths: the model reads it once, when it builds the feature.
__declspec(dllexport) void *dlssnr_d3d11_create(void *deviceContext, void *capabilityParams,
                                                unsigned int width, unsigned int height, int preset,
                                                float intensity, int style, float localStructure,
                                                float localTone, float skinStructure, int useAutoMask,
                                                int uiCorrection) {
    if (g_d3d11.create == nullptr || deviceContext == nullptr || capabilityParams == nullptr) {
        return nullptr;
    }
    nrkset::refuseApi("D3D11");

    setUInt(capabilityParams, "DLSSNR.Enabled", 1);
    setUInt(capabilityParams, "DLSSNR.Width", width);
    setUInt(capabilityParams, "DLSSNR.Height", height);
    setUInt(capabilityParams, "CreationNodeMask", 1);
    setUInt(capabilityParams, "VisibilityNodeMask", 1);
    setUInt(capabilityParams, "DLSSNR.Hint.Render.Preset", (unsigned int) preset);

    setFloat(capabilityParams, "DLSSNR.Intensity", intensity);
    setUInt(capabilityParams, "DLSSNR.Style", (unsigned int) style);
    setFloat(capabilityParams, "DLSSNR.LocalStructureStrength", localStructure);
    setFloat(capabilityParams, "DLSSNR.LocalToneStrength", localTone);
    setFloat(capabilityParams, "DLSSNR.SkinStructureStrength", skinStructure);
    setAutomaticMask(capabilityParams, useAutoMask);
    setUInt(capabilityParams, "DLSSNR.UICorrection", (unsigned int) uiCorrection);

    void *feature = nullptr;
    volatile int result = g_d3d11.create(deviceContext, 18, capabilityParams, &feature);

    dlssnr_d3d11_last_create = (int) result;

    return result == 1 ? feature : nullptr;
}

__declspec(dllexport) void dlssnr_d3d11_release(void *feature) {
    if (g_d3d11.release != nullptr && feature != nullptr) {
        volatile int ignored = g_d3d11.release(feature);
        (void) ignored;
    }
}

__declspec(dllexport) int dlssnr_vk_last_init = 0;
__declspec(dllexport) int dlssnr_vk_last_create = 0;

// Which of the four entry points resolved, as a bit field: init 1, create 2, evaluate 4, release 8.
// 15 means the model's Vulkan surface is entirely reachable from here. Answered without creating
// anything, so the host can decide whether the native path exists before committing to it.
__declspec(dllexport) int dlssnr_vk_probe(const wchar_t *snippetPath) {
    loadVkSnippet(snippetPath);

    int bits = 0;
    bits |= g_vk.init != nullptr ? 1 : 0;
    bits |= g_vk.create != nullptr ? 2 : 0;
    bits |= g_vk.evaluate != nullptr ? 4 : 0;
    bits |= g_vk.release != nullptr ? 8 : 0;

    return bits;
}

__declspec(dllexport) int dlssnr_vk_init(const wchar_t *snippetPath, const wchar_t *dataPath,
                                         void *instance, void *physicalDevice, void *device,
                                         int sdkVersion) {
    if (!loadVkSnippet(snippetPath) || g_vk.init == nullptr) {
        return -1;
    }

    if (device != nullptr && device == g_vk.initialisedDevice) {
        return 1;
    }

    // Assigned rather than returned directly. A tail call becomes a jmp, and the snippet resolves its
    // caller from the return address -- so tail calling hands it whoever called this instead of this
    // module, and the caller gate rejects it before a single argument is read.
    volatile int result = g_vk.init(0x0, dataPath, instance, physicalDevice, device, sdkVersion, nullptr);

    dlssnr_vk_last_init = (int) result;

    // Only a success changes what is tracked: a failed init on another device must not lose the one that is live.
    if (result == 1) {
        g_vk.initialisedDevice = device;
    }

    return (int) result;
}

// Real teardown on a live device: NGX frees what it holds for it. The host releases the features and the parameter
// block first. Returns NGX's result, or 0 if the model has no Shutdown1 or this device was never initialised here.
__declspec(dllexport) int dlssnr_vk_shutdown(void *device) {
    if (device == nullptr || device != g_vk.initialisedDevice) {
        return 0;
    }

    // The device is going either way, so it stops being tracked even when there is nothing to call.
    if (g_vk.shutdown == nullptr) {
        g_vk.initialisedDevice = nullptr;
        return 0;
    }

    volatile int result = g_vk.shutdown(device);
    g_vk.initialisedDevice = nullptr;

    return (int) result;
}

// The device is gone (the game destroyed it): nothing may be called on it, but the next device -- which can come
// back with the same handle value -- needs its own init.
__declspec(dllexport) void dlssnr_vk_forget() { g_vk.initialisedDevice = nullptr; }

// Creates the feature on a Vulkan command buffer. Same contract as the D3D12 one: initialisation work
// is recorded into the buffer, so the handle has to outlive its execution.
// Creates the feature on a Vulkan command buffer. Same contract as the D3D12 one: initialisation work
// is recorded into the buffer, so the handle has to outlive its execution.
//
// The tuning is set here and not at evaluate, for the same reason it is on the D3D12 path: the model
// reads these once, when it builds the feature, and anything set only at evaluate is ignored. That was
// why none of these controls did anything for a long time.
__declspec(dllexport) void *dlssnr_vk_create(void *cmdBuffer, void *capabilityParams, unsigned int width,
                                             unsigned int height, int preset, float intensity, int style,
                                             float localStructure, float localTone, float skinStructure,
                                             int useAutoMask, int uiCorrection) {
    if (g_vk.create == nullptr || cmdBuffer == nullptr || capabilityParams == nullptr) {
        return nullptr;
    }
    nrkset::refuseApi("Vulkan");

    setUInt(capabilityParams, "DLSSNR.Enabled", 1);
    setUInt(capabilityParams, "DLSSNR.Width", width);
    setUInt(capabilityParams, "DLSSNR.Height", height);
    setUInt(capabilityParams, "CreationNodeMask", 1);
    setUInt(capabilityParams, "VisibilityNodeMask", 1);

    // Written unconditionally, including zero. The block belongs to the driver and outlives the
    // feature, so skipping the write for "default" leaves the last chosen preset sitting in it.
    setUInt(capabilityParams, "DLSSNR.Hint.Render.Preset", (unsigned int) preset);

    setFloat(capabilityParams, "DLSSNR.Intensity", intensity);
    setUInt(capabilityParams, "DLSSNR.Style", (unsigned int) style);
    setFloat(capabilityParams, "DLSSNR.LocalStructureStrength", localStructure);
    setFloat(capabilityParams, "DLSSNR.LocalToneStrength", localTone);
    setFloat(capabilityParams, "DLSSNR.SkinStructureStrength", skinStructure);
    setAutomaticMask(capabilityParams, useAutoMask);
    setUInt(capabilityParams, "DLSSNR.UICorrection", (unsigned int) uiCorrection);

    void *feature = nullptr;
    volatile int result = g_vk.create(cmdBuffer, 18, capabilityParams, &feature);

    dlssnr_vk_last_create = (int) result;

    return result == 1 ? feature : nullptr;
}

// Evaluates on Vulkan. Same parameter block as the D3D12 path, filled the same way and in the same
// order, because it is the same feature -- only the four resources differ, and only in that each is a
// pointer to an NVSDK_NGX_Resource_VK the host built rather than an ID3D12Resource. Both go through
// the block's 64-bit setter, so the snippet sees the same shape either way.
//
// Filling it here rather than in the host keeps the two APIs from drifting: a parameter added to one
// evaluate and forgotten in the other would be a bug that only appears on one backend.
__declspec(dllexport) int dlssnr_vk_evaluate_v2(void *cmdBuffer, void *feature, void *capabilityParams,
                                             void *color, void *depth, void *motion, void *output,
                                             unsigned int width, unsigned int height,
                                             unsigned int guideWidth, unsigned int guideHeight,
                                             unsigned int motionWidth, unsigned int motionHeight,
                                             unsigned int depthBaseX, unsigned int depthBaseY,
                                             unsigned int motionBaseX, unsigned int motionBaseY,
                                             int depthInverted, int reset, float intensity, int style,
                                             float localStructure, float localTone, float skinStructure,
                                             int useAutoMask, float mvScaleX, float mvScaleY) {
    if (g_vk.evaluate == nullptr || feature == nullptr || capabilityParams == nullptr) {
        return -1;
    }

    setResourcePtr(capabilityParams, "DLSSNR.Color", color);
    setResourcePtr(capabilityParams, "DLSSNR.Depth", depth);
    setResourcePtr(capabilityParams, "DLSSNR.MVec", motion);
    setResourcePtr(capabilityParams, "DLSSNR.Output", output);

    // The block is shared with the game's own DLSS, which overwrites these between frames, so every
    // value the feature reads is set again here rather than relying on what create left behind.
    setUInt(capabilityParams, "DLSSNR.Enabled", 1);
    setUInt(capabilityParams, "DLSSNR.Width", width);
    setUInt(capabilityParams, "DLSSNR.Height", height);
    setUInt(capabilityParams, "DLSSNR.DepthInverted", (unsigned int) depthInverted);
    setUInt(capabilityParams, "DLSSNR.Reset", (unsigned int) reset);

    setUInt(capabilityParams, "DLSSNR.ColorSubrectBaseX", 0);
    setUInt(capabilityParams, "DLSSNR.ColorSubrectBaseY", 0);
    setUInt(capabilityParams, "DLSSNR.ColorSubrectWidth", width);
    setUInt(capabilityParams, "DLSSNR.ColorSubrectHeight", height);
    setUInt(capabilityParams, "DLSSNR.OutputSubrectBaseX", 0);
    setUInt(capabilityParams, "DLSSNR.OutputSubrectBaseY", 0);
    setUInt(capabilityParams, "DLSSNR.OutputSubrectWidth", width);
    setUInt(capabilityParams, "DLSSNR.OutputSubrectHeight", height);
    setUInt(capabilityParams, "DLSSNR.DepthSubrectBaseX", depthBaseX);
    setUInt(capabilityParams, "DLSSNR.DepthSubrectBaseY", depthBaseY);
    setUInt(capabilityParams, "DLSSNR.DepthSubrectWidth", guideWidth);
    setUInt(capabilityParams, "DLSSNR.DepthSubrectHeight", guideHeight);
    setUInt(capabilityParams, "DLSSNR.MVecSubrectBaseX", motionBaseX);
    setUInt(capabilityParams, "DLSSNR.MVecSubrectBaseY", motionBaseY);
    setUInt(capabilityParams, "DLSSNR.MVecSubrectWidth", motionWidth);
    setUInt(capabilityParams, "DLSSNR.MVecSubrectHeight", motionHeight);

    // The game's own encoding, passed through rather than derived. Deriving it from the resolutions
    // came out as exactly 1.0 at native, which told the model almost nothing had moved.
    setFloat(capabilityParams, "DLSSNR.MVecScaleX", mvScaleX);
    setFloat(capabilityParams, "DLSSNR.MVecScaleY", mvScaleY);

    setFloat(capabilityParams, "DLSSNR.Intensity", intensity);
    setUInt(capabilityParams, "DLSSNR.Style", (unsigned int) style);
    setFloat(capabilityParams, "DLSSNR.LocalStructureStrength", localStructure);
    setFloat(capabilityParams, "DLSSNR.LocalToneStrength", localTone);
    setFloat(capabilityParams, "DLSSNR.SkinStructureStrength", skinStructure);
    setAutomaticMask(capabilityParams, useAutoMask);

    // Assigned rather than returned. A tail call becomes a jmp and the snippet would resolve its
    // caller past this module, which the gate rejects.
    volatile int result = g_vk.evaluate(cmdBuffer, feature, capabilityParams, nullptr);

    return (int) result;
}

__declspec(dllexport) void dlssnr_vk_release(void *feature) {
    if (g_vk.release != nullptr && feature != nullptr) {
        volatile int ignored = g_vk.release(feature);
        (void) ignored;
    }
}

// Creates a persistent Neural Rendering feature. The handle records initialisation work into cmd, so it
// must outlive that command list's execution; releasing it early loses the device.
__declspec(dllexport) void *dlssnr_call_create(const wchar_t *snippetPath, const wchar_t *dataPath,
                                               ID3D12Device *device, ID3D12GraphicsCommandList *cmd,
                                               void *capabilityParams, unsigned int width,
                                               unsigned int height, int preset, float intensity,
                                               int style, float localStructure, float localTone,
                                               float skinStructure, int useAutoMask,
                                               int uiCorrection) {
    std::lock_guard<std::recursive_mutex> lock(g_snippetMutex);
    g_modelError.clear();
    auto* snippet = loadSnippet(snippetPath);
    if (!snippet || !capabilityParams) {
        recordModelError(snippet, "model DLL or capability parameters unavailable");
        return nullptr;
    }
    if (!snippet->initialisedDevices.count(device) && snippet->init) {
        // OptiScaler's own generic application id, the one it already hands DLSS when a game's id is
        // not wanted. What was here before was 0x4350324B -- "CP2K" -- so every game that ever loaded
        // this announced itself to the driver as Cyberpunk 2077.
        dlssnr_call_last_init = snippet->init(0x24480451ull, dataPath, device, 0x0000015, capabilityParams);
        if (dlssnr_call_last_init != 1) {
            recordModelError(snippet, "model initialization failed");
            return nullptr;
        }
        snippet->initialisedDevices.insert(device);
    }
    setUInt(capabilityParams, "DLSSNR.Enabled", 1);
    setUInt(capabilityParams, "DLSSNR.Width", width);
    setUInt(capabilityParams, "DLSSNR.Height", height);
    setUInt(capabilityParams, "CreationNodeMask", 1);
    setUInt(capabilityParams, "VisibilityNodeMask", 1);
    // Written unconditionally, including zero. This block belongs to the driver and outlives the
    // feature, so skipping the write for "default" left whichever preset was chosen last still sitting
    // in it -- and going back to default did nothing at all.
    setUInt(capabilityParams, "DLSSNR.Hint.Render.Preset", (unsigned int) preset);

    // The tuning has to be here rather than at evaluate. Everything this sets before create takes
    // effect; everything set only at evaluate is ignored, which is why none of these controls did
    // anything for a long time. The model reads them once, when it builds the feature.
    setFloat(capabilityParams, "DLSSNR.Intensity", intensity);
    setUInt(capabilityParams, "DLSSNR.Style", (unsigned int) style);
    setFloat(capabilityParams, "DLSSNR.LocalStructureStrength", localStructure);
    setFloat(capabilityParams, "DLSSNR.LocalToneStrength", localTone);
    setFloat(capabilityParams, "DLSSNR.SkinStructureStrength", skinStructure);
    setAutomaticMask(capabilityParams, useAutoMask);
    setUInt(capabilityParams, "DLSSNR.UICorrection", (unsigned int) uiCorrection);
    void *handle = nullptr;
    {
        // A kernel set, if one is chosen, is applied only around this call and put back after it
        nrkset::Window kernelSet(snippet->module, device, preset);
        if (kernelSet.blocked())
        {
            recordModelError(snippet, "an earlier kernel set could not be taken off the model DLL; restart the game");
            return nullptr;
        }
        dlssnr_call_last_create = snippet->create(cmd, 18, capabilityParams, &handle);
    }
    {
        std::lock_guard<std::mutex> weightsLock(nrweights::g_mutex);
        nrweights::freeOldCopies(nrkset::isKnownBase((const unsigned char*) snippet->module));
    }
    if (dlssnr_call_last_create == 1 && handle) g_featureOwners[handle] = snippet;
    else recordModelError(snippet, "model feature creation failed");
    // Match the DX11/Vulkan paths: a partial handle on failure is not usable.
    return dlssnr_call_last_create == 1 ? handle : nullptr;
}

// Colour and output are display resolution; depth and motion come from the game's own DLSS evaluation and
// may be render resolution, so each resource carries its own subrect and motion scales by the ratio.
__declspec(dllexport) int dlssnr_call_evaluate_v2(ID3D12GraphicsCommandList *cmd, void *feature,
                                               void *capabilityParams, ID3D12Resource *color,
                                               ID3D12Resource *depth, ID3D12Resource *motion,
                                               ID3D12Resource *output, unsigned int width,
                                               unsigned int height, unsigned int guideWidth,
                                               unsigned int guideHeight, unsigned int motionWidth,
                                               unsigned int motionHeight, unsigned int depthBaseX,
                                               unsigned int depthBaseY, unsigned int motionBaseX,
                                               unsigned int motionBaseY, int depthInverted, int reset,
                                               float intensity, int style, float localStructure,
                                               float localTone, float skinStructure, int useAutoMask,
                                               float mvScaleX, float mvScaleY) {
    std::lock_guard<std::recursive_mutex> lock(g_snippetMutex);
    g_modelError.clear();
    const auto owner = g_featureOwners.find(feature);
    if (!feature || !capabilityParams || owner == g_featureOwners.end()) {
        g_modelError = "invalid model feature or capability parameters";
        return 0;
    }
    setResource(capabilityParams, "DLSSNR.Color", color);
    setResource(capabilityParams, "DLSSNR.Depth", depth);
    setResource(capabilityParams, "DLSSNR.MVec", motion);
    setResource(capabilityParams, "DLSSNR.Output", output);

    // The block is shared with the game's own DLSS, which overwrites these between frames, so every
    // value the feature reads is set again here rather than relying on what create left behind.
    setUInt(capabilityParams, "DLSSNR.Enabled", 1);
    setUInt(capabilityParams, "DLSSNR.Width", width);
    setUInt(capabilityParams, "DLSSNR.Height", height);
    setUInt(capabilityParams, "DLSSNR.DepthInverted", (unsigned int) depthInverted);
    setUInt(capabilityParams, "DLSSNR.Reset", (unsigned int) reset);

    setUInt(capabilityParams, "DLSSNR.ColorSubrectBaseX", 0);
    setUInt(capabilityParams, "DLSSNR.ColorSubrectBaseY", 0);
    setUInt(capabilityParams, "DLSSNR.ColorSubrectWidth", width);
    setUInt(capabilityParams, "DLSSNR.ColorSubrectHeight", height);
    setUInt(capabilityParams, "DLSSNR.OutputSubrectBaseX", 0);
    setUInt(capabilityParams, "DLSSNR.OutputSubrectBaseY", 0);
    setUInt(capabilityParams, "DLSSNR.OutputSubrectWidth", width);
    setUInt(capabilityParams, "DLSSNR.OutputSubrectHeight", height);
    setUInt(capabilityParams, "DLSSNR.DepthSubrectBaseX", depthBaseX);
    setUInt(capabilityParams, "DLSSNR.DepthSubrectBaseY", depthBaseY);
    setUInt(capabilityParams, "DLSSNR.DepthSubrectWidth", guideWidth);
    setUInt(capabilityParams, "DLSSNR.DepthSubrectHeight", guideHeight);
    setUInt(capabilityParams, "DLSSNR.MVecSubrectBaseX", motionBaseX);
    setUInt(capabilityParams, "DLSSNR.MVecSubrectBaseY", motionBaseY);
    setUInt(capabilityParams, "DLSSNR.MVecSubrectWidth", motionWidth);
    setUInt(capabilityParams, "DLSSNR.MVecSubrectHeight", motionHeight);

    // The game's own encoding, passed through. Deriving this from the resolutions was a guess, and at
    // native resolution it came out as exactly 1.0 -- so a game using normalised vectors was telling
    // the model almost nothing had moved.
    setFloat(capabilityParams, "DLSSNR.MVecScaleX", mvScaleX);
    setFloat(capabilityParams, "DLSSNR.MVecScaleY", mvScaleY);

    setFloat(capabilityParams, "DLSSNR.Intensity", intensity);
    setUInt(capabilityParams, "DLSSNR.Style", (unsigned int) style);
    setFloat(capabilityParams, "DLSSNR.LocalStructureStrength", localStructure);
    setFloat(capabilityParams, "DLSSNR.LocalToneStrength", localTone);
    setFloat(capabilityParams, "DLSSNR.SkinStructureStrength", skinStructure);
    setAutomaticMask(capabilityParams, useAutoMask);

    // setAutomaticMask above cleared the entry; a control mask the host asked for goes in after it.
    if (g_controlMask != nullptr)
    {
        setResource(capabilityParams, "DLSSNR.ControlMask", g_controlMask);
    }

    // The result must not be returned directly. `return f(...)` is a tail call, and the compiler emits a
    // jmp rather than a call, which leaves this module's frame behind: the snippet then resolves its
    // caller to whoever called us and rejects it. Keeping the value in a volatile forces a real call and
    // a return through this module, which is the whole reason this file exists.
    volatile int result = owner->second->evaluate(cmd, feature, capabilityParams, nullptr);
    if (result != 1) recordModelError(owner->second, "model evaluation failed");
    return result;
}

// Hands the model a ControlMask texture for the evaluates that follow (null takes it back). The texture is the
// host's, not ours: it must stay alive until the evaluates that used it have finished on the GPU. The default is none,
// as before: setAutomaticMask clears the entry on every evaluate.
__declspec(dllexport) void dlssnr_call_set_control_mask(void* capabilityParams, ID3D12Resource* mask)
{
    (void) capabilityParams;
    std::lock_guard<std::recursive_mutex> lock(g_snippetMutex);
    g_controlMask = mask;
}

// Inputs NVIDIA's own Streamline plugin sets that the positional exports predate: the model's global
// tone strength (read at create), and the interface as the game draws it -- its layer, its alpha, and
// the composited back buffer -- which is what the model's UI correction was designed around. Called
// before create and before every evaluate; absent resources are written as null, because the block
// outlives everything and a stale pointer is a freed resource.
__declspec(dllexport) void dlssnr_call_set_extras(void *capabilityParams, float globalTone,
                                                  ID3D12Resource *ui, ID3D12Resource *uiAlpha,
                                                  ID3D12Resource *backbuffer, unsigned int uiWidth,
                                                  unsigned int uiHeight, unsigned int bbWidth,
                                                  unsigned int bbHeight) {
    if (!capabilityParams) {
        return;
    }
    // DLSSNR.GlobalToneStrength is deliberately not written. The string does not appear anywhere in
    // nvngx_dlssnr.dll -- the model's own vocabulary is 61 DLSSNR.* names and this is not one of them,
    // so every write went into a map nothing reads. It exists in Streamline's sl.dlss_nr.dll, which is
    // presumably where it was copied from. Left as a parameter here so the signature does not churn.
    (void) globalTone;

    setResource(capabilityParams, "DLSSNR.UI", ui);
    setResource(capabilityParams, "DLSSNR.UIAlpha", uiAlpha);
    setResource(capabilityParams, "DLSSNR.Backbuffer", backbuffer);
    setUInt(capabilityParams, "DLSSNR.UISubrectBaseX", 0);
    setUInt(capabilityParams, "DLSSNR.UISubrectBaseY", 0);
    setUInt(capabilityParams, "DLSSNR.UISubrectWidth", uiWidth);
    setUInt(capabilityParams, "DLSSNR.UISubrectHeight", uiHeight);
    setUInt(capabilityParams, "DLSSNR.UIAlphaSubrectBaseX", 0);
    setUInt(capabilityParams, "DLSSNR.UIAlphaSubrectBaseY", 0);
    setUInt(capabilityParams, "DLSSNR.UIAlphaSubrectWidth", uiWidth);
    setUInt(capabilityParams, "DLSSNR.UIAlphaSubrectHeight", uiHeight);
    setUInt(capabilityParams, "DLSSNR.BackbufferSubrectBaseX", 0);
    setUInt(capabilityParams, "DLSSNR.BackbufferSubrectBaseY", 0);
    setUInt(capabilityParams, "DLSSNR.BackbufferSubrectWidth", bbWidth);
    setUInt(capabilityParams, "DLSSNR.BackbufferSubrectHeight", bbHeight);
}

__declspec(dllexport) void dlssnr_call_release(void *feature) {
    std::lock_guard<std::recursive_mutex> lock(g_snippetMutex);
    const auto owner = g_featureOwners.find(feature);
    if (feature && owner != g_featureOwners.end()) {
        volatile int result = owner->second->release(feature); // retain this module's caller frame
        (void) result;
        g_featureOwners.erase(owner);
    }
}

// Model weights selector: the folders the next feature creates read their weights from, one per model
// (dirA = Model A, WEIGHTS_HT or WEIGHTS_PL; dirB = Model B, WEIGHTS_CC_SMALL_FP8*; null or empty = the model DLL's
// own). Takes effect at the next create; features already built keep what they were built with.
__declspec(dllexport) void dlssnr_weights_select2(const wchar_t* dirA, const wchar_t* dirB)
{
    std::lock_guard<std::mutex> lock(nrweights::g_mutex);
    const auto newA = nrweights::trimDir(dirA);
    const auto newB = nrweights::trimDir(dirB);
    if (newA != nrweights::g_dirA || newB != nrweights::g_dirB)
        nrweights::g_kernelServed[0] = nrweights::g_kernelServed[1] = 0;
    if (newA != nrweights::g_dirA)
        nrweights::g_outcome[0] = 0;
    if (newB != nrweights::g_dirB)
        nrweights::g_outcome[1] = 0;
    nrweights::g_dirA = newA;
    nrweights::g_dirB = newB;
}

// What the last read of a model's set got (0 = Model A, 1 = Model B): a DlssNr::WeightsOutcome::Kind as an int. 0 =
// nothing read yet with the folder that is chosen now; the menu says in words when a set is not in use.
__declspec(dllexport) int dlssnr_weights_outcome(int modelB)
{
    // No lock: a read may be unpacking for a while, and the menu asks from its own thread
    return nrweights::g_outcome[modelB != 0 ? 1 : 0].load();
}

// The first version of the selector (older OptiScaler builds): one folder for both models.
__declspec(dllexport) void dlssnr_weights_select(const wchar_t* setDir) { dlssnr_weights_select2(setDir, setDir); }

// Live kernel sets: the folder of the set the next creates run (made by the set packing tool), empty or
// null = Base, the model DLL as it is. Returns 1 if a set is chosen, 0 for Base. Nothing is read here: the set is
// loaded and checked at the first create after it is chosen, and chosen again to retry after a refusal.
__declspec(dllexport) int dlssnr_kernels_select(const wchar_t* setDir)
{
    std::lock_guard<std::mutex> lock(nrweights::g_mutex);
    const std::wstring dir = nrweights::trimDir(setDir);
    // The same folder chosen again (the host does it before every create) changes nothing, a damaged set stays refused
    // until the folder changes or the player asks again (dlssnr_kernels_retry)
    if (nrkset::lowered(dir) != nrkset::lowered(nrkset::g_dir))
    {
        nrkset::g_dir = dir;
        nrkset::g_refused.clear();
        nrkset::g_apiLogged.clear();
        nrkset::g_regsNote.clear();
        nrkset::g_regsInUse = false;
        nrkset::g_regsWaiting = false;
        nrkregs::ClearFailures();
        nrkregs::DropQueuedExcept({}); // compiles queued for the set that was left are not needed
        nrweights::g_kernelServed[0] = nrweights::g_kernelServed[1] = 0;
        nrweights::log(dir.empty() ? "kernel set: none (Base)" : "kernel set chosen: " + nrweights::narrow(dir));
    }
    nrweights::g_kernelChosen = !nrkset::g_dir.empty();
    return nrkset::g_dir.empty() ? 0 : 1;
}

// The player asked to try a refused set again: it is read from disk at the next create
__declspec(dllexport) void dlssnr_kernels_retry()
{
    std::wstring root;
    {
        std::lock_guard<std::mutex> lock(nrweights::g_mutex);
        nrkset::g_refused.clear();
        root = nrkset::setRoot(nrkset::g_dir);
        nrweights::log("kernel set: asked to try again");
    }
    // Compile failures kept on disk (and in memory) are tried again too
    nrkregs::ForgetFailed();
    nrkregs::DeleteFailureFiles(root);
}

// The CUDA architecture (10 * major + minor) of the GPU the last set was checked against, 0 = not checked yet
__declspec(dllexport) int dlssnr_kernels_sm()
{
    std::lock_guard<std::mutex> lock(nrweights::g_mutex);
    return nrkset::g_lastSm;
}

// Why the last create ran Base although a set was chosen (empty if it did not), copied into the host's buffer.
// Returns the length written.
__declspec(dllexport) int dlssnr_kernels_reason(char* buffer, int size)
{
    std::lock_guard<std::mutex> lock(nrweights::g_mutex);
    if (!buffer || size <= 0)
        return 0;
    const size_t room = (size_t) size - 1;
    const int n = (int) (nrkset::g_reason.size() < room ? nrkset::g_reason.size() : room);
    memcpy(buffer, nrkset::g_reason.data(), (size_t) n);
    buffer[n] = 0;
    return n;
}

// What the last create did: 0 = Base (no set chosen), 1 = the set was applied, -1 = a set was chosen but refused
// (Base ran; the reason is in the log), -2 = the model DLL could not be put back (no create runs until it is restored),
// -3 = a set refused earlier is not read again until the folder changes or dlssnr_kernels_retry.
__declspec(dllexport) int dlssnr_kernels_state()
{
    std::lock_guard<std::mutex> lock(nrweights::g_mutex);
    return nrkset::g_state;
}

// Under the applied kernel set, what the last create read for a model (0 = Model A, 1 = Model B): 0 nothing read,
// 1 the kernel set's own weights, 2 a chosen Model weights set's file for that kernel set, 3 the kernel set's own
// weights because the chosen set has no usable file for it.
__declspec(dllexport) int dlssnr_kernels_weights(int model)
{
    std::lock_guard<std::mutex> lock(nrweights::g_mutex);
    return model == 0 || model == 1 ? nrweights::g_kernelServed[model] : 0;
}

// Register edits of a custom set. The text says what the compile worker is doing ("Building kernels:
// 1 of 2") or why the old kernels were kept ("Kept the old value: Swin 64 did not compile at 64 registers"); the
// return value is 0 nothing to say, 1 building, 2 the edited kernels run, 3 kept the old value (trying again can change
// it), 4 kept the old value (it cannot be fixed by trying again: no source, not this GPU).
__declspec(dllexport) int dlssnr_kernels_regs_status(char* buffer, int size)
{
    std::string text;
    int code = nrkregs::StatusText(text);
    if (code == 0)
    {
        std::lock_guard<std::mutex> lock(nrweights::g_mutex);
        if (!nrkset::g_regsNote.empty())
        {
            text = nrkset::g_regsNote;
            code = nrkset::g_regsRetry ? 3 : 4;
        }
        else if (nrkset::g_regsInUse && nrkset::g_state == 1)
            code = 2;
    }
    if (!buffer || size <= 0)
        return code;
    const size_t room = (size_t) size - 1;
    const size_t n = text.size() < room ? text.size() : room;
    memcpy(buffer, text.data(), n);
    buffer[n] = 0;
    return code;
}

// Changes whenever a batch of kernels has been compiled with at least one success: a host whose last create ran the
// parent while waiting (dlssnr_kernels_regs_waiting) builds Neural Rendering again then
__declspec(dllexport) unsigned dlssnr_kernels_epoch() { return nrkregs::g_epoch.load(std::memory_order_relaxed); }

// 1 when the last create ran some of the parent's kernels because the custom set's own were still being built
__declspec(dllexport) int dlssnr_kernels_regs_waiting()
{
    std::lock_guard<std::mutex> lock(nrweights::g_mutex);
    return nrkset::g_regsWaiting.load() ? 1 : 0;
}

// 1: this forwarder can run a set that uses the model DLL's own kernels ("My Base", host_kernels). An older one lacks
// the export, and the page says so instead of offering a table it cannot use.
__declspec(dllexport) int dlssnr_kernels_host_sets() { return 1; }

// The player flipped the switch: earlier compile failures are forgotten, a later create tries them again
__declspec(dllexport) void dlssnr_kernels_regs_forget_failures() { nrkregs::ForgetFailed(); }

// The host's safe start: called with the set's folder name just before a create that runs edited kernels
__declspec(dllexport) void dlssnr_kernels_set_arm_hook(void(__cdecl* hook)(const char*))
{
    std::lock_guard<std::mutex> lock(nrweights::g_mutex);
    nrkset::g_armHook = hook;
    nrkregs::g_log = [](const std::string& line) { nrkset::noteRegs(line); };
}

// What the selector did since the last call (one line per weights read), copied into the host's buffer and
// cleared. Returns the length written (the text is cut to fit and always terminated).
__declspec(dllexport) int dlssnr_weights_take_log(char* buffer, int size)
{
    std::lock_guard<std::mutex> lock(nrweights::g_mutex);
    if (!buffer || size <= 0)
        return 0;
    const size_t room = (size_t) size - 1;
    const int n = (int) (nrweights::g_log.size() < room ? nrweights::g_log.size() : room);
    memcpy(buffer, nrweights::g_log.data(), (size_t) n);
    buffer[n] = 0;
    nrweights::g_log.clear();
    return n;
}

} // extern "C"
