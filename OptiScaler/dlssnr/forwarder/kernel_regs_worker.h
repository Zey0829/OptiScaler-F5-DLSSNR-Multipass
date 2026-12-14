#pragma once
// The compile worker of the register controls: recompiles the kernels of the modules a custom set
// changes, in the background, and keeps what it made in nr_kernels\cache. The forwarder includes this; the rules
// (parts, plan, cache file, container edit) are in kernel_regs.h and are tested on the host.
//
// What it never does:
//  - compile on the render, present or create path: a create only looks at the cache and, on a miss, hands the work
//    to the one worker thread and runs the set the custom one is based on until it is done (the compiler process itself
//    runs at idle priority; the worker thread does not, so the lock it takes briefly is never held up behind the game);
//  - trust a file: the PTX is checked against its manifest (size, CRC32), a cache file against its whole header and
//  CRC,
//    a compiled cubin is read as an ELF and must hold every kernel it should before it is cached;
//  - start anything but one fixed program: nr_kernels\compiler\ptxas.exe, by CreateProcessW with that path and quoted
//    arguments (no shell), handing it the one log handle and nothing else of the game's handles. The compiler runs in a
//    job object, so it dies with the game.

#include <windows.h>

#include <atomic>
#include <deque>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include "kernel_regs.h"

namespace nrkregs
{
struct Task
{
    std::wstring root;    // nr_kernels
    std::wstring ptxPath; // the checked file the module is compiled from
    ksetregs::PtxRef ptx;
    ksetregs::ModuleJob job;
    std::string label; // "Swin 64 did not compile at 64 registers": what the page says when this one fails
};

struct Outcome
{
    bool done = false;
    bool ok = false;
    std::string why;
};

// Under g_m
inline std::mutex g_m;
inline std::map<std::string, Outcome> g_outcomes; // by cache key
inline std::deque<Task> g_queue;
inline bool g_running = false;
inline int g_total = 0, g_done = 0;
inline std::vector<std::string> g_failures; // "Swin 64 did not compile at 64 registers (the compiler took too long)"
inline std::atomic<unsigned> g_epoch { 0 };
inline bool g_batchOk = false; // a module of the running batch compiled (under g_m)
// Where the worker writes a line for the log (set by the forwarder; called without g_m held)
inline void (*g_log)(const std::string&) = nullptr;

inline std::wstring CacheDir(const std::wstring& root) { return root + L"\\cache"; }
inline std::wstring
    g_cacheRoot; // the pack folder of the last batch (under g_m), where ForgetFailed looks for .fail files
inline std::wstring CompilerPath(const std::wstring& root) { return root + L"\\compiler\\ptxas.exe"; }

inline std::wstring WidenAscii(const std::string& s) { return std::wstring(s.begin(), s.end()); }

// The compiler's identity for the cache key: its file size and time stamp (a new ptxas recompiles everything once)
inline std::string CompilerId(const std::wstring& root)
{
    WIN32_FILE_ATTRIBUTE_DATA a {};
    if (!GetFileAttributesExW(CompilerPath(root).c_str(), GetFileExInfoStandard, &a))
        return "none";
    char b[64];
    snprintf(b, sizeof(b), "%lx.%lx.%lx", a.nFileSizeLow, a.ftLastWriteTime.dwHighDateTime,
             a.ftLastWriteTime.dwLowDateTime);
    return b;
}

inline bool ReadFileChecked(const std::wstring& path, size_t maxBytes, std::vector<uint8_t>& out)
{
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE)
        return false;
    LARGE_INTEGER size {};
    bool ok = GetFileSizeEx(h, &size) && size.QuadPart > 0 && (unsigned long long) size.QuadPart <= maxBytes;
    if (ok)
    {
        out.resize((size_t) size.QuadPart);
        size_t done = 0;
        while (ok && done < out.size())
        {
            DWORD got = 0;
            const DWORD want = (DWORD) (std::min<size_t>) (out.size() - done, 1u << 26);
            ok = ReadFile(h, out.data() + done, want, &got, nullptr) && got > 0;
            done += got;
        }
    }
    CloseHandle(h);
    return ok;
}

