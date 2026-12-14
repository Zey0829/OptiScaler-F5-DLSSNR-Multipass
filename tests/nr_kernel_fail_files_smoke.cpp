// x64 MSVC: cl /std:c++20 /EHsc /W4 /WX /O2 tests/nr_kernel_fail_files_smoke.cpp
// The compile failures the worker keeps on disk (cache\<key>.fail): which failures are kept, and that Try again clears
// them in a fresh process (nothing ran yet, so the worker's own folder is not known) while a switch flip does not.
#include "../OptiScaler/dlssnr/forwarder/kernel_regs_worker.h"

#include <cstdio>
#include <filesystem>
#include <fstream>

namespace fs = std::filesystem;
static int failures = 0;
#define CHECK(x)                                                                                                       \
    do                                                                                                                 \
    {                                                                                                                  \
        if (!(x))                                                                                                      \
        {                                                                                                              \
            std::printf("FAIL line %d: %s\n", __LINE__, #x);                                                           \
            failures++;                                                                                                \
        }                                                                                                              \
    } while (0)

static void Touch(const fs::path& p, const std::string& text)
{
    std::ofstream(p, std::ios::binary) << text;
}

int main()
{
    // Which failures are worth keeping
    CHECK(ksetregs::WorthKeeping("the compiler refused it"));
    CHECK(ksetregs::WorthKeeping("the compiled kernels do not match the source"));
    CHECK(!ksetregs::WorthKeeping("the compiler could not be started"));
    CHECK(!ksetregs::WorthKeeping("the compiler took too long"));
    CHECK(!ksetregs::WorthKeeping("the kernel source is missing or damaged"));
    CHECK(!ksetregs::WorthKeeping("the compiler is missing (nr_kernels\\compiler\\ptxas.exe)"));
    CHECK(!ksetregs::WorthKeeping("out of memory while compiling"));
    CHECK(!ksetregs::WorthKeeping("the cache folder cannot be written"));
    CHECK(!ksetregs::WorthKeeping("no thread for the compiler"));

    const fs::path root = fs::temp_directory_path() / "nr_kernel_fail_files_smoke";
    std::error_code ec;
    fs::remove_all(root, ec);
    fs::create_directories(root / "cache");
    const std::string pack = ksetregs::PackFailure("the compiler refused it");
    Touch(root / "cache" / "aaaa.fail", pack);
    Touch(root / "cache" / "bbbb.fail", pack);
    Touch(root / "cache" / "cccc.bin", "cache file");

    // A fresh process: the worker never ran, g_cacheRoot is empty. A switch flip forgets the in-memory failures only.
    CHECK(nrkregs::g_cacheRoot.empty());
    nrkregs::ForgetFailed();
    CHECK(fs::exists(root / "cache" / "aaaa.fail") && fs::exists(root / "cache" / "bbbb.fail"));
    std::string why;
    CHECK(nrkregs::FailureRead(root.wstring(), "aaaa", why) && why == "the compiler refused it");

    // Try again, with the root taken from the chosen set's folder: the .fail files go, the cache files stay
    nrkregs::DeleteFailureFiles(root.wstring());
    CHECK(!fs::exists(root / "cache" / "aaaa.fail") && !fs::exists(root / "cache" / "bbbb.fail"));
    CHECK(fs::exists(root / "cache" / "cccc.bin"));
    CHECK(!nrkregs::FailureRead(root.wstring(), "aaaa", why));
    nrkregs::DeleteFailureFiles(std::wstring()); // no root known: nothing happens
    nrkregs::DeleteFailureFiles((root / "no_such_folder").wstring());

    // The status text of a failed batch is dropped when a set without edits is loaded (Base after a failed set)
    {
        nrkregs::g_failures.push_back("Swin 64 did not compile at 128 registers (x)");
        std::string text;
        CHECK(nrkregs::StatusText(text) == 3 && text.find("Swin 64") != std::string::npos);
        nrkregs::ClearFailures();
        text.clear();
        CHECK(nrkregs::StatusText(text) == 0 && text.empty());
    }

    fs::remove_all(root, ec);
    std::printf(failures == 0 ? "PASS\n" : "FAILED %d\n", failures);
    return failures == 0 ? 0 : 1;
}
