// Kernels kit, the parts that need no network, no GPU and no NVIDIA compiler: which DLL this is, where its kernel
// containers are, how to read them, and what the pack files (set.txt, report.txt, ptx\*.ptx) say. Header only so the
// host test can build it without the tool's other sources.
//
// This file holds no NVIDIA bytes: only names, offsets, sizes and checksums. The PTX and the machine code are read from
// the player's own DLL at run time.
#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "kit_tables.h"

namespace nrkit
{

// ---------------------------------------------------------------------------------------------------------------
// Checksums
// ---------------------------------------------------------------------------------------------------------------
inline uint32_t Crc32(const uint8_t* p, size_t n, uint32_t crc = 0)
{
    static const std::array<uint32_t, 256> table = []
    {
        std::array<uint32_t, 256> t {};
        for (uint32_t i = 0; i < 256; i++)
        {
            uint32_t c = i;
            for (int k = 0; k < 8; k++)
                c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            t[i] = c;
        }
        return t;
    }();
    crc = ~crc;
    for (size_t i = 0; i < n; i++)
        crc = table[(crc ^ p[i]) & 0xFF] ^ (crc >> 8);
    return ~crc;
}

inline std::string Hex8(uint32_t v)
{
    char b[16];
    snprintf(b, sizeof b, "%08X", v);
    return b;
}

// SHA-256 as 64 lower-case hex digits
inline std::string Sha256Hex(const uint8_t* data, size_t n)
{
    static const uint32_t K[64] = {
        0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5, 0xd807aa98,
        0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174, 0xe49b69c1, 0xefbe4786,
        0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da, 0x983e5152, 0xa831c66d, 0xb00327c8,
        0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967, 0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13,
        0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85, 0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819,
        0xd6990624, 0xf40e3585, 0x106aa070, 0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a,
        0x5b9cca4f, 0x682e6ff3, 0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7,
        0xc67178f2
    };
    uint32_t h[8] = { 0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19 };
    auto rotr = [](uint32_t x, int r) { return (x >> r) | (x << (32 - r)); };
    auto block = [&](const uint8_t* b)
    {
        uint32_t w[64];
        for (int i = 0; i < 16; i++)
            w[i] = (uint32_t) b[i * 4] << 24 | (uint32_t) b[i * 4 + 1] << 16 | (uint32_t) b[i * 4 + 2] << 8 | b[i * 4 + 3];
        for (int i = 16; i < 64; i++)
        {
            const uint32_t s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
            const uint32_t s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
            w[i] = w[i - 16] + s0 + w[i - 7] + s1;
        }
        uint32_t a = h[0], b2 = h[1], c = h[2], d = h[3], e = h[4], f = h[5], g = h[6], hh = h[7];
        for (int i = 0; i < 64; i++)
        {
            const uint32_t S1 = rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25);
            const uint32_t t1 = hh + S1 + ((e & f) ^ (~e & g)) + K[i] + w[i];
            const uint32_t S0 = rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22);
            const uint32_t t2 = S0 + ((a & b2) ^ (a & c) ^ (b2 & c));
            hh = g, g = f, f = e, e = d + t1, d = c, c = b2, b2 = a, a = t1 + t2;
        }
        h[0] += a, h[1] += b2, h[2] += c, h[3] += d, h[4] += e, h[5] += f, h[6] += g, h[7] += hh;
    };
    size_t i = 0;
    for (; i + 64 <= n; i += 64)
        block(data + i);
    uint8_t tail[128] = {};
    const size_t rest = n - i;
    if (rest)
        memcpy(tail, data + i, rest);
    tail[rest] = 0x80;
    const size_t tailLen = rest + 9 <= 64 ? 64 : 128;
    const uint64_t bits = (uint64_t) n * 8;
    for (int k = 0; k < 8; k++)
        tail[tailLen - 1 - k] = (uint8_t) (bits >> (8 * k));
    for (size_t t = 0; t < tailLen; t += 64)
        block(tail + t);
    std::string out;
    for (uint32_t v : h)
    {
        char b[16];
        snprintf(b, sizeof b, "%08x", v);
        out += b;
    }
    return out;
}

// ---------------------------------------------------------------------------------------------------------------
// The DLLs this kit knows. Same layout facts the forwarder keeps for its host table (kernel_regs.h).
// ---------------------------------------------------------------------------------------------------------------
constexpr int kModules = 7;