// A cache hit: the compiled cubin and the report of its kernels
inline bool CacheRead(const std::wstring& root, const std::string& key, std::string& report,
                      std::vector<uint8_t>& cubin)
{
    std::vector<uint8_t> file;
    if (!ReadFileChecked(CacheDir(root) + L"\\" + WidenAscii(key) + L".bin",
                         ksetregs::kMaxCubinBytes + 5u * 1024 * 1024, file))
        return false;
    return ksetregs::ReadCache(file.data(), file.size(), key, report, cubin);
}

// Only the report of a cache file: its header and the kernel lines (not the cubin, which is tens of MB). The file's
// size is checked against its header; the cubin's CRC is the create's business (CacheRead).
inline bool CacheReadReport(const std::wstring& root, const std::string& key, std::string& report)
{
    const std::wstring path = CacheDir(root) + L"\\" + WidenAscii(key) + L".bin";
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0,
                           nullptr);
    if (h == INVALID_HANDLE_VALUE)
        return false;
    LARGE_INTEGER size {};
    uint8_t head[36] {};
    DWORD got = 0;
    bool ok = GetFileSizeEx(h, &size) && size.QuadPart >= 36 && ReadFile(h, head, 36, &got, nullptr) && got == 36 &&
              memcmp(head, "KRC1", 4) == 0 && key.size() == 16 && memcmp(head + 4, key.data(), 16) == 0;
    uint64_t cubin = 0;
    uint32_t rl = 0;
    if (ok)
    {
        memcpy(&cubin, head + 20, 8);
        memcpy(&rl, head + 32, 4);
        ok = cubin != 0 && cubin <= ksetregs::kMaxCubinBytes && rl <= ksetregs::kMaxReportBytes &&
             (uint64_t) size.QuadPart == 36 + (uint64_t) rl + cubin;
    }
    if (ok)
    {
        report.resize(rl);
        got = 0;
        ok = rl == 0 || (ReadFile(h, report.data(), rl, &got, nullptr) && got == rl);
    }
    CloseHandle(h);
    return ok;
}

inline bool WriteFileAtomic(const std::wstring& path, const std::vector<uint8_t>& data)
{
    // The temporary file carries this process's number: two games sharing a folder never write the same one
    const std::wstring tmp = path + L"." + std::to_wstring(GetCurrentProcessId()) + L".tmp";
    HANDLE h = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE)
        return false;
    bool ok = true;
    size_t done = 0;
    while (ok && done < data.size())
    {
        DWORD put = 0;
        ok = WriteFile(h, data.data() + done, (DWORD) (std::min<size_t>) (data.size() - done, 1u << 26), &put,
                       nullptr) &&
             put > 0;
        done += put;
    }
    CloseHandle(h);
    if (!ok || !MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING))
    {
        DeleteFileW(tmp.c_str());
        return false;
    }
    return true;
}

inline std::wstring FailurePath(const std::wstring& root, const std::string& key)
{
    return CacheDir(root) + L"\\" + WidenAscii(key) + L".fail";
}

// A compile that failed in an earlier session (see ksetregs::PackFailure)
inline bool FailureRead(const std::wstring& root, const std::string& key, std::string& why)
{
    std::vector<uint8_t> bytes;
    if (!ReadFileChecked(FailurePath(root, key), 1024, bytes))
        return false;
    return ksetregs::ParseFailure(std::string((const char*) bytes.data(), bytes.size()), why);
}

inline std::string FirstLineOf(const std::wstring& path)
{
    std::vector<uint8_t> b;
    if (!ReadFileChecked(path, 1u << 20, b))
        return {};
    std::string text((const char*) b.data(), (std::min<size_t>) (b.size(), 600));
    for (char& c : text)
        if (c == '\r' || c == '\n')
            c = ' ';
    return text;
}

