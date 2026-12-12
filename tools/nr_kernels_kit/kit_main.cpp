// nr_kernels_kit: builds the editable kernel pack ("Base") for the Kernels page on the player's own PC, from the
// player's own nvngx_dlssnr.dll, and fetches NVIDIA's own compiler from PyPI. Nothing NVIDIA-made is stored in this
// program or in its repository: the PTX is read out of the DLL you give it, and the compiler is downloaded here and
// checked against a fixed SHA-256 before it is used.
//
//   nr_kernels_kit.exe --dll <nvngx_dlssnr.dll> --out <the OptiScaler folder> [--ptxas-wheel <file>] [--no-ptxas]
//
// Writes <out>\nr_kernels\Base\{set.txt,report.txt}, <out>\nr_kernels\ptx\Base_*.ptx and, unless --no-ptxas, the
// compiler as <out>\nr_kernels\compiler\ptxas.exe. Any DLL it does not know: one sentence, nothing written.

#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <winhttp.h>

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "kit_core.h"
#include "kit_lower.h"
#include "kit_pypi.h"
#include "kit_zip.h"

extern "C" size_t ZSTD_decompress(void* dst, size_t dstCapacity, const void* src, size_t compressedSize);
extern "C" unsigned ZSTD_isError(size_t code);

namespace fs = std::filesystem;