struct Site
{
    uint32_t rva;
    uint32_t size;
};

struct KnownImage
{
    const char* label;
    uint32_t fileCrc;
    uint64_t fileSize;
    uint32_t sizeOfImage, stamp, checksum; // what the forwarder reads from the loaded module's PE header
    Site ptxSites[kModules];  // the containers that hold the sm_120 PTX
    Site hostSites[kModules]; // the containers the forwarder replaces (where the module's own code points)
    bool lowered;             // the pack also carries sm_75 / sm_86 / sm_89 (the DLL holds code for them)
};

// The signed NVIDIA build keeps its 7 containers (PTX + sm_120 code) in .rsrc; the compat FP16 build keeps those and adds
// its own with code for more architectures in a section of its own, where its model code points.
inline constexpr KnownImage kImages[] = {
    { "signed NVIDIA 310.9.16", 0x820FF100u, 266424944ull, 266530816u, 1790318716u, 266450371u,
      { { 0x1106d0, 0xcd7f8 }, { 0x1dded0, 0x87fe8 }, { 0x265ec0, 0x7ba60 }, { 0x2e1920, 0x8f450 }, { 0x370d70, 0x69c20 },
        { 0x3da990, 0x848f0 }, { 0x45f280, 0x112c0 } },
      { { 0x1106d0, 0xcd7f8 }, { 0x1dded0, 0x87fe8 }, { 0x265ec0, 0x7ba60 }, { 0x2e1920, 0x8f450 }, { 0x370d70, 0x69c20 },
        { 0x3da990, 0x848f0 }, { 0x45f280, 0x112c0 } },
      false },
    { "ShortFuse compat FP16 310.9.16", 0x7708C8DFu, 276162560ull, 276271104u, 1790318716u, 0u,
      { { 0x1106d0, 0xcd7f8 }, { 0x1dded0, 0x87fe8 }, { 0x265ec0, 0x7ba60 }, { 0x2e1920, 0x8f450 }, { 0x370d70, 0x69c20 },
        { 0x3da990, 0x848f0 }, { 0x45f280, 0x112c0 } },
      { { 0x0fe2f000, 0x272c20 }, { 0x100a1c20, 0x184418 }, { 0x10226040, 0x14e518 }, { 0x10374560, 0x162f80 },
        { 0x104d74e0, 0x125440 }, { 0x105fc920, 0x15a018 }, { 0x10756940, 0x0218d8 } },
      true },
};

inline const KnownImage* FindImageByCrc(uint32_t crc)
{
    for (const KnownImage& i : kImages)
        if (i.fileCrc == crc)
            return &i;
    return nullptr;
}

// ---------------------------------------------------------------------------------------------------------------
// PE file: only what is needed to turn an RVA into a file offset
// ---------------------------------------------------------------------------------------------------------------
struct PeSection
{
    uint32_t va = 0, vsize = 0, rawOff = 0, rawSize = 0;
};

struct PeInfo
{
    uint32_t sizeOfImage = 0, stamp = 0, checksum = 0;
    std::vector<PeSection> sections;
};

template <class T> inline bool ReadAt(const uint8_t* d, size_t n, size_t off, T& v)
{
    if (off > n || n - off < sizeof(T))
        return false;
    memcpy(&v, d + off, sizeof(T));
    return true;
}

inline bool ParsePe(const uint8_t* d, size_t n, PeInfo& pe)
{
    uint16_t mz = 0;
    uint32_t lfanew = 0, sig = 0;
    if (!ReadAt(d, n, 0, mz) || mz != 0x5A4D || !ReadAt(d, n, 0x3c, lfanew) || !ReadAt(d, n, lfanew, sig) || sig != 0x4550)
        return false;
    uint16_t nsec = 0, optSize = 0, magic = 0;
    if (!ReadAt(d, n, (size_t) lfanew + 6, nsec) || !ReadAt(d, n, (size_t) lfanew + 8 + 12, optSize) ||
        !ReadAt(d, n, (size_t) lfanew + 24, magic) || magic != 0x20B || nsec == 0 || nsec > 96)
        return false;
    if (!ReadAt(d, n, (size_t) lfanew + 8, pe.stamp) || !ReadAt(d, n, (size_t) lfanew + 24 + 56, pe.sizeOfImage) ||
        !ReadAt(d, n, (size_t) lfanew + 24 + 64, pe.checksum))
        return false;
    pe.sections.clear();
    for (unsigned i = 0; i < nsec; i++)
    {
        const size_t o = (size_t) lfanew + 24 + optSize + (size_t) i * 40;
        PeSection s;
        if (!ReadAt(d, n, o + 8, s.vsize) || !ReadAt(d, n, o + 12, s.va) || !ReadAt(d, n, o + 16, s.rawSize) ||
            !ReadAt(d, n, o + 20, s.rawOff))
            return false;
        pe.sections.push_back(s);
    }
    return true;
}

