// x64 MSVC: cl /std:c++20 /EHsc /W4 /WX /O2 tests/nr_kernel_regs_smoke.cpp
// Register controls of the Kernels page (OptiScaler/dlssnr/forwarder/kernel_regs.h): the parts and which kernels are in
// them, the register values (64 to 255, steps of 8), the recipe of a custom set, the compile report, a cubin read from
// its ELF, blocks per core, the compile plan and its cache key, the cache file and the container edit. Nothing here
// touches a GPU or a compiler; the cubins are built in the test.
#include "../OptiScaler/dlssnr/forwarder/kernel_regs.h"

#include <cstdio>

using namespace ksetregs;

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

// A minimal CUDA-style ELF: .shstrtab, .strtab, .symtab, .nv.info and one .text.<name> (+ .nv.shared.<name>) per kernel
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
    std::vector<uint32_t> symName;
    for (size_t i = 0; i < ks.size(); i++)
    {
        const uint32_t so = (uint32_t) strtab.size();
        strtab += ks[i].name;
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
        attr(0x2f, (uint32_t) i + 1, (uint32_t) ks[i].regs); // REGCOUNT: what the kernel uses
        attr(0x11, (uint32_t) i + 1, (uint32_t) ks[i].stack);
    }
    // order: [0] null, [1] .shstrtab, [2] .strtab, [3] .symtab, [4] .nv.info, then per kernel .text / .nv.shared
    const uint32_t nShstr = addName(".shstrtab");
    const uint32_t nStr = addName(".strtab");
    const uint32_t nSym = addName(".symtab");
    const uint32_t nInfo = addName(".nv.info");
    std::vector<uint32_t> nText, nShared, nInfoOf;
    for (const K& k : ks)
    {
        nInfoOf.push_back(addName(".nv.info." + k.name));
        nText.push_back(addName(".text." + k.name));
        nShared.push_back(addName(".nv.shared." + k.name));
    }
    const std::vector<uint8_t> strBytes(strtab.begin(), strtab.end());
    const std::vector<uint8_t> shBytes(shstr.begin(), shstr.end());
    secs.push_back({ nShstr, 3, addBytes(shBytes), shBytes.size(), 0, 0 });
    secs.push_back({ nStr, 3, addBytes(strBytes), strBytes.size(), 0, 0 });
    secs.push_back({ nSym, 2, addBytes(sym), sym.size(), 2, 0 });
    secs.push_back({ nInfo, 0x70000000, addBytes(nvinfo), nvinfo.size(), 3, 0 });
    for (size_t i = 0; i < ks.size(); i++)
    {
        // sh_info is 0 here, as on sm_120: the registers come from the global attribute
        secs.push_back({ nText[i], 1, addBytes(std::vector<uint8_t>(16, 0x11)), 16, 3, 0 });
        secs.push_back({ nShared[i], 8, 0, (uint64_t) ks[i].smem, 0, 0 });
        if (ks[i].cap) // EIATTR_MAXREG_COUNT, a 16-bit value in the entry's own .nv.info.<name>
        {
            const uint8_t rec[8] = { 3, 0x1b, (uint8_t) (ks[i].cap & 255), (uint8_t) (ks[i].cap >> 8), 1, 0x37, 0, 0 };
            secs.push_back({ nInfoOf[i], 0x70000000, addBytes(std::vector<uint8_t>(rec, rec + 8)), 8, 3, 0 });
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
    memcpy(blob.data(), "\x7f""ELF", 4);
    blob[4] = 2;
    blob[5] = 1;
    const uint16_t es = 64, num = (uint16_t) secs.size(), strndx = 1;
    memcpy(&blob[0x28], &shoff, 8);
    memcpy(&blob[0x3a], &es, 2);
    memcpy(&blob[0x3c], &num, 2);
    memcpy(&blob[0x3e], &strndx, 2);
    return blob;
}

// A fat binary container with one plain entry per architecture
static std::vector<uint8_t> MakeContainer(const std::vector<std::pair<int, std::vector<uint8_t>>>& archs)
{
    std::vector<uint8_t> body;
    for (const auto& [arch, elf] : archs)
    {
        std::vector<uint8_t> h(0x40, 0);
        const uint16_t kind = 2;
        const uint32_t hs = 0x40, a = (uint32_t) arch;
        const uint64_t psz = (elf.size() + 7) / 8 * 8, flags = 0x8041, dsz = elf.size();
        memcpy(h.data(), &kind, 2);
        memcpy(h.data() + 4, &hs, 4);
        memcpy(h.data() + 8, &psz, 8);
        memcpy(h.data() + 0x1c, &a, 4);
        memcpy(h.data() + 0x28, &flags, 8);
        memcpy(h.data() + 0x38, &dsz, 8);
        body.insert(body.end(), h.begin(), h.end());
        body.insert(body.end(), elf.begin(), elf.end());
        body.insert(body.end(), (size_t) (psz - elf.size()), 0);
    }
    std::vector<uint8_t> c = { 0x50, 0xed, 0x55, 0xba, 1, 0, 0x10, 0 };
    const uint64_t len = body.size();
    c.insert(c.end(), (uint8_t*) &len, (uint8_t*) &len + 8);
    c.insert(c.end(), body.begin(), body.end());
    return c;
}

int main()
{
    // parts: which kernel belongs where; fp8 and helpers belong nowhere
    CHECK(PartOfEntry(0, "cc_tinlayout_fused_pre_block_swin_1h_32_1") == 0);
    CHECK(PartOfEntry(0, "cc_tinlayout_fused_post_block_swin_1h_32_control_mask") == 0);
    CHECK(PartOfEntry(0, "cc_tinlayout_fused_swin_1h_32_1_chained") == 1);
    CHECK(PartOfEntry(0, "cc_tinlayout_fused_post_block_swin_1h_32_fp8") == -1);
    CHECK(PartOfEntry(1, "cc_tinlayout_fused_swin_2h_64_2_wait") == 2);
    CHECK(PartOfEntry(2, "cc_tinlayout_fused_swin_4h_128_4") == 3);
    CHECK(PartOfEntry(3, "cc_tinlayout_fused_swin_8h_256_8_ds") == 4);
    CHECK(PartOfEntry(3, "cc_tinlayout_fused_swin_8h_256_8_ds_fp8") == -1);
    CHECK(PartOfEntry(4, "cc_split_swin_16h_qkv_512") == 5);
    CHECK(PartOfEntry(5, "cc_vit_1d_qkv") == 6);
    CHECK(PartOfEntry(6, "cc_dec_input_upsample_1024_512") == -1);
    CHECK(PartOfEntry(1, "cc_tinlayout_fused_swin_4h_128_4") == -1); // a kernel in the wrong module
    CHECK(PartByKey("swin_256") == 4 && PartByKey("nope") == -1);

    // register values: 64..248 in steps of 8, then 255
    CHECK(ValidRegisters(64) && ValidRegisters(168) && ValidRegisters(248) && ValidRegisters(255));
    CHECK(!ValidRegisters(63) && !ValidRegisters(65) && !ValidRegisters(250) && !ValidRegisters(256) && !ValidRegisters(0));
    CHECK(ClampRegisters(0) == 64 && ClampRegisters(100) == 104 && ClampRegisters(171) == 168 && ClampRegisters(252) == 255 &&
          ClampRegisters(1000) == 255);
    CHECK(StepRegisters(248, +1) == 255 && StepRegisters(255, -1) == 248 && StepRegisters(64, -1) == 64 &&
          StepRegisters(168, +1) == 176 && StepRegisters(255, +1) == 255);

    // recipe
    {
        const auto r = ParseRecipe("format=1\r\nname=My V8b\r\nbased_on=V8b\r\nreg.swin_256=128\r\nreg.vit=255\r\n");
        CHECK(r.ok && r.name == "My V8b" && r.basedOn == "V8b" && r.regs[4] == 128 && r.regs[6] == 255 && r.regs[0] == 0);
        CHECK(r.HasEdits());
        CHECK(!ParseRecipe("format=1\nname=a\nbased_on=V8b\nreg.swin_256=130\n").ok);   // not a step of 8
        CHECK(!ParseRecipe("format=1\nname=a\nbased_on=V8b\nreg.swin_256=56\n").ok);    // below 64
        CHECK(!ParseRecipe("format=1\nname=a\nbased_on=V8b\nreg.swin_256=\n").ok);      // empty
        CHECK(!ParseRecipe("format=1\nname=a\nbased_on=V8b\nreg.swin_256=12x\n").ok);   // junk
        CHECK(!ParseRecipe("format=1\nname=a\nbased_on=V8b\nreg.nope=128\n").ok);       // unknown part
        CHECK(!ParseRecipe("format=1\nname=a\nbased_on=..\\x\nreg.vit=128\n").ok);      // path as parent
        CHECK(!ParseRecipe("format=1\nname=a\nbased_on=a/b\n").ok);
        CHECK(!ParseRecipe("format=1\nname=a\nreg.vit=128\n").ok);                      // edits without a parent
        CHECK(!ParseRecipe("format=1\nname=a\nbased_on=a\n").ok);                       // based on itself
        CHECK(!ParseRecipe("name=a\nbased_on=V8b\n").ok);                               // no format
        CHECK(!ParseRecipe(std::string(70000, 'x')).ok);                                // too large
        CHECK(ParseRecipe("format=1\nname=V8b\nmodule.0=module0.bin|1|AB|75\n").ok);   // a shipped set's other keys are fine
        const auto shipped = ParseRecipe("format=1\nname=V8b\n");
        std::string why;
        CHECK(ParentUsable(r, shipped, why));
        CHECK(!ParentUsable(r, r, why) && !why.empty()); // a custom set as parent: no chain, no loop
        CHECK(!ParentUsable(r, ParseRecipe("nothing"), why));
    }

    // report lines
    {
        std::vector<KernelInfo> v;
        CHECK(ParseReport("3|86|cc_tinlayout_fused_swin_8h_256_8|128|128|144|33792\n0|75|x|0|10|0|0\n", v));
        CHECK(v.size() == 2 && v[0].cap == 128 && v[0].stack == 144 && v[0].smem == 33792 && v[1].cap == 0);
        CHECK(ReportLine(v[0]) == "3|86|cc_tinlayout_fused_swin_8h_256_8|128|128|144|33792|0\n");
        // the eighth field is the launch size; an older seven-field line reads as unknown (0)
        CHECK(ParseReport("3|120|k|255|196|0|33792|256\n", v) && v.size() == 1 && v[0].threads == 256 && v[0].regs == 196);
        CHECK(!ParseReport("3|120|k|255|196|0|33792|2000\n", v)); // more threads than a block can have
        CHECK(!ParseReport("9|86|x|1|1|1|1\n", v));    // module out of range
        CHECK(!ParseReport("3|86|x|300|1|1|1\n", v));  // cap out of range
        CHECK(!ParseReport("garbage\n", v));
    }

    // compile report: the numbers of a ptxas -v report and a driver log
    {
        const char* log =
            "ptxas info    : 2 bytes gmem, 16 bytes cmem[4]\n"
            "ptxas info    : Compiling entry function 'cc_vit_ffn_expand_chained' for 'sm_86'\n"
            "ptxas info    : Function properties for cc_vit_ffn_expand_chained\n"
            "    88 bytes stack frame, 140 bytes spill stores, 168 bytes spill loads\n"
            "ptxas info    : Used 128 registers, used 1 barriers, 88 bytes cumulative stack size, 16400 bytes smem, 432 bytes cmem[0]\n"
            "ptxas info    : Compile time = 0.000 ms\n"
            "info    : Function properties for 'cc_tinlayout_fused_swin_8h_256_8':\n"
            "info    : used 199 registers, used 1 barriers, 0 stack, 33792 bytes smem, 984 bytes cmem[0], 0 bytes lmem\n";
        const auto c = ParseCompileReport(log);
        CHECK(c.size() == 2);
        if (c.size() == 2)
        {
            CHECK(c[0].entry == "cc_vit_ffn_expand_chained" && c[0].regs == 128 && c[0].stack == 88 &&
                  c[0].spillStores == 140 && c[0].spillLoads == 168 && c[0].smem == 16400);
            CHECK(c[1].entry == "cc_tinlayout_fused_swin_8h_256_8" && c[1].regs == 199 && c[1].stack == 0 &&
                  c[1].smem == 33792);
        }
        CHECK(ParseCompileReport("nothing to see\n").empty());
    }

    // blocks per core: 1-warp kernels at 168 / 144 / 128 registers (12 / 14 / 16 warps, as measured), the 256-thread
    // Swin 256 at 128 and at 255, shared memory, unknown architectures
    CHECK(BlocksPerSm(86, 168, 32, 0) == 12 && BlocksPerSm(86, 144, 32, 0) == 14 && BlocksPerSm(86, 128, 32, 0) == 16);
    CHECK(BlocksPerSm(75, 128, 32, 0) == 16 && BlocksPerSm(75, 255, 256, 0) == 1);
    CHECK(BlocksPerSm(86, 128, 256, 0) == 2 && BlocksPerSm(86, 255, 256, 0) == 1 && BlocksPerSm(86, 168, 256, 0) == 1);
    CHECK(BlocksPerSm(86, 40, 256, 0) == 6);                 // thread limit 1536 / 256
    CHECK(BlocksPerSm(86, 64, 32, 50000) == 2);              // shared memory
    CHECK(BlocksPerSm(120, 128, 32, 0) == 16 && BlocksPerSm(120, 64, 32, 0) == 24);
    CHECK(BlocksPerSm(61, 64, 32, 0) == 0 && BlocksPerSm(86, 0, 32, 0) == 0);

    // a cubin read from its ELF
    {
        const std::vector<K> ks = { { "cc_tinlayout_fused_swin_8h_256_8", 128, 128, 144, 33792 },
                                    { "cc_tinlayout_fused_swin_8h_256_8_fp8", 168, 168, 32, 17408 },
                                    { "cc_vit_1d_repack_2d_to_1d", 12, 0, 0, 0 } };
        const auto elfBytes = MakeCubin(ks);
        std::vector<KernelInfo> v;
        std::string why;
        CHECK(ReadCubin(elfBytes.data(), elfBytes.size(), v, why));
        CHECK(v.size() == 3);
        if (v.size() == 3)
        {
            CHECK(v[0].regs == 128 && v[0].cap == 128 && v[0].stack == 144 && v[0].smem == 33792);
            CHECK(v[1].regs == 168 && v[1].stack == 32);
            CHECK(v[2].regs == 12 && v[2].cap == 0);
        }
        // damaged files are refused, never read past their end
        for (size_t cut : { (size_t) 0, (size_t) 10, (size_t) 0x40, elfBytes.size() / 2, elfBytes.size() - 5 })
            CHECK(!ReadCubin(elfBytes.data(), cut, v, why));
        auto bad = elfBytes;
        bad[4] = 1; // ELF32
        CHECK(!ReadCubin(bad.data(), bad.size(), v, why));
        bad = elfBytes;
        const uint64_t huge = 0xFFFFFFFFFFFFull;
        memcpy(&bad[0x28], &huge, 8); // section table far outside
        CHECK(!ReadCubin(bad.data(), bad.size(), v, why));
    }

    // summary of a part's row
    {
        std::vector<KernelInfo> infos;
        for (const char* n : { "cc_tinlayout_fused_swin_8h_256_8", "cc_tinlayout_fused_swin_8h_256_8_ds" })
            infos.push_back({ 3, 86, n, 128, 128, 160, 0, 256 });
        infos.push_back({ 3, 86, "cc_tinlayout_fused_swin_8h_256_8_fp8", 168, 168, 32, 0, 0 });
        infos.push_back({ 3, 75, "cc_tinlayout_fused_swin_8h_256_8", 255, 255, 0, 0, 256 });
        // a kernel that is never launched (threads 0) stays out of the row: it does not run
        infos.push_back({ 3, 86, "cc_tinlayout_fused_swin_8h_256_8_wait", 128, 200, 900, 0, 0 });
        const PartRow r = SummarisePart(infos, 4, 86);
        CHECK(r.any && r.capMin == 128 && r.capMax == 128 && r.regsMax == 128 && r.stackMax == 160 && r.blocks == 2);
        const PartRow r75 = SummarisePart(infos, 4, 75);
        CHECK(r75.any && r75.capMax == 255 && r75.blocks == 1);
        CHECK(!SummarisePart(infos, 5, 86).any);
        // a report without launch sizes: every kernel shows, no Blocks value
        std::vector<KernelInfo> old;
        old.push_back({ 3, 86, "cc_tinlayout_fused_swin_8h_256_8", 128, 128, 160, 0, 0 });
        const PartRow ro = SummarisePart(old, 4, 86);
        CHECK(ro.any && ro.regsMax == 128 && ro.blocks == 0);
    }

    // the PTX list of a shipped set
    {
        PtxRefs r;
        CHECK(ParsePtxRefs("format=1\nptx_dir=..\\ptx_v8\nptx.0.75=m0_75.ptx|1000|ABCD1234\nptx.3.86=m3_86.ptx|2000|0000ABCD\n",
                           r));
        CHECK(r.dir == "ptx_v8" && r.For(0, 75).Has() && r.For(0, 75).crc == 0xABCD1234u && r.For(0, 75).size == 1000);
        CHECK(r.For(3, 86).Has() && r.For(3, 120).Has() && r.For(3, 120).file == "m3_86.ptx"); // 120 recompiles the 86 file
        CHECK(!r.For(1, 86).Has() && !r.For(3, 75).Has());
        CHECK(ParsePtxRefs("format=1\n", r) && r.dir.empty());
        CHECK(!ParsePtxRefs("ptx_dir=C:\\x\n", r)); // not a sibling folder
        CHECK(!ParsePtxRefs("ptx_dir=..\\..\\x\n", r));
        CHECK(!ParsePtxRefs("ptx.0.75=..\\m.ptx|1|AB\n", r)); // path as a file name
        CHECK(!ParsePtxRefs("ptx.9.75=m.ptx|1|AB\n", r));     // module out of range
        CHECK(!ParsePtxRefs("ptx.0.90=m.ptx|1|AB\n", r));     // architecture with no PTX
        CHECK(!ParsePtxRefs("ptx.0.75=m.ptx|0|AB\n", r));
        CHECK(!ParsePtxRefs("ptx.0.75=m.ptx|99999999999|AB\n", r));
        CHECK(!ParsePtxRefs("ptx.0.75=m.ptx\n", r));
    }

    // a set with sources of its own for RTX 40 and RTX 50 (host_kernels): 89 and 120 files are used as they are, a 120
    // with none still falls back on the 86 file
    {
        PtxRefs r;
        CHECK(ParsePtxRefs("format=1\nptx_dir=..\\ptx\nptx.3.89=b3_89.ptx|2000|0000ABCD\nptx.3.120=b3_120.ptx|3000|0000BCDE\n"
                           "ptx.1.86=b1_86.ptx|100|00000001\n",
                           r));
        CHECK(r.For(3, 89).Has() && r.For(3, 89).native && r.For(3, 89).file == "b3_89.ptx");
        CHECK(r.For(3, 120).Has() && r.For(3, 120).native && r.For(3, 120).file == "b3_120.ptx");
        CHECK(!r.For(3, 86).Has() && !r.For(3, 75).Has());
        CHECK(r.For(1, 120).Has() && !r.For(1, 120).native && r.For(1, 120).file == "b1_86.ptx"); // retargeted as before
        CHECK(!r.For(1, 89).Has() && !r.For(0, 120).Has() && !r.For(0, 89).Has()); // a part with no source is locked
        CHECK(EditableArch(89) && EditableArch(120) && !EditableArch(100) && !EditableArch(0));
    }

    // host_kernels: the manifest word, and which entries belong to a part
    {
        const Recipe base = ParseRecipe("format=1\nname=Base\nhost_kernels=1\n");
        CHECK(base.ok && base.hostKernels && base.basedOn.empty());
        CHECK(!ParseRecipe("format=1\nname=V8\n").hostKernels);
        CHECK(!ParseRecipe("format=1\nname=My Base\nbased_on=Base\nhost_kernels=1\n").ok); // only a shipped pack says it
        const Recipe mine = ParseRecipe("format=1\nname=My Base\nbased_on=Base\nreg.swin_256=128\n");
        CHECK(mine.ok && !mine.hostKernels && mine.regs[4] == 128);
        // a plain set maps plain entries; a host_kernels set the fp8 ones, and neither takes the other's
        CHECK(PartOfEntry(3, "cc_tinlayout_fused_swin_8h_256_8_ds_fp8") == -1);
        CHECK(PartOfEntry(3, "cc_tinlayout_fused_swin_8h_256_8_ds_fp8", true) == 4);
        CHECK(PartOfEntry(3, "cc_tinlayout_fused_swin_8h_256_8_ds", true) == -1);
        CHECK(PartOfEntry(3, "cc_tinlayout_fused_swin_8h_256_8_ds", false) == 4);
        CHECK(PartOfEntry(0, "cc_tinlayout_fused_pre_block_swin_1h_32_1_ds_fp8", true) == 0);
        CHECK(PartOfEntry(0, "cc_tinlayout_fused_post_block_swin_1h_32_fp8_control_mask_full_rect", true) == 0);
        CHECK(PartOfEntry(0, "cc_tinlayout_fused_swin_1h_32_1_upsample_tilesync_fp8", true) == 1);
        CHECK(PartOfEntry(4, "cc_split_swin_16h_qkv_512_fp8", true) == 5);
        CHECK(PartOfEntry(5, "cc_vit_1d_qkv_chained_fp8", true) == 6);
        CHECK(PartOfEntry(6, "cc_dec_input_upsample_1024_512_fp8", true) == -1);
        CHECK(PartOfEntry(6, "cc_cb_clear", true) == -1);
    }

    // the words of a locked part
    {
        CHECK(std::string(HostLockReason(120, 0, true)).empty() && std::string(HostLockReason(89, 3, true)).empty());
        CHECK(std::string(HostLockReason(120, 0, false)).rfind("Locked on RTX 50", 0) == 0);
        CHECK(std::string(HostLockReason(89, 0, false)) == "No source for these kernels on this GPU.");
        CHECK(std::string(HostLockReason(120, 3, false)) == "No source for these kernels on this GPU.");
    }

    // the plan of a host_kernels set: the fp8 kernels of the edited part; the compile cache keys of V7 / V8 are unchanged
    {
        std::vector<KernelInfo> infos = {
            { 3, 120, "cc_tinlayout_fused_swin_8h_256_8_ds", 168, 164, 0, 0 },
            { 3, 120, "cc_tinlayout_fused_swin_8h_256_8_wait", 168, 164, 0, 0 },
            { 3, 120, "cc_tinlayout_fused_swin_8h_256_8_ds_fp8", 168, 164, 0, 0 },
            { 0, 86, "cc_tinlayout_fused_swin_1h_32_1_chained", 168, 164, 0, 0 },
        };
        int regs[kParts] = {};
        auto ptx = [](int) -> unsigned { return 0x1234ABCDu; };
        regs[4] = 128;
        // a plain-kernel set (V7 / V8): the same cache key as before host_kernels existed
        auto jobs = PlanJobs(infos, regs, 120, "cid", ptx);
        CHECK(jobs.size() == 1 && jobs[0].module == 3 && jobs[0].key == "a31fe67b2516b434" && jobs[0].caps.size() == 3);
        CHECK(jobs[0].caps.at("cc_tinlayout_fused_swin_8h_256_8_ds") == 128 &&
              jobs[0].caps.at("cc_tinlayout_fused_swin_8h_256_8_ds_fp8") == 168);
        int r2[kParts] = {};
        r2[1] = 96;
        jobs = PlanJobs(infos, r2, 86, "cid", ptx);
        CHECK(jobs.size() == 1 && jobs[0].module == 0 && jobs[0].key == "e57c7019c635a319");
        // the same report as a host_kernels set: the fp8 entry is the part's, the plain ones are left at their limit
        jobs = PlanJobs(infos, regs, 120, "cid", ptx, nullptr, true);
        CHECK(jobs.size() == 1 && jobs[0].module == 3 && jobs[0].caps.size() == 3);
        CHECK(jobs[0].caps.at("cc_tinlayout_fused_swin_8h_256_8_ds_fp8") == 128 &&
              jobs[0].caps.at("cc_tinlayout_fused_swin_8h_256_8_ds") == 168 &&
              jobs[0].caps.at("cc_tinlayout_fused_swin_8h_256_8_wait") == 168);
        CHECK(jobs[0].key != "a31fe67b2516b434"); // other caps, another file
        // a part with no source gets no job and is named
        std::vector<int> missing;
        jobs = PlanJobs(infos, regs, 120, "cid", [](int) { return 0u; }, &missing, true);
        CHECK(jobs.empty() && missing == std::vector<int> { 4 });
        // the row of a part counts the fp8 kernels for a host_kernels set only
        std::vector<KernelInfo> rows = {
            { 3, 120, "cc_tinlayout_fused_swin_8h_256_8_ds_fp8", 128, 126, 8, 16384, 256 },
            { 3, 120, "cc_tinlayout_fused_swin_8h_256_8_ds", 255, 255, 0, 0, 256 },
        };
        const PartRow host = SummarisePart(rows, 4, 120, true), plain = SummarisePart(rows, 4, 120);
        CHECK(host.any && host.capMax == 128 && host.regsMax == 126 && host.stackMax == 8);
        CHECK(plain.any && plain.capMax == 255);
    }

    // compile plan: only modules with a real change, own caps kept for the other kernels, no PTX = no job
    {
        std::vector<KernelInfo> infos = {
            { 3, 86, "cc_tinlayout_fused_swin_8h_256_8", 255, 255, 0, 0 },
            { 3, 86, "cc_tinlayout_fused_swin_8h_256_8_fp8", 168, 168, 0, 0 },
            { 1, 86, "cc_tinlayout_fused_swin_2h_64_2", 168, 168, 0, 0 },
            { 1, 86, "cc_tinlayout_fused_swin_2h_64_2_fp8", 168, 168, 0, 0 },
            { 0, 86, "cc_tinlayout_fused_pre_block_swin_1h_32_1", 255, 255, 0, 0 },
            { 0, 86, "cc_tinlayout_fused_swin_1h_32_1", 168, 168, 0, 0 },
            { 0, 75, "cc_tinlayout_fused_swin_1h_32_1", 168, 168, 0, 0 },
        };
        int regs[kParts] = {};
        auto ptx = [](int module) -> unsigned { return module == 0 ? 0u : 0x1000u + (unsigned) module; };
        CHECK(PlanJobs(infos, regs, 86, "c1", ptx).empty());
        regs[4] = 255; // the value it already has: no edit
        CHECK(PlanJobs(infos, regs, 86, "c1", ptx).empty());
        regs[4] = 128;
        auto jobs = PlanJobs(infos, regs, 86, "c1", ptx);
        CHECK(jobs.size() == 1 && jobs[0].module == 3 && jobs[0].editedParts == std::vector<int> { 4 });
        if (!jobs.empty())
        {
            CHECK(jobs[0].caps.at("cc_tinlayout_fused_swin_8h_256_8") == 128);
            CHECK(jobs[0].caps.at("cc_tinlayout_fused_swin_8h_256_8_fp8") == 168); // untouched
            CHECK(jobs[0].key.size() == 16);
            // the key follows what changes the output
            regs[4] = 120;
            CHECK(PlanJobs(infos, regs, 86, "c1", ptx)[0].key != jobs[0].key);
            regs[4] = 128;
            CHECK(PlanJobs(infos, regs, 86, "c2", ptx)[0].key != jobs[0].key);
            CHECK(PlanJobs(infos, regs, 86, "c1", [](int) { return 7u; })[0].key != jobs[0].key);
            CHECK(PlanJobs(infos, regs, 86, "c1", ptx)[0].key == jobs[0].key);
        }
        regs[0] = 96; // first + last and Swin 32 live in module 0, which has no PTX here
        regs[1] = 96;
        std::vector<int> missing;
        jobs = PlanJobs(infos, regs, 86, "c1", ptx, &missing);
        CHECK(jobs.size() == 1 && missing.size() == 2);
        regs[0] = regs[1] = 0;
        regs[2] = 96; // module 1, 75 vs 86 are separate: the same part gets the 86 kernels' caps
        jobs = PlanJobs(infos, regs, 86, "c1", ptx);
        CHECK(jobs.size() == 2);
    }

    // cache file: whole-file checks
    {
        const std::vector<uint8_t> cubin(1000, 0x5a);
        const std::string key = "0123456789abcdef", rep = "3|86|x|128|128|0|0\n";
        auto file = PackCache(key, rep, cubin);
        std::string r2;
        std::vector<uint8_t> c2;
        CHECK(ReadCache(file.data(), file.size(), key, r2, c2) && r2 == rep && c2 == cubin);
        CHECK(!ReadCache(file.data(), file.size(), "fedcba9876543210", r2, c2)); // another key
        auto flip = file;
        flip.back() ^= 1;
        CHECK(!ReadCache(flip.data(), flip.size(), key, r2, c2)); // CRC
        CHECK(!ReadCache(file.data(), file.size() - 1, key, r2, c2));
        flip = file;
        flip.push_back(0);
        CHECK(!ReadCache(flip.data(), flip.size(), key, r2, c2));
        flip = file;
        const uint64_t huge = 1ull << 40;
        memcpy(&flip[20], &huge, 8);
        CHECK(!ReadCache(flip.data(), flip.size(), key, r2, c2));
        CHECK(!ReadCache(file.data(), 10, key, r2, c2));
        flip = file;
        flip[0] = 'X';
        CHECK(!ReadCache(flip.data(), flip.size(), key, r2, c2));
    }

    // container edit: one architecture's entry replaced, the others byte for byte
    {
        const auto e75 = MakeCubin({ { "a", 10, 10, 0, 0 } });
        const auto e86 = MakeCubin({ { "a", 20, 20, 0, 0 } });
        const auto fresh = MakeCubin({ { "a", 30, 30, 8, 0 }, { "b", 5, 0, 0, 0 } });
        const auto box = MakeContainer({ { 75, e75 }, { 86, e86 } });
        std::vector<uint8_t> out;
        std::string why;
        CHECK(ReplaceElfEntry(box.data(), box.size(), 86, fresh.data(), fresh.size(), out, why));
        uint64_t len = 0;
        memcpy(&len, out.data() + 8, 8);
        CHECK(len + 0x10 == out.size());
        // entry 75 unchanged
        CHECK(memcmp(out.data() + 0x10, box.data() + 0x10, 0x40 + (e75.size() + 7) / 8 * 8) == 0);
        // entry 86: plain flag, size fields, content
        const size_t at = 0x10 + 0x40 + (e75.size() + 7) / 8 * 8;
        uint64_t psz, flags, dsz;
        uint32_t csz;
        memcpy(&psz, &out[at + 8], 8);
        memcpy(&csz, &out[at + 16], 4);
        memcpy(&flags, &out[at + 0x28], 8);
        memcpy(&dsz, &out[at + 0x38], 8);
        CHECK(psz == (fresh.size() + 7) / 8 * 8 && csz == 0 && (flags & 0x8000) == 0 && (flags & 0x41) == 0x41 &&
              dsz == fresh.size());
        CHECK(memcmp(&out[at + 0x40], fresh.data(), fresh.size()) == 0);
        CHECK(at + 0x40 + psz == out.size());
        // the new container reads back
        std::vector<KernelInfo> v;
        CHECK(ReadCubin(&out[at + 0x40], fresh.size(), v, why) && v.size() == 2);
        // no code for the architecture, damaged containers
        CHECK(!ReplaceElfEntry(box.data(), box.size(), 120, fresh.data(), fresh.size(), out, why));
        CHECK(!ReplaceElfEntry(box.data(), box.size() - 3, 86, fresh.data(), fresh.size(), out, why));
        auto bad = box;
        const uint32_t hs = 0x7fffffff;
        memcpy(&bad[0x10 + 4], &hs, 4);
        CHECK(!ReplaceElfEntry(bad.data(), bad.size(), 86, fresh.data(), fresh.size(), out, why));
        bad = box;
        bad[0] = 0;
        CHECK(!ReplaceElfEntry(bad.data(), bad.size(), 86, fresh.data(), fresh.size(), out, why));
    }

    // PTX edits: the cap of the named entries, an entry without one gets one, others untouched
    {
        const std::string ptx =
            ".version 9.3\n.target sm_86\n.address_size 64\n\n"
            ".visible .entry kern_a(\n.param .b64 p\n)\n.maxnreg 168\n{\n.reg .b32 %r<4>;\n}\n"
            ".visible .entry kern_b(\n.param .b64 p\n)\n{\n.reg .b32 %r<4>;\n}\n"
            ".entry kern_c(\n.param .b64 p\n)\n.maxnreg 255\n{\n}\n";
        const auto edited = ApplyCaps(ptx, { { "kern_a", 128 }, { "kern_b", 96 } });
        CHECK(edited.find("kern_a(\n.param .b64 p\n)\n.maxnreg 128\n{") != std::string::npos);
        CHECK(edited.find("kern_b(\n.param .b64 p\n)\n.maxnreg 96\n{") != std::string::npos);
        CHECK(edited.find("kern_c(\n.param .b64 p\n)\n.maxnreg 255\n{") != std::string::npos);
        CHECK(edited.find("168") == std::string::npos);
        CHECK(ApplyCaps(ptx, {}) == ptx);
        CHECK(ApplyCaps(ptx, { { "kern_a", 168 }, { "kern_c", 255 } }) == ptx); // same values: same text
        const auto t = RetargetTo120(ptx);
        CHECK(t.find(".target sm_120") != std::string::npos && t.find(".version 9.4") != std::string::npos &&
              t.find("sm_86") == std::string::npos);
        CHECK(RetargetTo120(".target sm_75\n") == ".target sm_75\n");
    }

    // The Parts card's "Show numbers for" view and the "same kernels" line read the report lines per architecture: V7b and
    // V7c differ in Swin 256 on sm_86 (255 against 128) and are the same on sm_120. Small sample text, not the real pack.
    {
        auto line = [](int arch, int cap, int regs, int threads)
        {
            KernelInfo k;
            k.module = 3;
            k.arch = arch;
            k.entry = "cc_tinlayout_fused_swin_8h_256_1";
            k.cap = cap;
            k.regs = regs;
            k.threads = threads;
            k.smem = 16384;
            return ReportLine(k);
        };
        const std::string v7b = line(75, 255, 200, 256) + line(86, 255, 255, 256) + line(120, 128, 128, 256);
        const std::string v7c = line(75, 255, 200, 256) + line(86, 128, 128, 256) + line(120, 128, 128, 256);
        std::vector<KernelInfo> b, c;
        CHECK(ParseReport(v7b, b) && ParseReport(v7c, c));
        auto row = [&](const std::vector<KernelInfo>& infos, int arch) { return SummarisePart(infos, 4, arch); };
        CHECK(row(b, 86).any && row(c, 86).any);
        CHECK(row(b, 86).capMax == 255 && row(c, 86).capMax == 128);
        CHECK(row(b, 120).capMax == row(c, 120).capMax && row(b, 120).regsMax == row(c, 120).regsMax);
        CHECK(row(b, 75).capMax == row(c, 75).capMax);
        // the fingerprint the menu line uses: the report lines of one architecture
        auto lines = [](const std::vector<KernelInfo>& infos, int arch)
        {
            std::string s;
            for (const auto& k : infos)
                if (k.arch == arch)
                    s += ReportLine(k);
            return Fnv64(s);
        };
        CHECK(lines(b, 86) != lines(c, 86));
        CHECK(lines(b, 120) == lines(c, 120));
        // blocks are known for every architecture the page can show
        CHECK(row(c, 75).blocks > 0 && row(c, 86).blocks > 0 && row(c, 120).blocks > 0);
        CHECK(row(c, 86).blocks >= row(b, 86).blocks); // fewer registers: no fewer blocks
        CHECK(!row(c, 61).any);                         // an architecture the report has nothing for: no row
    }
    // reg.<part>=as86 / as75 / as120: every kernel entry of the part gets the limit the same entry has on that
    // architecture in the parent's report (a part that is mixed there stays mixed); a missing entry keeps its own
    {
        const auto r = ParseRecipe("format=1\nname=My V8c\nbased_on=V8c\nreg.swin_256=as86\nreg.vit=as75\nreg.swin_64=as120\n");
        CHECK(r.ok && r.src[4] == 86 && r.src[6] == 75 && r.src[2] == 120);
        CHECK(r.regs[4] == 0 && r.HasEdits());
        const auto ada = ParseRecipe("format=1\nname=My Base\nbased_on=Base\nreg.vit=as89\n");
        CHECK(ada.ok && ada.src[6] == 89 && ada.regs[6] == 0);
        CHECK(!ParseRecipe("format=1\nname=a\nbased_on=V8c\nreg.vit=as99\n").ok);
        CHECK(!ParseRecipe("format=1\nname=a\nbased_on=V8c\nreg.vit=AS86\n").ok);
        // a number after a source replaces it, and the other way round
        const auto o = ParseRecipe("format=1\nname=a\nbased_on=V8c\nreg.vit=as86\nreg.vit=128\n");
        CHECK(o.ok && o.regs[6] == 128 && o.src[6] == 0);
        const auto o2 = ParseRecipe("format=1\nname=a\nbased_on=V8c\nreg.vit=128\nreg.vit=as86\n");
        CHECK(o2.ok && o2.regs[6] == 0 && o2.src[6] == 86);

        auto entry = [](int arch, const char* name, int cap, int threads)
        {
            KernelInfo k;
            k.module = 3;
            k.arch = arch;
            k.entry = name;
            k.cap = cap;
            k.regs = cap;
            k.threads = threads;
            return k;
        };
        // two Swin 256 entries: on sm_86 one is 255 and one 128 (mixed), on sm_120 both 128; a third only exists on 120
        std::vector<KernelInfo> infos = { entry(86, "cc_x_swin_8h_256_a", 255, 256), entry(86, "cc_x_swin_8h_256_b", 128, 256),
                                          entry(120, "cc_x_swin_8h_256_a", 128, 256), entry(120, "cc_x_swin_8h_256_b", 128, 256),
                                          entry(120, "cc_x_swin_8h_256_c", 96, 256), entry(75, "cc_x_swin_8h_256_a", 200, 256),
                                          entry(75, "cc_x_swin_8h_256_b", 200, 256) };
        auto ptx = [](int) { return 11u; };
        int regs[kParts] = {}, src[kParts] = {};
        // as sm_86 on sm_120: a gets 255 (was 128), b stays 128 (same): mixed; c has no entry on sm_86 and keeps 96
        src[4] = 86;
        auto jobs = PlanJobs(infos, regs, src, 120, "c1", ptx);
        CHECK(jobs.size() == 1 && jobs[0].module == 3 && jobs[0].caps.size() == 3);
        CHECK(jobs[0].caps["cc_x_swin_8h_256_a"] == 255 && jobs[0].caps["cc_x_swin_8h_256_b"] == 128 &&
              jobs[0].caps["cc_x_swin_8h_256_c"] == 96);
        CHECK(jobs[0].editedParts.size() == 1 && jobs[0].editedParts[0] == 4);
        // as sm_75: both 200
        src[4] = 75;
        jobs = PlanJobs(infos, regs, src, 120, "c1", ptx);
        CHECK(jobs.size() == 1 && jobs[0].caps["cc_x_swin_8h_256_a"] == 200 && jobs[0].caps["cc_x_swin_8h_256_b"] == 200 &&
              jobs[0].caps["cc_x_swin_8h_256_c"] == 96);
        // the cache key follows the per-entry limits, and a source equal to this GPU's architecture is no edit
        const auto key75 = jobs[0].key;
        src[4] = 86;
        CHECK(PlanJobs(infos, regs, src, 120, "c1", ptx)[0].key != key75);
        src[4] = 120;
        CHECK(PlanJobs(infos, regs, src, 120, "c1", ptx).empty());
        // asking for what the kernels already have on this GPU is no compile: sm_86's mixed limits as themselves
        src[4] = 86;
        CHECK(PlanJobs(infos, regs, src, 86, "c1", ptx).empty());
        // the same limits as a number give the same key as the source that resolves to them
        src[4] = 75;
        int plain[kParts] = {};
        plain[4] = 200;
        int none[kParts] = {};
        const auto viaSrc = PlanJobs(infos, regs, src, 120, "c1", ptx);
        const auto viaNumber = PlanJobs(infos, plain, none, 120, "c1", ptx);
        CHECK(viaSrc.size() == 1 && viaNumber.size() == 1 && viaSrc[0].key != viaNumber[0].key); // c: 96 vs 200
        // a number overrides the source for that part only
        regs[4] = 80;
        src[4] = 86;
        jobs = PlanJobs(infos, regs, src, 120, "c1", ptx);
        CHECK(jobs.size() == 1 && jobs[0].caps["cc_x_swin_8h_256_a"] == 80 && jobs[0].caps["cc_x_swin_8h_256_c"] == 80);
        CHECK(CapOnArch(infos, 3, "cc_x_swin_8h_256_c", 86) == 0 && CapOnArch(infos, 3, "cc_x_swin_8h_256_a", 75) == 200);
    }

    // ptx_close.<module>=1 marks a module whose source rebuilds close, not exact, kernels
    {
        PtxRefs refs;
        const std::string text = "ptx_dir=..\\ptx\nptx.3.86=a.ptx|10|AB\nptx_close.3=1\nptx_close.9=1\nptx_close.2=0\n";
        CHECK(ParsePtxRefs(text, refs));
        CHECK(refs.close[3] && !refs.close[2] && !refs.close[0]);
    }
    CHECK(EditableArch(75) && EditableArch(86) && EditableArch(120));
    CHECK(EditableArch(89) && !EditableArch(0) && !EditableArch(61));

    // Two starts with one good module (A) and one that never compiles (B)
    {
        // start 1: nothing is known, both are queued, nothing applies yet
        ApplyPlan s1 = PlanApply({ JobStatus::Unknown, JobStatus::Unknown });
        CHECK(s1.use.empty() && s1.build.size() == 2 && s1.pending);
        // while B is still compiling at start 2, A's cached kernels apply at once (they are not held back)
        ApplyPlan s2a = PlanApply({ JobStatus::Cached, JobStatus::Pending });
        CHECK(s2a.use.size() == 1 && s2a.use[0] == 0 && s2a.build.empty() && s2a.pending && s2a.failed.empty());
        ApplyPlan s2b = PlanApply({ JobStatus::Cached, JobStatus::Unknown });
        CHECK(s2b.use.size() == 1 && s2b.build.size() == 1 && s2b.build[0] == 1 && s2b.pending);
        // B's failure is on disk after start 1: start 2 applies A, leaves B out with its message, queues nothing
        ApplyPlan s2 = PlanApply({ JobStatus::Cached, JobStatus::FailedBefore });
        CHECK(s2.use.size() == 1 && s2.failed.size() == 1 && s2.failed[0] == 1 && s2.build.empty() && !s2.pending);
        // all failed: nothing applies, nothing waits
        ApplyPlan s3 = PlanApply({ JobStatus::FailedBefore, JobStatus::FailedBefore });
        CHECK(s3.use.empty() && s3.failed.size() == 2 && !s3.pending);
        // the failure record on disk round-trips, and anything else is not one
        std::string why;
        CHECK(ParseFailure(PackFailure("the compiler refused it"), why) && why == "the compiler refused it");
        CHECK(!ParseFailure("not a record", why));
        CHECK(!ParseFailure(std::string("kfail1\n") + std::string(700, 'x'), why));
        CHECK(PackFailure("a\r\nb").find('\r') == std::string::npos);
    }

    // G1: edits on a part without a source keep the others; the note names the parts
    {
        std::vector<KernelInfo> infos;
        infos.push_back({ 0, 120, "cc_tinlayout_fused_swin_1h_32_1_fp8", 168, 168, 0, 0, 0 });
        infos.push_back({ 3, 120, "cc_tinlayout_fused_swin_8h_256_1_fp8", 128, 128, 0, 0, 0 });
        int regs[kParts] = {};
        for (int p = 0; p < kParts; p++)
            if (kPartDefs[p].module == 0 || kPartDefs[p].module == 3)
                regs[p] = 96;
        std::vector<int> noPtx;
        const auto jobs = PlanJobs(infos, regs, 120, "c", [](int m) { return m == 3 ? 0x1234u : 0u; }, &noPtx, true);
        CHECK(jobs.size() == 1 && jobs[0].module == 3);
        CHECK(!noPtx.empty());
        for (int p : noPtx)
            CHECK(kPartDefs[p].module == 0);
        const std::string one = NoSourceNote({ 0 });
        CHECK(one.find("Kept the old value: ") == 0 && one.find("cannot be edited in this set") != std::string::npos);
        CHECK(NoSourceNote({ 0, 1 }).find(" and ") != std::string::npos);
    }
    // G5: why a set has nothing to show on this GPU
    CHECK(NoKernelsNote(true, 86) == "Base's kernels can be edited on RTX 40 and RTX 50 only.");
    CHECK(NoKernelsNote(false, 89).find("RTX 40") != std::string::npos);
    CHECK(NoKernelsNote(false, 0).find("this GPU") != std::string::npos);
    // G4: which model DLL a pack was made for
    {
        const std::string pack = "format=1\nname=Base\nbase_size_of_image=100\nbase_time_date_stamp=7\nbase_checksum=0\n";
        const BaseId id = ParseBaseId(pack);
        CHECK(id.known && id.size == 100 && id.stamp == 7 && id.checksum == 0);
        CHECK(!ParseBaseId("format=1\nname=Base\n").known);
        BaseId model;
        CHECK(PackFitsModel(id, model) == PackFit::Fits); // the model is not read yet: the forwarder decides at the create
        model = { true, 100, 7, 0 };
        CHECK(PackFitsModel(id, model) == PackFit::Fits);
        model.stamp = 8;
        CHECK(PackFitsModel(id, model) == PackFit::OtherDll);
        // a pack without the base_* lines fits nothing, whether or not the model is known (one rule for page + forwarder)
        const BaseId none = ParseBaseId("format=1\nname=Base\nbase_size_of_image=100\n"); // incomplete = unknown
        CHECK(!none.known);
        CHECK(PackFitsModel(none, BaseId {}) == PackFit::NoIdentity);
        CHECK(PackFitsModel(none, { true, 100, 7, 0 }) == PackFit::NoIdentity);
        CHECK(std::string(PackFitNote(PackFit::NoIdentity)).find("Kernels kit") != std::string::npos);
        CHECK(std::string(PackFitNote(PackFit::Fits)).empty());
    }
    // Kernels kit: the host table. The compat build and the signed NVIDIA 310.9.16 are both hosts of a Base pack, with their
    // own container tables; a pack names exactly one of them, and only the compat build hosts the shipped sets.
    {
        const HostImage* compat = FindHostImage(276271104, 1790318716, 0);
        const HostImage* stock = FindHostImage(266530816, 1790318716, 266450371);
        CHECK(compat && stock && compat != stock);
        CHECK(compat->shippedSets && !stock->shippedSets);
        CHECK(compat->sites[0].target == 0x0fe2f000 && compat->sites[0].size == 0x272c20);
        CHECK(compat->sites[6].target == 0x10756940 && compat->sites[6].size == 0x218d8);
        CHECK(stock->sites[0].target == 0x1106d0 && stock->sites[0].size == 0xcd7f8);
        CHECK(stock->sites[6].target == 0x45f280 && stock->sites[6].size == 0x112c0);
        for (int k = 0; k < 7; k++)
            CHECK(compat->sites[k].target != stock->sites[k].target && compat->sites[k].size != stock->sites[k].size);
        CHECK(!FindHostImage(276271104, 1790318716, 266450371)); // the checksum is part of the identity
        CHECK(!FindHostImage(266530816, 1790318717, 266450371));
        CHECK(!FindHostImage(1, 2, 3));
        // what the kit writes for each (kit_core.h SetText) names that image
        const std::string stockPack = "format=1\nname=Base\nhost_kernels=1\nbase_size_of_image=266530816\n"
                                      "base_time_date_stamp=1790318716\nbase_checksum=266450371\n";
        const std::string compatPack = "format=1\nname=Base\nhost_kernels=1\nbase_size_of_image=276271104\n"
                                       "base_time_date_stamp=1790318716\nbase_checksum=0\n";
        auto fit = [](const HostImage& h, const std::string& pack) { return PackFitsModel(ParseBaseId(pack), HostBaseId(h)); };
        CHECK(fit(*stock, stockPack) == PackFit::Fits && fit(*compat, stockPack) == PackFit::OtherDll);
        CHECK(fit(*compat, compatPack) == PackFit::Fits && fit(*stock, compatPack) == PackFit::OtherDll);
        CHECK(fit(*stock, "format=1\nname=Base\n") == PackFit::NoIdentity); // no identity lines: refused, and why
    }
    // RangeReadable: a range over several regions (a copy-on-write section) is readable when every region is; one
    // unreadable region, a hole or a region that does not move on fails
    {
        std::vector<MemRegion> map = { { (const unsigned char*) 0x1000, 0x1000, true },
                                       { (const unsigned char*) 0x2000, 0x1000, true },
                                       { (const unsigned char*) 0x3000, 0x1000, false },
                                       { (const unsigned char*) 0x5000, 0x1000, true } };
        auto query = [&](const unsigned char* at, MemRegion& r)
        {
            for (const MemRegion& m : map)
                if (at >= m.base && at < m.base + m.size)
                {
                    r = m;
                    return true;
                }
            return false;
        };
        auto at = [](size_t a) { return (const void*) a; };
        CHECK(RangeReadable(at(0x1000), 0x1000, query));         // one region, exactly
        CHECK(RangeReadable(at(0x1800), 0x1000, query));         // across two regions
        CHECK(RangeReadable(at(0x1000), 0x2000, query));         // all of two
        CHECK(!RangeReadable(at(0x1000), 0x2001, query));        // one byte into the unreadable region
        CHECK(!RangeReadable(at(0x3800), 1, query));             // starts in it
        CHECK(!RangeReadable(at(0x4000), 1, query));             // a hole
        CHECK(!RangeReadable(at(0x2800), 0x3000, query));        // reaches the hole through the unreadable one
        CHECK(RangeReadable(at(0x9000), 0, query));              // nothing to read
        CHECK(!RangeReadable(at(0x1000), 1, [](const unsigned char*, MemRegion& r)
                             {
                                 r = { (const unsigned char*) 0x1000, 0, true }; // a region that does not cover the address
                                 return true;
                             }));
        CHECK(!RangeReadable(at(0x1000), 0x2000, [](const unsigned char* a, MemRegion& r)
                             {
                                 r = { a, 0x10, true }; // a region that ends where it starts moving: still progresses
                                 return a < (const unsigned char*) 0x1100;
                             })); // runs into a hole after a few steps
    }
    // G8: the DLL's containers are checked by CRC32 before any is spliced
    {
        std::string text = "format=1\n";
        unsigned crc[7] = {};
        CHECK(!ParseContainerCrcs(text, crc));
        for (int k = 0; k < 6; k++)
            text += "container." + std::to_string(k) + "=0000000" + std::to_string(k + 1) + "\n";
        CHECK(!ParseContainerCrcs(text, crc)); // one missing = unusable
        text += "container.6=DEADBEEF\r\n";
        CHECK(ParseContainerCrcs(text, crc) && crc[0] == 1 && crc[5] == 6 && crc[6] == 0xDEADBEEFu);
    }
    // G8: the patch list of a set that runs the DLL's own kernels
    {
        bool replaced[7] = {};
        const PatchSites none = PlanPatchSites(true, replaced);
        CHECK(none.renameCalls == 0 && none.sites.empty());
        replaced[3] = replaced[5] = true;
        const PatchSites two = PlanPatchSites(true, replaced);
        CHECK(two.renameCalls == 0 && two.sites.size() == 4);
        int leas = 0, sizes = 0;
        for (const auto& s : two.sites)
        {
            CHECK(s.module == 3 || s.module == 5);
            (s.lea ? leas : sizes)++;
        }
        CHECK(leas == 2 && sizes == 2); // a lea and a size for each replaced module
        bool all[7] = { true, true, true, true, true, true, true };
        const PatchSites plain = PlanPatchSites(false, all);
        CHECK(plain.renameCalls == 2 && plain.sites.size() == 14);
    }

    // A pack without a compiler says so in plain words, not "did not compile at N registers"
    {
        const std::string note = CompilerMissingNote();
        CHECK(note.find("compiler is missing") != std::string::npos && note.find("did not compile") == std::string::npos);
        CHECK(note.rfind("Kept the old value: ", 0) == 0);
    }

    if (failures)
        printf("%d FAILED\n", failures);
    else
        printf("nr_kernel_regs_smoke: all passed\n");
    return failures ? 1 : 0;
}
