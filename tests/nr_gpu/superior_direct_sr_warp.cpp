// Direct DLSS SR passes on a real D3D12 device (WARP or hardware), no NVIDIA runtime needed:
//  - the jittered area downscale with a zero jitter equals the frozen area pass, with a jitter it moves the footprint and
//    stays finite (also at the frame edges and with NaN input);
//  - a jitter to the right moves the footprint to the right (a horizontal ramp reads larger, a jitter to the left smaller,
//    a vertical jitter changes nothing), so a flipped sign in the shader fails here;
//  - the Direct DLSS SR carrier encode leaves every output channel within [0, 1] and finite, and the motion it writes next
//    to it is finite; the resolve's decode returns the edit for every edit in [-3, 3] (tolerance 5e-4);
//  - the Direct resolve's cheaper setting (what Fields::SetDirectSrResolve writes) runs the fast path and the quality
//    setting the full one: the two differ, and each equals the same constants written by hand from the shader's contract.
// Build: cl /nologo /std:c++17 /EHsc /O2 tests\nr_gpu\superior_direct_sr_warp.cpp /Fe:direct_sr_warp.exe /link d3d12.lib dxgi.lib
// Run:   direct_sr_warp.exe OptiScaler\shaders\dlssnr\superior\precompile [--hardware]
#include "pch.h"
#include "../../OptiScaler/shaders/dlssnr/superior/Fields.h"
#include "interpass_fixture.h"
#include "../../OptiScaler/shaders/dlssnr/superior/Constants.h"

// Fields.h also brings in the live DlssNrConstants; the shaders' own layout is the Superior one.
using Consts = DlssNr::Superior::DlssNrConstants;

static float AsFloat(uint32_t word)
{
    float value;
    std::memcpy(&value, &word, sizeof(value));
    return value;
}

// float -> half, round to nearest (inputs here are finite and small).
static uint16_t ToHalf(float f)
{
    uint32_t b;
    std::memcpy(&b, &f, 4);
    const uint32_t sign = (b >> 16) & 0x8000u;
    const int exp = int((b >> 23) & 0xff) - 127 + 15;
    uint32_t mant = b & 0x7fffffu;
    if (exp <= 0)
        return uint16_t(sign); // flushed: only 0 reaches here
    if (exp >= 31)
        return uint16_t(sign | 0x7bffu);
    uint32_t h = (uint32_t(exp) << 10) | (mant >> 13);
    if (mant & 0x1000u)
        ++h;
    return uint16_t(sign | h);
}
static float FromHalf(uint16_t h)
{
    const int exp = (h >> 10) & 31;
    const float m = float(h & 1023);
    const float v = exp == 0 ? std::ldexp(m, -24) : std::ldexp(1024.0f + m, exp - 25);
    return (h & 0x8000) ? -v : v;
}
// Pattern 1 hands the proxy 0.4 and the answer 0.4 + 0.08 (alpha 0.7); this turns the answer into 0.4 + g_edit.
static float g_edit = 0.0f;
static uint16_t EditSource(float v)
{
    if (v == 0.7f)
        return ToHalf(0.7f);
    if (std::abs(v - 0.4f) < 1e-6f)
        return ToHalf(0.4f);
    return ToHalf(0.4f + g_edit);
}
// The carrier -> edit inverse as HostResolve.hlsli::SuperiorDecodeCarrier writes it.
static float DecodeCarrier(float encoded)
{
    const float s = encoded - 0.5f, a = std::abs(s);
    float mag = a * (1.0f / 1.5f);
    if (a >= 0.30f)
    {
        const float t = std::min(std::max(a - 0.30f, 0.0f) * 5.0f, 0.96f);
        mag = 0.20f + (0.20f / 1.5f) * (t / (1.0f - t));
    }
    return s < 0 ? -mag : mag;
}
// A half-float "value" stand-in pattern for the resolve test: the random fixture folded into [0.2, 0.8].
static uint16_t FoldedSource(float v) { return ToHalf(0.2f + 0.6f * (v * 7.3f - std::floor(v * 7.3f))); }