namespace
{

bool ReadWhole(const fs::path& p, uint64_t maxBytes, std::vector<uint8_t>& out, std::string& err)
{
    std::error_code ec;
    const auto size = fs::file_size(p, ec);
    if (ec || size == 0 || size > maxBytes)
    {
        err = "cannot read " + p.string() + (ec ? "" : " (unexpected size)");
        return false;
    }
    std::ifstream f(p, std::ios::binary);
    out.resize((size_t) size);
    if (!f.read((char*) out.data(), (std::streamsize) size))
    {
        err = "cannot read " + p.string();
        return false;
    }
    return true;
}

bool WriteWhole(const fs::path& p, const void* data, size_t n, std::string& err)
{
    std::ofstream f(p, std::ios::binary | std::ios::trunc);
    if (!f.write((const char*) data, (std::streamsize) n) || !(f.flush(), f.good()))
    {
        err = "cannot write " + p.string();
        return false;
    }
    return true;
}

// `child` is inside `root` (both resolved; a junction or link that leaves `root` fails this)
bool Inside(const fs::path& root, const fs::path& child)
{
    std::error_code ec;
    const fs::path r = fs::weakly_canonical(root, ec), c = fs::weakly_canonical(child, ec);
    if (ec)
        return false;
    auto ri = r.begin(), ci = c.begin();
    for (; ri != r.end(); ++ri, ++ci)
        if (ci == c.end() || _wcsicmp(ri->c_str(), ci->c_str()) != 0)
            return false;
    return true;
}

bool HttpsGet(const std::string& host, const std::string& path, size_t maxBytes, std::vector<uint8_t>& out, std::string& err)
{
    const std::wstring whost(host.begin(), host.end()), wpath(path.begin(), path.end());
    HINTERNET session = WinHttpOpen(L"nr_kernels_kit", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME,
                                    WINHTTP_NO_PROXY_BYPASS, 0);
    if (!session)
    {
        err = "no network access (WinHTTP)";
        return false;
    }
    bool ok = false;
    HINTERNET conn = WinHttpConnect(session, whost.c_str(), INTERNET_DEFAULT_HTTPS_PORT, 0);
    HINTERNET req = conn ? WinHttpOpenRequest(conn, L"GET", wpath.c_str(), nullptr, WINHTTP_NO_REFERER,
                                              WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE)
                         : nullptr;
    if (req)
    {
        DWORD policy = WINHTTP_OPTION_REDIRECT_POLICY_DISALLOW_HTTPS_TO_HTTP;
        WinHttpSetOption(req, WINHTTP_OPTION_REDIRECT_POLICY, &policy, sizeof policy);
        DWORD status = 0, sz = sizeof status;
        if (WinHttpSendRequest(req, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) &&
            WinHttpReceiveResponse(req, nullptr) &&
            WinHttpQueryHeaders(req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX,
                                &status, &sz, WINHTTP_NO_HEADER_INDEX) &&
            status == 200)
        {
            out.clear();
            ok = true;
            for (;;)
            {
                DWORD avail = 0;
                if (!WinHttpQueryDataAvailable(req, &avail))
                {
                    ok = false;
                    break;
                }
                if (avail == 0)
                    break;
                if (out.size() + avail > maxBytes)
                {
                    err = "the download is larger than expected";
                    ok = false;
                    break;
                }
                const size_t at = out.size();
                out.resize(at + avail);
                DWORD got = 0;
                if (!WinHttpReadData(req, out.data() + at, avail, &got))
                {
                    ok = false;
                    break;
                }
                out.resize(at + got);
            }
        }
        else if (status)
            err = "the server answered " + std::to_string(status) + " for " + host + path;
    }
    if (!ok && err.empty())
        err = "could not download from " + host;
    if (req)
        WinHttpCloseHandle(req);
    if (conn)
        WinHttpCloseHandle(conn);
    WinHttpCloseHandle(session);
    return ok;
}

// NVIDIA's own compiler: the win_amd64 wheel of nvidia-cuda-nvcc 13.4.92 from PyPI, or a copy of that wheel the player has
bool FetchCompiler(const fs::path& wheelFile, const fs::path& target, std::string& err)
{
    std::vector<uint8_t> wheel;
    if (!wheelFile.empty())
    {
        if (!ReadWhole(wheelFile, 256ull << 20, wheel, err))
            return false;
    }
    else
    {
        std::puts("Downloading NVIDIA's compiler (PyPI nvidia-cuda-nvcc 13.4.92, about 34 MB) ...");
        std::vector<uint8_t> json;
        if (!HttpsGet("pypi.org", "/pypi/nvidia-cuda-nvcc/13.4.92/json", 4u << 20, json, err))
            return false;
        const std::string url = nrkit::FindWheelUrl(std::string(json.begin(), json.end()), nrkit::kWheelName);
        nrkit::HttpsUrl parts;
        if (!nrkit::ParseWheelUrl(url, nrkit::kWheelName, parts))
        {
            err = "PyPI did not name the expected file";
            return false;
        }
        if (!HttpsGet(parts.host, parts.path, 96ull << 20, wheel, err))
            return false;
    }
    if (nrkit::Sha256Hex(wheel.data(), wheel.size()) != nrkit::kWheelSha256)
    {
        err = "the compiler package is not the expected file (SHA-256 differs); nothing was used";
        return false;
    }
    std::vector<uint8_t> exe;
    if (!nrkit::ZipExtract(wheel.data(), wheel.size(), nrkit::kPtxasInWheel, exe, err))
        return false;
    if (nrkit::Sha256Hex(exe.data(), exe.size()) != nrkit::kPtxasSha256)
    {
        err = "the compiler inside the package is not the expected file (SHA-256 differs); nothing was used";
        return false;
    }
    fs::create_directories(target.parent_path());
    const fs::path part = target.string() + ".kit_part";
    if (!WriteWhole(part, exe.data(), exe.size(), err))
        return false;
    std::error_code ec;
    fs::rename(part, target, ec);
    if (ec)
    {
        err = "cannot place " + target.string();
        return false;
    }
    return true;
}

bool CompilerIsThere(const fs::path& exe)
{
    std::vector<uint8_t> d;
    std::string e;
    return fs::exists(exe) && ReadWhole(exe, 64ull << 20, d, e) && nrkit::Sha256Hex(d.data(), d.size()) == nrkit::kPtxasSha256;
}

void Usage()
{
    std::puts("nr_kernels_kit: builds the editable Base kernels for OptiScaler's Kernels page from your own DLL.\n"
              "  nr_kernels_kit.exe --dll <nvngx_dlssnr.dll> --out <OptiScaler folder> [--ptxas-wheel <wheel file>] [--no-ptxas]\n"
              "The DLL is the signed NVIDIA 310.9.16 or the ShortFuse compat FP16 build of it. The compiler is NVIDIA's own\n"
              "(PyPI nvidia-cuda-nvcc 13.4.92), downloaded here and checked by SHA-256; --ptxas-wheel uses a copy you have.");
}

} // namespace

