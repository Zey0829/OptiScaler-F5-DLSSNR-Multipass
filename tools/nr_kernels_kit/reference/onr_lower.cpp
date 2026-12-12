// Runs openNR's compat-fp16 PTX lowering (github.com/clshortfuse/openNR, MIT) on the original PTX of each fatbin module
// WITHOUT needing the CUDA 13.3 toolkit: openNR's own `sources` command extracts the PTX with cuobjdump 13.3.29, which is not
// installed here. The PTX comes instead from fbx.py's extraction of the same DLL (BASE_<offset>_ptx120.bin); cuobjdump's text is that
// with the trailing NUL dropped and CRLF line ends, which is checked against the recipe's own hash for the modules that keep PTX.
//
// Nothing NVIDIA-derived is stored here: the tool reads the PTX files you point it at and writes generated PTX into a new directory.
//
// Build (from a VS x64 prompt), OPENNR = the openNR checkout:
//   cl /nologo /std:c++20 /EHsc /utf-8 /W4 /DNOMINMAX /DWIN32_LEAN_AND_MEAN /I%OPENNR%\src /I%OPENNR%\external\json onr_lower.cpp bcrypt.lib
// Run:
//   onr_lower.exe <openNR root> <dir with BASE_<offset>_ptx120.bin> <new output dir> [--original]
// Writes module_NNN/{approximate.ptx, module.sm_75.generated.ptx, module.sm_86.generated.ptx, module.sm_89.generated.ptx,
// module.sm_89.async.ptx, module.sm_89.async_noffp.ptx} (with --original also module_NNN/original.crlf.ptx). The async files are our
// variant of the Ada lowering that keeps TMA bulk copies asynchronous (LowerOriginalPtxForAdaAsync below); async_noffp leaves the
// split-Swin ffwd_proj kernels blocking (bimodal 1.7x slowdown per process in the sm_120 stand-in replay, 2026-09-28).
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "architectures.hpp"
#include "io.hpp"
#include "transforms.hpp"

using namespace opennr;
using Json = nlohmann::json;

static std::string ToCrlf(std::string ptx)
{
    while (!ptx.empty() && ptx.back() == '\0')
        ptx.pop_back();

    std::string out;
    out.reserve(ptx.size() + ptx.size() / 30);

    for (size_t i = 0; i < ptx.size(); ++i)
    {
        if (ptx[i] == '\r' && i + 1 < ptx.size() && ptx[i + 1] == '\n')
            continue;

        if (ptx[i] == '\n')
            out += '\r';

        out += ptx[i];
    }

    return out;
}

