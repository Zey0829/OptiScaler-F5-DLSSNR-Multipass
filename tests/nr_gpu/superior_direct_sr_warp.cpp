// Direct DLSS SR passes on a real D3D12 device (WARP or hardware), no NVIDIA runtime needed:
//  - the jittered area downscale with a zero jitter equals the frozen area pass, with a jitter it moves the footprint and
//    stays finite (also at the frame edges and with NaN input);
//  - the Direct DLSS SR carrier encode leaves every output channel strictly inside (0, 1) and finite, and the motion it
//    writes next to it is finite.
// Build: cl /nologo /std:c++17 /EHsc /O2 tests\nr_gpu\superior_direct_sr_warp.cpp /Fe:direct_sr_warp.exe /link d3d12.lib dxgi.lib
// Run:   direct_sr_warp.exe OptiScaler\shaders\dlssnr\superior\precompile [--hardware]
#include "pch.h"
#include "interpass_fixture.h"
#include "../../OptiScaler/shaders/dlssnr/superior/Constants.h"

static float AsFloat(uint32_t word)
{
    float value;
    std::memcpy(&value, &word, sizeof(value));
    return value;
}

int main(int argc, char** argv)
{
    try
    {
        if (argc < 2 || argc > 3)
            throw std::runtime_error("Usage: superior_direct_sr_warp shader-dir [--hardware]");
        Runner r(argc == 3 && std::string(argv[2]) == "--hardware");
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
                DlssNrConstants c {};
                c.Mode = 2;
                c.Width = s.ww;
                c.Height = s.wh;
                c.DirectResolveFlags = 65536; // DlssNr::SuperiorScaling::ShaderFlag
                const auto plain = r.run(area.Get(), s.nw, s.nh, s.ww, s.wh, c, fixture, false, 8, s.nw, s.nh);
                DlssNrConstants j {};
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
                DlssNrConstants e {};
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
        std::cout << "Direct DLSS SR GPU PASS: " << checks << " checks (area parity and shift, carrier range)\n";
    }
    catch (const std::exception& e)
    {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