// File offset of [rva, rva + size) when the whole range is bytes of one section that are in the file
inline bool RvaToFile(const PeInfo& pe, size_t fileSize, uint32_t rva, uint64_t size, size_t& off)
{
    for (const PeSection& s : pe.sections)
    {
        if (rva < s.va || rva - s.va >= s.rawSize)
            continue;
        const uint64_t within = rva - s.va;
        if (within + size > s.rawSize || (uint64_t) s.rawOff + within + size > fileSize)
            return false;
        off = (size_t) (s.rawOff + within);
        return true;
    }
    return false;
}

// ---------------------------------------------------------------------------------------------------------------
// Kernel containers (CUDA fat binaries): 0x10 byte header, then entries with a 0x40 / 0x78 byte header and a payload
// ---------------------------------------------------------------------------------------------------------------
struct FatEntry
{
    uint16_t kind = 0; // 1 = PTX text, 2 = ELF (machine code)
    uint32_t arch = 0;
    uint64_t flags = 0;
    const uint8_t* payload = nullptr;
    uint64_t payloadSize = 0;    // the compressed size when the entry is compressed, else the stored size
    uint64_t rawSize = 0;        // size after decompression
    bool compressed = false;     // the header names a compressed size
};

inline bool ParseContainer(const uint8_t* c, size_t n, std::vector<FatEntry>& out, std::string& err)
{
    out.clear();
    uint32_t magic = 0;
    uint64_t body = 0;
    if (!ReadAt(c, n, 0, magic) || magic != 0xBA55ED50u || !ReadAt(c, n, 8, body) || body + 0x10 != n)
    {
        err = "not a kernel container";
        return false;
    }
    size_t q = 0x10;
    while (q < n)
    {
        uint16_t kind = 0;
        uint32_t hs = 0, csz = 0, arch = 0;
        uint64_t psz = 0, fl = 0, dsz = 0;
        if (!ReadAt(c, n, q, kind) || !ReadAt(c, n, q + 4, hs) || !ReadAt(c, n, q + 8, psz) || !ReadAt(c, n, q + 16, csz) ||
            !ReadAt(c, n, q + 0x1c, arch) || !ReadAt(c, n, q + 0x28, fl) || !ReadAt(c, n, q + 0x38, dsz) || hs < 0x40 ||
            hs > n - q || psz > n - q - hs)
        {
            err = "damaged kernel container";
            return false;
        }
        const uint64_t use = csz ? csz : psz;
        if (use > psz)
        {
            err = "damaged kernel container";
            return false;
        }
        FatEntry e;
        e.kind = kind, e.arch = arch, e.flags = fl, e.payload = c + q + hs, e.payloadSize = use, e.rawSize = dsz;
        e.compressed = csz != 0;
        out.push_back(e);
        q += hs + psz;
    }
    return true;
}

// Decompresses (or copies) one entry. `zstd` is the caller's zstd decoder; LZ4 blocks are decoded here.
using ZstdFn = std::function<bool(const uint8_t* src, size_t srcSize, uint8_t* dst, size_t dstSize)>;

