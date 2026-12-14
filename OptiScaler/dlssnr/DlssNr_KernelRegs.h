#pragma once
// Register controls of the Kernels page, host side. The rules are in forwarder/kernel_regs.h (tested
// on the host); the compile worker and the cache are the forwarder's (forwarder/kernel_regs_worker.h). This file:
//  - the forwarder's exports (what the worker is doing, when a batch of kernels is done, and the hook it calls just
//    before a create that uses edited kernels),
//  - a custom set's folder: reading and writing its recipe ("My <set>"),
//  - the rows of the Parts card (what each part's kernels use, from the set's report and the compile cache),
//  - the safe start (DlssNr_SafeStart.h): a custom set or an engine set (NVFP4, INT8, FP8) that did not get through its
//    first 300 frames last time is not applied.
//
// Everything is edited only while Neural Rendering is off and used when it is turned on again; there is no apply
// button. A change to the recipe is read by the forwarder at the next create.
#include <Config.h>
#include <dlssnr/DlssNr_KernelSet.h>
#include <dlssnr/DlssNr_SafeStart.h>
#include <dlssnr/forwarder/kernel_regs_worker.h>

#include <atomic>
#include <chrono>
#include <misc/IdentifyGpu.h>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace DlssNr::KernelRegs
{
using StatusFn = int (*)(char*, int);
using EpochFn = unsigned (*)();
using WaitingFn = int (*)();
using ForgetFn = void (*)();
using ArmFn = void(__cdecl*)(const char*);
using SetArmHookFn = void (*)(ArmFn);

inline StatusFn g_statusFn = nullptr;
inline EpochFn g_epochFn = nullptr;
inline WaitingFn g_waitingFn = nullptr;
inline ForgetFn g_forgetFn = nullptr;
inline WaitingFn g_hostSetsFn = nullptr; // dlssnr_kernels_host_sets: the forwarder can run "My Base"

// Called by the forwarder, on the create path, just before a create that runs a custom set's edited kernels: `folder`
// is that set's folder name. Defined with the safe start below.
inline void __cdecl ArmHook(const char* folder);

inline void Load(HMODULE forwarder)
{
    g_statusFn = (StatusFn) GetProcAddress(forwarder, "dlssnr_kernels_regs_status");
    g_epochFn = (EpochFn) GetProcAddress(forwarder, "dlssnr_kernels_epoch");
    g_waitingFn = (WaitingFn) GetProcAddress(forwarder, "dlssnr_kernels_regs_waiting");
    g_forgetFn = (ForgetFn) GetProcAddress(forwarder, "dlssnr_kernels_regs_forget_failures");
    g_hostSetsFn = (WaitingFn) GetProcAddress(forwarder, "dlssnr_kernels_host_sets");
    if (auto setHook = (SetArmHookFn) GetProcAddress(forwarder, "dlssnr_kernels_set_arm_hook"))
        setHook(&ArmHook);
}

// The last create ran the set the custom one is based on because its own kernels were still being compiled
inline bool Waiting() { return g_waitingFn && g_waitingFn() != 0; }

// An older forwarder cannot run a set on the model DLL's own kernels: no Base table, and "My Base" says why
inline bool HostSetsSupported() { return g_hostSetsFn && g_hostSetsFn() != 0; }

// The player flipped the switch: failures of earlier compiles are forgotten, so a later create tries them again
inline void ForgetFailures()
{
    if (g_forgetFn)
        g_forgetFn();
}

// 0 nothing to say, 1 building (text), 2 the edited kernels were applied by the last create, 3 the old value was kept
// (text; trying again can change it), 4 the old value was kept (text; trying again cannot change it)
inline int Status(std::string& text)
{
    text.clear();
    if (!g_statusFn)
        return 0;
    char buf[512] {};
    const int code = g_statusFn(buf, (int) sizeof(buf));
    text = buf;
    return code;
}

// Changes when a batch of kernels has been compiled with at least one success. Only a create that left some kernels
// to the parent while waiting for them builds again (Waiting + a changed epoch), so Base, the engine and a failed batch
// are not rebuilt for nothing.
inline unsigned Epoch() { return g_epochFn ? g_epochFn() : 0; }

inline std::filesystem::path SetFolder(const std::string& name) { return KernelSet::Root() / string_to_wstring(name); }

inline bool ReadText(const std::filesystem::path& path, size_t maxBytes, std::string& out)
{
    std::error_code ec;
    const auto size = std::filesystem::file_size(path, ec);
    if (ec || size == 0 || size > maxBytes)
        return false;
    std::ifstream in(path, std::ios::binary);
    if (!in)
        return false;
    out.resize((size_t) size);
    in.read(out.data(), (std::streamsize) size);
    return (size_t) in.gcount() == out.size();
}

// The recipe of a set folder (a shipped set parses too: no parent, no edits)
inline bool ReadRecipe(const std::string& name, ksetregs::Recipe& out, std::string* rawText = nullptr)
{
    if (!ksetregs::PlainName(name))
        return false;
    std::string text;
    if (!ReadText(SetFolder(name) / L"set.txt", ksetregs::kMaxRecipeBytes, text))
        return false;
    out = ksetregs::ParseRecipe(text);
    if (rawText)
        *rawText = std::move(text);
    return out.ok;
}

// Writes the custom set "My <parent>" (the parent is a shipped set). Returns its name, empty when it could not be
// written (`why` then says what).
inline std::string WriteCustom(const std::string& parent, const int (&regs)[ksetregs::kParts],
                               const int (&src)[ksetregs::kParts], std::string* why = nullptr)
{
    const std::string name = "My " + parent;
    auto fail = [&](const char* text)
    {
        if (why)
            *why = text;
        return std::string();
    };
    if (!ksetregs::PlainName(parent) || !ksetregs::PlainName(name))
        return fail("The set's name cannot be used for a copy.");
    std::error_code ec;
    std::filesystem::create_directories(SetFolder(name), ec);
    if (ec)
        return fail("The nr_kernels folder cannot be written to: the change was not saved.");
    std::string text = "format=1\nname=" + name + "\nbased_on=" + parent + "\n";
    for (int i = 0; i < ksetregs::kParts; i++)
        if (regs[i])
            text += std::string("reg.") + ksetregs::kPartDefs[i].key + "=" + std::to_string(regs[i]) + "\n";
        else if (src[i])
            text += std::string("reg.") + ksetregs::kPartDefs[i].key + "=as" + std::to_string(src[i]) + "\n";
    const auto path = SetFolder(name) / L"set.txt";
    const auto tmp = SetFolder(name) / L"set.txt.tmp";
    {
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        if (!out)
            return fail("The nr_kernels folder cannot be written to: the change was not saved.");
        out << text;
        if (!out.good())
            return fail("The nr_kernels folder cannot be written to: the change was not saved.");
    }
    std::filesystem::rename(tmp, path, ec);
    if (ec)
    {
        std::filesystem::remove(path, ec);
        std::filesystem::rename(tmp, path, ec);
    }
    if (ec)
        return fail("The new values could not be saved over the old file.");
    return name;
}

// ---------------------------------------------------------------------------------------------
// The rows of the Parts card
// ---------------------------------------------------------------------------------------------
struct Row
{
    const char* label = "";
    std::string format;       // "FP16", "INT8" or empty
    bool editable = false;    // there is source for this part's kernels
    std::string lockWhy;      // a part of Base that has no controls on this GPU: why, in one line
    bool closeSource = false; // the source rebuilds close, not exact kernels: the picture can differ slightly
    int regs = 0;             // the recipe's value, 0 = the set's own
    int src = 0;        // 75 / 86 / 120: the limits of that architecture's kernels are asked for (reg.<part>=as86)
    bool mixed = false; // the limits shown differ between the part's kernels
    std::string own;    // "168", "mixed", "-"; with src: "255 (as RTX 30)", "128-255 (as RTX 30)"
    std::string used, spills, blocks;
    int shownRegs = 0; // the value the buttons start from (the recipe's, else the set's own highest)
};

struct Table
{
    bool valid = false;
    bool custom = false;
    std::string parent;
    int sm = 0;
    int regs[ksetregs::kParts] = {};
    int src[ksetregs::kParts] = {};
    bool host = false;       // the set runs the DLL's own kernels (Base and "My Base")
    bool hasKernels = false; // the report lists kernels of a part for this GPU
    int choice = 0; // what the Registers combo shows: 0 = this GPU's own, 75 / 86 / 120 = as that GPU, -1 = custom
    bool modelMismatch = false; // the pack of the DLL's own kernels was made for another model DLL: no controls
    bool locked = false;  // the pack has no sources and no compiler: the numbers are only shown, with nothing to fix
    std::string keepNote; // "Swin 256 keeps this GPU's value: no source for it." (empty for none)
    std::vector<Row> rows;
    std::string note;     // why nothing can be edited, if so
    std::string sameNote; // "On this GPU V7, V7b and V7c are the same kernels." (empty for none)
};

// The GPU architecture before any create has happened, for showing the table. Asked of the driver on a background
// thread (cuInit can take a while) for the adapter the game renders on (its LUID), not for "CUDA device 0": 0 until the
// answer is there, and 0 when the driver cannot say.
inline int ProbeSm()
{
    static std::atomic<int> sm { -1 };
    static std::atomic<bool> started { false };
    if (sm.load() >= 0)
        return sm.load();
    if (!started.exchange(true))
    {
        LUID luid = IdentifyGpu::getPrimaryGpu().luid;
        try
        {
            std::thread(
                [luid]
                {
                    int found = 0;
                    HMODULE cuda = LoadLibraryExW(L"nvcuda.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
                    using PInit = int(WINAPI*)(unsigned);
                    using PCount = int(WINAPI*)(int*);
                    using PGet = int(WINAPI*)(int*, int);
                    using PLuid = int(WINAPI*)(char*, unsigned*, int);
                    using PAttr = int(WINAPI*)(int*, int, int);
                    auto init = cuda ? (PInit) GetProcAddress(cuda, "cuInit") : nullptr;
                    auto count = cuda ? (PCount) GetProcAddress(cuda, "cuDeviceGetCount") : nullptr;
                    auto get = cuda ? (PGet) GetProcAddress(cuda, "cuDeviceGet") : nullptr;
                    auto getLuid = cuda ? (PLuid) GetProcAddress(cuda, "cuDeviceGetLuid") : nullptr;
                    auto attr = cuda ? (PAttr) GetProcAddress(cuda, "cuDeviceGetAttribute") : nullptr;
                    int n = 0;
                    if (init && count && get && getLuid && attr && init(0) == 0 && count(&n) == 0)
                        for (int i = 0; i < n && !found; i++)
                        {
                            int dev = 0, major = 0, minor = 0;
                            char l[8] {};
                            unsigned mask = 0;
                            if (get(&dev, i) == 0 && getLuid(l, &mask, dev) == 0 && memcmp(l, &luid, 8) == 0 &&
                                attr(&major, 75, dev) == 0 && attr(&minor, 76, dev) == 0)
                                found = major * 10 + minor;
                        }
                    sm.store(found);
                })
                .detach();
        }
        catch (...)
        {
            sm.store(0);
        }
    }
    return 0;
}

inline int CurrentSm()
{
    const int sm = KernelSet::Current().sm;
    return sm ? sm : ProbeSm();
}

// What a compiled module's cache file says about its kernels. Only the report is read (not the cubin, which is
// 14 to 32 MB), and a parsed answer is kept: a cache file never changes under its key.
inline bool CompiledInfos(const std::wstring& root, const std::string& key, std::vector<ksetregs::KernelInfo>& out)
{
    static std::mutex m;
    static std::map<std::string, std::vector<ksetregs::KernelInfo>> kept;
    {
        std::lock_guard<std::mutex> lock(m);
        auto it = kept.find(key);
        if (it != kept.end())
        {
            out = it->second;
            return true;
        }
    }
    std::string report;
    std::vector<ksetregs::KernelInfo> parsed;
    if (!nrkregs::CacheReadReport(root, key, report) || !ksetregs::ParseReport(report, parsed))
        return false;
    std::lock_guard<std::mutex> lock(m);
    out = kept[key] = std::move(parsed);
    return true;
}

// Sets whose kernels are the same on one architecture (V7, V7b and V7c differ only on sm_86): "On this GPU V7, V7b and
// V7c are the same kernels." Found by comparing the report lines of every set folder for that architecture, not by
// name; read at most every 30 s (a handful of small files), empty when the set is alone or the GPU is sm_86.
inline const char* ArchLabel(int sm)
{
    return sm == 75 ? "RTX 20" : sm == 86 ? "RTX 30" : sm == 89 ? "RTX 40" : sm == 120 ? "RTX 50" : "";
}

inline std::string SameKernelsNote(const std::string& setName, int sm, const std::string& where = "this GPU")
{
    static std::mutex m;
    static std::string forSet, text, forWhere;
    static int forSm = -1;
    static ULONGLONG at = 0;
    const ULONGLONG now = GetTickCount64();
    std::lock_guard<std::mutex> lock(m);
    if (forSet == setName && forSm == sm && forWhere == where && now - at < 30000)
        return text;
    forSet = setName;
    forWhere = where;
    forSm = sm;
    at = now;
    text.clear();
    if (sm == 0 || sm == 86)
        return text;
    auto fingerprint = [&](const std::string& name, uint64_t& out)
    {
        std::string report;
        std::vector<ksetregs::KernelInfo> infos;
        if (!ReadText(SetFolder(name) / L"report.txt", ksetregs::kMaxReportBytes, report) ||
            !ksetregs::ParseReport(report, infos))
            return false;
        std::string lines;
        for (const auto& k : infos)
            if (k.arch == sm)
                lines += ksetregs::ReportLine(k);
        out = lines.empty() ? 0 : ksetregs::Fnv64(lines);
        return out != 0;
    };
    uint64_t mine = 0;
    if (!fingerprint(setName, mine))
        return text;
    std::vector<std::string> same;
    std::error_code ec;
    for (std::filesystem::directory_iterator it(KernelSet::Root(), ec);
         !ec && it != std::filesystem::directory_iterator(); it.increment(ec))
    {
        const std::string name = wstring_to_string(it->path().filename().wstring());
        uint64_t other = 0;
        if (name.rfind("My ", 0) == 0 || !ksetregs::PlainName(name) || !it->is_directory(ec))
            continue;
        if (fingerprint(name, other) && other == mine)
            same.push_back(name);
    }
    if (same.size() < 2)
        return text;
    std::sort(same.begin(), same.end());
    text = "On " + where + " ";
    for (size_t i = 0; i < same.size(); i++)
        text += (i == 0 ? "" : i + 1 == same.size() ? " and " : ", ") + same[i];
    text += " are the same kernels.";
    return text;
}

// A custom set whose parent runs the model DLL's own kernels ("My Base"), or that pack itself: its kernels are Base's
// (its weights, Reuse and the status words follow Base, not the plain FP16 sets)
inline bool RunsHostKernels(const std::string& setName)
{
    // Read at most every two seconds (the status line asks every frame)
    static std::mutex m;
    static std::string forName;
    static bool answer = false;
    static ULONGLONG at = 0;
    const ULONGLONG now = GetTickCount64();
    std::lock_guard<std::mutex> lock(m);
    if (forName == setName && now - at < 2000)
        return answer;
    forName = setName;
    at = now;
    answer = false;
    ksetregs::Recipe recipe;
    if (!setName.empty() && ReadRecipe(setName, recipe))
    {
        ksetregs::Recipe parent;
        answer =
            recipe.hostKernels || (!recipe.basedOn.empty() && ReadRecipe(recipe.basedOn, parent) && parent.hostKernels);
    }
    return answer;
}

// Builds the table for a set folder. Reads the parent's report.txt / set.txt and the compile cache (a few small files
// and at most the cubins of the edited modules): the caller keeps the result for a while.
inline Table BuildTable(const std::string& setName, int sm)
{
    Table t;
    ksetregs::Recipe recipe;
    if (!ReadRecipe(setName, recipe))
        return t;
    t.custom = !recipe.basedOn.empty();
    t.parent = t.custom ? recipe.basedOn : setName;
    t.sm = sm;
    for (int i = 0; i < ksetregs::kParts; i++)
    {
        t.regs[i] = recipe.regs[i];
        t.src[i] = recipe.src[i];
    }

    std::string parentText, reportText;
    std::vector<ksetregs::KernelInfo> infos;
    ksetregs::PtxRefs refs;
    if (!ReadText(SetFolder(t.parent) / L"set.txt", ksetregs::kMaxRecipeBytes, parentText) ||
        !ReadText(SetFolder(t.parent) / L"report.txt", ksetregs::kMaxReportBytes, reportText) ||
        !ksetregs::ParseReport(reportText, infos) || !ksetregs::ParsePtxRefs(parentText, refs))
    {
        t.note = "This set has no kernel list: its values cannot be shown or edited.";
        return t;
    }
    const bool host = ksetregs::ParseRecipe(parentText).hostKernels;
    t.host = host;
    // The numbers of a pack are for the model DLL it was made from
    if (host)
    {
        const auto model = KernelSet::ModelDllId();
        const ksetregs::BaseId modelId { model.known, model.size, model.stamp, model.checksum };
        const ksetregs::PackFit fit = ksetregs::PackFitsModel(ksetregs::ParseBaseId(parentText), modelId);
        if (fit != ksetregs::PackFit::Fits)
        {
            t.modelMismatch = true;
            t.note = ksetregs::PackFitNote(fit);
            return t;
        }
    }
    const std::wstring root = KernelSet::Root().wstring();
    const bool compilerThere = GetFileAttributesW(nrkregs::CompilerPath(root).c_str()) != INVALID_FILE_ATTRIBUTES;
    const std::string compilerId = nrkregs::CompilerId(root);
    t.locked = !compilerThere && refs.dir.empty();

    // Formats from the manifest: format.<part>=INT8|FP16
    auto formatOf = [&](int part)
    {
        const std::string key = std::string("format.") + ksetregs::kPartDefs[part].key + "=";
        const size_t at = parentText.find("\n" + key);
        if (at == std::string::npos)
            return std::string();
        const size_t from = at + 1 + key.size(), end = parentText.find_first_of("\r\n", from);
        return parentText.substr(from, end == std::string::npos ? std::string::npos : end - from);
    };

    // What the compiled kernels of the edited modules say, put over the set's own lines
    std::vector<ksetregs::KernelInfo> shown = infos;
    const auto jobs = ksetregs::PlanJobs(
        infos, recipe.regs, recipe.src, sm, compilerId,
        [&](int m) { return refs.dir.empty()        ? 0u
                            : refs.For(m, sm).Has() ? refs.For(m, sm).crc
                                                    : 0u; }, nullptr, host);
    bool compiledPart[ksetregs::kParts] = {};
    for (const auto& job : jobs)
    {
        std::vector<ksetregs::KernelInfo> compiled;
        if (!CompiledInfos(root, job.key, compiled))
            continue;
        // the launch sizes are a fact of the set's own report, the compiler does not know them
        for (auto& c : compiled)
            for (const auto& k : infos)
                if (k.module == c.module && k.arch == c.arch && k.entry == c.entry)
                {
                    c.threads = k.threads;
                    break;
                }
        shown.erase(std::remove_if(shown.begin(), shown.end(), [&](const ksetregs::KernelInfo& k)
                                   { return k.module == job.module && k.arch == sm; }),
                    shown.end());
        shown.insert(shown.end(), compiled.begin(), compiled.end());
        for (int part : job.editedParts)
            compiledPart[part] = true;
    }

    for (int p = 0; p < ksetregs::kParts; p++)
    {
        Row r;
        r.label = ksetregs::kPartDefs[p].label;
        r.format = formatOf(p);
        r.regs = recipe.regs[p];
        r.src = recipe.src[p];
        const int module = ksetregs::kPartDefs[p].module;
        r.editable = compilerThere && ksetregs::EditableArch(sm) && !refs.dir.empty() && refs.For(module, sm).Has();
        r.closeSource = r.editable && refs.close[module];
        const auto own = ksetregs::SummarisePart(infos, p, sm, host);
        const auto now = ksetregs::SummarisePart(shown, p, sm, host);
        // The limits asked as another GPU's: that architecture's own numbers for the part's kernels
        const auto asked = r.src ? ksetregs::SummarisePart(infos, p, r.src, host) : ksetregs::PartRow {};
        t.hasKernels = t.hasKernels || own.any;
        if (host && own.any && !r.editable && compilerThere && ksetregs::EditableArch(sm))
            r.lockWhy = ksetregs::HostLockReason(sm, module, false);
        const auto& limits = r.src && asked.any ? asked : own;
        if (!limits.any)
            r.own = "-";
        else
            r.own = limits.capMin == limits.capMax
                        ? std::to_string(limits.capMax)
                        : (r.src ? std::to_string(limits.capMin) + "-" + std::to_string(limits.capMax)
                                 : std::string("mixed"));
        r.mixed = limits.any && limits.capMin != limits.capMax;
        if (r.src && asked.any)
            r.own += std::string(" (as ") + ArchLabel(r.src) + ")";
        r.shownRegs = r.regs ? r.regs : limits.any ? limits.capMax : 0;
        // The row shows the edited kernels once they are compiled, until then the set's own
        const auto& row = now.any ? now : own;
        // An edited part whose new kernel is not compiled yet would show the old numbers, as if nothing changed
        const bool waiting =
            !compiledPart[p] &&
            std::any_of(jobs.begin(), jobs.end(), [&](const ksetregs::ModuleJob& j)
                        { return std::find(j.editedParts.begin(), j.editedParts.end(), p) != j.editedParts.end(); });
        if (waiting)
            r.used = r.spills = r.blocks = "after compile";
        else if (row.any)
        {
            r.used = std::to_string(row.regsMax);
            r.spills = row.stackMax > 0 ? std::to_string(row.stackMax) + " B" : std::string("0");
            r.blocks = row.blocks > 0 ? std::to_string(row.blocks) : std::string("-");
        }
        else
            r.used = r.spills = r.blocks = "-";
        t.rows.push_back(std::move(r));
    }
    if (!t.custom)
        t.sameNote = SameKernelsNote(t.parent, sm); // for shipped sets only
    if (!ksetregs::EditableArch(sm))
        t.note = sm == 0 ? "The GPU's architecture is not known yet: the values are shown but cannot be edited."
                         : "Only RTX 20, 30, 40 and 50 GPUs can be edited: the values are shown but not editable.";
    else if (!t.hasKernels)
        t.note = ksetregs::NoKernelsNote(host, sm);
    else if (!compilerThere && !t.locked)
        t.note =
            "The compiler (nr_kernels\\compiler\\ptxas.exe) is missing: the values are shown but cannot be edited.";
    // What the Registers combo shows: every editable part on the same source (or on none), or something else
    {
        int choice = -2;
        bool anyEditable = false;
        for (const auto& r : t.rows)
        {
            if (!r.editable)
                continue;
            anyEditable = true;
            const int mine = r.regs ? -1 : r.src;
            if (choice == -2)
                choice = mine;
            else if (choice != mine)
                choice = -1;
        }
        t.choice = anyEditable && choice != -2 ? choice : 0;
        for (const auto& r : t.rows)
            if (!r.editable && compilerThere && ksetregs::EditableArch(sm) && t.choice > 0 && t.choice != sm)
                t.keepNote += (t.keepNote.empty() ? "" : " ") + std::string(r.label) +
                              " keeps this GPU's value: no source for it.";
    }
    t.valid = true;
    return t;
}

// The values an edit starts from: the table's, or, while a shipped set is shown, those of an existing "My <set>" that
// is based on it (so a second edit of one part does not start the others over from zero)
inline void StartingRegs(const Table& table, int (&regs)[ksetregs::kParts], int (&src)[ksetregs::kParts])
{
    for (int i = 0; i < ksetregs::kParts; i++)
    {
        regs[i] = table.regs[i];
        src[i] = table.src[i];
    }
    if (table.custom)
        return;
    ksetregs::Recipe mine;
    if (ReadRecipe("My " + table.parent, mine) && KernelSetRules::EqualsNoCase(mine.basedOn, table.parent))
        for (int i = 0; i < ksetregs::kParts; i++)
        {
            regs[i] = mine.regs[i];
            src[i] = mine.src[i];
        }
}

// ---------------------------------------------------------------------------------------------
// Safe start (DlssNr_SafeStart.h). A custom set with edited kernels, and the engine sets (NVFP4, INT8, FP8), are
// "tried" from just before the create that uses them until 300 frames of Neural Rendering later; the marker line is
// there in between. A game that died in that time leaves it; after two such sessions in a row (or a device removed
// during the trial) the same set with the same recipe is not applied at the next start (Base runs) until the player
// says Try again, or the recipe changes.
// ---------------------------------------------------------------------------------------------
inline std::filesystem::path MarkerPath() { return KernelSet::Root() / L"cache" / L"trying.txt"; }

inline SafeStart::Marker& Safe()
{
    static auto* marker = new SafeStart::Marker(MarkerPath());
    return *marker;
}

inline std::string RecipeHashOf(const std::string& name)
{
    std::string text;
    if (!ReadText(SetFolder(name) / L"set.txt", ksetregs::kMaxRecipeBytes, text))
        return {};
    char hex[17];
    snprintf(hex, sizeof(hex), "%016llx", (unsigned long long) ksetregs::Fnv64(text));
    return hex;
}

// The hash of a set's set.txt. Read at most twice a second (the render path asks every frame while Neural Rendering is
// off) and again at once after the player flipped the switch, so an edit made just before turning it on is seen.
inline std::string RecipeHash(const std::string& name)
{
    static std::mutex m;
    static std::string cachedName, cachedHash;
    static ULONGLONG cachedAt = 0;
    static unsigned cachedEpoch = ~0u;
    const unsigned epoch = KernelSet::g_switchEpoch.load(std::memory_order_relaxed);
    const ULONGLONG now = GetTickCount64();
    std::lock_guard<std::mutex> lock(m);
    if (cachedName != name || cachedEpoch != epoch || now - cachedAt > 500)
    {
        cachedHash = RecipeHashOf(name);
        cachedName = name;
        cachedEpoch = epoch;
        cachedAt = now;
    }
    return cachedHash;
}

// The configured set, or Base ("") when it is the one a dead session did not get through (same name, same recipe)
inline std::string Guard(const std::string& configured)
{
    const std::string name = KernelSetRules::Effective(configured);
    if (name.empty() || !Safe().HasName(name) || !Safe().Held(name, RecipeHash(name)))
        return configured;
    // Asked from the menu thread and the render thread: the name is kept under a lock
    static std::mutex saidMutex;
    static std::string said;
    bool first = false;
    {
        std::lock_guard<std::mutex> lock(saidMutex);
        first = said != name;
        said = name;
    }
    if (first)
    {
        LOG_WARN(
            "DLSS-NR: kernel set '{}' did not get through its first {} frames in the last {} starts (the game ended "
            "in between, or the graphics device was lost); Base runs until Try again is pressed or its recipe "
            "changes",
            name, SafeStart::kSafeFrames, SafeStart::kHoldAfter);
    }
    return std::string();
}

// True while the configured set is held back (the page says so and offers Try again)
inline bool HeldBack(const std::string& configured)
{
    return !KernelSetRules::Effective(configured).empty() && Guard(configured).empty();
}

// The player says Try again: forget the marker; the caller flips the switch so the next look latches the set
inline void TryAgain(const std::string& name) { Safe().TryAgain(name); }

// Just before a create that will use the set `name` (edited kernels, or the engine): armed only for the set this
// session is latched to, with the recipe it was latched with.
inline void Arm(const std::string& name)
{
    // The epoch moves when more compiled kernels become available: a later create applies more of them
    Safe().Arm(name, KernelSet::LatchedHash(), KernelSet::Latched(""), Epoch());
}

inline void __cdecl ArmHook(const char* folder)
{
    if (folder)
        Arm(folder);
}

// Called wherever Neural Rendering runs. `latched` is the set it is latched to; `frame` is the same for every call of
// one frame.
inline void NoteFrame(const std::string& latched, bool nrOn, unsigned long long frame)
{
    Safe().NoteFrame(latched, nrOn, frame);
}

// The graphics device was removed while a set was on trial: held back at the next start at once
inline void DeviceLost() { Safe().DeviceLost(); }
} // namespace DlssNr::KernelRegs
