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

// One line of text for the player. Paths can hold any character, so the text is UTF-8 and goes out as wide text on a
// console (an ANSI printf would turn a non-ASCII folder name into question marks, or throw)
void Say(const std::string& utf8)
{
    const std::string line = utf8 + "\n";
    const HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
    DWORD mode = 0;
    if (out != INVALID_HANDLE_VALUE && GetConsoleMode(out, &mode))
    {
        const int n = MultiByteToWideChar(CP_UTF8, 0, line.data(), (int) line.size(), nullptr, 0);
        std::wstring w((size_t) std::max(n, 0), L'\0');
        if (n > 0)
            MultiByteToWideChar(CP_UTF8, 0, line.data(), (int) line.size(), w.data(), n);
        DWORD done = 0;
        WriteConsoleW(out, w.data(), (DWORD) w.size(), &done, nullptr);
    }
    else
    {
        DWORD done = 0;
        WriteFile(out, line.data(), (DWORD) line.size(), &done, nullptr);
    }
}

std::string Show(const fs::path& p)
{
    const std::u8string u = p.u8string();
    return std::string(u.begin(), u.end());
}

// Every .kit_part file this run made: all of them are removed when the run does not finish
std::vector<fs::path> g_parts;

void RemoveParts()
{
    std::error_code ec;
    for (const fs::path& p : g_parts)
        fs::remove(p, ec);
    g_parts.clear();
}

// A Windows error code (GetLastError, or the value of a std::filesystem error_code) as a sentence for the player
std::string WhyFailed(unsigned code)
{
    switch (code)
    {
    case ERROR_SHARING_VIOLATION:
    case ERROR_LOCK_VIOLATION:
        return "another program has the file open (is the game still running?). Close it and run the kit again";
    case ERROR_ACCESS_DENIED:
        return "access denied (a read-only file, or a folder that needs administrator rights)";
    case ERROR_DISK_FULL:
    case ERROR_HANDLE_DISK_FULL:
        return "the disk is full";
    case ERROR_PATH_NOT_FOUND:
    case ERROR_FILE_NOT_FOUND:
        return "the path does not exist";
    default:
        return "Windows error " + std::to_string(code);
    }
}

bool ReadWhole(const fs::path& p, uint64_t maxBytes, std::vector<uint8_t>& out, std::string& err)
{
    std::error_code ec;
    const auto size = fs::file_size(p, ec);
    if (ec || size == 0 || size > maxBytes)
    {
        err = "cannot read " + Show(p) + (ec ? ": " + WhyFailed((unsigned) ec.value()) : " (unexpected size)");
        return false;
    }
    std::ifstream f(p, std::ios::binary);
    out.resize((size_t) size);
    if (!f.read((char*) out.data(), (std::streamsize) size))
    {
        err = "cannot read " + Show(p) + " (is it open in another program?)";
        return false;
    }
    return true;
}