// openNR's LowerOriginalPtxForAda with one change: each bulk copy's lane copies end in `cp.async.mbarrier.arrive` on the copy's
// own mbarrier (as openNR's Ampere lowering does) instead of `commit_group; wait_group 0`, so the copy runs in the background and the
// kernel's existing mbarrier wait is where it waits for the data, like the TMA original. Without .noinc the arrive adds its own
// pending count, so the barrier's thread count stays right whether a warp copies or takes the zero-fill branch.
// Entries whose name contains one of `keep_sync` keep openNR's blocking copy (commit + wait_group 0).
static std::string LowerOriginalPtxForAdaAsync(std::string original_ptx, const std::vector<std::string>& keep_sync = {})
{
    auto lowered_ptx = Replace(original_ptx, "\r\n", "\n");
    lowered_ptx = internal::RetargetPtx(lowered_ptx, "sm_120", "sm_89");
    lowered_ptx = internal::LowerWarpLeaderElection(lowered_ptx, internal::CompatibilityTarget::ADA);
    constexpr int BYTES_PER_WARP_COPY = 32 * 16;
    const std::string_view bulk_copy_source_snapshot = lowered_ptx;
    lowered_ptx = Rewrite(
        lowered_ptx,
        R"(cp\.async\.bulk\.shared::cta\.global\.mbarrier::complete_tx::bytes \[(%r\d+)\], \[(%rd\d+)\], (%r\d+), \[(%r\d+)\];)",
        [&](const std::cmatch& match)
        {
            const auto entry_start = bulk_copy_source_snapshot.rfind(".visible .entry ", match.position());
            const auto preceding_entry_ptx = bulk_copy_source_snapshot.substr(entry_start, match.position() - entry_start);
            const std::regex size_assignments(
                std::format("(?:^|\\n)mov\\.b32 {}, ([1-9][0-9]*);(?=\\n|$)", StringViewFromCsubMatch(match[3])));
            int copy_size_bytes = 0;

            for (auto it = std::cregex_iterator(preceding_entry_ptx.data(), preceding_entry_ptx.data() + preceding_entry_ptx.size(),
                                                size_assignments);
                 it != std::cregex_iterator(); ++it)
            {
                copy_size_bytes = std::stoi(std::string(StringViewFromCsubMatch((*it)[1])));
            }

            if (copy_size_bytes == 0 || copy_size_bytes % BYTES_PER_WARP_COPY != 0)
                throw std::runtime_error(std::format("Ada copy size must be a positive multiple of {} bytes", BYTES_PER_WARP_COPY));

            std::string replacement = "{\n.reg .b32 ADA_LANE, ADA_OFFSET, ADA_DESTINATION;\n.reg .b64 ADA_OFFSET_64, ADA_SOURCE;\n"
                                      "mov.u32 ADA_LANE, %laneid;\nshl.b32 ADA_OFFSET, ADA_LANE, 4;\n";

            for (int copy_offset = 0; copy_offset < copy_size_bytes; copy_offset += BYTES_PER_WARP_COPY)
            {
                replacement += std::format("add.u32 ADA_DESTINATION, {}, ADA_OFFSET;\ncvt.u64.u32 ADA_OFFSET_64, ADA_OFFSET;\n"
                                           "add.u64 ADA_SOURCE, {}, ADA_OFFSET_64;\ncp.async.ca.shared.global [ADA_DESTINATION], [ADA_SOURCE], 16;",
                                           StringViewFromCsubMatch(match[1]), StringViewFromCsubMatch(match[2]));

                if (copy_offset + BYTES_PER_WARP_COPY < copy_size_bytes)
                    replacement += std::format("\nadd.u32 ADA_OFFSET, ADA_OFFSET, {};\n", BYTES_PER_WARP_COPY);
            }

            const auto name_start = entry_start + std::string_view(".visible .entry ").size();
            const auto entry_name = bulk_copy_source_snapshot.substr(name_start, bulk_copy_source_snapshot.find('(', name_start) - name_start);

            for (const auto& keep : keep_sync)
            {
                if (entry_name.find(keep) != std::string_view::npos)
                    return replacement + "\ncp.async.commit_group;\ncp.async.wait_group 0;\n}";
            }

            return replacement + std::format("\ncp.async.mbarrier.arrive.shared.b64 [{}];\n}}", StringViewFromCsubMatch(match[4]));
        });
    lowered_ptx = internal::RemoveBulkCopyTransactionExpectation(lowered_ptx);
    lowered_ptx = internal::LowerBarrierArrival(lowered_ptx);
    lowered_ptx = internal::LowerBarrierWaitForAda(lowered_ptx);
    lowered_ptx = internal::LowerVectorHalfReduction(lowered_ptx, internal::CompatibilityTarget::ADA);
    lowered_ptx = internal::AddAcquireSemanticsToGpuReleaseFence(lowered_ptx);
    lowered_ptx = internal::LowerSignedMinimumWithRelu(lowered_ptx);
    return lowered_ptx;
}

static void WriteFile(const fs::path& path, const std::string& bytes)
{
    std::ofstream file(path, std::ios::binary);
    file.write(bytes.data(), (std::streamsize) bytes.size());
}