inline bool Lz4Block(const uint8_t* src, size_t n, uint8_t* dst, size_t dstSize)
{
    size_t i = 0, o = 0;
    while (i < n)
    {
        const unsigned token = src[i++];
        size_t lit = token >> 4;
        if (lit == 15)
        {
            unsigned b;
            do
            {
                if (i >= n)
                    return false;
                b = src[i++];
                lit += b;
            } while (b == 255);
        }
        if (lit > n - i || lit > dstSize - o)
            return false;
        memcpy(dst + o, src + i, lit);
        i += lit, o += lit;
        if (i >= n)
            break;
        if (n - i < 2)
            return false;
        const size_t offset = src[i] | (size_t) src[i + 1] << 8;
        i += 2;
        size_t len = token & 15;
        if (len == 15)
        {
            unsigned b;
            do
            {
                if (i >= n)
                    return false;
                b = src[i++];
                len += b;
            } while (b == 255);
        }
        len += 4;
        if (offset == 0 || offset > o || len > dstSize - o)
            return false;
        for (size_t k = 0; k < len; k++, o++)
            dst[o] = dst[o - offset];
    }
    return o == dstSize;
}

inline bool Unpack(const FatEntry& e, const ZstdFn& zstd, std::vector<uint8_t>& out, std::string& err)
{
    constexpr uint64_t kMaxRaw = 256ull << 20;
    if (e.rawSize == 0 || e.rawSize > kMaxRaw)
    {
        err = "a kernel entry has an unusable size";
        return false;
    }
    out.assign((size_t) e.rawSize, 0);
    if (e.compressed)
    {
        // a zstd frame starts with its magic number; anything else the fat binary compresses is an LZ4 block
        const bool isZstd = e.payloadSize >= 4 && e.payload[0] == 0x28 && e.payload[1] == 0xB5 && e.payload[2] == 0x2F &&
                            e.payload[3] == 0xFD;
        if (isZstd)
        {
            if (!zstd || !zstd(e.payload, (size_t) e.payloadSize, out.data(), out.size()))
            {
                err = "a kernel entry could not be decompressed (zstd)";
                return false;
            }
        }
        else if (!Lz4Block(e.payload, (size_t) e.payloadSize, out.data(), out.size()))
        {
            err = "a kernel entry could not be decompressed (lz4)";
            return false;
        }
    }
    else
    {
        if (e.payloadSize < e.rawSize)
        {
            err = "a kernel entry is shorter than it says";
            return false;
        }
        memcpy(out.data(), e.payload, out.size());
    }
    return true;
}

// ---------------------------------------------------------------------------------------------------------------
// Machine code (ELF) of one architecture: registers, cap, stack frame and shared memory per kernel
// ---------------------------------------------------------------------------------------------------------------
struct KernelInfo
{
    int regs = 0, cap = 0, stack = 0, smem = 0;
    uint32_t textCrc = 0;
};

