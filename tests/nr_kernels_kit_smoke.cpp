// x64 MSVC: cl /std:c++20 /EHsc /W4 /O2 /I. /IOptiScaler tests/nr_kernels_kit_smoke.cpp
// The Kernels kit (tools/nr_kernels_kit): which DLL it takes, how it reads the kernel containers (raw, zstd and lz4
// entries), the machine-code numbers of the report, the files it writes (set.txt, report.txt, ptx), the zip reader that
// takes the compiler out of the PyPI wheel, the PyPI answer and the address it is allowed to fetch from, where it may
// write, and that no NVIDIA bytes (PTX text, containers, ELF) are in its sources. The DLLs, containers and cubins are
// made in the test; nothing here needs a GPU, a compiler or a network.
#include "../OptiScaler/dlssnr/forwarder/kernel_regs.h"
#include "../tools/nr_kernels_kit/kit_core.h"
#include "../tools/nr_kernels_kit/kit_pypi.h"
#include "../tools/nr_kernels_kit/kit_zip.h"

#include <cstdio>
#include <filesystem>
#include <fstream>

using namespace nrkit;

static int failures = 0;
#define CHECK(c)                                                                                                       \
    do                                                                                                                 \
    {                                                                                                                  \
        if (!(c))                                                                                                      \
        {                                                                                                              \
            printf("FAIL line %d: %s\n", __LINE__, #c);                                                                \
            ++failures;                                                                                                \
        }                                                                                                              \
    } while (0)

static const unsigned char kDeflateDynamic[] = {
    0x6d, 0x93, 0x4b, 0x0e, 0xc2, 0x30, 0x0c, 0x44, 0xf7, 0x3e, 0x45, 0xae, 0x16, 0x68, 0x04, 0x52, 
    0x3f, 0x54, 0xa8, 0x2c, 0xb8, 0x3d, 0xd4, 0xe3, 0xb6, 0xcf, 0x94, 0x4d, 0x0a, 0xf1, 0x67, 0x26, 
    0xe3, 0x71, 0xdf, 0x9e, 0x53, 0x1b, 0xac, 0xf7, 0x4f, 0x19, 0x1f, 0xdd, 0x6b, 0x68, 0x76, 0xab, 
    0xe3, 0x58, 0x6d, 0xae, 0xd7, 0xde, 0xe2, 0x46, 0x9f, 0xe2, 0x81, 0x38, 0xe3, 0x4a, 0x95, 0xd6, 
    0xb5, 0x61, 0xa9, 0xa5, 0x4d, 0xcb, 0xf3, 0xad, 0x42, 0x5d, 0xd4, 0x61, 0xbe, 0xd7, 0x72, 0x69, 
    0xdf, 0x9f, 0x91, 0x18, 0x0d, 0x15, 0xf0, 0xcc, 0x35, 0xaa, 0x1a, 0xbf, 0xdc, 0x32, 0x7a, 0x32, 
    0xb3, 0x5c, 0x2d, 0x82, 0x0e, 0x61, 0x8e, 0x19, 0x40, 0x02, 0x55, 0x54, 0x2c, 0xd7, 0xbe, 0x82, 
    0x51, 0x1e, 0x70, 0x9c, 0x95, 0x1f, 0xa2, 0xed, 0x3c, 0x14, 0x02, 0xf9, 0xac, 0xc0, 0xc6, 0xc3, 
    0x73, 0xf7, 0x06, 0x06, 0x00, 0x9d, 0xa2, 0x00, 0xc8, 0x10, 0xd8, 0xb3, 0xb3, 0xa6, 0xc2, 0x8a, 
    0xb8, 0x20, 0x55, 0x4d, 0xd5, 0x22, 0xcc, 0xf7, 0x11, 0xce, 0x5f, 0xc9, 0x60, 0x1a, 0x4e, 0xc9, 
    0xd3, 0x3d, 0x9e, 0x5c, 0x7e, 0xa4, 0xe7, 0xfc, 0x32, 0x70, 0x7c, 0x1c, 0x87, 0xf0, 0x59, 0x15, 
    0x4c, 0x5b, 0xea, 0x53, 0x2d, 0xf5, 0xd6, 0xc9, 0x69, 0xd1, 0x39, 0x01, 0x83, 0x01, 0xfe, 0x13, 
    0x2b, 0xc6, 0x43, 0x7f, 0x72, 0xe4, 0x3a, 0xa9, 0xa4, 0x9a, 0xab, 0x96, 0x54, 0x93, 0x86, 0xe0, 
    0x91, 0xa4, 0x54, 0x66, 0xf2, 0x02, 0x4c, 0x42, 0x23, 0xa7, 0x37, 0x83, 0x8b, 0xa5, 0xe1, 0x62, 
    0x3b, 0x22, 0x15, 0xaa, 0x9e, 0x6d, 0xb0, 0x49, 0xcc, 0x97, 0xa7, 0x1d, 0xc2, 0x68, 0x38, 0x45, 
    0x52, 0x0a, 0xf1, 0x0e, 0xdb, 0xc3, 0xba, 0x78, 0xb0, 0x11, 0x2a, 0x6f, 0xf9, 0x61, 0x70, 0x98, 
    0x73, 0x63, 0x8b, 0x0d, 0xb4, 0x7d, 0xa3, 0xb3, 0x73, 0xb9, 0xab, 0x0a, 0x47, 0x63, 0xef, 0x73, 
    0x32, 0x4b, 0x12, 0xd1, 0xf8, 0xe7, 0x03
};
static const unsigned char kDeflateFixed[] = {
    0xcb, 0x4e, 0x2d, 0xca, 0x4b, 0xcd, 0xe1, 0xca, 0x06, 0x53, 0x0a, 0xb9, 0xf9, 0x29, 0xa5, 0x39, 
    0xa9, 0x5c, 0xe9, 0x89, 0xb9, 0xb9, 0x89, 0x5c, 0x05, 0x89, 0xc9, 0xd9, 0x5c, 0x50, 0x11, 0x08, 
    0xa5, 0x00, 0x96, 0x80, 0x92, 0x50, 0x21, 0x88, 0x4e, 0xae, 0x94, 0xd4, 0x9c, 0x92, 0x44, 0x85, 
    0xd4, 0xbc, 0x92, 0xa2, 0x4a, 0x88, 0x46, 0x88, 0x40, 0x62, 0x4e, 0x41, 0x46, 0xa2, 0x42, 0x52, 
    0x2a, 0x90, 0x09, 0x55, 0x08, 0x35, 0x10, 0x22, 0x01, 0x56, 0x09, 0x92, 0x85, 0xe8, 0x01, 0x0b, 
    0xc2, 0x54, 0x64, 0x23, 0xbb, 0x8c, 0x0b, 0x55, 0x37, 0xc4, 0x81, 0x60, 0x2b, 0xb8, 0xc0, 0x76, 
    0x42, 0x2d, 0x82, 0x58, 0x0a, 0x91, 0x85, 0xb8, 0x12, 0x64, 0x2e, 0xc4, 0x1a, 0x88, 0x3a, 0x24, 
    0x7b, 0xc0, 0xae, 0x02, 0x13, 0x10, 0x67, 0x83, 0xdd, 0x01, 0x91, 0x42, 0x72, 0x3c, 0x6a, 0x08, 
    0xc0, 0xdc, 0x01, 0x56, 0x0b, 0x37, 0x80, 0x0b, 0xc9, 0x02, 0x08, 0x09, 0x71, 0x02, 0x92, 0x95, 
    0xd0, 0x00, 0x06, 0xab, 0x46, 0x0d, 0x53, 0x88, 0x5d, 0x50, 0x79, 0x88, 0x95, 0x10, 0xdd, 0xc8, 
    0xa1, 0x06, 0x95, 0x46, 0xf6, 0x1f, 0xb2, 0x75, 0x60, 0x5f, 0x22, 0x4b, 0xa2, 0x44, 0x8e, 0x02, 
    0x6a, 0xec, 0x22, 0xbc, 0xac, 0x80, 0x16, 0xf4, 0xc8, 0xf1, 0x87, 0x6a, 0x31, 0x94, 0x02, 0xdb, 
    0x83, 0x6c, 0x3d, 0x6a, 0xa8, 0x20, 0xc5, 0x36, 0x24, 0xf4, 0x91, 0x43, 0x0b, 0x62, 0x36, 0x84, 
    0x44, 0x8e, 0x2d, 0xe4, 0x94, 0x03, 0xb5, 0x06, 0x29, 0x02, 0xb1, 0x05, 0x16, 0x34, 0x7a, 0x90, 
    0xd3, 0x27, 0x72, 0x94, 0x43, 0x48, 0xe4, 0x90, 0x84, 0x18, 0x0e, 0xd1, 0x8b, 0xec, 0x54, 0x94, 
    0x30, 0x44, 0x72, 0x07, 0x4a, 0x50, 0x42, 0x54, 0xa2, 0xa4, 0x05, 0xa4, 0x44, 0x82, 0x9c, 0x90, 
    0x51, 0xfc, 0x8c, 0xe4, 0x16, 0x2e, 0x94, 0xc8, 0x45, 0xca, 0x1d, 0x50, 0xa5, 0x48, 0xa1, 0x8a, 
    0x99, 0x0c, 0x60, 0x41, 0x8c, 0xec, 0x73, 0x94, 0x3c, 0x84, 0x14, 0x35, 0xc8, 0xb1, 0x88, 0xec, 
    0x24, 0x68, 0xe0, 0x21, 0x92, 0x3d, 0x52, 0xd2, 0x45, 0xf2, 0x30, 0x17, 0xb2, 0x55, 0xa8, 0xb9, 
    0x1c, 0x91, 0xc0, 0x91, 0x12, 0x27, 0xcc, 0xb5, 0x48, 0x39, 0x90, 0x0b, 0x9e, 0xa3, 0x51, 0x53, 
    0x2e, 0x72, 0x5e, 0x85, 0x48, 0x43, 0x0d, 0x06, 0x9b, 0x83, 0x91, 0x58, 0x50, 0x02, 0x91, 0x0b, 
    0x99, 0x03, 0x00
};

static std::string GenText(size_t n)
{
    static const char* words[] = { "alpha", "beta", "gamma", "delta", "kernel", "module", "entry", "pack" };
    uint32_t s = 12345;
    std::string out;
    while (out.size() < n)
    {
        s = (s * 1103515245u + 12345u) & 0x7fffffffu;
        out += words[(s >> 16) % 8];
        out += ((s >> 8) & 1) ? " " : "\n";
    }
    out.resize(n);
    return out;
}

template <class T> static void Put(std::vector<uint8_t>& v, size_t at, T x)
{
    if (v.size() < at + sizeof(T))
        v.resize(at + sizeof(T), 0);
    memcpy(v.data() + at, &x, sizeof(T));
}

// A CUDA-style ELF: .shstrtab, .strtab, .symtab, .nv.info and per kernel .text / .nv.shared / .nv.info.<name>
struct K
{
    std::string name;
    int regs, cap, stack, smem;
};

static std::vector<uint8_t> MakeCubin(const std::vector<K>& ks)
{
    std::string shstr(1, '\0'), strtab(1, '\0');
    struct S
    {
        uint32_t nameOff, type;
        uint64_t off, size;
        uint32_t link, info;
    };
    std::vector<S> secs(1);
    std::vector<uint8_t> blob(0x40, 0);
    auto addName = [&](const std::string& n)
    {
        const uint32_t at = (uint32_t) shstr.size();
        shstr += n;
        shstr.push_back('\0');
        return at;
    };
    auto addBytes = [&](const std::vector<uint8_t>& d)
    {
        while (blob.size() % 8)
            blob.push_back(0);
        const uint64_t at = blob.size();
        blob.insert(blob.end(), d.begin(), d.end());
        return at;
    };
    std::vector<uint8_t> sym(24, 0), nvinfo;
    for (const K& k : ks)
    {
        const uint32_t so = (uint32_t) strtab.size();
        strtab += k.name;
        strtab.push_back('\0');
        uint8_t e[24] = {};
        memcpy(e, &so, 4);
        sym.insert(sym.end(), e, e + 24);
    }
    auto attr = [&](uint8_t a, uint32_t idx, uint32_t v)
    {
        const uint8_t h[4] = { 4, a, 8, 0 };
        nvinfo.insert(nvinfo.end(), h, h + 4);
        nvinfo.insert(nvinfo.end(), (uint8_t*) &idx, (uint8_t*) &idx + 4);
        nvinfo.insert(nvinfo.end(), (uint8_t*) &v, (uint8_t*) &v + 4);
    };
    for (size_t i = 0; i < ks.size(); i++)
    {
        attr(0x2f, (uint32_t) i + 1, (uint32_t) ks[i].regs);
        attr(0x11, (uint32_t) i + 1, (uint32_t) ks[i].stack);
    }
    const uint32_t nShstr = addName(".shstrtab"), nStr = addName(".strtab"), nSym = addName(".symtab"),
                   nInfo = addName(".nv.info");
    std::vector<uint32_t> nText, nShared, nInfoOf;
    for (const K& k : ks)
    {
        nInfoOf.push_back(addName(".nv.info." + k.name));
        nText.push_back(addName(".text." + k.name));
        nShared.push_back(addName(".nv.shared." + k.name));
    }
    const std::vector<uint8_t> strBytes(strtab.begin(), strtab.end()), shBytes(shstr.begin(), shstr.end());
    secs.push_back({ nShstr, 3, addBytes(shBytes), shBytes.size(), 0, 0 });
    secs.push_back({ nStr, 3, addBytes(strBytes), strBytes.size(), 0, 0 });
    secs.push_back({ nSym, 2, addBytes(sym), sym.size(), 2, 0 });
    secs.push_back({ nInfo, 0x70000000, addBytes(nvinfo), nvinfo.size(), 3, 0 });
    for (size_t i = 0; i < ks.size(); i++)
    {
        secs.push_back({ nText[i], 1, addBytes(std::vector<uint8_t>(16, (uint8_t) (0x11 + i))), 16, 3, 0 });
        secs.push_back({ nShared[i], 8, 0, (uint64_t) ks[i].smem, 0, 0 });
        if (ks[i].cap)
        {
            // an entry the reader must step over (format 4, 8 payload bytes), then EIATTR_MAXREG_COUNT
            const uint8_t rec[12] = { 4, 5, 8, 0, 1, 2, 3, 4, 5, 6, 7, 8 };
            std::vector<uint8_t> v(rec, rec + 12);
            v.insert(v.end(), { 3, 0x1b, (uint8_t) (ks[i].cap & 255), (uint8_t) (ks[i].cap >> 8) });
            secs.push_back({ nInfoOf[i], 0x70000000, addBytes(v), v.size(), 3, 0 });
        }
    }
    while (blob.size() % 8)
        blob.push_back(0);
    const uint64_t shoff = blob.size();
    for (const S& s : secs)
    {
        uint8_t h[64] = {};
        memcpy(h, &s.nameOff, 4);
        memcpy(h + 4, &s.type, 4);
        memcpy(h + 0x18, &s.off, 8);
        memcpy(h + 0x20, &s.size, 8);
        memcpy(h + 0x28, &s.link, 4);
        memcpy(h + 0x2c, &s.info, 4);
        blob.insert(blob.end(), h, h + 64);
    }
    memcpy(blob.data(), "\x7f" "ELF", 4);
    blob[4] = 2; // 64-bit
    blob[5] = 1; // little endian
    Put<uint64_t>(blob, 0x28, shoff);
    Put<uint16_t>(blob, 0x3a, 64);
    Put<uint16_t>(blob, 0x3c, (uint16_t) secs.size());
    Put<uint16_t>(blob, 0x3e, 1);
    return blob;
}

struct Ent
{
    int kind, arch;
    uint64_t flags;
    std::vector<uint8_t> payload; // as stored
    uint64_t rawSize;
    uint32_t csz;
};

// Stand-in for zstd in the test: the zstd frame magic, then the raw bytes xor 0x5A
static bool FakeZstd(const uint8_t* src, size_t n, uint8_t* dst, size_t dstSize)
{
    if (n < 4 || n - 4 != dstSize || src[0] != 0x28 || src[1] != 0xB5 || src[2] != 0x2F || src[3] != 0xFD)
        return false;
    for (size_t i = 0; i < dstSize; i++)
        dst[i] = src[i + 4] ^ 0x5A;
    return true;
}

static Ent Raw(int kind, int arch, const std::vector<uint8_t>& b)
{
    return { kind, arch, 0x41, b, b.size(), 0 };
}
static Ent Packed(int kind, int arch, const std::vector<uint8_t>& b)
{
    std::vector<uint8_t> p = { 0x28, 0xB5, 0x2F, 0xFD };
    for (uint8_t c : b)
        p.push_back(c ^ 0x5A);
    return { kind, arch, 0x8041, p, b.size(), (uint32_t) p.size() };
}

static std::vector<uint8_t> MakeContainer(const std::vector<Ent>& ents)
{
    std::vector<uint8_t> body;
    for (const Ent& e : ents)
    {
        const uint32_t hs = 0x40;
        const uint64_t psz = (e.payload.size() + 7) / 8 * 8;
        std::vector<uint8_t> h(hs, 0);
        Put<uint16_t>(h, 0, (uint16_t) e.kind);
        Put<uint32_t>(h, 4, hs);
        Put<uint64_t>(h, 8, psz);
        Put<uint32_t>(h, 16, e.csz);
        Put<uint32_t>(h, 0x1c, (uint32_t) e.arch);
        Put<uint64_t>(h, 0x28, e.flags);
        Put<uint64_t>(h, 0x38, e.rawSize);
        body.insert(body.end(), h.begin(), h.end());
        body.insert(body.end(), e.payload.begin(), e.payload.end());
        body.insert(body.end(), (size_t) (psz - e.payload.size()), 0);
    }
    std::vector<uint8_t> c = { 0x50, 0xed, 0x55, 0xba, 1, 0, 0x10, 0 };
    Put<uint64_t>(c, 8, (uint64_t) body.size());
    c.insert(c.end(), body.begin(), body.end());
    return c;
}

static std::vector<uint8_t> Bytes(const std::string& s)
{
    return std::vector<uint8_t>(s.begin(), s.end());
}

// A PE with one section (.rsrc, RVA 0x1000) holding `blob`
static std::vector<uint8_t> MakePe(const std::vector<uint8_t>& blob, uint32_t sizeOfImage, uint32_t stamp, uint32_t checksum)
{
    std::vector<uint8_t> f(0x400, 0);
    f[0] = 'M', f[1] = 'Z';
    Put<uint32_t>(f, 0x3c, 0x80);
    Put<uint32_t>(f, 0x80, 0x4550);
    Put<uint16_t>(f, 0x80 + 6, 1);
    Put<uint32_t>(f, 0x80 + 8, stamp);
    Put<uint16_t>(f, 0x80 + 20, 0xF0);
    Put<uint16_t>(f, 0x80 + 24, 0x20B);
    Put<uint32_t>(f, 0x80 + 24 + 56, sizeOfImage);
    Put<uint32_t>(f, 0x80 + 24 + 64, checksum);
    const size_t sh = 0x80 + 24 + 0xF0;
    memcpy(&f[sh], ".rsrc", 5);
    Put<uint32_t>(f, sh + 8, (uint32_t) blob.size());
    Put<uint32_t>(f, sh + 12, 0x1000);
    Put<uint32_t>(f, sh + 16, (uint32_t) blob.size());
    Put<uint32_t>(f, sh + 20, 0x400);
    f.insert(f.end(), blob.begin(), blob.end());
    return f;
}

int main()
{
    // ---- checksums
    CHECK(Crc32((const uint8_t*) "123456789", 9) == 0xCBF43926u);
    CHECK(Crc32((const uint8_t*) "", 0) == 0);
    CHECK(Hex8(0xABC) == "00000ABC");
    CHECK(Sha256Hex((const uint8_t*) "abc", 3) == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    CHECK(Sha256Hex((const uint8_t*) "", 0) == "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
    {
        // 56 bytes: the padding spills into a second block
        const std::string m = "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq";
        CHECK(Sha256Hex((const uint8_t*) m.data(), m.size()) ==
              "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");
    }

    // ---- which DLLs the kit knows
    {
        const KnownImage* stock = FindImageByCrc(0x820FF100u);
        const KnownImage* compat = FindImageByCrc(0x7708C8DFu);
        CHECK(stock && compat && stock != compat);
        CHECK(!FindImageByCrc(0x12345678u)); // an unknown DLL is not a host
        CHECK(!FindImageByCrc(0));
        CHECK(!stock->lowered && compat->lowered);
        // the kit's table and the forwarder's host table describe the same DLLs: the same containers, and "lowered" (the DLL
        // holds code for more architectures) is exactly "the shipped sets were made for it"
        for (const KnownImage& k : kImages)
        {
            const ksetregs::HostImage* h = ksetregs::FindHostImage(k.sizeOfImage, k.stamp, k.checksum);
            CHECK(h && h->shippedSets == k.lowered);
        }
        CHECK(std::size(kImages) == std::size(ksetregs::kHostImages));
        CHECK(stock->fileSize == 266424944ull && compat->fileSize == 276162560ull);
        // the signed build's containers are where its own code points: PTX and machine code are in the same ones
        for (int k = 0; k < kModules; k++)
        {
            CHECK(stock->ptxSites[k].rva == stock->hostSites[k].rva && stock->ptxSites[k].size == stock->hostSites[k].size);
            CHECK(compat->ptxSites[k].rva == stock->ptxSites[k].rva); // compat keeps the signed build's containers too
            CHECK(compat->hostSites[k].rva != compat->ptxSites[k].rva);
        }
        // the kit and the forwarder agree on both images
        for (const KnownImage& i : kImages)
        {
            const ksetregs::HostImage* h = ksetregs::FindHostImage(i.sizeOfImage, i.stamp, i.checksum);
            CHECK(h != nullptr);
            if (!h)
                continue;
            for (int k = 0; k < kModules; k++)
                CHECK(h->sites[k].target == i.hostSites[k].rva && h->sites[k].size == i.hostSites[k].size);
        }
    }

    // ---- PE and containers
    const std::string ptxText = ".version 9.0\n.target sm_120\n.entry kernelA()\n{\n}\n";
    {
        const std::vector<uint8_t> b = MakeCubin({ { "kA", 40, 168, 24, 0 } });
        const std::vector<uint8_t> pe = MakePe(b, 0x5000, 7, 9);
        PeInfo info;
        CHECK(ParsePe(pe.data(), pe.size(), info));
        CHECK(info.sizeOfImage == 0x5000 && info.stamp == 7 && info.checksum == 9 && info.sections.size() == 1);
        size_t off = 0;
        CHECK(RvaToFile(info, pe.size(), 0x1000, b.size(), off) && off == 0x400);
        CHECK(RvaToFile(info, pe.size(), 0x1008, b.size() - 8, off) && off == 0x408);
        CHECK(!RvaToFile(info, pe.size(), 0x1008, b.size(), off));   // runs past the section
        CHECK(!RvaToFile(info, pe.size(), 0x2000, 4, off));          // not in any section
        CHECK(!RvaToFile(info, pe.size() - 4, 0x1000, b.size(), off)); // the file is cut short
        std::vector<uint8_t> bad = pe;
        bad[0] = 'X';
        CHECK(!ParsePe(bad.data(), bad.size(), info));
        CHECK(!ParsePe(pe.data(), 0x60, info));
    }
    {
        // raw, zstd (stub) and lz4 entries
        const std::vector<uint8_t> a = Bytes("plain entry"), z = Bytes("packed with zstd stand-in");
        // "abcabcabcd" = literals "abc", a match of 6 at offset 3, one more literal
        const std::vector<uint8_t> lz = { 0x32, 'a', 'b', 'c', 0x03, 0x00, 0x10, 'd' };
        const Ent lz4 { 2, 86, 0x2041, lz, 10, (uint32_t) lz.size() };
        const std::vector<uint8_t> c = MakeContainer({ Raw(1, 120, a), Packed(2, 75, z), lz4 });
        std::vector<FatEntry> es;
        std::string err;
        CHECK(ParseContainer(c.data(), c.size(), es, err) && es.size() == 3);
        CHECK(es[0].kind == 1 && es[0].arch == 120 && es[1].kind == 2 && es[1].arch == 75 && es[2].arch == 86);
        std::vector<uint8_t> out;
        CHECK(Unpack(es[0], FakeZstd, out, err) && out == a);
        CHECK(Unpack(es[1], FakeZstd, out, err) && out == z);
        CHECK(!Unpack(es[1], nullptr, out, err)); // no zstd decoder: refused, not copied
        CHECK(es[0].compressed == false && es[1].compressed && es[2].compressed);
        CHECK(Unpack(es[2], FakeZstd, out, err) && std::string(out.begin(), out.end()) == "abcabcabcd");
        // damaged containers
        std::vector<uint8_t> cut(c.begin(), c.end() - 40);
        CHECK(!ParseContainer(cut.data(), cut.size(), es, err));
        std::vector<uint8_t> magic = c;
        magic[0] = 0;
        CHECK(!ParseContainer(magic.data(), magic.size(), es, err));
        std::vector<uint8_t> big = c;
        Put<uint64_t>(big, 0x10 + 8, uint64_t(1) << 40); // an entry that claims more than the container holds
        CHECK(!ParseContainer(big.data(), big.size(), es, err));
    }
    {
        // LZ4: literals only, a match, an overlapping match, and malformed streams
        std::vector<uint8_t> out(10);
        const uint8_t lit[] = { 0x50, 'h', 'e', 'l', 'l', 'o' };
        std::vector<uint8_t> o5(5);
        CHECK(Lz4Block(lit, sizeof lit, o5.data(), 5) && memcmp(o5.data(), "hello", 5) == 0);
        const uint8_t overlap[] = { 0x12, 'x', 0x01, 0x00, 0x10, 'y' }; // x, then 6 copies of x at offset 1, then y
        CHECK(Lz4Block(overlap, sizeof overlap, out.data(), 8) && memcmp(out.data(), "xxxxxxxy", 8) == 0);
        const uint8_t zeroOff[] = { 0x12, 'x', 0x00, 0x00, 0x10, 'y' };
        CHECK(!Lz4Block(zeroOff, sizeof zeroOff, out.data(), 8));
        const uint8_t farOff[] = { 0x12, 'x', 0x05, 0x00, 0x10, 'y' };
        CHECK(!Lz4Block(farOff, sizeof farOff, out.data(), 8));
        CHECK(!Lz4Block(lit, sizeof lit, o5.data(), 4));     // the output is too small
        const uint8_t shortLit[] = { 0x50, 'h', 'e' };
        CHECK(!Lz4Block(shortLit, sizeof shortLit, o5.data(), 5));
    }

    // ---- machine code numbers
    {
        const std::vector<K> ks = { { "cc_a_fp8", 48, 168, 24, 128 }, { "cc_b", 255, 0, 0, 0 }, { "cc_c_fp8", 96, 255, 8, 16 } };
        const std::vector<uint8_t> b = MakeCubin(ks);
        std::map<std::string, KernelInfo> out;
        CHECK(ReadCubin(b.data(), b.size(), out) && out.size() == 3);
        CHECK(out["cc_a_fp8"].regs == 48 && out["cc_a_fp8"].cap == 168 && out["cc_a_fp8"].stack == 24 &&
              out["cc_a_fp8"].smem == 128);
        CHECK(out["cc_b"].regs == 255 && out["cc_b"].cap == 0 && out["cc_b"].smem == 0);
        CHECK(out["cc_c_fp8"].cap == 255 && out["cc_c_fp8"].stack == 8);
        CHECK(out["cc_a_fp8"].textCrc != out["cc_b"].textCrc); // each kernel has its own code
        // the register page's own reader reads the same numbers
        std::vector<ksetregs::KernelInfo> theirs;
        std::string why;
        CHECK(ksetregs::ReadCubin(b.data(), b.size(), theirs, why) && theirs.size() == 3);
        for (const auto& t : theirs)
        {
            const KernelInfo& m = out[t.entry];
            CHECK(t.regs == m.regs && t.stack == m.stack && t.smem == m.smem);
        }
        // report line: module|arch|name|cap|registers|stack|shared|threads
        CHECK(ReportLine(2, 86, "cc_a_fp8", out["cc_a_fp8"]) == "2|86|cc_a_fp8|168|48|24|128|0\n");
        std::vector<uint8_t> bad = b;
        bad[0] = 0;
        CHECK(!ReadCubin(bad.data(), bad.size(), out));
        bad = b;
        bad[4] = 1; // ELF32
        CHECK(!ReadCubin(bad.data(), bad.size(), out));
        std::vector<uint8_t> cut(b.begin(), b.begin() + 0x80);
        CHECK(!ReadCubin(cut.data(), cut.size(), out));
        CHECK(LaunchThreads("cc_tinlayout_fused_swin_1h_32_1_ds_wait_fp8") == 32);
        CHECK(LaunchThreads("no_such_kernel") == 0);
    }

    // ---- a crafted machine-code file must be refused, never read outside the file
    {
        const std::vector<uint8_t> good = MakeCubin({ { "cc_a_fp8", 48, 168, 24, 128 } });
        std::map<std::string, KernelInfo> out;
        CHECK(ReadCubin(good.data(), good.size(), out) && out["cc_a_fp8"].smem == 128);
        uint64_t shoff = 0;
        memcpy(&shoff, good.data() + 0x28, 8);
        // sections of MakeCubin: 1 .shstrtab, 2 .strtab, 3 .symtab, 4 .nv.info, 5 .text.cc_a_fp8, 6 .nv.shared.cc_a_fp8, 7 .nv.info.cc_a_fp8
        auto header = [&](int i) { return (size_t) shoff + (size_t) i * 64; };
        auto craft = [&](int sec, uint32_t type, uint64_t off, uint64_t size)
        {
            std::vector<uint8_t> b = good;
            Put<uint32_t>(b, header(sec) + 4, type);
            Put<uint64_t>(b, header(sec) + 0x18, off);
            Put<uint64_t>(b, header(sec) + 0x20, size);
            return b;
        };
        std::vector<uint8_t> b = craft(6, 8, 0x00FFFFFFFFFFFF00ull, 128); // .nv.shared.*: no bytes, its offset means nothing
        CHECK(ReadCubin(b.data(), b.size(), out) && out["cc_a_fp8"].smem == 128);
        b = craft(6, 8, 0, 1ull << 40); // a shared size nobody has
        CHECK(!ReadCubin(b.data(), b.size(), out));
        b = craft(5, 8, 0x00FFFFFFFFFFFF00ull, 16); // .text as NOBITS: its bytes are read, so it has to be inside the file
        CHECK(!ReadCubin(b.data(), b.size(), out));
        b = craft(5, 1, 0x00FFFFFFFFFFFF00ull, 16);
        CHECK(!ReadCubin(b.data(), b.size(), out));
        b = craft(4, 8, 0x00FFFFFFFFFFFF00ull, 64); // .nv.info as NOBITS
        CHECK(!ReadCubin(b.data(), b.size(), out));
        b = craft(3, 8, 0x00FFFFFFFFFFFF00ull, 48); // .symtab as NOBITS
        CHECK(!ReadCubin(b.data(), b.size(), out));
        b = craft(1, 8, 0x00FFFFFFFFFFFF00ull, 64); // the name table itself
        CHECK(!ReadCubin(b.data(), b.size(), out));
        b = craft(2, 1, good.size() - 4, 64); // starts inside, runs past the end
        CHECK(!ReadCubin(b.data(), b.size(), out));
    }

    // ---- the launch-size table against the kernels in a DLL, both ways
    {
        std::set<std::string> used;
        for (const LaunchSize& l : kLaunchSizes)
            used.insert(l.name);
        CHECK(used.size() == sizeof(kLaunchSizes) / sizeof(kLaunchSizes[0])); // no name twice
        std::vector<std::string> unlisted, unused;
        TableCoverage(used, unlisted, unused);
        CHECK(unlisted.empty() && unused.empty());
        used.insert("cc_new_kernel_fp8"); // a kernel the table does not know
        used.erase("cc_cb_clear");        // a table name no kernel uses
        TableCoverage(used, unlisted, unused);
        CHECK(unlisted.size() == 1 && unlisted[0] == "cc_new_kernel_fp8");
        CHECK(unused.size() == 1 && unused[0] == "cc_cb_clear");
    }

    // ---- the whole pack, from a DLL made in the test
    {
        // per module: a container with the PTX (and sm_120 code) where the signed build keeps them, and the host
        // container (code for 75 / 86 / 120) where the compat build points its model code
        std::vector<uint8_t> blob;
        Site ptxSites[kModules], hostSites[kModules];
        std::vector<std::string> ptxOfModule;
        auto place = [&](const std::vector<uint8_t>& c) -> Site
        {
            while (blob.size() % 16)
                blob.push_back(0);
            const Site s { 0x1000 + (uint32_t) blob.size(), (uint32_t) c.size() };
            blob.insert(blob.end(), c.begin(), c.end());
            return s;
        };
        for (int k = 0; k < kModules; k++)
        {
            std::string ptx = ptxText + "// module " + std::to_string(k) + "\n";
            ptxOfModule.push_back(ptx);
            std::vector<uint8_t> raw = Bytes(ptx);
            raw.push_back(0); // the container pads the PTX with a NUL
            ptxSites[k] = place(MakeContainer({ Packed(1, 120, raw) }));
            const std::string n = "cc_mod" + std::to_string(k) + "_fp8";
            const std::vector<uint8_t> e75 = MakeCubin({ { n, 32 + k, 168, 8, 0 } });
            const std::vector<uint8_t> e86 = MakeCubin({ { n, 40 + k, 168, 0, 64 } });
            const std::vector<uint8_t> e120 = MakeCubin({ { n, 48 + k, 128, 16, 0 }, { "cc_cb_clear", 16, 0, 0, 0 } });
            hostSites[k] = place(MakeContainer({ Packed(2, 75, e75), Raw(2, 86, e86), Packed(2, 120, e120) }));
        }
        const std::vector<uint8_t> dll = MakePe(blob, 0x9000, 1790318716u, 0);
        KnownImage image { "test image", 0, dll.size(), 0x9000, 1790318716u, 0, {}, {}, true };
        for (int k = 0; k < kModules; k++)
            image.ptxSites[k] = ptxSites[k], image.hostSites[k] = hostSites[k];

        int lowered = 0;
        const LowerFn lower = [&](const std::string& ptx, std::map<int, std::string>& out, std::string&)
        {
            lowered++;
            out[75] = "LOW75\n" + ptx;
            out[86] = "LOW86\n" + ptx;
            out[89] = "LOW89\n" + ptx;
            return true;
        };
        PackResult pack;
        std::string err;
        CHECK(BuildPack(dll.data(), dll.size(), image, FakeZstd, lower, pack, err));
        CHECK(lowered == kModules);
        std::map<std::string, std::string> files;
        for (const OutFile& f : pack.files)
        {
            CHECK(SafeRelative(f.path));
            files[f.path] = f.data;
        }
        // 7 modules x (75, 86, 89, 120) minus module 0 / sm_120, plus the manifest and the report
        CHECK(files.size() == 27 + 2);
        CHECK(!files.count("ptx/Base_m0_sm120.ptx") && files.count("ptx/Base_m0_sm89.ptx") && files.count("ptx/Base_m6_sm120.ptx"));
        CHECK(files["ptx/Base_m3_sm120.ptx"] == ptxOfModule[3]); // as in the DLL, the NUL cut
        CHECK(files["ptx/Base_m3_sm75.ptx"] == "LOW75\n" + ptxOfModule[3]);
        CHECK(pack.notes.size() == 1);
        // set.txt is the last file (the kit moves them in this order: set.txt = the pack is complete), report.txt before it
        CHECK(pack.files.size() >= 2 && pack.files.back().path == "Base/set.txt" &&
              pack.files[pack.files.size() - 2].path == "Base/report.txt");
        // the kernels the report names are the ones the coverage check sees
        CHECK(pack.kernelNames.count("cc_cb_clear") && pack.kernelNames.count("cc_mod3_fp8") && pack.kernelNames.size() == 8);

        const std::string set = files["Base/set.txt"];
        CHECK(set.rfind("format=1\nname=Base\nhost_kernels=1\nbase_size_of_image=36864\nbase_time_date_stamp=1790318716\n"
                        "base_checksum=0\ncontainer.0=",
                        0) == 0);
        // the container CRC lines are those of the host containers
        for (int k = 0; k < kModules; k++)
        {
            size_t off = 0;
            PeInfo pe;
            CHECK(ParsePe(dll.data(), dll.size(), pe) && RvaToFile(pe, dll.size(), hostSites[k].rva, hostSites[k].size, off));
            const std::string line = "container." + std::to_string(k) + "=" + Hex8(Crc32(dll.data() + off, hostSites[k].size)) + "\n";
            CHECK(set.find(line) != std::string::npos);
        }
        const std::string& p86 = files["ptx/Base_m2_sm86.ptx"];
        CHECK(set.find("ptxn.2.86=Base_m2_sm86.ptx|" + std::to_string(p86.size()) + "|" +
                       Hex8(Crc32((const uint8_t*) p86.data(), p86.size())) + "\n") != std::string::npos);
        CHECK(set.find("\nptx.2.89=Base_m2_sm89.ptx|") != std::string::npos);
        CHECK(set.find("\nptx.2.120=Base_m2_sm120.ptx|") != std::string::npos);
        CHECK(set.find("ptx.0.120") == std::string::npos && set.find("ptxn.0.120") == std::string::npos);
        CHECK(set.find("ptx_dir=..\\ptx\n") != std::string::npos);
        CHECK(set.find("\nformat.vit=FP8\n") != std::string::npos && set.find("\nformat.first_last=FP8\n") != std::string::npos);
        // lines are ordered by module, then architecture
        CHECK(set.find("ptxn.1.75") < set.find("ptxn.1.86") && set.find("ptxn.1.86") < set.find("ptx.1.89") &&
              set.find("ptx.1.89") < set.find("ptx.1.120") && set.find("ptx.1.120") < set.find("ptxn.2.75"));
        // the forwarder's parsers read it
        unsigned crc[7] = {};
        CHECK(ksetregs::ParseContainerCrcs(set, crc));
        const ksetregs::Recipe r = ksetregs::ParseRecipe(set);
        CHECK(r.ok && r.hostKernels);
        const ksetregs::BaseId id = ksetregs::ParseBaseId(set);
        CHECK(id.known && id.size == 0x9000 && id.stamp == 1790318716ull && id.checksum == 0);

        // the numbers: every architecture of the host container, kernels sorted by name, launch sizes from the table
        const std::string& rep = files["Base/report.txt"];
        CHECK(rep.find("1|75|cc_mod1_fp8|168|33|8|0|0\n") != std::string::npos);
        CHECK(rep.find("1|86|cc_mod1_fp8|168|41|0|64|0\n") != std::string::npos);
        CHECK(rep.find("1|120|cc_cb_clear|0|16|0|0|256\n") != std::string::npos);
        CHECK(rep.find("1|120|cc_cb_clear|") < rep.find("1|120|cc_mod1_fp8|")); // sorted by name
        CHECK(rep.find("|89|") == std::string::npos);                          // the test DLL has no sm_89 code

        // a PE header that is not the image's
        KnownImage wrong = image;
        wrong.checksum = 5;
        PackResult p2;
        CHECK(!BuildPack(dll.data(), dll.size(), wrong, FakeZstd, lower, p2, err) && p2.files.empty());
        // no zstd decoder: refused
        PackResult p3;
        CHECK(!BuildPack(dll.data(), dll.size(), image, nullptr, lower, p3, err));
        // a lowering that fails stops the build (nothing half-made is returned as complete)
        PackResult p4;
        CHECK(!BuildPack(dll.data(), dll.size(), image, FakeZstd,
                         [](const std::string&, std::map<int, std::string>&, std::string& e)
                         {
                             e = "no";
                             return false;
                         },
                         p4, err));

        // the signed build's shape: PTX and code in the same containers, only sm_120, nothing lowered
        KnownImage signedLike = image;
        signedLike.lowered = false;
        for (int k = 0; k < kModules; k++)
            signedLike.hostSites[k] = signedLike.ptxSites[k];
        // those containers hold PTX only here; give the host side code by putting both in new containers
        std::vector<uint8_t> blob2;
        Site s2[kModules];
        for (int k = 0; k < kModules; k++)
        {
            std::vector<uint8_t> raw = Bytes(ptxOfModule[k]);
            raw.push_back(0);
            const std::vector<uint8_t> e120 = MakeCubin({ { "cc_mod" + std::to_string(k) + "_fp8", 50, 168, 0, 0 } });
            const std::vector<uint8_t> c = MakeContainer({ Packed(1, 120, raw), Packed(2, 120, e120) });
            while (blob2.size() % 16)
                blob2.push_back(0);
            s2[k] = { 0x1000 + (uint32_t) blob2.size(), (uint32_t) c.size() };
            blob2.insert(blob2.end(), c.begin(), c.end());
        }
        for (int k = 0; k < kModules; k++)
            signedLike.ptxSites[k] = signedLike.hostSites[k] = s2[k];
        signedLike.sizeOfImage = 0xA000, signedLike.checksum = 123456;
        const std::vector<uint8_t> dll2 = MakePe(blob2, 0xA000, 1790318716u, 123456);
        PackResult ps;
        lowered = 0;
        CHECK(BuildPack(dll2.data(), dll2.size(), signedLike, FakeZstd, lower, ps, err) && lowered == 0);
        std::map<std::string, std::string> f2;
        for (const OutFile& f : ps.files)
            f2[f.path] = f.data;
        CHECK(f2.size() == 6 + 2 && f2.count("ptx/Base_m1_sm120.ptx") && !f2.count("ptx/Base_m1_sm75.ptx"));
        CHECK(f2["Base/set.txt"].find("base_size_of_image=40960\n") != std::string::npos &&
              f2["Base/set.txt"].find("base_checksum=123456\n") != std::string::npos);
        CHECK(f2["Base/set.txt"].find("ptxn.") == std::string::npos);
        CHECK(f2["Base/report.txt"].find("|75|") == std::string::npos);
    }

    // ---- zip and deflate (the compiler comes out of a wheel)
    {
        const std::string text = GenText(1200);
        CHECK(Crc32((const uint8_t*) text.data(), text.size()) == 0xe85b3ea3u);
        std::vector<uint8_t> out(text.size());
        CHECK(Inflate(kDeflateDynamic, sizeof kDeflateDynamic, out.data(), out.size()) && memcmp(out.data(), text.data(), text.size()) == 0);
        CHECK(Inflate(kDeflateFixed, sizeof kDeflateFixed, out.data(), out.size()) && memcmp(out.data(), text.data(), text.size()) == 0);
        CHECK(!Inflate(kDeflateDynamic, sizeof kDeflateDynamic, out.data(), out.size() - 1)); // output size must match
        CHECK(!Inflate(kDeflateDynamic, 100, out.data(), out.size()));                         // cut short
        std::vector<uint8_t> noise(kDeflateDynamic, kDeflateDynamic + sizeof kDeflateDynamic);
        noise[40] ^= 0xFF;
        noise[41] ^= 0xFF;
        std::vector<uint8_t> o2(text.size());
        CHECK(!(Inflate(noise.data(), noise.size(), o2.data(), o2.size()) && o2 == std::vector<uint8_t>(text.begin(), text.end())));
        // stored block
        std::vector<uint8_t> stored = { 0x01, 5, 0, 0xFA, 0xFF, 'h', 'e', 'l', 'l', 'o' };
        std::vector<uint8_t> o5(5);
        CHECK(Inflate(stored.data(), stored.size(), o5.data(), 5) && memcmp(o5.data(), "hello", 5) == 0);
        stored[3] = 0;
        CHECK(!Inflate(stored.data(), stored.size(), o5.data(), 5));

        // a zip with the wheel's shape: one stored and one deflated entry
        auto zipOf = [&](uint32_t crcOfDeflated)
        {
            std::vector<uint8_t> z;
            struct E
            {
                std::string name;
                uint16_t method;
                std::vector<uint8_t> data;
                uint32_t crc, usize;
                uint32_t lho;
            };
            const std::string small = "tiny file";
            std::vector<E> es = {
                { "nvidia/other.txt", 0, Bytes(small), Crc32((const uint8_t*) small.data(), small.size()), (uint32_t) small.size(), 0 },
                { kPtxasInWheel, 8, std::vector<uint8_t>(kDeflateDynamic, kDeflateDynamic + sizeof kDeflateDynamic), crcOfDeflated,
                  (uint32_t) text.size(), 0 },
            };
            for (E& e : es)
            {
                e.lho = (uint32_t) z.size();
                Put<uint32_t>(z, z.size(), 0x04034b50);
                Put<uint16_t>(z, z.size(), 20);
                Put<uint16_t>(z, z.size(), 0);
                Put<uint16_t>(z, z.size(), e.method);
                Put<uint32_t>(z, z.size(), 0);
                Put<uint32_t>(z, z.size(), e.crc);
                Put<uint32_t>(z, z.size(), (uint32_t) e.data.size());
                Put<uint32_t>(z, z.size(), e.usize);
                Put<uint16_t>(z, z.size(), (uint16_t) e.name.size());
                Put<uint16_t>(z, z.size(), 0);
                z.insert(z.end(), e.name.begin(), e.name.end());
                z.insert(z.end(), e.data.begin(), e.data.end());
            }
            const uint32_t cd = (uint32_t) z.size();
            for (const E& e : es)
            {
                Put<uint32_t>(z, z.size(), 0x02014b50);
                Put<uint16_t>(z, z.size(), 20);
                Put<uint16_t>(z, z.size(), 20);
                Put<uint16_t>(z, z.size(), 0);
                Put<uint16_t>(z, z.size(), e.method);
                Put<uint32_t>(z, z.size(), 0);
                Put<uint32_t>(z, z.size(), e.crc);
                Put<uint32_t>(z, z.size(), (uint32_t) e.data.size());
                Put<uint32_t>(z, z.size(), e.usize);
                Put<uint16_t>(z, z.size(), (uint16_t) e.name.size());
                Put<uint16_t>(z, z.size(), 0);
                Put<uint16_t>(z, z.size(), 0);
                Put<uint16_t>(z, z.size(), 0);
                Put<uint16_t>(z, z.size(), 0);
                Put<uint32_t>(z, z.size(), 0);
                Put<uint32_t>(z, z.size(), e.lho);
                z.insert(z.end(), e.name.begin(), e.name.end());
            }
            const uint32_t cdSize = (uint32_t) z.size() - cd;
            Put<uint32_t>(z, z.size(), 0x06054b50);
            Put<uint16_t>(z, z.size(), 0);
            Put<uint16_t>(z, z.size(), 0);
            Put<uint16_t>(z, z.size(), 2);
            Put<uint16_t>(z, z.size(), 2);
            Put<uint32_t>(z, z.size(), cdSize);
            Put<uint32_t>(z, z.size(), cd);
            Put<uint16_t>(z, z.size(), 0);
            return z;
        };
        const std::vector<uint8_t> z = zipOf(0xe85b3ea3u);
        std::vector<uint8_t> file;
        std::string err;
        CHECK(ZipExtract(z.data(), z.size(), kPtxasInWheel, file, err) && file == std::vector<uint8_t>(text.begin(), text.end()));
        CHECK(ZipExtract(z.data(), z.size(), "nvidia/other.txt", file, err) && std::string(file.begin(), file.end()) == "tiny file");
        CHECK(!ZipExtract(z.data(), z.size(), "nvidia/missing", file, err));
        CHECK(!ZipExtract(z.data(), z.size(), "nvidia/cu13/bin/ptxas.exe ", file, err)); // exact name only
        const std::vector<uint8_t> badCrc = zipOf(0x12345678u);
        CHECK(!ZipExtract(badCrc.data(), badCrc.size(), kPtxasInWheel, file, err) && file.empty());
        CHECK(!ZipExtract(z.data(), 10, kPtxasInWheel, file, err));
        std::vector<uint8_t> noEnd(z.begin(), z.end() - 22);
        CHECK(!ZipExtract(noEnd.data(), noEnd.size(), kPtxasInWheel, file, err));
    }

    // ---- PyPI answer and address
    {
        const std::string json =
            R"({"info":{"name":"nvidia-cuda-nvcc","note":"a \"quoted\" } ] text"},"urls":[)"
            R"({"filename":"nvidia_cuda_nvcc-13.4.92-py3-none-manylinux2014_x86_64.whl","digests":{"sha256":"aa"},)"
            R"("url":"https://files.pythonhosted.org/packages/aa/bb/nvidia_cuda_nvcc-13.4.92-py3-none-manylinux2014_x86_64.whl"},)"
            R"({"digests":{"sha256":"bb","md5":"cc"},"size":33767752,"yanked":false,"url":"https://files.pythonhosted.org/packages/0f/b1/6247/nvidia_cuda_nvcc-13.4.92-py3-none-win_amd64.whl",)"
            R"("filename":"nvidia_cuda_nvcc-13.4.92-py3-none-win_amd64.whl"}],"vulnerabilities":[]})";
        const std::string url = FindWheelUrl(json, kWheelName);
        CHECK(url == "https://files.pythonhosted.org/packages/0f/b1/6247/nvidia_cuda_nvcc-13.4.92-py3-none-win_amd64.whl");
        HttpsUrl parts;
        CHECK(ParseWheelUrl(url, kWheelName, parts) && parts.host == "files.pythonhosted.org" &&
              parts.path == "/packages/0f/b1/6247/nvidia_cuda_nvcc-13.4.92-py3-none-win_amd64.whl");
        CHECK(FindWheelUrl(json, "nvidia_cuda_nvcc-13.4.92-py3-none-win_arm64.whl").empty());
        CHECK(FindWheelUrl("{}", kWheelName).empty() && FindWheelUrl("", kWheelName).empty() && FindWheelUrl("[1,2", kWheelName).empty());
        CHECK(FindWheelUrl("{\"urls\":[{\"filename\":\"x\"", "x").empty()); // truncated
        // only https, only PyPI's file host, only a plain path that ends in the wheel's name
        const std::string good = "https://files.pythonhosted.org/packages/0f/b1/";
        const std::string name = kWheelName;
        CHECK(!ParseWheelUrl("http://files.pythonhosted.org/packages/" + name, name, parts));
        CHECK(!ParseWheelUrl("https://evil.example/packages/" + name, name, parts));
        CHECK(!ParseWheelUrl("https://files.pythonhosted.org.evil.example/packages/" + name, name, parts));
        CHECK(!ParseWheelUrl("https://files.pythonhosted.org@evil.example/packages/" + name, name, parts));
        CHECK(!ParseWheelUrl("https://files.pythonhosted.org:444/packages/" + name, name, parts));
        CHECK(!ParseWheelUrl(good + "other-1.0-py3-none-win_amd64.whl", name, parts));
        CHECK(!ParseWheelUrl(good + "x" + name, name, parts)); // the name is a whole path part
        CHECK(!ParseWheelUrl(good + "../" + name, name, parts));
        CHECK(!ParseWheelUrl(good + "a b/" + name, name, parts));
        CHECK(!ParseWheelUrl(good + name + "?x=1", name, parts));
        CHECK(!ParseWheelUrl("", name, parts) && !ParseWheelUrl("https://", name, parts));
        CHECK(ParseWheelUrl(good + name, name, parts));
        CHECK(std::string(kWheelSha256).size() == 64 && std::string(kPtxasSha256).size() == 64);
    }

    // ---- where the kit may write
    {
        CHECK(SafeRelative("Base/set.txt") && SafeRelative("ptx/Base_m3_sm120.ptx"));
        CHECK(!SafeRelative("") && !SafeRelative("/abs") && !SafeRelative("a/") && !SafeRelative("../x") &&
              !SafeRelative("a/../x") && !SafeRelative("a//b") && !SafeRelative("a\\b") && !SafeRelative("C:/x") &&
              !SafeRelative("a/./b") && !SafeRelative("a b") && !SafeRelative("a:b"));
    }

    // ---- no NVIDIA bytes in the kit: no PTX text, no kernel container, no ELF in any file of ours
    {
        namespace fs = std::filesystem;
        // the markers are assembled here so this file does not contain them either
        const std::string markers[] = { std::string(".vers") + "ion ", std::string(".target s") + "m_", std::string(".visible ") + ".entry",
                                        std::string("\x7f") + "ELF", std::string("\x50\xed\x55\xba", 4),
                                        std::string("\x28\xb5\x2f\xfd", 4) /* a zstd frame */ };
        // Only the files git tracks: a local build of the kit leaves an exe, objects and logs in the same folder, and
        // those are not sources. Without git (a source zip) the folder is walked and build folders are skipped.
        std::vector<fs::path> tracked;
        if (FILE* g = _popen("git ls-files -- tools/nr_kernels_kit", "r"))
        {
            char line[1024];
            while (fgets(line, sizeof line, g))
            {
                std::string s = line;
                while (!s.empty() && (s.back() == '\n' || s.back() == '\r'))
                    s.pop_back();
                if (!s.empty() && fs::is_regular_file(s))
                    tracked.push_back(s);
            }
            _pclose(g);
        }
        if (tracked.empty())
            for (const auto& e : fs::recursive_directory_iterator("tools/nr_kernels_kit"))
            {
                const std::string rel = e.path().generic_string();
                const std::string ext = e.path().extension().string();
                if (e.is_regular_file() && (ext == ".h" || ext == ".cpp" || ext == ".c" || ext == ".txt" || ext == ".vcxproj" ||
                                            ext == ".hpp" || e.path().filename() == "LICENSE") &&
                    rel.find("/x64/") == std::string::npos && rel.find("/bin/") == std::string::npos &&
                    rel.find("/obj/") == std::string::npos)
                    tracked.push_back(e.path());
            }
        int scanned = 0;
        for (const fs::path& path : tracked)
        {
            const std::string rel = path.generic_string();
            // third-party code is not ours; it has its own licence and is no NVIDIA data
            if (rel.find("/third_party/") != std::string::npos || rel.find("/reference/") != std::string::npos)
                continue;
            std::ifstream in(path, std::ios::binary);
            const std::string data((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
            CHECK(data.size() < 300 * 1024); // sources and tables, not data
            for (const std::string& m : markers)
            {
                if (data.find(m) != std::string::npos)
                {
                    printf("FAIL: %s contains a marker of NVIDIA data\n", rel.c_str());
                    ++failures;
                }
            }
            scanned++;
        }
        CHECK(scanned >= 6);
        // the third-party code is the decoder and the lowering the kit builds on, not data: no file is a PTX or ELF
        for (const char* p : { "tools/nr_kernels_kit/third_party/zstd/zstddeclib.c", "tools/nr_kernels_kit/reference/onr_lower.cpp" })
        {
            std::ifstream in(p, std::ios::binary);
            CHECK(in.good());
            const std::string data((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
            CHECK(data.find(std::string("\x7f") + "ELF") == std::string::npos);
            CHECK(data.find(std::string("\x50\xed\x55\xba", 4)) == std::string::npos);
        }
    }

    if (failures)
        printf("%d FAILED\n", failures);
    else
        printf("nr_kernels_kit_smoke: all passed\n");
    return failures ? 1 : 0;
}