int main(int argc, char** argv)
{
    try
    {
        if (argc < 4)
        {
            std::puts("onr_lower <openNR root> <ptx dir> <new output dir> [--original] [--fences] [--no-caps]");
            return 2;
        }

        const fs::path root = argv[1];
        const fs::path ptxDir = argv[2];
        const fs::path out = argv[3];
        bool keepOriginal = false, fences = false, noCaps = false;
        for (int i = 4; i < argc; ++i)
        {
            const std::string a = argv[i];
            if (a == "--original") keepOriginal = true;
            else if (a == "--fences") fences = true;     // 310.9.16: openNR's StrengthenGpuAcquireFences (fence.acquire.gpu -> fence.acq_rel.gpu)
            else if (a == "--no-caps") noCaps = true;    // 310.9.16: its recipe has no register-cap overrides (310.8's caps assume .maxnreg 168)
            else throw std::runtime_error("unknown option " + a);
        }

        if (fs::exists(out))
            throw std::runtime_error("Output must be a new directory");

        const Json recipe = Json::parse(Read(root / "profiles/compat-fp16-recipe.json"));
        int mismatches = 0;

        for (const auto& module : recipe.at("modules"))
        {
            const int index = module.at("index");
            char name[64];
            std::snprintf(name, sizeof name, "BASE_%08x_ptx120.bin", (unsigned) module.at("offset").get<size_t>());
            std::string original = ToCrlf(Read(ptxDir / name));

            for (const auto& source : module.at("files"))
            {
                if (source.at("kind") == "ptx" && Hash(original) != source.at("sha256").get<std::string>())
                {
                    std::printf("module %d: original PTX hash differs from the recipe's\n", index);
                    ++mismatches;
                }
            }

            const fs::path dir = out / std::format("module_{:03}", index);
            fs::create_directories(dir);

            if (keepOriginal)
                WriteFile(dir / "original.crlf.ptx", original);

            if (fences)
            {
                size_t at = 0;
                const std::string from = "fence.acquire.gpu;", to = "fence.acq_rel.gpu;";
                while ((at = original.find(from, at)) != std::string::npos) { original.replace(at, from.size(), to); at += to.size(); }
            }

            std::vector<RegisterCapOverride> approximateCaps;

            for (const auto& cap : noCaps ? Json::array() : module.value("approximate_register_caps", Json::array()))
                approximateCaps.push_back({ cap.at("entry"), cap.at("expected"), cap.at("replacement") });

            const auto approximate = GenerateApproximatePtx(original, approximateCaps);
            WriteFile(dir / "approximate.ptx", approximate);

            for (const auto& source : module.at("compile"))
            {
                const int sm = source.at("sm");
                std::vector<RegisterCapOverride> caps;

                for (const auto& cap : noCaps ? Json::array() : source.value("register_caps", Json::array()))
                    caps.push_back({ cap.at("entry"), cap.at("expected"), cap.at("replacement") });

                const auto generated = LowerApproximatePtx(approximate, sm, caps);
                WriteFile(dir / std::format("module.sm_{}.generated.ptx", sm), generated);
                std::printf("module %2d sm_%d  %9zu bytes  %s  (recipe %s)\n", index, sm, generated.size(),
                            Hash(generated).substr(0, 8).c_str(), source.at("sha256").get<std::string>().substr(0, 8).c_str());
            }

            WriteFile(dir / "module.sm_89.generated.ptx", LowerOriginalPtxForAda(original));
            WriteFile(dir / "module.sm_89.async.ptx", LowerOriginalPtxForAdaAsync(original));
            WriteFile(dir / "module.sm_89.async_noffp.ptx", LowerOriginalPtxForAdaAsync(original, { "ffwd_proj" }));
        }

        std::printf("done, %d original-PTX hash mismatches\n", mismatches);
        return mismatches == 0 ? 0 : 1;
    }
    catch (const std::exception& e)
    {
        std::fprintf(stderr, "%s\n", e.what());
        return 1;
    }
}