// Writes `p`; the file is made as <final>.kit_part, so the caller renames it into place when everything is written
bool WriteWhole(const fs::path& p, const void* data, size_t n, std::string& err)
{
    g_parts.push_back(p);
    const HANDLE h = CreateFileW(p.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE)
    {
        err = "cannot write " + Show(p) + ": " + WhyFailed(GetLastError());
        return false;
    }
    bool ok = true;
    const char* at = (const char*) data;
    size_t left = n;
    while (left && ok)
    {
        const DWORD chunk = (DWORD) std::min<size_t>(left, 1u << 30);
        DWORD done = 0;
        ok = WriteFile(h, at, chunk, &done, nullptr) && done == chunk;
        at += done, left -= done;
    }
    const DWORD code = ok ? 0 : GetLastError();
    ok = CloseHandle(h) && ok;
    if (!ok)
        err = "cannot write " + Show(p) + ": " + WhyFailed(code ? code : GetLastError());
    return ok;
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

// The sentence for a path that does not stay inside the OptiScaler folder (a junction or link that points elsewhere)
std::string OutsideMessage(const fs::path& root, const fs::path& child)
{
    std::error_code ec;
    const fs::path c = fs::weakly_canonical(child, ec);
    return Show(child) + " leads to " + Show(ec ? child : c) + ", outside " + Show(root) +
           " (a junction or link?). Nothing was written. Run the kit with --out set to the folder the link points to.";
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
        Say("Downloading NVIDIA's compiler (PyPI nvidia-cuda-nvcc 13.4.92, about 34 MB) ...");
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
    std::error_code ec;
    fs::create_directories(target.parent_path(), ec);
    if (ec)
    {
        err = "cannot make the folder " + Show(target.parent_path()) + ": " + WhyFailed((unsigned) ec.value());
        return false;
    }
    const fs::path part = fs::path(target.native() + L".kit_part");
    if (!WriteWhole(part, exe.data(), exe.size(), err))
        return false;
    fs::rename(part, target, ec);
    if (ec)
    {
        err = "cannot place " + Show(target) + ": " + WhyFailed((unsigned) ec.value());
        return false;
    }
    return true;
}

bool CompilerIsThere(const fs::path& exe)
{
    std::vector<uint8_t> d;
    std::string e;
    std::error_code ec;
    return fs::exists(exe, ec) && ReadWhole(exe, 64ull << 20, d, e) &&
           nrkit::Sha256Hex(d.data(), d.size()) == nrkit::kPtxasSha256;
}

void Usage()
{
    Say("nr_kernels_kit: builds the editable Base kernels for OptiScaler's Kernels page from your own DLL.\n"
        "  nr_kernels_kit.exe --dll <nvngx_dlssnr.dll> --out <OptiScaler folder> [--ptxas-wheel <wheel file>] [--no-ptxas]\n"
        "The DLL is the signed NVIDIA 310.9.16 or the ShortFuse compat FP16 build of it. The compiler is NVIDIA's own\n"
        "(PyPI nvidia-cuda-nvcc 13.4.92), downloaded here and checked by SHA-256; --ptxas-wheel uses a copy you have.\n"
        "The kit is only needed for register editing, which is turned on in the Kernels page (Edit registers).");
}

int Run(int argc, wchar_t** argv)
{
    fs::path dllPath, outDir, wheelPath;
    bool noPtxas = false;
    for (int i = 1; i < argc; i++)
    {
        const std::wstring a = argv[i];
        if ((a == L"--dll" || a == L"--out" || a == L"--ptxas-wheel") && i + 1 < argc)
            (a == L"--dll" ? dllPath : a == L"--out" ? outDir : wheelPath) = fs::path(argv[++i]);
        else if (a == L"--no-ptxas")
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
        Say("--out must be an existing folder (the OptiScaler folder): " + Show(outDir));
        return 2;
    }

    std::vector<uint8_t> dll;
    std::string err;
    if (!ReadWhole(dllPath, 1ull << 30, dll, err))
    {
        Say(err);
        return 2;
    }
    const uint32_t crc = nrkit::Crc32(dll.data(), dll.size());
    const nrkit::KnownImage* image = nrkit::FindImageByCrc(crc);
    if (!image || image->fileSize != dll.size())
    {
        Say("This is not a DLL the kit can use (CRC32 " + nrkit::Hex8(crc) +
            "). It needs the signed NVIDIA nvngx_dlssnr.dll 310.9.16 (820FF100) or the ShortFuse compat FP16 build "
            "(7708C8DF). Nothing was written.");
        return 2;
    }
    Say(std::string("Found ") + image->label + " (" + nrkit::Hex8(crc) + ").");

    const fs::path nrk = outDir / "nr_kernels";
    const fs::path exe = nrk / "compiler" / "ptxas.exe";
    for (const fs::path& p : { nrk, exe })
        if (!Inside(outDir, p))
        {
            Say(OutsideMessage(outDir, p));
            return 2;
        }

    const nrkit::ZstdFn zstd = [](const uint8_t* src, size_t n, uint8_t* dst, size_t dstSize)
    { return ZSTD_decompress(dst, dstSize, src, n) == dstSize; };
    int lowered = 0;
    const nrkit::LowerFn lower = [&](const std::string& ptx, std::map<int, std::string>& o, std::string& e)
    {
        Say("Lowering module " + std::to_string(lowered++) + " to sm_75 / sm_86 / sm_89 ...");
        return nrkit::LowerModule(ptx, o, e);
    };
    nrkit::PackResult pack;
    const auto t0 = std::chrono::steady_clock::now();
    if (!nrkit::BuildPack(dll.data(), dll.size(), *image, zstd, lower, pack, err))
    {
        Say("Could not read the kernels from this DLL: " + err + ". Nothing was written.");
        return 1;
    }
    {
        char buf[96];
        snprintf(buf, sizeof buf, "Built %zu files in %.0f s.", pack.files.size(),
                 std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count());
        Say(buf);
    }
    {
        std::vector<std::string> unlisted, unused;
        nrkit::TableCoverage(pack.kernelNames, unlisted, unused);
        // kernels without a recorded launch are normal (the table lists the launched ones only); a table name that no
        // kernel of the DLL uses means the table is for another build
        if (!unused.empty())
            pack.notes.push_back(std::to_string(unused.size()) + " name(s) in the launch-size table are not kernels of this DLL");
    }

    // Base files of another build of the pack (the other DLL) that this one does not use: they are removed once the new
    // pack is in place, and kit_notes.txt says so
    std::vector<fs::path> stale;
    for (const auto& e : fs::directory_iterator(nrk / "ptx", ec))
    {
        const std::string n = Show(e.path().filename());
        if (n.rfind("Base_m", 0) == 0 && n.size() > 4 && n.substr(n.size() - 4) == ".ptx")
        {
            bool kept = false;
            for (const nrkit::OutFile& f : pack.files)
                kept = kept || f.path == "ptx/" + n;
            if (!kept)
                stale.push_back(e.path());
        }
    }
    ec.clear();
    std::vector<nrkit::OutFile> files = pack.files;
    if (!stale.empty())
    {
        std::string note = "The kit removed these files of an older Base pack that this DLL does not use:\n";
        for (const fs::path& s : stale)
            note += "  ptx/" + Show(s.filename()) + "\n";
        // before report.txt and set.txt, which stay the last two
        files.insert(files.end() - 2, nrkit::OutFile { "Base/kit_notes.txt", note });
    }

    // Stage every file next to its place, then move them in: the manifest (set.txt) last, so a half-written pack never
    // looks complete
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
            err = OutsideMessage(outDir, target);
            return false;
        }
        std::error_code mk;
        fs::create_directories(target.parent_path(), mk);
        if (mk)
        {
            err = "cannot make the folder " + Show(target.parent_path()) + ": " + WhyFailed((unsigned) mk.value());
            return false;
        }
        const fs::path part = fs::path(target.native() + L".kit_part");
        if (!WriteWhole(part, f.data.data(), f.data.size(), err))
            return false;
        staged.emplace_back(part, target);
        return true;
    };
    bool ok = true;
    for (const nrkit::OutFile& f : files)
        if (f.path.rfind("ptx/", 0) == 0)
            ok = ok && place(f);
    for (const nrkit::OutFile& f : files)
        if (f.path.rfind("ptx/", 0) != 0)
            ok = ok && place(f);
    if (ok)
    {
        for (const auto& [part, target] : staged)
        {
            fs::rename(part, target, ec);
            if (ec)
            {
                err = "cannot place " + Show(target) + ": " + WhyFailed((unsigned) ec.value());
                ok = false;
                break;
            }
        }
        if (ok)
        {
            for (const fs::path& s : stale)
                fs::remove(s, ec);
            if (stale.empty())
                fs::remove(nrk / "Base" / "kit_notes.txt", ec); // a note of an older run no longer applies
        }
    }
    if (!ok)
    {
        RemoveParts();
        Say("Could not write the pack: " + err);
        return 1;
    }
    for (const std::string& n : pack.notes)
        Say("Note: " + n);
    Say("Kernel pack written to " + Show(nrk / "Base"));

    if (noPtxas)
        return 0;
    if (CompilerIsThere(exe))
    {
        Say("The compiler is already in place.");
        return 0;
    }
    if (!FetchCompiler(wheelPath, exe, err))
    {
        Say("The compiler is missing: " + err +
            "\nRun the kit again when you are online, or pass --ptxas-wheel with a copy of "
            "nvidia_cuda_nvcc-13.4.92-py3-none-win_amd64.whl.");
        return 3;
    }
    Say("Compiler placed at " + Show(exe));
    return 0;
}

} // namespace

int wmain(int argc, wchar_t** argv)
{
    int rc = 1;
    try
    {
        rc = Run(argc, argv);
    }
    catch (const std::exception& e)
    {
        Say(std::string("The kit stopped: ") + e.what() + ". Nothing was left half written.");
        rc = 1;
    }
    catch (...)
    {
        Say("The kit stopped for an unknown reason. Nothing was left half written.");
        rc = 1;
    }
    if (rc != 0)
        RemoveParts();
    return rc;
}
