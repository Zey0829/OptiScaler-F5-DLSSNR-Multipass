// Lowers the sm_120 PTX of one module to sm_75, sm_86 and sm_89 with openNR's compat FP16 passes (MIT, see
// third_party/openNR and SOURCE.txt). The calls and options are those of reference/onr_lower.cpp with
// `--fences --no-caps`; the output of both is byte-identical (checked, see SOURCE.txt).
#pragma once

#include <map>
#include <span>
#include <string>

#include "third_party/openNR/transforms.hpp"

namespace nrkit
{

// openNR works on CRLF text without the NUL the container pads the PTX with
inline std::string ToCrlf(std::string ptx)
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

inline bool LowerModule(const std::string& ptx120, std::map<int, std::string>& out, std::string& err)
{
    try
    {
        std::string original = ToCrlf(ptx120);
        // 310.9.16: openNR's StrengthenGpuAcquireFences (fence.acquire.gpu -> fence.acq_rel.gpu)
        const std::string from = "fence.acquire.gpu;", to = "fence.acq_rel.gpu;";
        for (size_t at = 0; (at = original.find(from, at)) != std::string::npos; at += to.size())
            original.replace(at, from.size(), to);

        // 310.9.16 has no register-cap overrides in its recipe
        const std::span<const opennr::RegisterCapOverride> noCaps;
        const std::string approximate = opennr::GenerateApproximatePtx(original, noCaps);
        out[75] = opennr::LowerApproximatePtx(approximate, 75, noCaps);
        out[86] = opennr::LowerApproximatePtx(approximate, 86, noCaps);
        out[89] = opennr::LowerOriginalPtxForAda(original);
        return true;
    }
    catch (const std::exception& e)
    {
        err = std::string("lowering the PTX failed: ") + e.what();
        return false;
    }
}

} // namespace nrkit