// Runs the compiler on one module. Returns the report text on success; `why` says what failed otherwise.
inline bool Compile(const Task& t, std::string& report, std::vector<uint8_t>& cubin, std::string& why)
{
    std::vector<uint8_t> ptxBytes;
    if (!ReadFileChecked(t.ptxPath, (size_t) t.ptx.size + 16, ptxBytes) || ptxBytes.size() != t.ptx.size ||
        ksetregs::Crc32(ptxBytes.data(), ptxBytes.size()) != t.ptx.crc)
    {
        why = "the kernel source is missing or damaged";
        return false;
    }
    std::string text((const char*) ptxBytes.data(), ptxBytes.size());
    ptxBytes.clear();
    ptxBytes.shrink_to_fit();
    text = ksetregs::ApplyCaps(text, t.job.caps);
    // sm_120 compiled from the set's sm_86 file is retargeted; a file written for sm_120 is compiled as it is
    if (t.job.arch == 120 && !t.ptx.native)
        text = ksetregs::RetargetTo120(std::move(text));

    const std::wstring cache = CacheDir(t.root);
    CreateDirectoryW(cache.c_str(), nullptr);
    // Named after this process too: a second game on the same folder does not write the same files
    const std::wstring stem = cache + L"\\" + WidenAscii(t.job.key) + L"." + std::to_wstring(GetCurrentProcessId());
    const std::wstring ptxFile = stem + L".ptx", cubinFile = stem + L".cubin", logFile = stem + L".log";
    if (!WriteFileAtomic(ptxFile, std::vector<uint8_t>(text.begin(), text.end())))
    {
        why = "the cache folder cannot be written";
        return false;
    }
    text.clear();
    text.shrink_to_fit();

    const std::wstring exe = CompilerPath(t.root);
    if (GetFileAttributesW(exe.c_str()) == INVALID_FILE_ATTRIBUTES)
    {
        DeleteFileW(ptxFile.c_str());
        why = "the compiler is missing (nr_kernels\\compiler\\ptxas.exe)";
        return false;
    }
    // A few threads of the compiler, not every one of the CPU (0 means all of them, and the game is running)
    const unsigned threads = (std::min) (4u, (std::max) (1u, std::thread::hardware_concurrency() / 4));
    const std::wstring cmd = L"\"" + exe + L"\" -arch sm_" + std::to_wstring(t.job.arch) +
                             L" -O3 --set-texmode-raw=true --split-compile=" + std::to_wstring(threads) + L" \"" +
                             ptxFile + L"\" -o \"" + cubinFile + L"\"";
    std::vector<wchar_t> cmdline(cmd.begin(), cmd.end());
    cmdline.push_back(0);

    SECURITY_ATTRIBUTES inherit { sizeof(inherit), nullptr, TRUE };
    HANDLE log = CreateFileW(logFile.c_str(), GENERIC_WRITE, FILE_SHARE_READ, &inherit, CREATE_ALWAYS,
                             FILE_ATTRIBUTE_NORMAL, nullptr);
    // Only the log handle is handed on (not every inheritable handle of the game)
    STARTUPINFOEXW si {};
    si.StartupInfo.cb = sizeof(si);
    si.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    si.StartupInfo.hStdOutput = si.StartupInfo.hStdError = log;
    si.StartupInfo.hStdInput = INVALID_HANDLE_VALUE;
    std::vector<unsigned char> attrBuffer;
    bool attrReady = false;
    if (log != INVALID_HANDLE_VALUE)
    {
        SIZE_T attrSize = 0;
        InitializeProcThreadAttributeList(nullptr, 1, 0, &attrSize);
        attrBuffer.resize(attrSize);
        si.lpAttributeList = (LPPROC_THREAD_ATTRIBUTE_LIST) attrBuffer.data();
        attrReady = InitializeProcThreadAttributeList(si.lpAttributeList, 1, 0, &attrSize) &&
                    UpdateProcThreadAttribute(si.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, &log,
                                              sizeof(HANDLE), nullptr, nullptr);
    }
    if (!attrReady)
        si.StartupInfo.dwFlags = 0; // nothing handed on: the compiler runs without a log
    PROCESS_INFORMATION pi {};
    // One job for the process: it is killed when the game closes
    static HANDLE job = []
    {
        HANDLE j = CreateJobObjectW(nullptr, nullptr);
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION li {};
        li.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        if (j)
            SetInformationJobObject(j, JobObjectExtendedLimitInformation, &li, sizeof(li));
        return j;
    }();
    // Without the handle list the compiler would inherit nothing but could not write its log: still started
    const BOOL started = CreateProcessW(exe.c_str(), cmdline.data(), nullptr, nullptr, attrReady,
                                        CREATE_NO_WINDOW | IDLE_PRIORITY_CLASS | CREATE_SUSPENDED |
                                            (attrReady ? EXTENDED_STARTUPINFO_PRESENT : 0),
                                        nullptr, nullptr, &si.StartupInfo, &pi);
    if (attrReady)
        DeleteProcThreadAttributeList(si.lpAttributeList);
    if (log != INVALID_HANDLE_VALUE)
        CloseHandle(log);
    bool ok = false;
    if (!started)
        why = "the compiler could not be started";
    else
    {
        if (job)
            AssignProcessToJobObject(job, pi.hProcess);
        ResumeThread(pi.hThread);
        const DWORD limitMs = 20 * 60 * 1000;
        const DWORD waited = WaitForSingleObject(pi.hProcess, limitMs);
        DWORD code = 1;
        if (waited == WAIT_TIMEOUT)
        {
            TerminateProcess(pi.hProcess, 1);
            why = "the compiler took too long";
        }
        else if (GetExitCodeProcess(pi.hProcess, &code) && code == 0)
            ok = true;
        else
            why = "the compiler refused it";
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    }
    if (!ok && why == "the compiler refused it")
    {
        const std::string line = FirstLineOf(logFile);
        if (!line.empty())
            why += ": " + line;
    }
    DeleteFileW(ptxFile.c_str());
    DeleteFileW(logFile.c_str());
    if (ok)
    {
        std::vector<uint8_t> raw;
        std::vector<ksetregs::KernelInfo> kernels;
        std::string elfWhy;
        ok = ReadFileChecked(cubinFile, ksetregs::kMaxCubinBytes, raw) &&
             ksetregs::ReadCubin(raw.data(), raw.size(), kernels, elfWhy);
        if (!ok)
            why = "the compiler's output cannot be read" + (elfWhy.empty() ? std::string() : ": " + elfWhy);
        else
        {
            // every kernel the module has must be there, and none above its cap
            std::map<std::string, const ksetregs::KernelInfo*> have;
            for (const auto& k : kernels)
                have[k.entry] = &k;
            for (const auto& [name, cap] : t.job.caps)
            {
                auto it = have.find(name);
                if (it == have.end() || it->second->regs > cap)
                {
                    ok = false;
                    why = "the compiled kernels do not match the source";
                    break;
                }
            }
        }
        if (ok)
        {
            report.clear();
            for (auto k : kernels)
            {
                k.module = t.job.module;
                k.arch = t.job.arch;
                report += ksetregs::ReportLine(k);
            }
            cubin = std::move(raw);
        }
    }
    DeleteFileW(cubinFile.c_str());
    return ok;
}