int main(int argc, char** argv)
{
    fs::path dllPath, outDir, wheelPath;
    bool noPtxas = false;
    for (int i = 1; i < argc; i++)
    {
        const std::string a = argv[i];
        if ((a == "--dll" || a == "--out" || a == "--ptxas-wheel") && i + 1 < argc)
            (a == "--dll" ? dllPath : a == "--out" ? outDir : wheelPath) = fs::path(argv[++i]);
        else if (a == "--no-ptxas")
            noPtxas = true;
        else
        {
            Usage();
            return 2;
        }
    }
    if (dllPath.empty() || outDir.empty())
    {
        Usage();
        return 2;
    }
    std::error_code ec;
    if (!fs::is_directory(outDir, ec))
    {
        std::printf("--out must be an existing folder (the OptiScaler folder): %s\n", outDir.string().c_str());
        return 2;
    }

    std::vector<uint8_t> dll;
    std::string err;
    if (!ReadWhole(dllPath, 1ull << 30, dll, err))
    {
        std::printf("%s\n", err.c_str());
        return 2;
    }
    const uint32_t crc = nrkit::Crc32(dll.data(), dll.size());
    const nrkit::KnownImage* image = nrkit::FindImageByCrc(crc);
    if (!image || image->fileSize != dll.size())
    {
        std::printf("This is not a DLL the kit can use (CRC32 %08X). It needs the signed NVIDIA nvngx_dlssnr.dll 310.9.16 "
                    "(820FF100) or the ShortFuse compat FP16 build (7708C8DF). Nothing was written.\n",
                    crc);
        return 2;
    }
    std::printf("Found %s (%08X).\n", image->label, crc);

    const fs::path nrk = outDir / "nr_kernels";
    if (!Inside(outDir, nrk))
    {
        std::puts("The nr_kernels folder does not resolve inside --out. Nothing was written.");
        return 2;
    }

    const nrkit::ZstdFn zstd = [](const uint8_t* src, size_t n, uint8_t* dst, size_t dstSize)
    { return ZSTD_decompress(dst, dstSize, src, n) == dstSize; };
    int lowered = 0;
    const nrkit::LowerFn lower = [&](const std::string& ptx, std::map<int, std::string>& o, std::string& e)
    {
        std::printf("Lowering module %d to sm_75 / sm_86 / sm_89 ...\n", lowered++);
        std::fflush(stdout);
        return nrkit::LowerModule(ptx, o, e);
    };
    nrkit::PackResult pack;
    const auto t0 = std::chrono::steady_clock::now();
    if (!nrkit::BuildPack(dll.data(), dll.size(), *image, zstd, lower, pack, err))
    {
        std::printf("Could not read the kernels from this DLL: %s. Nothing was written.\n", err.c_str());
        return 1;
    }
    std::printf("Built %zu files in %.0f s.\n", pack.files.size(),
                std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count());

    // Stage every file next to its place, then move them in: the manifest last, so a half-written pack never looks complete
    std::vector<std::pair<fs::path, fs::path>> staged; // part, final
    auto place = [&](const nrkit::OutFile& f) -> bool
    {
        if (!nrkit::SafeRelative(f.path))
        {
            err = "internal: unsafe path " + f.path;
            return false;
        }
        const fs::path target = nrk / fs::path(f.path);
        if (!Inside(outDir, target))
        {
            err = "refusing to write outside --out: " + target.string();
            return false;
        }
        fs::create_directories(target.parent_path(), ec);
        const fs::path part = target.string() + ".kit_part";
        if (!WriteWhole(part, f.data.data(), f.data.size(), err))
            return false;
        staged.emplace_back(part, target);
        return true;
    };
    bool ok = true;
    for (const nrkit::OutFile& f : pack.files)
        if (f.path.rfind("ptx/", 0) == 0)
            ok = ok && place(f);
    for (const nrkit::OutFile& f : pack.files)
        if (f.path.rfind("ptx/", 0) != 0)
            ok = ok && place(f);
    if (ok)
    {
        // Base files of another build of the pack (the other DLL) that this one does not use
        std::vector<fs::path> stale;
        for (const auto& e : fs::directory_iterator(nrk / "ptx", ec))
        {
            const std::string n = e.path().filename().string();
            if (n.rfind("Base_m", 0) == 0 && n.size() > 4 && n.substr(n.size() - 4) == ".ptx")
                stale.push_back(e.path());
        }
        for (const auto& s : staged)
            std::erase(stale, s.second);
        for (const auto& [part, target] : staged)
        {
            fs::rename(part, target, ec);
            if (ec)
            {
                err = "cannot place " + target.string();
                ok = false;
                break;
            }
        }
        if (ok)
            for (const fs::path& s : stale)
                fs::remove(s, ec);
    }
    if (!ok)
    {
        for (const auto& s : staged)
            fs::remove(s.first, ec);
        std::printf("Could not write the pack: %s\n", err.c_str());
        return 1;
    }
    for (const std::string& n : pack.notes)
        std::printf("Note: %s\n", n.c_str());
    std::printf("Kernel pack written to %s\n", (nrk / "Base").string().c_str());

    if (noPtxas)
        return 0;
    const fs::path exe = nrk / "compiler" / "ptxas.exe";
    if (CompilerIsThere(exe))
    {
        std::puts("The compiler is already in place.");
        return 0;
    }
    if (!FetchCompiler(wheelPath, exe, err))
    {
        std::printf("The compiler is missing: %s\nRun the kit again when you are online, or pass --ptxas-wheel with a copy "
                    "of nvidia_cuda_nvcc-13.4.92-py3-none-win_amd64.whl.\n",
                    err.c_str());
        return 3;
    }
    std::printf("Compiler placed at %s\n", exe.string().c_str());
    return 0;
}