// Same reading the register page uses for its own numbers: regs = the count in the global info section (what the
// kernel uses), cap = `.maxnreg` the kernel was built with (255 = none), stack = frame bytes, smem = shared bytes
inline bool ReadCubin(const uint8_t* b, size_t n, std::map<std::string, KernelInfo>& out)
{
    out.clear();
    uint64_t shoff = 0;
    uint16_t shentsize = 0, shnum = 0, shstrndx = 0;
    if (n < 0x40 || memcmp(b, "\x7f" "ELF", 4) != 0 || b[4] != 2 || b[5] != 1 || !ReadAt(b, n, 0x28, shoff) || !ReadAt(b, n, 0x3a, shentsize) ||
        !ReadAt(b, n, 0x3c, shnum) || !ReadAt(b, n, 0x3e, shstrndx) || shentsize < 64 || shnum == 0 || shstrndx >= shnum)
        return false;
    struct Sec
    {
        uint32_t nameOff = 0, type = 0, link = 0, info = 0;
        uint64_t off = 0, size = 0;
        std::string name;
    };
    std::vector<Sec> secs(shnum);
    for (unsigned i = 0; i < shnum; i++)
    {
        const size_t o = (size_t) shoff + (size_t) i * shentsize;
        Sec& s = secs[i];
        if (!ReadAt(b, n, o, s.nameOff) || !ReadAt(b, n, o + 4, s.type) || !ReadAt(b, n, o + 0x18, s.off) ||
            !ReadAt(b, n, o + 0x20, s.size) || !ReadAt(b, n, o + 0x28, s.link) || !ReadAt(b, n, o + 0x2c, s.info))
            return false;
    }
    // The section names come first: only a .nv.shared.* section may be SHT_NOBITS (a size and no bytes in the file),
    // every other section's bytes must be inside the file, so a crafted DLL cannot make us read outside it
    const Sec& names = secs[shstrndx];
    if (names.off > n || names.size > n - names.off)
        return false;
    for (Sec& s : secs)
    {
        if (s.nameOff >= names.size)
            return false;
        const char* p = (const char*) b + names.off + s.nameOff;
        const size_t room = (size_t) (names.size - s.nameOff);
        s.name.assign(p, strnlen(p, room));
    }
    for (const Sec& s : secs)
    {
        const bool noBitsShared = s.type == 8 && s.name.rfind(".nv.shared.", 0) == 0 && s.size <= (1u << 24);
        if (!noBitsShared && (s.off > n || s.size > n - s.off))
            return false;
    }
    for (const Sec& s : secs)
    {
        if (s.name.rfind(".text.", 0) == 0)
        {
            KernelInfo k;
            k.regs = (int) (s.info >> 24);
            k.textCrc = Crc32(b + s.off, (size_t) s.size);
            out[s.name.substr(6)] = k;
        }
    }
    for (const Sec& s : secs)
    {
        if (s.name.rfind(".nv.shared.", 0) == 0)
        {
            if (auto it = out.find(s.name.substr(11)); it != out.end())
                it->second.smem = (int) s.size;
        }
        else if (s.name.rfind(".nv.info.", 0) == 0)
        {
            auto it = out.find(s.name.substr(9));
            if (it == out.end())
                continue;
            size_t q = 0;
            while (q + 4 <= s.size)
            {
                const uint8_t fmt = b[s.off + q], attr = b[s.off + q + 1];
                uint16_t v = 0;
                memcpy(&v, b + s.off + q + 2, 2);
                if (fmt == 4)
                    q += 4 + (size_t) v;
                else
                {
                    if (attr == 0x1b)
                        it->second.cap = v;
                    q += 4;
                }
            }
        }
    }
    const Sec* global = nullptr;
    const Sec* symtab = nullptr;
    for (const Sec& s : secs)
    {
        if (s.name == ".nv.info")
            global = &s;
        else if (s.name == ".symtab")
            symtab = &s;
    }
    if (global && symtab && symtab->link < shnum)
    {
        const Sec& strt = secs[symtab->link];
        size_t q = 0;
        while (q + 4 <= global->size)
        {
            const uint8_t fmt = b[global->off + q], attr = b[global->off + q + 1];
            if (fmt != 4)
            {
                q += 4;
                continue;
            }
            uint16_t sz = 0;
            memcpy(&sz, b + global->off + q + 2, 2);
            if (sz == 8 && (attr == 0x2f || attr == 0x11) && q + 4 + 8 <= global->size)
            {
                uint32_t idx = 0, v = 0;
                memcpy(&idx, b + global->off + q + 4, 4);
                memcpy(&v, b + global->off + q + 8, 4);
                const uint64_t so = symtab->off + (uint64_t) idx * 24;
                uint32_t nm = 0;
                if (so + 24 <= n && symtab->size >= (uint64_t) idx * 24 + 24 && ReadAt(b, n, (size_t) so, nm) &&
                    nm < strt.size)
                {
                    const char* p = (const char*) b + strt.off + nm;
                    const std::string name(p, strnlen(p, (size_t) (strt.size - nm)));
                    if (auto it = out.find(name); it != out.end())
                        (attr == 0x2f ? it->second.regs : it->second.stack) = (int) v;
                }
            }
            q += 4 + (size_t) sz;
        }
    }
    return true;
}

inline int LaunchThreads(const std::string& name)
{
    for (const LaunchSize& l : kLaunchSizes)
        if (name == l.name)
            return l.threads;
    return 0;
}

// ---------------------------------------------------------------------------------------------------------------
// The pack
// ---------------------------------------------------------------------------------------------------------------
constexpr int kArchs[] = { 75, 86, 89, 120 };

struct OutFile
{
    std::string path; // relative to the nr_kernels folder, forward slashes
    std::string data;
};

inline std::string PtxFileName(int module, int arch)
{
    return "Base_m" + std::to_string(module) + "_sm" + std::to_string(arch) + ".ptx";
}

// The shapes of the Parts table, in the order the forwarder lists them
inline constexpr const char* kParts[] = { "first_last", "swin_32", "swin_64", "swin_128", "swin_256", "split_512", "vit" };

struct PtxLine
{
    int module, arch;
    std::string file;
    uint64_t size;
    uint32_t crc;
};