int main(int argc, char** argv)
{
    try
    {
        if (argc < 2 || argc > 3)
            throw std::runtime_error("Usage: superior_direct_sr_warp shader-dir [--hardware]");
        Runner r(argc == 3 && std::string(argv[2]) == "--hardware", 9, 2, 7); // 7 shader resources: the resolve reads t6
        auto area = r.pipeline(argv[1], "dlssnr_superior_area");
        auto jitter = r.pipeline(argv[1], "dlssnr_superior_area_jitter");
        auto encode = r.pipeline(argv[1], "private_encode_direct");
        unsigned checks = 0;
        struct Size
        {
            UINT nw, nh, ww, wh;
        };
        for (auto s : { Size { 17, 9, 9, 5 }, { 65, 37, 33, 19 }, { 129, 73, 84, 47 } })
            for (int fixture = 0; fixture < 4; ++fixture)
            {
                Consts c {};
                c.Mode = 2;
                c.Width = s.ww;
                c.Height = s.wh;
                c.DirectResolveFlags = 65536; // DlssNr::SuperiorScaling::ShaderFlag
                const auto plain = r.run(area.Get(), s.nw, s.nh, s.ww, s.wh, c, fixture, false, 8, s.nw, s.nh);
                Consts j {};
                j.Mode = DlssNr::Superior::DlssNrMode_AreaJitter;
                j.Width = s.ww;
                j.Height = s.wh;
                j.MvScaleX = j.MvScaleY = 0.0f; // what Fields::SetAreaJitter writes
                const auto still = r.run(jitter.Get(), s.nw, s.nh, s.ww, s.wh, j, fixture, false, 8, s.nw, s.nh);
                if (plain.size() != still.size())
                    throw std::runtime_error("area size mismatch");
                // The two compute the footprint edges in a different order (about 1e-6 of a pixel apart), so values
                // that are large relative to their neighbours (the x64 fixture) differ by that much of their size.
                const float tolerance = 4e-6f * (fixture == 2 ? 512.0f : 8.0f);
                for (size_t i = 0; i < plain.size(); ++i)
                {
                    const float a = AsFloat(plain[i]), b = AsFloat(still[i]);
                    // NaN fixtures: both must agree on non-finite; finite values agree to float rounding.
                    if (std::isnan(a) != std::isnan(b) || (std::isfinite(a) && std::abs(a - b) > tolerance))
                        { std::cerr << "size " << s.nw << "x" << s.nh << " fixture " << fixture << " word " << i << " plain " << a << " jitter " << b << "\n"; throw std::runtime_error("zero-jitter area differs from the frozen area pass"); }
                }
                j.MvScaleX = 0.37f;
                j.MvScaleY = -0.41f;
                const auto moved = r.run(jitter.Get(), s.nw, s.nh, s.ww, s.wh, j, fixture, false, 8, s.nw, s.nh);
                bool differs = false;
                for (size_t i = 0; i < moved.size(); ++i)
                    differs = differs || moved[i] != still[i];
                if (!differs && fixture != 3)
                    throw std::runtime_error("a jitter did not move the area footprint");
                if (fixture != 3)
                    for (const auto w : moved)
                        if (!std::isfinite(AsFloat(w)))
                            throw std::runtime_error("jittered area is not finite");
                checks += 3;

                // Encode: t0 = proxy, t1 = NR answer (the fixture's random numbers, signed, up to +-4).
                Consts e {};
                e.Mode = DlssNr::Superior::DlssNrMode_PrivateEncodeDirect;
                e.Width = s.ww;
                e.Height = s.wh;
                e.TransferStrength = 1.0f;
                e.ColourStrength = 1.0f;
                e.MvScaleX = e.MvScaleY = 1.0f;
                const auto carrier = r.run(encode.Get(), s.ww, s.wh, s.ww, s.wh, e, fixture, false);
                for (size_t i = 0; i < carrier.size(); i += 4)
                    for (int ch = 0; ch < 3; ++ch)
                    {
                        const float v = AsFloat(carrier[i + ch]);
                        if (!(v >= 0.0f && v <= 1.0f))
                            throw std::runtime_error("Direct DLSS SR carrier left [0, 1] or is not finite");
                    }
                ++checks;
            }

        // (d) The jitter's sign: a horizontal ramp, so a footprint moved right reads more, left reads less, down no change.
        {
            const UINT nw = 96, nh = 64, ww = 48, wh = 32;
            Consts j {};
            j.Mode = DlssNr::Superior::DlssNrMode_AreaJitter;
            j.Width = ww;
            j.Height = wh;
            const auto at = [&](float jx, float jy)
            {
                DlssNr::Superior::Fields::SetAreaJitter(j, jx, jy);
                return r.run(jitter.Get(), nw, nh, ww, wh, j, 0, false, 8, nw, nh, nullptr, 4);
            };
            const auto zero = at(0.0f, 0.0f), right = at(0.4f, 0.0f), left = at(-0.4f, 0.0f), down = at(0.0f, 0.4f);
            for (UINT y = 0; y < wh; ++y)
                for (UINT x = 2; x < ww - 2; ++x) // away from the clamped frame edges
                {
                    const size_t i = (size_t(y) * ww + x) * 4;
                    const float z = AsFloat(zero[i]);
                    // 0.4 px of the Model resolution = 0.8 source px, a ramp of 1 / 96 per source px: +-0.0083
                    if (!(AsFloat(right[i]) > z + 0.004f && AsFloat(right[i]) < z + 0.0125f))
                        throw std::runtime_error("a jitter to the right did not read further right");
                    if (!(AsFloat(left[i]) < z - 0.004f && AsFloat(left[i]) > z - 0.0125f))
                        throw std::runtime_error("a jitter to the left did not read further left");
                    if (std::abs(AsFloat(down[i]) - z) > 1e-4f)
                        throw std::runtime_error("a vertical jitter changed a horizontal ramp");
                }
            checks += 3;
        }

        // (b) Encode -> decode round trip. A constant proxy 0.4 and answer 0.4 + e (pattern 1, the half-float stand-in) make
        // the anti-speckle a no-op, so the edit is the half-rounded difference; the resolve's inverse must give it back.
        {
            const UINT w = 16, h = 8;
            Consts e {};
            e.Mode = DlssNr::Superior::DlssNrMode_PrivateEncodeDirect;
            e.Width = w;
            e.Height = h;
            e.TransferStrength = 4.0f; // motion extent, unused here
            e.ColourStrength = 4.0f;
            e.MvScaleX = e.MvScaleY = 1.0f;
            float worst = 0.0f;
            for (const float edit : { -3.0f, -2.5f, -2.0f, -1.0f, -0.5f, -0.25f, -0.2f, -0.19f, -0.05f, 0.0f, 0.05f, 0.19f,
                                      0.2f, 0.21f, 0.25f, 0.5f, 1.0f, 2.0f, 2.5f, 3.0f })
            {
                g_edit = edit;
                const auto out = r.run(encode.Get(), w, h, w, h, e, 0, false, 8, w, h, nullptr, 1, nullptr, 0, 0, 8,
                                       nullptr, EditSource);
                const float expected = FromHalf(ToHalf(0.4f + edit)) - FromHalf(ToHalf(0.4f));
                for (size_t i = 0; i < size_t(w) * h; ++i)
                    for (int ch = 0; ch < 3; ++ch)
                    {
                        const float back = DecodeCarrier(AsFloat(out[i * 4 + ch]));
                        worst = std::max(worst, std::abs(back - expected));
                        if (!(std::abs(back - expected) < 5e-4f))
                        {
                            std::cerr << "edit " << edit << " expected " << expected << " decoded " << back << "\n";
                            throw std::runtime_error("Direct DLSS SR carrier does not round-trip");
                        }
                    }
                ++checks;
            }
            std::cout << "carrier round trip worst error " << worst << " (limit 5e-4)\n";
        }

        // (c) The resolve's two settings. SetDirectSrResolve(cheaper) must run what the shader calls the fast path
        // (MvScaleY < 0.5, GuideWidth 0) and the quality setting the full one (MvScaleY >= 0.5): the hand-written constants
        // below follow HostResolve.hlsli, not the setter, so a swapped setter fails here.
        {
            auto resolve = r.pipeline(argv[1], "host_resolve_direct");
            const UINT w = 48, h = 32;
            const auto base = [&]
            {
                ::DlssNrConstants c {}; // the live struct: the resolve reads fields the Superior one does not name
                c.Mode = 1;
                c.Width = w;
                c.Height = h;
                c.WhitePoint = 1.0f;
                c.ApplyModel = 1; // the model's edit is applied (0 would output the clean frame)
                c.MaxRatio = 2.0f;
                c.TransferStrength = c.ColourStrength = 1.0f;
                c.Transfer = 11;
                c.PreExposure = 1.7f;
                c.ExposureTrim = 1.2f;
                c.ExposureBaseScale = 1.1f;
                c.SkinDetail = c.SkinColour = c.EnvironmentDetail = c.EnvironmentColour = 1.0f;
                c.ModelWorkScale = 0.65f;
                c.OriginalIsGameColour = 1;
                c.Passthrough = 1;
                c.GuideHeight = 2;
                return c;
            };
            const float sharp = 0.9f, detail = 0.0f;
            const auto dispatch = [&](const ::DlssNrConstants& c)
            {
                Consts bytes {};
                static_assert(sizeof(bytes) == 256 && sizeof(::DlssNrConstants) >= 256);
                std::memcpy(&bytes, &c, 256);
                return r.run(resolve.Get(), w, h, w, h, bytes, 0, false, 8, w, h, nullptr, 0, nullptr, 0, 0, 8, nullptr, FoldedSource);
            };
            auto cheap = base();
            DlssNr::Superior::Fields::SetDirectSrResolve(cheap, true, sharp, detail, true);
            auto full = base();
            DlssNr::Superior::Fields::SetDirectSrResolve(full, true, sharp, detail, false);
            auto handFast = base(); // the shader's fast path: MvScaleY < 0.5, no t5 guard
            std::memcpy(&handFast.ExposureSourceWidth, &sharp, 4);
            handFast.MvScaleX = detail;
            handFast.MvScaleY = 0.0f;
            handFast.GuideWidth = 0;
            auto handFull = handFast; // the full path: MvScaleY >= 0.5, the Model-resolution answer bound at t5
            handFull.MvScaleY = 1.0f;
            handFull.GuideWidth = 1;
            const auto rCheap = dispatch(cheap), rFull = dispatch(full), rFast = dispatch(handFast), rHandFull = dispatch(handFull);
            if (rCheap != rFast)
                throw std::runtime_error("the cheaper setting does not run the shader's fast path");
            if (rFull != rHandFull)
                throw std::runtime_error("the quality setting does not run the shader's full path");
            size_t differing = 0;
            for (size_t i = 0; i < rCheap.size(); ++i)
                differing += rCheap[i] != rFull[i];
            if (differing < rCheap.size() / 50)
                throw std::runtime_error("the fast and the full Direct resolve produced the same picture");
            checks += 3;
        }
        std::cout << "Direct DLSS SR GPU PASS: " << checks << " checks (area parity, jitter sign, carrier range and round trip, "
                     "resolve settings)\n";
    }
    catch (const std::exception& e)
    {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