// Files an earlier game left in the cache folder (a compile killed with the game): temporary names older than an hour.
// A compile never runs for more than twenty minutes, so nothing of a running one is touched.
inline void SweepLeftovers(const std::wstring& root)
{
    const std::wstring dir = CacheDir(root);
    FILETIME now {};
    GetSystemTimeAsFileTime(&now);
    ULARGE_INTEGER nowTicks;
    nowTicks.LowPart = now.dwLowDateTime;
    nowTicks.HighPart = now.dwHighDateTime;
    for (const wchar_t* pattern : { L"\\*.ptx", L"\\*.cubin", L"\\*.log", L"\\*.tmp" })
    {
        WIN32_FIND_DATAW f {};
        HANDLE h = FindFirstFileW((dir + pattern).c_str(), &f);
        if (h == INVALID_HANDLE_VALUE)
            continue;
        do
        {
            ULARGE_INTEGER written;
            written.LowPart = f.ftLastWriteTime.dwLowDateTime;
            written.HighPart = f.ftLastWriteTime.dwHighDateTime;
            const unsigned long long hour = 36000000000ull; // 100 ns ticks
            if (!(f.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && nowTicks.QuadPart > written.QuadPart + hour)
                DeleteFileW((dir + L"\\" + f.cFileName).c_str());
        } while (FindNextFileW(h, &f));
        FindClose(h);
    }
}

inline void WorkerMain()
{
    // Normal priority on purpose: g_m is taken by the render thread too, and a lowest-priority thread holding it could
    // be left waiting behind the game. The compiler process is the heavy part and runs at idle priority.
    for (;;)
    {
        Task task;
        {
            std::lock_guard<std::mutex> lock(g_m);
            if (g_queue.empty())
            {
                g_running = false;
                if (g_batchOk)
                    g_epoch.fetch_add(1, std::memory_order_relaxed); // something is built: the host rebuilds once
                g_batchOk = false;
                return;
            }
            task = std::move(g_queue.front());
            g_queue.pop_front();
        }
        std::string report, why;
        std::vector<uint8_t> cubin;
        bool ok = false;
        try
        {
            ok = Compile(task, report, cubin, why);
            if (ok)
            {
                const auto file = ksetregs::PackCache(task.job.key, report, cubin);
                if (!WriteFileAtomic(CacheDir(task.root) + L"\\" + WidenAscii(task.job.key) + L".bin", file))
                {
                    ok = false;
                    why = "the cache folder cannot be written";
                }
            }
        }
        catch (...)
        {
            ok = false;
            why = "out of memory while compiling";
        }
        report.clear();
        report.shrink_to_fit();
        cubin.clear();
        cubin.shrink_to_fit();
        if (!ok && g_log)
            g_log("kernel compile failed: " + task.label + ": " + why);
        // Remembered on disk so the next start does not wait for the same failing compile again. Only what the source
        // itself causes: the compiler refused it, or its output does not match the source. A compiler that did not
        // start, a timeout, a missing or damaged source, no memory or no room in the cache folder may pass next time.
        if (!ok && ksetregs::WorthKeeping(why))
        {
            const std::string text = ksetregs::PackFailure(why);
            WriteFileAtomic(FailurePath(task.root, task.job.key), std::vector<uint8_t>(text.begin(), text.end()));
        }
        std::lock_guard<std::mutex> lock(g_m);
        // Forgotten while it ran (the player flipped the switch or changed the recipe): nobody waits for the answer
        auto it = g_outcomes.find(task.job.key);
        if (it == g_outcomes.end())
            it = g_outcomes.emplace(task.job.key, Outcome()).first;
        Outcome& o = it->second;
        o.done = true;
        o.ok = ok;
        o.why = why;
        g_done++;
        g_batchOk = g_batchOk || ok;
        if (!ok)
            g_failures.push_back(task.label + " (" + why + ")");
    }
}

// Hands a batch of modules to the worker in one go (so the worker cannot end between two of them and start the count
// over), except the ones already known (queued, running, done or failed). Returns how many were new.
inline int EnqueueBatch(std::vector<Task> tasks)
{
    std::lock_guard<std::mutex> lock(g_m);
    int added = 0;
    for (Task& task : tasks)
    {
        const std::string key = task.job.key;
        if (g_outcomes.count(key))
            continue;
        if (!g_running && g_queue.empty() && added == 0)
        {
            g_total = 0;
            g_done = 0;
            g_failures.clear();
        }
        g_outcomes[key] = Outcome();
        g_cacheRoot = task.root;
        g_total++;
        g_queue.push_back(std::move(task));
        added++;
    }
    if (added > 0 && !g_running)
    {
        static bool swept = false;
        if (!swept)
        {
            swept = true;
            SweepLeftovers(g_queue.front().root);
        }
        g_running = true;
        try
        {
            std::thread(WorkerMain).detach();
        }
        catch (...)
        {
            g_running = false;
            for (Task& queued : g_queue)
            {
                Outcome& o = g_outcomes[queued.job.key];
                o.done = true;
                o.why = "no thread for the compiler";
                g_failures.push_back(queued.label + " (no thread for the compiler)");
            }
            g_queue.clear();
        }
    }
    return added;
}

// The compiles this create needs are `keep`: queued ones that nobody needs any more (the player changed the recipe or
// the set while they waited) are dropped. The running one is left to finish.
inline void DropQueuedExcept(const std::set<std::string>& keep)
{
    std::lock_guard<std::mutex> lock(g_m);
    for (auto it = g_queue.begin(); it != g_queue.end();)
    {
        if (keep.count(it->job.key))
        {
            ++it;
            continue;
        }
        g_outcomes.erase(it->job.key);
        g_total--;
        it = g_queue.erase(it);
    }
}

// The failures a batch of an earlier set left in the status text: a set without edits (Base) has its own state
inline void ClearFailures()
{
    std::lock_guard<std::mutex> lock(g_m);
    if (!g_running)
        g_failures.clear();
}

// Failed compiles are forgotten (the player flipped the switch: a later create tries them again)
inline void ForgetFailed()
{
    std::lock_guard<std::mutex> lock(g_m);
    for (auto it = g_outcomes.begin(); it != g_outcomes.end();)
        it = it->second.done && !it->second.ok ? g_outcomes.erase(it) : std::next(it);
    if (!g_running)
        g_failures.clear();
    // The failures kept on disk stay: only Try again (DeleteFailureFiles) or a changed recipe clears them
}

// The failures kept on disk for a pack folder (Try again). The root comes from the chosen set's folder, so it works at
// the start of a session too, before any batch ran.
inline void DeleteFailureFiles(const std::wstring& root)
{
    if (root.empty())
        return;
    WIN32_FIND_DATAW found;
    const std::wstring dir = CacheDir(root);
    HANDLE find = FindFirstFileW((dir + L"\\*.fail").c_str(), &found);
    if (find == INVALID_HANDLE_VALUE)
        return;
    do
        DeleteFileW((dir + L"\\" + found.cFileName).c_str());
    while (FindNextFileW(find, &found));
    FindClose(find);
}

// An answer that said Done but whose cache file is gone: forget it so the compile is queued again
inline void Forget(const std::string& key)
{
    std::lock_guard<std::mutex> lock(g_m);
    auto it = g_outcomes.find(key);
    if (it != g_outcomes.end() && it->second.done)
        g_outcomes.erase(it);
}

enum class JobState
{
    Unknown,
    Pending,
    Failed,
    Done
};

inline JobState StateOf(const std::string& key, std::string* why = nullptr)
{
    std::lock_guard<std::mutex> lock(g_m);
    auto it = g_outcomes.find(key);
    if (it == g_outcomes.end())
        return JobState::Unknown;
    if (!it->second.done)
        return JobState::Pending;
    if (why)
        *why = it->second.why;
    return it->second.ok ? JobState::Done : JobState::Failed;
}

// 0 = nothing going on, 1 = building (text "Building kernels: 1 of 2"), 3 = the last batch kept the old value
inline int StatusText(std::string& text)
{
    std::lock_guard<std::mutex> lock(g_m);
    if (g_running)
    {
        text =
            "Building kernels: " + std::to_string((std::min) (g_done + 1, g_total)) + " of " + std::to_string(g_total);
        return 1;
    }
    if (!g_failures.empty())
    {
        text = "Kept the old value: " + g_failures.front();
        if (g_failures.size() > 1)
            text += " and " + std::to_string(g_failures.size() - 1) + " more";
        return 3;
    }
    return 0;
}
} // namespace nrkregs
