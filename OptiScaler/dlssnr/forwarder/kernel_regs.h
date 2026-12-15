#pragma once
// Register controls of the Kernels page. Plain rules, no Windows and no ImGui: the forwarder, the
// menu and tests/nr_kernel_regs_smoke.cpp include this one file.
//
//  - the parts of the network the page lists and which kernels belong to each,
//  - the register values the page offers (64 to 255; 255 is the top value, the rest are steps of 8),
//  - a custom set's recipe (set.txt with `based_on` and `reg.<part>` lines),
//  - what a compiled cubin says about each kernel (registers, cap, stack bytes), read from its ELF,
//  - blocks per core from registers, threads and shared memory,
//  - the compile plan, the cache file and the container edit that puts a compiled cubin into a set.
//
// Everything that comes from a file (recipe, report, cache, cubin) is untrusted: sizes are checked, nothing here
// builds a path from file content.

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <string_view>
#include <vector>

namespace ksetregs
{
// ---------------------------------------------------------------------------------------------
// Parts
// ---------------------------------------------------------------------------------------------
constexpr int kParts = 7;
struct PartDef
{
    const char* key;   // recipe key: reg.<key>
    const char* label; // the table's first column
    int module;        // the kernel container (module 0..6) it lives in
};
constexpr PartDef kPartDefs[kParts] = {
    { "first_last", "First + last", 0 },
    { "swin_32", "Swin 32", 0 },
    { "swin_64", "Swin 64", 1 },
    { "swin_128", "Swin 128", 2 },
    { "swin_256", "Swin 256", 3 },
    { "split_512", "Split 512", 4 },
    { "vit", "ViT", 5 },
};

// An entry named *_fp8* is the kernel RTX 40 and RTX 50 run
inline bool IsFp8Entry(std::string_view n) { return n.find("_fp8") != std::string_view::npos; }

// The part a kernel belongs to, or -1 (helpers, the small decoder module). A shipped set of plain FP16 kernels maps the
// plain entries and leaves its fp8 ones alone. A set that runs the model DLL's own kernels (host_kernels=1: "My Base")
// has only fp8 entries on RTX 40 and RTX 50, and those are what its parts are.
inline int PartOfEntry(int module, std::string_view name, bool hostKernels = false)
{
    if (IsFp8Entry(name) != hostKernels)
        return -1;
    auto has = [&](const char* s) { return name.find(s) != std::string_view::npos; };
    switch (module)
    {
    case 0:
        if (has("_pre_block_") || has("_post_block_"))
            return 0;
        return has("swin_1h_32") ? 1 : -1;
    case 1:
        return has("swin_2h_64") ? 2 : -1;
    case 2:
        return has("swin_4h_128") ? 3 : -1;
    case 3:
        return has("swin_8h_256") ? 4 : -1;
    case 4:
        return has("cc_split_swin_16h") ? 5 : -1;
    case 5:
        return has("cc_vit_") ? 6 : -1;
    }
    return -1;
}

inline int PartByKey(std::string_view key)
{
    for (int i = 0; i < kParts; i++)
        if (key == kPartDefs[i].key)
            return i;
    return -1;
}

// ---------------------------------------------------------------------------------------------
// Register values
// ---------------------------------------------------------------------------------------------
constexpr int kMinRegisters = 64;
constexpr int kMaxRegisters = 255;

inline bool ValidRegisters(int n) { return n == kMaxRegisters || (n >= kMinRegisters && n <= 248 && n % 8 == 0); }

// The nearest value the page offers
inline int ClampRegisters(int n)
{
    if (n >= 252)
        return kMaxRegisters;
    n = std::clamp(n, kMinRegisters, 248);
    return (n + 4) / 8 * 8;
}

// One step up (+1) or down (-1) on the page's scale: ... 240, 248, 255
inline int StepRegisters(int current, int dir)
{
    current = ClampRegisters(current);
    if (dir > 0)
        return current >= 248 ? kMaxRegisters : current + 8;
    return current == kMaxRegisters ? 248 : (std::max) (kMinRegisters, current - 8);
}

// ---------------------------------------------------------------------------------------------
// Recipe: set.txt of a custom set
//   format=1
//   name=My V8b
//   based_on=V8b
//   reg.swin_256=128
//   reg.vit=as86        (every kernel of the part gets the limit the parent's report gives the same entry on sm_86;
//                        as75 and as120 likewise)
// A recipe without based_on is a shipped set (reg lines are not allowed there). Only a plain folder name may be
// named as parent, and the parent must not be a custom set itself (one level, so there is no loop to follow).
// ---------------------------------------------------------------------------------------------
struct Recipe
{
    bool ok = false;
    std::string name;
    std::string basedOn;      // empty = a shipped set
    int regs[kParts] = {};    // 0 = the set's own
    int src[kParts] = {};     // 0 = none; 75, 86, 89 or 120: the limits another architecture's kernels have
                              // (reg.<part>=as86)
    bool hostKernels = false; // host_kernels=1: no module files of its own, the kernels are the model DLL's
    std::string error;
    bool HasEdits() const
    {
        for (int i = 0; i < kParts; i++)
            if (regs[i] || src[i])
                return true;
        return false;
    }
};

inline bool PlainName(std::string_view n)
{
    if (n.empty() || n.size() > 64 || n == "." || n.find("..") != std::string_view::npos)
        return false;
    if (n.find_first_of("\\/:*?\"<>|") != std::string_view::npos)
        return false;
    return std::none_of(n.begin(), n.end(), [](char c) { return (unsigned char) c < 32; }) && n.front() != ' ' &&
           n.back() != ' ' && n.back() != '.';
}

constexpr size_t kMaxRecipeBytes = 64 * 1024;

inline Recipe ParseRecipe(std::string_view text)
{
    Recipe r;
    if (text.size() > kMaxRecipeBytes)
    {
        r.error = "the set file is too large";
        return r;
    }
    bool format = false;
    size_t at = 0;
    while (at <= text.size())
    {
        size_t end = text.find('\n', at);
        if (end == std::string_view::npos)
            end = text.size();
        std::string_view line = text.substr(at, end - at);
        at = end + 1;
        while (!line.empty() && (line.back() == '\r' || line.back() == ' '))
            line.remove_suffix(1);
        const size_t eq = line.find('=');
        if (eq == std::string_view::npos)
            continue;
        const std::string_view key = line.substr(0, eq), val = line.substr(eq + 1);
        if (key == "format")
            format = val == "1";
        else if (key == "name")
            r.name = std::string(val);
        else if (key == "host_kernels")
            r.hostKernels = val == "1";
        else if (key == "based_on")
        {
            if (!PlainName(val))
            {
                r.error = "based_on is not a plain set name";
                return r;
            }
            r.basedOn = std::string(val);
        }
        else if (key.substr(0, 4) == "reg.")
        {
            const int part = PartByKey(key.substr(4));
            char* endp = nullptr;
            const std::string num(val);
            if (part < 0)
            {
                r.error = "unknown part in " + std::string(key);
                return r;
            }
            if (num == "as75" || num == "as86" || num == "as89" || num == "as120")
            {
                r.src[part] = atoi(num.c_str() + 2);
                r.regs[part] = 0;
                continue;
            }
            const long n = strtol(num.c_str(), &endp, 10);
            if (num.empty() || *endp != 0 || !ValidRegisters((int) n))
            {
                r.error = "bad register value in " + std::string(key);
                return r;
            }
            r.regs[part] = (int) n;
            r.src[part] = 0;
        }
    }
    if (!format)
    {
        r.error = "set.txt is not a usable manifest";
        return r;
    }
    if (r.basedOn.empty() && r.HasEdits())
    {
        r.error = "register lines need based_on";
        return r;
    }
    if (r.hostKernels && !r.basedOn.empty())
    {
        r.error = "host_kernels belongs to a shipped set";
        return r;
    }
    if (!r.basedOn.empty() && (r.name.empty() || r.basedOn == r.name))
    {
        r.error = "a set cannot be based on itself";
        return r;
    }
    r.ok = true;
    return r;
}

// The parent of a custom set must be a shipped one: the one level that cannot loop
inline bool ParentUsable(const Recipe& custom, const Recipe& parent, std::string& why)
{
    if (!parent.ok)
    {
        why = "the set it is based on is not usable";
        return false;
    }
    if (!parent.basedOn.empty())
    {
        why = "the set it is based on is itself a custom set";
        return false;
    }
    (void) custom;
    return true;
}

// ---------------------------------------------------------------------------------------------
// Kernel facts: what a cubin says about each kernel (also the lines of a set's report.txt)
//   <module>|<arch>|<entry>|<cap>|<regs>|<stack>|<smem>[|<threads>]
// threads = threads per block the model launches the kernel with (read from the real launches when the pack was made);
// 0 or missing = never launched / unknown: such a kernel has no Blocks value and is left out of a part's row when the
// part's launched kernels are known.
// ---------------------------------------------------------------------------------------------
struct KernelInfo
{
    int module = -1;
    int arch = 0;
    std::string entry;
    int cap = 0;     // the .maxnreg it was built with (255 = none), 0 = not stated
    int regs = 0;    // registers per thread the compiler used
    int stack = 0;   // stack frame bytes (spills land here)
    int smem = 0;    // static shared memory bytes
    int threads = 0; // threads per block of its launches, 0 = unknown
};

inline std::string ReportLine(const KernelInfo& k)
{
    char b[512];
    snprintf(b, sizeof(b), "%d|%d|%s|%d|%d|%d|%d|%d\n", k.module, k.arch, k.entry.c_str(), k.cap, k.regs, k.stack,
             k.smem, k.threads);
    return b;
}

constexpr size_t kMaxReportBytes = 4 * 1024 * 1024;

inline bool ParseReport(std::string_view text, std::vector<KernelInfo>& out)
{
    out.clear();
    if (text.size() > kMaxReportBytes)
        return false;
    size_t at = 0;
    while (at < text.size())
    {
        size_t end = text.find('\n', at);
        if (end == std::string_view::npos)
            end = text.size();
        std::string line(text.substr(at, end - at));
        at = end + 1;
        while (!line.empty() && line.back() == '\r')
            line.pop_back();
        if (line.empty())
            continue;
        KernelInfo k;
        std::vector<std::string> f;
        for (size_t from = 0;;)
        {
            const size_t bar = line.find('|', from);
            f.push_back(line.substr(from, bar == std::string::npos ? std::string::npos : bar - from));
            if (bar == std::string::npos)
                break;
            from = bar + 1;
        }
        if ((f.size() != 7 && f.size() != 8) || f[2].empty() || f[2].size() > 255)
            return false;
        long v[8] = {};
        for (int i = 0; i < (int) f.size(); i++)
        {
            if (i == 2)
                continue;
            char* endp = nullptr;
            v[i] = strtol(f[i].c_str(), &endp, 10);
            if (f[i].empty() || *endp != 0)
                return false;
        }
        const long module = v[0], arch = v[1], cap = v[3], regs = v[4], stack = v[5], smem = v[6], threads = v[7];
        if (module < 0 || module > 6 || cap < 0 || cap > 255 || regs < 0 || regs > 255 || stack < 0 || smem < 0 ||
            threads < 0 || threads > 1024)
            return false;
        k.threads = (int) threads;
        k.module = (int) module;
        k.arch = (int) arch;
        k.entry = f[2];
        k.cap = (int) cap;
        k.regs = (int) regs;
        k.stack = (int) stack;
        k.smem = (int) (std::min) (smem, 0x7fffffffl);
        out.push_back(std::move(k));
    }
    return true;
}

// ---------------------------------------------------------------------------------------------
// Reading a cubin (ELF64, CUDA): registers the kernel uses (global .nv.info attribute 0x2f, REGCOUNT; the .text sh_info
// is 0 on sm_120), the register cap it was built with (attribute 0x1b of the entry's own .nv.info.<entry>, 255 = none),
// stack frame (0x11) and static shared memory (.nv.shared.<entry>) of every kernel
// ---------------------------------------------------------------------------------------------
namespace elf
{
struct Reader
{
    const uint8_t* p;
    size_t n;
    template <class T> bool get(size_t at, T& v) const
    {
        if (at > n || n - at < sizeof(T))
            return false;
        memcpy(&v, p + at, sizeof(T));
        return true;
    }
};

struct Section
{
    std::string name;
    uint32_t type = 0, link = 0, info = 0;
    uint64_t off = 0, size = 0;
    bool hasBytes = false; // it has bytes in the file (not SHT_NOBITS), checked to lie inside it
};

inline bool Sections(const uint8_t* b, size_t n, std::vector<Section>& out, std::string& why)
{
    Reader r { b, n };
    uint64_t shoff = 0;
    uint16_t shentsize = 0, shnum = 0, shstrndx = 0;
    if (n < 0x40 ||
        memcmp(b,
               "\x7f"
               "ELF",
               4) != 0 ||
        b[4] != 2 || b[5] != 1)
    {
        why = "not an ELF64 file";
        return false;
    }
    r.get(0x28, shoff);
    r.get(0x3a, shentsize);
    r.get(0x3c, shnum);
    r.get(0x3e, shstrndx);
    if (shentsize != 64 || shnum == 0 || shnum > 20000 || shstrndx >= shnum || shoff > n ||
        (uint64_t) shnum * 64 > n - shoff)
    {
        why = "bad section table";
        return false;
    }
    out.resize(shnum);
    for (uint16_t i = 0; i < shnum; i++)
    {
        const size_t o = (size_t) shoff + (size_t) i * 64;
        uint32_t nameOff = 0;
        Section& s = out[i];
        r.get(o, nameOff);
        r.get(o + 4, s.type);
        r.get(o + 0x18, s.off);
        r.get(o + 0x20, s.size);
        r.get(o + 0x28, s.link);
        r.get(o + 0x2c, s.info);
        s.hasBytes = s.type != 8 && s.type != 0; // SHT_NOBITS and SHT_NULL have no file bytes
        if (s.hasBytes && (s.off > n || s.size > n - s.off))
        {
            why = "a section lies outside the file";
            return false;
        }
        s.name.clear();
        out[i].link = s.link;
        s.type = s.type;
        s.name = std::to_string(nameOff); // resolved below
    }
    const Section& str = out[shstrndx];
    if (!str.hasBytes)
    {
        why = "bad section name table";
        return false;
    }
    for (Section& s : out)
    {
        const uint32_t off = (uint32_t) strtoul(s.name.c_str(), nullptr, 10);
        if (off >= str.size)
        {
            why = "bad section name";
            return false;
        }
        const char* base = (const char*) b + str.off;
        size_t len = 0;
        while (off + len < str.size && base[off + len])
            len++;
        s.name.assign(base + off, len);
    }
    return true;
}
} // namespace elf

inline bool ReadCubin(const uint8_t* b, size_t n, std::vector<KernelInfo>& out, std::string& why)
{
    out.clear();
    std::vector<elf::Section> secs;
    if (!elf::Sections(b, n, secs, why))
        return false;
    std::map<std::string, size_t> at;
    for (const auto& s : secs)
        if (s.name.rfind(".text.", 0) == 0)
        {
            KernelInfo k;
            k.entry = s.name.substr(6);
            k.regs = (int) (s.info >> 24);
            at[k.entry] = out.size();
            out.push_back(std::move(k));
        }
    for (const auto& s : secs)
    {
        if (s.name.rfind(".nv.shared.", 0) == 0)
        {
            auto it = at.find(s.name.substr(11));
            if (it != at.end())
                out[it->second].smem = (int) (std::min<uint64_t>) (s.size, 0x7fffffff);
        }
        else if (s.name.rfind(".nv.info.", 0) == 0 && s.hasBytes)
        {
            auto it = at.find(s.name.substr(9));
            if (it == at.end())
                continue;
            for (size_t q = 0; q + 4 <= s.size;)
            {
                const uint8_t fmt = b[s.off + q], attr = b[s.off + q + 1];
                if (fmt == 4)
                {
                    uint16_t sz = 0;
                    memcpy(&sz, b + s.off + q + 2, 2);
                    q += 4 + (size_t) sz;
                    continue;
                }
                if (attr == 0x1b)
                {
                    uint16_t v = 0;
                    memcpy(&v, b + s.off + q + 2, 2);
                    out[it->second].cap = v;
                }
                q += 4;
            }
        }
    }
    const elf::Section* info = nullptr;
    const elf::Section* sym = nullptr;
    for (const auto& s : secs)
    {
        if (s.name == ".nv.info" && s.hasBytes)
            info = &s;
        else if (s.name == ".symtab" && s.hasBytes)
            sym = &s;
    }
    if (info && sym && sym->link < secs.size() && secs[sym->link].hasBytes)
    {
        const elf::Section& strs = secs[sym->link];
        size_t q = 0;
        while (q + 4 <= info->size)
        {
            const uint8_t fmt = b[info->off + q], attr = b[info->off + q + 1];
            if (fmt != 4)
            {
                q += 4;
                continue;
            }
            uint16_t sz = 0;
            memcpy(&sz, b + info->off + q + 2, 2);
            if (q + 4 + sz > info->size)
                break;
            if (sz == 8 && (attr == 0x2f || attr == 0x11))
            {
                uint32_t idx = 0, val = 0;
                memcpy(&idx, b + info->off + q + 4, 4);
                memcpy(&val, b + info->off + q + 8, 4);
                const uint64_t so = sym->off + (uint64_t) idx * 24;
                uint32_t nm = 0;
                if (so + 24 <= n && sym->size >= (uint64_t) idx * 24 + 24)
                {
                    memcpy(&nm, b + so, 4);
                    if (nm < strs.size)
                    {
                        const char* base = (const char*) b + strs.off;
                        size_t len = 0;
                        while (nm + len < strs.size && base[nm + len])
                            len++;
                        auto it = at.find(std::string(base + nm, len));
                        if (it != at.end())
                            (attr == 0x2f ? out[it->second].regs : out[it->second].stack) =
                                (int) (std::min) (val, 0x7fffffffu);
                    }
                }
            }
            q += 4 + sz;
        }
    }
    if (out.empty())
    {
        why = "the cubin holds no kernels";
        return false;
    }
    return true;
}

// ---------------------------------------------------------------------------------------------
// The compiler's own report (ptxas -v, or the driver's linker log): registers, stack frame, spills, shared memory
// ---------------------------------------------------------------------------------------------
struct CompileLine
{
    std::string entry;
    int regs = 0, stack = 0, spillStores = 0, spillLoads = 0, smem = 0;
};

// The integer written just before `after` in a line ("140 bytes spill stores" -> 140), -1 when it is not there
inline int NumberBefore(const std::string& l, const char* after, size_t from = 0)
{
    const size_t at = l.find(after, from);
    if (at == std::string::npos)
        return -1;
    size_t a = at;
    while (a > 0 && l[a - 1] >= '0' && l[a - 1] <= '9')
        a--;
    return a == at ? -1 : atoi(l.c_str() + a);
}

inline std::vector<CompileLine> ParseCompileReport(std::string_view text)
{
    std::vector<CompileLine> out;
    size_t at = 0;
    while (at < text.size())
    {
        size_t end = text.find('\n', at);
        if (end == std::string_view::npos)
            end = text.size();
        std::string l(text.substr(at, end - at));
        at = end + 1;
        while (!l.empty() && l.back() == '\r')
            l.pop_back();
        // "Compiling entry function 'name' for 'sm_86'" (ptxas -v) / "Function properties for 'name':" (driver)
        for (const char* tag : { "Compiling entry function '", "Function properties for '" })
        {
            const size_t a = l.find(tag);
            if (a == std::string::npos)
                continue;
            const size_t from = a + strlen(tag), to = l.find('\'', from);
            if (to != std::string::npos)
            {
                out.emplace_back();
                out.back().entry = l.substr(from, to - from);
            }
        }
        if (out.empty())
            continue;
        CompileLine& c = out.back();
        // "    88 bytes stack frame, 140 bytes spill stores, 168 bytes spill loads"
        int v = NumberBefore(l, " bytes stack frame");
        if (v >= 0)
        {
            c.stack = v;
            c.spillStores = (std::max) (0, NumberBefore(l, " bytes spill stores"));
            c.spillLoads = (std::max) (0, NumberBefore(l, " bytes spill loads"));
        }
        // "Used 128 registers, ... 88 bytes cumulative stack size, 16400 bytes smem" and
        // "used 199 registers, used 1 barriers, 0 stack, 33792 bytes smem"
        if (l.find("sed ") != std::string::npos)
        {
            const size_t u = l.find("sed ");
            const size_t r = l.find(" registers", u);
            if (r != std::string::npos)
            {
                v = atoi(l.c_str() + u + 4);
                c.regs = v;
            }
        }
        v = NumberBefore(l, " bytes smem");
        if (v >= 0)
            c.smem = v;
        v = NumberBefore(l, " bytes cumulative stack size");
        if (v >= 0)
            c.stack = (std::max) (c.stack, v);
        v = NumberBefore(l, " stack, ");
        if (v >= 0 && l.find(" registers") != std::string::npos)
            c.stack = v;
    }
    return out;
}

// ---------------------------------------------------------------------------------------------
// Blocks per core
// ---------------------------------------------------------------------------------------------
struct SmLimits
{
    int threads, blocks, smem, reservedSmem;
};

inline bool LimitsFor(int sm, SmLimits& l)
{
    if (sm == 75)
        l = { 1024, 16, 65536, 0 };
    else if (sm == 86 || sm == 89)
        l = { 1536, sm == 89 ? 24 : 16, 102400, 1024 };
    else if (sm == 120)
        l = { 1536, 24, 102400, 1024 };
    else
        return false;
    return true;
}

// Thread blocks that fit one core (SM) at once. 0 = unknown architecture. Registers are given per warp in whole
// multiples of 8 per thread (256 per warp).
inline int BlocksPerSm(int sm, int regsPerThread, int threadsPerBlock, int smemBytes)
{
    SmLimits l;
    if (!LimitsFor(sm, l) || threadsPerBlock <= 0 || regsPerThread <= 0)
        return 0;
    const int warps = (threadsPerBlock + 31) / 32;
    const int regsPerWarp = (regsPerThread + 7) / 8 * 8 * 32;
    int blocks = (std::min) (l.blocks, l.threads / (warps * 32));
    blocks = (std::min) (blocks, 65536 / (warps * regsPerWarp));
    if (smemBytes > 0)
        blocks = (std::min) (blocks, l.smem / (smemBytes + l.reservedSmem));
    return (std::max) (blocks, 0);
}

// What a part's row shows for one architecture
struct PartRow
{
    bool any = false;
    int capMin = 0, capMax = 0; // the set's own caps (0 = none)
    int regsMax = 0;            // most registers any of its kernels uses
    int stackMax = 0;           // most stack bytes (the spills) any of its kernels has
    int blocks = 0;             // fewest blocks per core of any kernel, 0 = not known (no launch sizes in the report)
};

// Kernels the model never launches (unused twins) do not run, so they stay out of the row when the report says which
// ones launch (threads > 0); a report without launch sizes shows every kernel of the part and no Blocks.
inline PartRow SummarisePart(const std::vector<KernelInfo>& infos, int part, int arch, bool hostKernels = false)
{
    PartRow row;
    bool launchKnown = false;
    for (const auto& k : infos)
        if (k.arch == arch && PartOfEntry(k.module, k.entry, hostKernels) == part && k.threads > 0)
            launchKnown = true;
    bool blocksKnown = launchKnown;
    for (const auto& k : infos)
    {
        if (k.arch != arch || PartOfEntry(k.module, k.entry, hostKernels) != part)
            continue;
        if (k.cap == 0 && k.regs == 0)
            continue; // helper kernels without a body of interest
        if (launchKnown && k.threads <= 0)
            continue;
        const int blocks = launchKnown ? BlocksPerSm(arch, k.regs, k.threads, k.smem) : 0;
        if (launchKnown && blocks == 0)
            blocksKnown = false; // an architecture without limits: no Blocks value
        if (!row.any)
        {
            row.any = true;
            row.capMin = row.capMax = k.cap;
            row.blocks = blocks;
        }
        row.capMin = (std::min) (row.capMin, k.cap);
        row.capMax = (std::max) (row.capMax, k.cap);
        row.regsMax = (std::max) (row.regsMax, k.regs);
        row.stackMax = (std::max) (row.stackMax, k.stack);
        row.blocks = (std::min) (row.blocks, blocks);
    }
    if (!blocksKnown)
        row.blocks = 0;
    return row;
}

// ---------------------------------------------------------------------------------------------
// The PTX a shipped set can be recompiled from (set.txt):
//   ptx_dir=..\ptx_v8
//   ptx.<module>.<arch>=<file>|<size>|<CRC32>        arch 75, 86, 89 or 120. A Blackwell GPU (120) with no 120 file
//                                                    recompiles the 86 file (retargeted); a 120 or 89 file is used as
//                                                    it is
// ---------------------------------------------------------------------------------------------
// The architectures kernels can be recompiled for: RTX 20, RTX 30, RTX 40, and RTX 50 (from the sm_86 source, or from
// a source of its own)
constexpr bool EditableArch(int arch) { return arch == 75 || arch == 86 || arch == 89 || arch == 120; }

// Why a part of a host_kernels set has no source on this GPU, in one line for the page ("" when it has one)
inline const char* HostLockReason(int sm, int module, bool hasSource)
{
    if (hasSource)
        return "";
    if (sm == 120 && module == 0)
        return "Locked on RTX 50: rebuilt copies of these kernels once gave wrong colours in a game.";
    return "No source for these kernels on this GPU.";
}

// The words for a recipe when the pack has no compiler (a pack made with --no-ptxas, or the file was removed): said
// before any compile is tried, so the page does not blame the register value
inline std::string CompilerMissingNote()
{
    return "Kept the old value: the compiler is missing. Run the Kernels kit again while online (or with "
           "--ptxas-wheel).";
}

// The words for a recipe that asks for a part this set has no source for (the other parts of the recipe still apply)
inline std::string NoSourceNote(const std::vector<int>& parts)
{
    std::string names;
    for (size_t i = 0; i < parts.size(); i++)
        names += (i == 0 ? "" : i + 1 == parts.size() ? " and " : ", ") + std::string(kPartDefs[parts[i]].label);
    if (parts.size() == 1)
        return "Kept the old value: " + names + " cannot be edited in this set (no source for its kernels)";
    return "Kept the old value: " + names + " cannot be edited in this set (no source for their kernels)";
}

// Why a set has no table of this GPU's kernels: its report lists none for this architecture
inline std::string NoKernelsNote(bool hostKernels, int sm)
{
    if (hostKernels)
        return "Base's kernels can be edited on RTX 40 and RTX 50 only.";
    const char* gpu = sm == 75 ? "RTX 20" : sm == 86 ? "RTX 30" : sm == 89 ? "RTX 40" : sm == 120 ? "RTX 50" : nullptr;
    return gpu ? std::string("This set has no kernels for ") + gpu + ": its values cannot be edited."
               : std::string("This set has no kernels for this GPU: its values cannot be edited.");
}

// The model DLL a pack of its kernels was made from (base_* lines of set.txt) and the one that is in use
struct BaseId
{
    bool known = false;
    unsigned long long size = 0, stamp = 0, checksum = 0;
};

inline BaseId ParseBaseId(std::string_view text)
{
    BaseId id;
    int seen = 0;
    size_t at = 0;
    while (at < text.size())
    {
        size_t end = text.find('\n', at);
        if (end == std::string_view::npos)
            end = text.size();
        std::string line(text.substr(at, end - at));
        at = end + 1;
        while (!line.empty() && (line.back() == '\r' || line.back() == ' '))
            line.pop_back();
        const size_t eq = line.find('=');
        if (eq == std::string::npos)
            continue;
        const std::string key = line.substr(0, eq);
        const unsigned long long val = strtoull(line.c_str() + eq + 1, nullptr, 10);
        if (key == "base_size_of_image")
            id.size = val, seen |= 1;
        else if (key == "base_time_date_stamp")
            id.stamp = val, seen |= 2;
        else if (key == "base_checksum")
            id.checksum = val, seen |= 4;
    }
    id.known = seen == 7;
    return id;
}

// Whether a Base pack can be used with a model DLL: ONE rule for the Kernels page and the forwarder. A pack has to say
// which model DLL it was made from (the kit and the shipped pack write the base_* lines), otherwise nothing is known
// about its containers. A model DLL that is not read yet is not a mismatch for the page; the forwarder always has it.
enum class PackFit
{
    Fits,
    NoIdentity, // the pack has no base_* lines
    OtherDll    // the pack names another model DLL build
};

inline PackFit PackFitsModel(const BaseId& pack, const BaseId& model)
{
    if (!pack.known)
        return PackFit::NoIdentity;
    if (!model.known)
        return PackFit::Fits;
    return pack.size == model.size && pack.stamp == model.stamp && pack.checksum == model.checksum ? PackFit::Fits
                                                                                                   : PackFit::OtherDll;
}

inline const char* PackFitNote(PackFit fit)
{
    switch (fit)
    {
    case PackFit::NoIdentity:
        return "This pack does not say which model DLL it was made from. Make it again with the Kernels kit.";
    case PackFit::OtherDll:
        return "These numbers are for another model DLL.";
    default:
        return "";
    }
}

// What a memory range needs to be readable: every region it covers is committed and not guarded. A section whose pages
// were touched at load (copy on write) is split into several regions, so one region is not enough. `query(address,
// region)` describes the region that holds `address` (false when there is none); the forwarder asks VirtualQuery.
struct MemRegion
{
    const unsigned char* base = nullptr;
    size_t size = 0;
    bool readable = false;
};

template <class Query> inline bool RangeReadable(const void* p, size_t n, Query query)
{
    const unsigned char* at = (const unsigned char*) p;
    size_t left = n;
    while (left)
    {
        MemRegion r;
        if (!query(at, r) || !r.readable || r.base > at)
            return false;
        const unsigned char* end = r.base + r.size;
        if (end <= at)
            return false;
        const size_t have = (size_t) (end - at);
        if (have >= left)
            return true;
        left -= have;
        at = end;
    }
    return true;
}

// The model DLLs a host_kernels set can run on: what the forwarder reads from the loaded module's PE header, and where
// that DLL keeps its 7 kernel containers (RVA, size as the registration is given it). The `lea` sites of the model's
// own code are the same in all of them. The ShortFuse compat FP16 build is also the base of the shipped sets (V7, V8,
// ...); the signed NVIDIA build is accepted for Base only, its container table is its own (checked 2026-12-12: only the
// architecture gate and the 7 container displacements differ in code, modules 0-6 hold the same sm_120 code).
struct HostSite
{
    unsigned target;
    unsigned long long size;
};

struct HostImage
{
    const char* label;
    unsigned long long sizeOfImage, stamp, checksum;
    bool shippedSets; // the shipped sets (module files of their own) were made for this build
    HostSite sites[7];
};

inline constexpr HostImage kHostImages[] = {
    { "ShortFuse compat FP16",
      276271104ull,
      1790318716ull,
      0ull,
      true,
      { { 0x0fe2f000, 0x272c20 },
        { 0x100a1c20, 0x184418 },
        { 0x10226040, 0x14e518 },
        { 0x10374560, 0x162f80 },
        { 0x104d74e0, 0x125440 },
        { 0x105fc920, 0x15a018 },
        { 0x10756940, 0x0218d8 } } },
    { "signed NVIDIA 310.9.16",
      266530816ull,
      1790318716ull,
      266450371ull,
      false,
      { { 0x1106d0, 0xcd7f8 },
        { 0x1dded0, 0x87fe8 },
        { 0x265ec0, 0x7ba60 },
        { 0x2e1920, 0x8f450 },
        { 0x370d70, 0x69c20 },
        { 0x3da990, 0x848f0 },
        { 0x45f280, 0x112c0 } } },
};

inline const HostImage* FindHostImage(unsigned long long size, unsigned long long stamp, unsigned long long checksum)
{
    for (const HostImage& h : kHostImages)
        if (h.sizeOfImage == size && h.stamp == stamp && h.checksum == checksum)
            return &h;
    return nullptr;
}

// The image of a host row, as a pack's base_* lines name it (for PackFitsModel)
inline BaseId HostBaseId(const HostImage& host) { return { true, host.sizeOfImage, host.stamp, host.checksum }; }

// container.<module>=<CRC32 hex> lines of a host_kernels set: the model DLL's own containers, checked before any of
// them is spliced. True when all seven are there.
inline bool ParseContainerCrcs(std::string_view text, unsigned (&crc)[7])
{
    int seen = 0;
    size_t at = 0;
    while (at < text.size())
    {
        size_t end = text.find('\n', at);
        if (end == std::string_view::npos)
            end = text.size();
        std::string line(text.substr(at, end - at));
        at = end + 1;
        while (!line.empty() && (line.back() == '\r' || line.back() == ' '))
            line.pop_back();
        if (line.rfind("container.", 0) != 0)
            continue;
        const size_t eq = line.find('=');
        if (eq == std::string::npos || eq != 11)
            continue;
        const int k = line[10] - '0';
        if (k < 0 || k > 6)
            continue;
        crc[k] = (unsigned) strtoul(line.c_str() + eq + 1, nullptr, 16);
        seen |= 1 << k;
    }
    return seen == 0x7f;
}

// What patching a set into the model DLL writes: for a host_kernels set no renaming calls and only the replaced
// modules, each with its `lea` and its size qword; for a plain set both renaming calls and every module
struct PatchSite
{
    int module;
    bool lea; // true: the 7-byte lea that points at the container, false: its size in the size table
};

struct PatchSites
{
    int renameCalls = 0;
    std::vector<PatchSite> sites; // all leas first (module order), then all sizes
};

inline PatchSites PlanPatchSites(bool hostKernels, const bool (&replaced)[7])
{
    PatchSites plan;
    plan.renameCalls = hostKernels ? 0 : 2;
    for (const bool lea : { true, false })
        for (int k = 0; k < 7; k++)
            if (replaced[k])
                plan.sites.push_back({ k, lea });
    return plan;
}

struct PtxRef
{
    std::string file;
    unsigned long long size = 0;
    unsigned crc = 0;
    bool native = false; // written for this very architecture: compiled as it is, not retargeted from sm_86
    bool Has() const { return !file.empty() && crc != 0; }
};

struct PtxRefs
{
    std::string dir;    // folder name beside the sets (plain name)
    PtxRef ref[7][4];   // [module][0 = sm_75, 1 = sm_86, 2 = sm_89, 3 = sm_120]
    bool close[7] = {}; // ptx_close.<module>=1: rebuilt from close source, the picture can differ slightly from the set
    // The file a module is recompiled from for an architecture; none for one that cannot be edited (EditableArch)
    const PtxRef& For(int module, int arch) const
    {
        static const PtxRef none;
        if (module < 0 || module > 6)
            return none;
        if (arch == 75)
            return ref[module][0];
        if (arch == 89)
            return ref[module][2];
        if (arch == 120)
            return ref[module][3].Has() ? ref[module][3] : ref[module][1];
        return arch == 86 ? ref[module][1] : none;
    }
};

inline bool ParsePtxRefs(std::string_view text, PtxRefs& out)
{
    out = PtxRefs();
    size_t at = 0;
    while (at < text.size())
    {
        size_t end = text.find('\n', at);
        if (end == std::string_view::npos)
            end = text.size();
        std::string line(text.substr(at, end - at));
        at = end + 1;
        while (!line.empty() && (line.back() == '\r' || line.back() == ' '))
            line.pop_back();
        const size_t eq = line.find('=');
        if (eq == std::string::npos)
            continue;
        const std::string key = line.substr(0, eq), val = line.substr(eq + 1);
        if (key == "ptx_dir")
        {
            const std::string name = val.rfind("..\\", 0) == 0 ? val.substr(3) : std::string();
            if (!PlainName(name))
                return false;
            out.dir = name;
        }
        else if (key.rfind("ptx_close.", 0) == 0)
        {
            const long module = strtol(key.c_str() + 10, nullptr, 10);
            if (module >= 0 && module <= 6)
                out.close[module] = val == "1";
        }
        else if (key.rfind("ptx.", 0) == 0)
        {
            const size_t dot = key.find('.', 4);
            if (dot == std::string::npos)
                return false;
            const long module = strtol(key.substr(4, dot - 4).c_str(), nullptr, 10);
            const long arch = strtol(key.c_str() + dot + 1, nullptr, 10);
            if (module < 0 || module > 6 || (arch != 75 && arch != 86 && arch != 89 && arch != 120))
                return false;
            const size_t b1 = val.find('|'), b2 = b1 == std::string::npos ? b1 : val.find('|', b1 + 1);
            if (b2 == std::string::npos)
                return false;
            PtxRef r;
            r.file = val.substr(0, b1);
            r.size = strtoull(val.substr(b1 + 1, b2 - b1 - 1).c_str(), nullptr, 10);
            r.crc = (unsigned) strtoul(val.c_str() + b2 + 1, nullptr, 16);
            if (!PlainName(r.file) || r.size == 0 || r.size > 96ull * 1024 * 1024)
                return false;
            r.native = arch == 89 || arch == 120;
            out.ref[module][arch == 75 ? 0 : arch == 86 ? 1 : arch == 89 ? 2 : 3] = r;
        }
    }
    return true;
}

// ---------------------------------------------------------------------------------------------
// Compile plan and cache key
// ---------------------------------------------------------------------------------------------
inline uint64_t Fnv64(std::string_view s, uint64_t h = 1469598103934665603ull)
{
    for (unsigned char c : s)
    {
        h ^= c;
        h *= 1099511628211ull;
    }
    return h;
}

struct ModuleJob
{
    int module = -1;
    int arch = 0;
    std::map<std::string, int> caps; // every kernel of the module/arch that carries a cap, the edited ones changed
    std::vector<int> editedParts;
    std::string key; // names the cache file (16 hex digits)
};

inline std::string CacheKey(unsigned ptxCrc, int arch, const std::string& compilerId,
                            const std::map<std::string, int>& caps)
{
    std::string text = "ksetregs1|" + std::to_string(ptxCrc) + "|" + std::to_string(arch) + "|" + compilerId + "|";
    for (const auto& [name, cap] : caps)
        text += name + "=" + std::to_string(cap) + ";";
    char hex[17];
    snprintf(hex, sizeof(hex), "%016llx", (unsigned long long) Fnv64(text));
    return hex;
}

// The modules to compile for a recipe on one architecture. A part set to the value its kernels already have is no
// edit. `ptxCrcOf(module)` is the checked PTX file's CRC32 (0 = no PTX for this module and architecture).
// The limit one kernel entry has on another architecture in the report (0 = the report has no such entry there)
inline int CapOnArch(const std::vector<KernelInfo>& infos, int module, const std::string& entry, int arch)
{
    for (const auto& k : infos)
        if (k.module == module && k.arch == arch && k.entry == entry)
            return k.cap;
    return 0;
}

// `src` (reg.<part>=as86): each kernel entry of the part gets the limit the same module + entry has on that
// architecture (a part that is mixed there stays mixed); an entry the report does not have there keeps its own limit.
// The code compiled is still this architecture's. A source equal to this GPU's architecture is no edit.
template <class PtxCrcFn>
std::vector<ModuleJob> PlanJobs(const std::vector<KernelInfo>& infos, const int (&regs)[kParts],
                                const int (&src)[kParts], int arch, const std::string& compilerId, PtxCrcFn ptxCrcOf,
                                std::vector<int>* noPtxParts = nullptr, bool hostKernels = false)
{
    std::vector<ModuleJob> jobs;
    for (int module = 0; module < 7; module++)
    {
        ModuleJob job;
        job.module = module;
        job.arch = arch;
        bool changed = false;
        for (const auto& k : infos)
        {
            if (k.module != module || k.arch != arch || k.cap == 0)
                continue;
            const int part = PartOfEntry(module, k.entry, hostKernels);
            int cap = k.cap;
            int wanted = part >= 0 ? regs[part] : 0;
            if (part >= 0 && wanted == 0 && src[part] != 0 && src[part] != arch)
                wanted = CapOnArch(infos, module, k.entry, src[part]);
            if (part >= 0 && wanted != 0 && wanted != k.cap)
            {
                cap = wanted;
                changed = true;
                if (std::find(job.editedParts.begin(), job.editedParts.end(), part) == job.editedParts.end())
                    job.editedParts.push_back(part);
            }
            job.caps[k.entry] = cap;
        }
        if (!changed)
            continue;
        const unsigned crc = ptxCrcOf(module);
        if (crc == 0)
        {
            if (noPtxParts)
                for (int p : job.editedParts)
                    noPtxParts->push_back(p);
            continue;
        }
        job.key = CacheKey(crc, arch, compilerId, job.caps);
        jobs.push_back(std::move(job));
    }
    return jobs;
}

template <class PtxCrcFn>
std::vector<ModuleJob> PlanJobs(const std::vector<KernelInfo>& infos, const int (&regs)[kParts], int arch,
                                const std::string& compilerId, PtxCrcFn ptxCrcOf,
                                std::vector<int>* noPtxParts = nullptr, bool hostKernels = false)
{
    static const int none[kParts] = {};
    return PlanJobs(infos, regs, none, arch, compilerId, ptxCrcOf, noPtxParts, hostKernels);
}

// ---------------------------------------------------------------------------------------------
// Cache file: "KRC1", key (16 chars), cubin size, cubin CRC32, report length, report text, cubin. Checked fully
// before use; a file that fails any check is a miss.
// ---------------------------------------------------------------------------------------------
inline uint32_t Crc32(const uint8_t* p, size_t n)
{
    // Built once, thread-safely (the compile worker and the render thread both call this)
    static const std::array<uint32_t, 256> t = []
    {
        std::array<uint32_t, 256> table {};
        for (uint32_t i = 0; i < 256; i++)
        {
            uint32_t c = i;
            for (int k = 0; k < 8; k++)
                c = c & 1 ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            table[i] = c;
        }
        return table;
    }();
    uint32_t c = 0xFFFFFFFFu;
    while (n--)
        c = t[(c ^ *p++) & 0xFF] ^ (c >> 8);
    return c ^ 0xFFFFFFFFu;
}

constexpr size_t kMaxCubinBytes = 48u * 1024 * 1024;

// What a create does with the modules of a custom set (one entry per job): the ones in the cache apply at once, a
// module whose compile failed (this session or an earlier one) is left out with its message, and the ones still to
// build or being built never hold the others back.
enum class JobStatus
{
    Cached,
    FailedBefore,
    Pending,
    Unknown // nobody has tried it yet: it is queued now
};
struct ApplyPlan
{
    std::vector<size_t> use, build, failed;
    bool pending = false; // something is still compiling or queued: the host builds again when the batch is done
};
inline ApplyPlan PlanApply(const std::vector<JobStatus>& status)
{
    ApplyPlan plan;
    for (size_t i = 0; i < status.size(); i++)
        switch (status[i])
        {
        case JobStatus::Cached:
            plan.use.push_back(i);
            break;
        case JobStatus::FailedBefore:
            plan.failed.push_back(i);
            break;
        case JobStatus::Unknown:
            plan.build.push_back(i);
            plan.pending = true;
            break;
        case JobStatus::Pending:
            plan.pending = true;
            break;
        }
    return plan;
}

// A compile that failed is kept on disk (cache\<key>.fail) so the next start does not try it again: the file holds the
// message. Try again deletes them; a changed recipe has other keys.
// Only what the source itself causes is kept: the compiler refused it, or its output does not match the source. A
// compiler that did not start, a timeout, a missing or damaged source, no memory or no room in the cache folder may
// pass the next time.
inline bool WorthKeeping(const std::string& why)
{
    return why.rfind("the compiler refused it", 0) == 0 ||
           why.rfind("the compiled kernels do not match the source", 0) == 0;
}
inline std::string PackFailure(const std::string& why)
{
    std::string text = "kfail1\n" + why.substr(0, 400);
    for (char& c : text)
        if (c == '\r')
            c = ' ';
    return text;
}
inline bool ParseFailure(const std::string& bytes, std::string& why)
{
    if (bytes.compare(0, 7, "kfail1\n") != 0 || bytes.size() > 600)
        return false;
    why = bytes.substr(7);
    return true;
}

inline std::vector<uint8_t> PackCache(const std::string& key, const std::string& report,
                                      const std::vector<uint8_t>& cubin)
{
    std::vector<uint8_t> out(4 + 16 + 8 + 4 + 4);
    memcpy(out.data(), "KRC1", 4);
    memcpy(out.data() + 4, key.c_str(), (std::min<size_t>) (key.size(), 16));
    const uint64_t size = cubin.size();
    const uint32_t crc = Crc32(cubin.data(), cubin.size()), rl = (uint32_t) report.size();
    memcpy(out.data() + 20, &size, 8);
    memcpy(out.data() + 28, &crc, 4);
    memcpy(out.data() + 32, &rl, 4);
    out.insert(out.end(), report.begin(), report.end());
    out.insert(out.end(), cubin.begin(), cubin.end());
    return out;
}

inline bool ReadCache(const uint8_t* p, size_t n, const std::string& key, std::string& report,
                      std::vector<uint8_t>& cubin)
{
    if (n < 36 || memcmp(p, "KRC1", 4) != 0 || key.size() != 16 || memcmp(p + 4, key.data(), 16) != 0)
        return false;
    uint64_t size;
    uint32_t crc, rl;
    memcpy(&size, p + 20, 8);
    memcpy(&crc, p + 28, 4);
    memcpy(&rl, p + 32, 4);
    if (size == 0 || size > kMaxCubinBytes || rl > kMaxReportBytes || (uint64_t) n != 36 + (uint64_t) rl + size)
        return false;
    if (Crc32(p + 36 + rl, (size_t) size) != crc)
        return false;
    report.assign((const char*) p + 36, rl);
    cubin.assign(p + 36 + rl, p + 36 + rl + size);
    return true;
}

// ---------------------------------------------------------------------------------------------
// Container edit: the ELF entry of one architecture replaced by a cubin (stored uncompressed). Every other entry is
// copied as it is.
// ---------------------------------------------------------------------------------------------
inline bool ReplaceElfEntry(const uint8_t* c, size_t n, int arch, const uint8_t* elfBytes, size_t elfLen,
                            std::vector<uint8_t>& out, std::string& why)
{
    if (n < 0x10 || memcmp(c, "\x50\xed\x55\xba", 4) != 0)
    {
        why = "not a kernel container";
        return false;
    }
    uint64_t len = 0;
    memcpy(&len, c + 8, 8);
    if (len + 0x10 != n)
    {
        why = "container size does not match its header";
        return false;
    }
    out.assign(c, c + 0x10);
    bool replaced = false;
    size_t q = 0x10;
    while (q < n)
    {
        uint16_t kind;
        uint32_t hs, a;
        uint64_t psz;
        if (n - q < 0x40)
        {
            why = "bad container entry";
            return false;
        }
        memcpy(&kind, c + q, 2);
        memcpy(&hs, c + q + 4, 4);
        memcpy(&psz, c + q + 8, 8);
        memcpy(&a, c + q + 0x1c, 4);
        if (hs < 0x40 || hs > n - q || psz > n - q - hs)
        {
            why = "bad container entry";
            return false;
        }
        if (kind == 2 && (int) a == arch)
        {
            const uint64_t padded = (elfLen + 7) / 8 * 8;
            std::vector<uint8_t> h(c + q, c + q + hs);
            uint32_t csz = 0;
            uint64_t flags, dsz = elfLen;
            memcpy(&flags, h.data() + 0x28, 8);
            flags &= ~0x8000ull; // stored plain
            memcpy(h.data() + 8, &padded, 8);
            memcpy(h.data() + 16, &csz, 4);
            memcpy(h.data() + 0x28, &flags, 8);
            memcpy(h.data() + 0x38, &dsz, 8);
            out.insert(out.end(), h.begin(), h.end());
            out.insert(out.end(), elfBytes, elfBytes + elfLen);
            out.insert(out.end(), (size_t) (padded - elfLen), 0);
            replaced = true;
        }
        else
            out.insert(out.end(), c + q, c + q + hs + psz);
        q += hs + (size_t) psz;
    }
    if (!replaced)
    {
        why = "the container has no code for this architecture";
        return false;
    }
    const uint64_t body = out.size() - 0x10;
    memcpy(out.data() + 8, &body, 8);
    return true;
}

// ---------------------------------------------------------------------------------------------
// PTX: the `.maxnreg` of the named entries set (others untouched), and the retarget for a Blackwell GPU
// ---------------------------------------------------------------------------------------------
inline std::string ApplyCaps(const std::string& ptx, const std::map<std::string, int>& caps)
{
    std::string out;
    out.reserve(ptx.size() + 4096);
    size_t last = 0, at = 0;
    const std::string tagA = "\n.entry ", tagB = "\n.visible .entry ";
    std::vector<std::pair<size_t, size_t>> entries; // start of "<line>", name start
    for (;;)
    {
        size_t a = ptx.find("\n.entry ", at), b = ptx.find("\n.visible .entry ", at);
        const size_t hit = (std::min) (a, b);
        if (hit == std::string::npos)
            break;
        const size_t nameAt = hit + (hit == a ? tagA.size() : tagB.size());
        entries.push_back({ hit + 1, nameAt });
        at = nameAt;
    }
    for (size_t i = 0; i < entries.size(); i++)
    {
        const size_t nameAt = entries[i].second;
        size_t nameEnd = nameAt;
        while (nameEnd < ptx.size() && (isalnum((unsigned char) ptx[nameEnd]) || ptx[nameEnd] == '_'))
            nameEnd++;
        auto cap = caps.find(ptx.substr(nameAt, nameEnd - nameAt));
        if (cap == caps.end())
            continue;
        const size_t blockEnd = i + 1 < entries.size() ? entries[i + 1].first : ptx.size();
        const size_t brace = ptx.find('{', nameEnd);
        if (brace == std::string::npos || brace > blockEnd)
            continue;
        const size_t m = ptx.find(".maxnreg ", nameEnd);
        out.append(ptx, last, (m != std::string::npos && m < brace ? m + 9 : brace) - last);
        if (m != std::string::npos && m < brace)
        {
            size_t e = m + 9;
            while (e < ptx.size() && ptx[e] >= '0' && ptx[e] <= '9')
                e++;
            out += std::to_string(cap->second);
            last = e;
        }
        else
        {
            out += ".maxnreg " + std::to_string(cap->second) + "\n";
            last = brace;
        }
    }
    out.append(ptx, last, std::string::npos);
    return out;
}

// The PTX of an sm_86 build as the Blackwell compiler takes it (the stand-in build the sets use for sm_120)
inline std::string RetargetTo120(std::string ptx)
{
    auto swap = [&](const char* from, const char* to)
    {
        // at the start of the text, or at the start of a line
        const bool first = ptx.rfind(from, 0) == 0;
        size_t at = first ? 0 : ptx.find(std::string("\n") + from);
        if (at == std::string::npos)
            return;
        if (!first)
            at++; // past the newline in front of it
        ptx.replace(at, strlen(from), to);
    };
    swap(".target sm_86", ".target sm_120");
    swap(".version 9.3", ".version 9.4");
    return ptx;
}
} // namespace ksetregs