inline std::string SetText(const KnownImage& image, const uint32_t (&containerCrc)[kModules], std::vector<PtxLine> ptx)
{
    std::sort(ptx.begin(), ptx.end(),
              [](const PtxLine& a, const PtxLine& b) { return a.module != b.module ? a.module < b.module : a.arch < b.arch; });
    std::string t = "format=1\nname=Base\nhost_kernels=1\n";
    t += "base_size_of_image=" + std::to_string(image.sizeOfImage) + "\n";
    t += "base_time_date_stamp=" + std::to_string(image.stamp) + "\n";
    t += "base_checksum=" + std::to_string(image.checksum) + "\n";
    for (int k = 0; k < kModules; k++)
        t += "container." + std::to_string(k) + "=" + Hex8(containerCrc[k]) + "\n";
    t += "ptx_dir=..\\ptx\n";
    for (const PtxLine& l : ptx)
    {
        // RTX 20 / 30 sources use the key older code ignores (it would retarget an sm_86 file to RTX 50)
        const char* key = (l.arch == 75 || l.arch == 86) ? "ptxn" : "ptx";
        char buf[64];
        snprintf(buf, sizeof buf, "|%llu|%08X\n", (unsigned long long) l.size, l.crc);
        t += std::string(key) + "." + std::to_string(l.module) + "." + std::to_string(l.arch) + "=" + l.file + buf;
    }
    for (const char* p : kParts)
        t += std::string("format.") + p + "=FP8\n";
    return t;
}

// One kernel per line: module|arch|name|cap|registers|stack|shared|launch threads
inline std::string ReportLine(int module, int arch, const std::string& name, const KernelInfo& k)
{
    char buf[512];
    snprintf(buf, sizeof buf, "%d|%d|%s|%d|%d|%d|%d|%d\n", module, arch, name.c_str(), k.cap, k.regs, k.stack, k.smem,
             LaunchThreads(name));
    return buf;
}

// Lowers the sm_120 PTX of one module to the other architectures: arch -> PTX text. Supplied by the tool (it uses
// openNR's lowering); the host test passes its own.
using LowerFn = std::function<bool(const std::string& ptx120, std::map<int, std::string>& out, std::string& err)>;

inline bool UnpackTo(const uint8_t* d, size_t n, const PeInfo& pe, Site site, std::vector<FatEntry>& entries,
                     std::string& err, uint32_t* crc = nullptr)
{
    size_t off = 0;
    if (!RvaToFile(pe, n, site.rva, site.size, off))
    {
        err = "a kernel container is not inside the DLL file";
        return false;
    }
    if (crc)
        *crc = Crc32(d + off, site.size);
    return ParseContainer(d + off, site.size, entries, err);
}

struct PackResult
{
    std::vector<OutFile> files;
    std::vector<std::string> notes;      // one line each, for the player
    std::set<std::string> kernelNames;   // every kernel the DLL's machine code names (for TableCoverage)
};

// The launch-size table against the kernels a DLL really has: names with no recorded launch (report.txt shows 0 threads
// for them), and table names no kernel uses (a table that has gone stale)
inline void TableCoverage(const std::set<std::string>& used, std::vector<std::string>& unlisted,
                          std::vector<std::string>& unused)
{
    unlisted.clear();
    unused.clear();
    for (const std::string& n : used)
        if (LaunchThreads(n) == 0)
            unlisted.push_back(n);
    for (const LaunchSize& l : kLaunchSizes)
        if (!used.count(l.name))
            unused.push_back(l.name);
}

// Everything the tool writes except the compiler. The module 0 / sm_120 code stays out on purpose: First + last and
// Swin 32 are locked on RTX 50 (an unresolved grey-colour fault in 2026-09, see the plan 2026-12-08 notes).
inline bool BuildPack(const uint8_t* dll, size_t n, const KnownImage& image, const ZstdFn& zstd, const LowerFn& lower,
                      PackResult& out, std::string& err)
{
    PeInfo pe;
    if (!ParsePe(dll, n, pe) || pe.sizeOfImage != image.sizeOfImage || pe.stamp != image.stamp ||
        pe.checksum != image.checksum)
    {
        err = "this file's PE header is not the one its checksum says";
        return false;
    }
    std::string report;
    std::vector<PtxLine> ptxLines;
    uint32_t containerCrc[kModules] = {};
    for (int k = 0; k < kModules; k++)
    {
        // the player's own PTX, as it sits in the DLL
        std::vector<FatEntry> entries;
        if (!UnpackTo(dll, n, pe, image.ptxSites[k], entries, err))
            return false;
        std::string ptx120;
        int ptxCount = 0;
        for (const FatEntry& e : entries)
        {
            if (e.kind != 1 || e.arch != 120)
                continue;
            std::vector<uint8_t> raw;
            if (!Unpack(e, zstd, raw, err))
                return false;
            while (!raw.empty() && raw.back() == 0)
                raw.pop_back();
            ptx120.assign((const char*) raw.data(), raw.size());
            ptxCount++;
        }
        if (ptxCount != 1 || ptx120.empty())
        {
            err = "module " + std::to_string(k) + " holds no single sm_120 PTX";
            return false;
        }

        std::map<int, std::string> ptxOf;
        if (image.lowered)
        {
            if (!lower(ptx120, ptxOf, err))
                return false;
        }
        ptxOf[120] = ptx120;

        // the DLL's own machine code: what the kernels use now (the numbers the register page starts from)
        std::vector<FatEntry> host;
        if (!UnpackTo(dll, n, pe, image.hostSites[k], host, err, &containerCrc[k]))
            return false;
        for (const FatEntry& e : host)
        {
            if (e.kind != 2 || std::find(std::begin(kArchs), std::end(kArchs), (int) e.arch) == std::end(kArchs))
                continue;
            std::vector<uint8_t> raw;
            std::map<std::string, KernelInfo> kernels;
            if (!Unpack(e, zstd, raw, err))
                return false;
            if (!ReadCubin(raw.data(), raw.size(), kernels))
            {
                err = "module " + std::to_string(k) + ": machine code could not be read";
                return false;
            }
            for (const auto& [name, info] : kernels)
            {
                report += ReportLine(k, (int) e.arch, name, info);
                out.kernelNames.insert(name);
            }
        }

        for (const auto& [arch, text] : ptxOf)
        {
            if (arch == 120 && k == 0)
            {
                out.notes.push_back("module 0 / sm_120 stays locked (First + last, Swin 32)");
                continue;
            }
            PtxLine l { k, arch, PtxFileName(k, arch), text.size(), Crc32((const uint8_t*) text.data(), text.size()) };
            ptxLines.push_back(l);
            out.files.push_back({ "ptx/" + l.file, text });
        }
    }
    // set.txt last: the kit moves the files in this order, so a pack with its manifest is a complete pack
    out.files.push_back({ "Base/report.txt", report });
    out.files.push_back({ "Base/set.txt", SetText(image, containerCrc, ptxLines) });
    return true;
}

// ---------------------------------------------------------------------------------------------------------------
// Where files may go
// ---------------------------------------------------------------------------------------------------------------
// A relative path the tool itself made: letters, digits, '_', '.', '-' in plain names, '/' between them, nothing else
inline bool SafeRelative(std::string_view p)
{
    if (p.empty() || p.front() == '/' || p.back() == '/')
        return false;
    size_t start = 0;
    while (start <= p.size())
    {
        size_t end = p.find('/', start);
        if (end == std::string_view::npos)
            end = p.size();
        const std::string_view part = p.substr(start, end - start);
        if (part.empty() || part == "." || part == "..")
            return false;
        for (char c : part)
            if (!(isalnum((unsigned char) c) || c == '_' || c == '.' || c == '-'))
                return false;
        start = end + 1;
    }
    return true;
}

// ptxas the PyPI wheel provides (nvidia-cuda-nvcc 13.4.92, win_amd64); pinned so nothing else can take its place
inline constexpr const char* kWheelSha256 = "4e0f5af276baf0abb9f8305e3d4cf2c70eb0202f80b33be5e8fcefedf7226234";
inline constexpr const char* kPtxasSha256 = "ba758767da154a6be6fe798cd906dbc4b69e79aa9138237a9e79fec782461ef7";
inline constexpr const char* kWheelName = "nvidia_cuda_nvcc-13.4.92-py3-none-win_amd64.whl";
inline constexpr const char* kPtxasInWheel = "nvidia/cu13/bin/ptxas.exe";

} // namespace nrkit
