#include "pch.h"
#include "../../OptiScaler/dlssnr/DlssNr_SuperiorPrivatePolicy.h"
#include "../../OptiScaler/dlssnr/DlssNr_SuperiorScaling.h"
#include "../../OptiScaler/dlssnr/DlssNr_InterPassSchedule.h"
#include "../../OptiScaler/shaders/dlssnr/superior/Constants.h"
using namespace DlssNr::Superior;
static_assert(!DlssNr::SuperiorScaling::NeedsGhostField(DlssNr::SuperiorScaling::NoPrivateDlss));
static_assert(!DlssNr::SuperiorScaling::NeedsGhostField(DlssNr::SuperiorScaling::CnnD));
static_assert(!DlssNr::SuperiorScaling::NeedsGhostField(DlssNr::SuperiorScaling::CnnE));
static_assert(!DlssNr::SuperiorScaling::NeedsGhostField(0)); // Runtime default after a rejected preset hint.
static_assert(DlssNr::SuperiorScaling::NeedsGhostField(DlssNr::SuperiorScaling::TransformerK));
#include "../../OptiScaler/shaders/dlssnr/DlssNr_Guides.h"
#include <optional>

template<class T> struct Setting { T value; T value_or_default() const { return value; } };
struct GainSelections
{
    Setting<unsigned> DlssNrPreset { 0 }, DlssNrStyle { 0 };
    std::optional<unsigned> DlssNrPass2Preset, DlssNrPass3Preset, DlssNrPass2Style, DlssNrPass3Style;
    struct Extra
    {
        std::optional<unsigned> style;
    };
    std::array<Extra, 27> DlssNrExtraPasses {};
};
struct SavedSettings {
    Setting<uint32_t> DlssNrTransfer {11};
};
void require(bool condition, int line)
{
    if (!condition)
        throw std::runtime_error("Superior policy check failed at line " + std::to_string(line));
}
#define require(condition) require(condition, __LINE__)
int main() {
    try {
        using namespace DlssNr::SuperiorScaling;
        SavedSettings cfg;
        require(Enabled(cfg));
        for (bool packed : { false, true })
            for (unsigned mapping = 0; mapping < 12; ++mapping)
                for (unsigned pass : { 0u, 1u })
                {
                    const int normal = NormalResolveVariant(false, packed, pass, mapping, 0, 0, 1);
                    const bool supported =
                        pass ? mapping == 0 : mapping == 0 || mapping == 2 || mapping == 4 || mapping == 6;
                    require((normal >= 0) == supported);
                    if (supported)
                    {
                        require(normal == (pass ? 0 : int(mapping / 2 + 1)) + (packed ? 5 : 0));
                        require(NormalResolveVariant(true, packed, pass, mapping, 0, 0, 1) == -1);
                        require(NormalResolveVariant(false, packed, pass, mapping, 1, 0, 1) == -1);
                        require(NormalResolveVariant(false, packed, pass, mapping, 0, 1, 1) == -1);
                        require(NormalResolveVariant(false, packed, pass, mapping, 0, 0, 0) == -1);
                    }
                }
        require(High(0)==.8f && Low(0)==.661f && High(1)==.75f && Low(1)==.787f);
        require(High(2) == .95f && Low(2) == .784f && High(99) == .950f && Low(99) == .850f);
        require(High(0,2)==.950f && Low(0,2)==.861f);
        require(High(1, 2) == .900f && Low(1, 2) == .838f);
        require(High(2,2)==.955f && Low(2,2)==.861f);
        require(MainOnlyRuntime(310, 8) && !MainOnlyRuntime(310, 9));
        require(!MainOnlyRuntime(310, 10) && !MainOnlyRuntime(311, 0) && !MainOnlyRuntime(0, 0));
        const float mainHigh[] { .8f, .75f, .95f }, mainLow[] { .661f, .787f, .784f };
        const float smallHigh[] { .950f, .900f, .955f }, smallLow[] { .861f, .838f, .861f };
        for (unsigned requested : { 0u, 1u, 2u, 3u })
            for (unsigned style = 0; style < 3; ++style)
            {
                const bool useSmallModel = requested != 1u;
                require(EffectiveNrPreset(requested, false) == (useSmallModel ? 2u : 1u));
                require(High(style, requested) == (useSmallModel ? smallHigh[style] : mainHigh[style]));
                require(Low(style, requested) == (useSmallModel ? smallLow[style] : mainLow[style]));
                // 310.8 ignores every requested preset and always runs Main.
                require(EffectiveNrPreset(requested, true) == 1u);
                require(High(style, requested, true) == mainHigh[style]);
                require(Low(style, requested, true) == mainLow[style]);
                for (float scale : { .5f, .65f, 1.0f })
                {
                    require(EffectiveBand(High(style, 0), scale, .75f, .6f) ==
                            EffectiveBand(High(style, 2), scale, .75f, .6f));
                    require(EffectiveBand(Low(style, 0), scale, .75f, .6f) ==
                            EffectiveBand(Low(style, 2), scale, .75f, .6f));
                }
            }
        for (unsigned newStyle : { 3u, 4u, 99u, UINT32_MAX })
            for (unsigned preset : { 0u, 1u, 2u, 3u, 4u, 99u, UINT32_MAX })
                for (bool mainOnly : { false, true })
                    require(High(newStyle, preset, mainOnly) == .950f && Low(newStyle, preset, mainOnly) == .850f);
        for (unsigned newPreset : { 4u, 5u, 99u, UINT32_MAX })
            for (unsigned style : { 0u, 1u, 2u })
                for (bool mainOnly : { false, true })
                    require(High(style, newPreset, mainOnly) == .950f && Low(style, newPreset, mainOnly) == .850f);
        GainSelections future;
        future.DlssNrPreset.value = 7;
        future.DlssNrStyle.value = 4;
        future.DlssNrPass2Preset = 0;
        future.DlssNrPass2Style = 1;
        future.DlssNrPass3Preset = 1;
        future.DlssNrPass3Style = 9;
        future.DlssNrExtraPasses[0].style = 2;
        future.DlssNrExtraPasses[26].style = 8;
        // Out-of-range ini values are clamped exactly like PassPreset/PassStyle, so the gains follow the running model.
        require(GainPresetSelection(future, 0) == 3 && GainStyleSelection(future, 0) == 2);
        require(GainPresetSelection(future, 1) == 0 && GainStyleSelection(future, 1) == 1);
        require(High(GainStyleSelection(future, 1), GainPresetSelection(future, 1)) == .900f);
        require(GainPresetSelection(future, 2) == 1 && GainStyleSelection(future, 2) == 2);
        require(GainStyleSelection(future, 3) == 2 && GainPresetSelection(future, 3) == 3);
        require(GainStyleSelection(future, 29) == 2 && GainStyleSelection(future, 30) == 2);
        const auto futureSchedule =
            DlssNr::InterPass::MakeGainSchedule(3, true, true, false,
                                                [&](unsigned pass) -> DlssNr::InterPass::ScheduleGains
                                                {
                                                    const auto style = GainStyleSelection(future, pass),
                                                               preset = GainPresetSelection(future, pass);
                                                    return { High(style, preset), Low(style, preset) };
                                                });
        require(std::abs(futureSchedule.Block(0, 3).high - .955f * .900f * .95f) < 1e-6f);
        require(std::abs(futureSchedule.Block(0, 3).low - (.861f + .838f + .784f) / 3) < 1e-6f);
        require(EffectiveBand(.8f,.5f,1,1)==.8f);
        require(EffectiveBand(.8f,1,1,1)==1 && EffectiveBand(.8f,.5f,.75f,0)==1);
        require(std::abs(EffectiveBand(.8f,.5f,.5f,.5f)-.95f)<1e-6f);
        // Mixed NR models: each pass uses its own table, then block high is a product
        // and low an arithmetic mean. SR A/K never participates in this calculation.
        const auto mixed = DlssNr::InterPass::MakeGainSchedule(3, true, true, false,
            [](unsigned pass) -> DlssNr::InterPass::ScheduleGains {
                const unsigned style = pass == 2 ? 2u : 1u;
                const unsigned model = pass == 1 ? 2u : 1u;
                return { EffectiveBand(High(style,model),.5f,1,1),
                         EffectiveBand(Low(style,model),.5f,1,1) };
            });
        require(std::abs(mixed.Block(0, 2).high - .75f * .900f) < 1e-6f);
        require(std::abs(mixed.Block(0,2).low - (.787f+.838f)/2)<1e-6f);
        require(mixed.expectedMask == 2u); // .900 Small Natural crosses .15 before the third mixed-model pass
        const auto mainNatural = DlssNr::InterPass::MakeGainSchedule(3, true, true, false,
            [](unsigned) -> DlssNr::InterPass::ScheduleGains { return { High(1),Low(1) }; });
        require(mainNatural.expectedMask == 3u); // .787 - .75*.75 > .15 before either next pass
        require(mainNatural.Block(2,3).low == Low(1)); // final low covers only the tail
        const auto defaultNatural =
            DlssNr::InterPass::MakeGainSchedule(3, true, true, false,
                                                [](unsigned) -> DlssNr::InterPass::ScheduleGains {
                                                    return { High(1, 0), Low(1, 0) };
                                                });
        require(defaultNatural.expectedMask == 0u); // 310.9 Default runs Small, not Main
        require(std::abs(defaultNatural.Block(0, 3).high - .900f * .900f * .900f) < 1e-6f);
        require(std::abs(defaultNatural.Block(0, 3).low - .838f) < 1e-6f);
        const auto oldDefaultNatural =
            DlssNr::InterPass::MakeGainSchedule(3, true, true, false,
                                                [](unsigned) -> DlssNr::InterPass::ScheduleGains {
                                                    return { High(1, 0, true), Low(1, 0, true) };
                                                });
        require(oldDefaultNatural.expectedMask == mainNatural.expectedMask);
        require(WorkingExtent(3840,.65f)==2496 && WorkingExtent(2160,.65f)==1404);
        require(WorkingExtent(3840,.59f)==2266 && WorkingExtent(2160,.59f)==1274);
        require(WorkingExtent(1919,1.0f)==1919 && WorkingExtent(1079,1.0f)==1079);
        require(WorkingExtent(1919,.65f)==1247 && WorkingExtent(1079,.65f)==701);
        {
            // Auto scale hysteresis: the exact raster only moves with the ordinary 16-pixel cell or the frame size.
            ScaleHold hold;
            require(hold.Hold(3840, 2160, 2496, 1408, .650f) == .650f);
            require(hold.Hold(3840, 2160, 2496, 1408, .652f) == .650f); // same cells: no new raster
            require(hold.Hold(3840, 2160, 2512, 1408, .654f) == .654f); // width cell moved
            require(hold.Hold(3840, 2160, 2512, 1424, .656f) == .656f); // height cell moved
            require(hold.Hold(2560, 1440, 2512, 1424, .657f) == .657f); // frame size changed
            require(WorkingExtent(3840, .650f) != WorkingExtent(3840, .652f)); // what the hold saves a rebuild for
        }
        require(MotionScale(1920,1920,1920)==1920); // native NR, game uses render-size vectors
        require(MotionScale(1920,2496,1920)==2496); // P65 of 3840, matched guides
        require(MotionScale(3840,2496,3840)==2496); // high-resolution motion texture
        require(MotionScale(-1,1274,1440)==-1*(1274.f/1440.f));
        require(MotionScale(1, 1274, 0, 1440) ==
                1274.f / 1440.f); // missing declared reference uses valid source, not allocation/depth
        require(MotionScale(1920, 2496, 0, 1920) == 2496);
        require(MotionScale(1,1274,0)==1); // unspecified game reference
        for (unsigned i = 0; i < 30; ++i)
            require(Preset(i) == (i == 0 || i == 11 ? i : 1u));
        require(Preset(UINT32_MAX)==1u);
        require(std::abs(GuidedRange(.25f) - .015f) < 1e-9f);
        require(std::abs(GuidedRange(.5f) - .015f) < 1e-9f);
        require(std::abs(GuidedRange(.7f) - .014232f) < 1e-9f);
        require(std::abs(GuidedRange(1.f) - .003f) < 2e-9f);
        require(GuidedRange(1.5f) == GuidedRange(1.f));
        require(GuidedRange(NAN) == .015f);
        float previousSigma = .015f;
        for (unsigned percent = 25; percent <= 200; ++percent)
        {
            const float sigma = GuidedRange(percent / 100.f);
            require(sigma <= previousSigma && sigma > 0.f);
            previousSigma = sigma;
            require(PrivatePreset(1, sigma) == (sigma < .01f ? 5u : 4u));
            require(PrivatePreset(11, sigma) == 11u);
            for (unsigned mode : { 0u, 1u, 2u, 11u })
                require(CanSelectUpscaleMode(mode, percent / 100.f) == (mode == 11u || mode == 0u || percent < 100));
            DlssNrConstants resolve {};
            SetGuidedRange(resolve, percent / 100.f);
            float inverse;
            std::memcpy(&inverse, &resolve.ExposureSourceWidth, 4);
            require(inverse == 1.f / (sigma * sigma));
        }
        require(PrivatePreset(1, .01f) == CnnD && PrivatePreset(1, std::nextafter(.01f, 0.f)) == CnnE);
        require(PrivatePreset(0, .003f) == NoPrivateDlss);
        PrivatePresetChoice latch;
        require(latch.Select(CnnPreference, true, .65f, .65f) == CnnD);
        require(latch.Select(CnnPreference, true, .65f, .98f) == CnnD);
        require(latch.Select(TransformerK, true, .65f, .98f) == TransformerK);
        require(latch.Select(CnnPreference, true, .65f, .98f) == CnnE);
        require(latch.Select(NoPrivateDlss, true, .65f, .98f) == NoPrivateDlss);
        latch = {};
        require(latch.Select(CnnPreference, true, .65f, .65f) == CnnD);

        // Still below 288 / 576 moving samples, moving from 432; in between the last reading stands. A reading has to
        // hold 50 ms before the preset follows it (both ways), then a 0.3 s fade; only a switch resets the next one.
        using DlssNr::SuperiorPrivate::CnnMotion;
        {
            CnnMotion motion;
            motion.Observe(287, 1.0);
            require(!motion.Advance(1.0));
            motion.Observe(287, 1.04);
            require(!motion.Advance(1.04) && motion.fade.weight == 1.f);
            motion.Observe(287, 1.06);
            require(!motion.Advance(1.06) && motion.fade.weight == 1.f);
            require(!motion.Advance(1.2) && !motion.idle && motion.fade.weight < 1.f);
            require(!motion.Advance(1.35) && !motion.idle);
            require(motion.Advance(1.36) && motion.idle && motion.fade.weight == 1.f);
            require(!motion.Advance(1.37));
            // A single moving reading while on E does not switch back (R2-F4: symmetric dwell).
            motion.Observe(432, 1.39);
            require(!motion.Advance(1.39) && !motion.Advance(1.43) && motion.fade.weight == 1.f);
            motion.Observe(100, 1.42);
            require(!motion.Advance(1.6) && motion.idle && motion.fade.weight == 1.f);
            // Two moving readings 50 ms apart do: fade from then, switch 0.3 s later.
            motion.Observe(432, 1.62);
            motion.Observe(432, 1.68);
            require(!motion.Advance(1.68) && motion.fade.weight == 1.f);
            require(!motion.Advance(1.9) && motion.idle && motion.fade.weight < 1.f);
            require(motion.Advance(1.98) && !motion.idle);
            motion.Invalidate();
            require(!motion.Advance(2.0) && motion.fade.weight == 1.f);
        }
        {
            // Hysteresis: from still, counts between 288 and 431 keep it still; from moving, they keep it moving.
            CnnMotion motion;
            motion.Observe(431, 1.0); // no earlier reading: in-between counts as moving
            require(!motion.quiet);
            motion.Observe(100, 1.05);
            motion.Observe(431, 1.08);
            require(motion.quiet);
            motion.Observe(432, 1.1);
            motion.Observe(300, 1.12);
            require(!motion.quiet);
        }
        {
            // Time going backwards or standing still is ignored; a gap over 0.5 s restarts the dwell.
            CnnMotion motion;
            motion.Observe(0, 1.0);
            motion.Observe(0, 0.9);
            require(motion.observed == 1.0);
            motion.Observe(0, 1.0);
            require(motion.observed == 1.0 && motion.since == 1.0);
            motion.Observe(0, 1.7);
            require(motion.since == 1.7);
        }
        {
            // A stale reading (over 0.5 s old) drops E back to D through the fade.
            CnnMotion motion;
            motion.Observe(0, 1.0);
            motion.Observe(0, 1.06);
            require(!motion.Advance(1.06));
            require(motion.Advance(1.4) && motion.idle);
            require(!motion.Advance(1.6) && motion.idle && motion.fade.weight == 1.f); // still fresh at 1.56 s
            require(!motion.Advance(1.7) && motion.fade.weight < 1.f);
            require(motion.Advance(2.0) && !motion.idle);
        }
        {
            // Fade on its own: reversal mid-fade climbs back without a switch; a long gap jumps the whole way.
            DlssNr::SuperiorPrivate::Fade fade;
            require(fade.Advance(false, 1.0) == 1.f); // the starting frame takes no time
            require(fade.Advance(false, 1.15) < 1.f && fade.weight > 0.f);
            require(fade.Advance(true, 1.2) > .5f && fade.Advance(true, 1.6) == 1.f);
            DlssNr::SuperiorPrivate::Fade gap;
            gap.Advance(false, 1.0);
            gap.Advance(false, 1.01);
            require(gap.Advance(false, 5.0) == 0.f);
        }
        // Resolve PSO slots: every combination lands in the 9-slot table, guided raw always in 6..8.
        for (bool raw : { false, true })
            for (bool guided : { false, true })
                for (bool packed : { false, true })
                    for (bool cached : { false, true })
                        for (bool sdr : { false, true })
                        {
                            const unsigned i = ResolveIndex(raw, guided, packed, cached, sdr);
                            require(i < 9u);
                            require(!guided || (i == (packed ? (cached ? 8u : 7u) : 6u)));
                        }
        require(ResolveIndex(true, false, false, false, false) == 2u && ResolveIndex(true, false, false, false, true) == 2u);
        require(ResolveIndex(false, false, true, false, true) == 5u && ResolveIndex(false, false, false, false, false) == 0u);
        // Frame-rate independence: 0.1 px per 60 Hz frame whatever the frame time; nonsense frame times count as 60 Hz.
        {
            using DlssNr::SuperiorPrivate::PerSecondScale;
            require(PerSecondScale(1000.f / 60.f) == 1.f);
            require(std::abs(PerSecondScale(1000.f / 240.f) - 4.f) < 1e-4f);
            require(std::abs(PerSecondScale(1000.f / 30.f) - .5f) < 1e-4f);
            require(PerSecondScale(0.f) == 1.f && PerSecondScale(-5.f) == 1.f && PerSecondScale(NAN) == 1.f);
            require(PerSecondScale(1e-3f) == 10.f && PerSecondScale(1e5f) == .1f);
        }
        {
            // Retire wait: the full bound, then give up once; nothing pending resets it; a later wait gets the full
            // bound again.
            using namespace DlssNr::SuperiorPrivate;
            using Step = RetireWait::Step;
            RetireWait wait;
            require(wait.Next(false) == Step::Go);
            for (unsigned i = 0; i < RetireWaitFrames; ++i)
                require(wait.Next(true) == Step::Wait);
            require(wait.Next(true) == Step::GiveUp);
            require(wait.Next(true) == Step::Wait); // only reached if the caller kept the stuck ones: a fresh bound
            for (unsigned i = 0; i < 10; ++i)
                require(wait.Next(true) == Step::Wait);
            require(wait.Next(false) == Step::Go);
            for (unsigned i = 0; i < RetireWaitFrames; ++i)
                require(wait.Next(true) == Step::Wait);
            require(wait.Next(true) == Step::GiveUp);

            // Hook retry: first attempt at once; throttled while it fails; at once again after the hook came off.
            HookRetry hook;
            require(hook.Due(false));
            for (unsigned i = 0; i < HookRetryFrames; ++i)
                require(!hook.Due(false));
            require(hook.Due(false));
            require(!hook.Due(true) && !hook.Due(true));
            require(hook.Due(false)); // came off: no throttle
            require(!hook.Due(false));

            // Idle: only after IdleAfterCalls evaluates without a Superior frame, then on every one until it runs.
            IdleWatch idle;
            for (unsigned i = 1; i < IdleAfterCalls; ++i)
                require(!idle.Due());
            require(idle.Due() && idle.Due());
            idle.Ran();
            require(!idle.Due());

            // Creation: runtime/feature missing or too old latches for the session; the rest is per generation.
            require(ClassifyCreate(1u, true) == CreateVerdict::Ok);
            require(ClassifyCreate(1u, false) == CreateVerdict::Generation);
            for (unsigned r : { NgxFeatureNotSupported, NgxPlatformError, NgxFeatureNotFound, NgxOutOfDate })
                require(ClassifyCreate(r, false) == CreateVerdict::Session);
            for (unsigned r : { NgxFail, NgxFail | 5u /* InvalidParameter */, NgxFail | 13u /* OutOfGPUMemory */ })
                require(ClassifyCreate(r, false) == CreateVerdict::Generation);
        }

        // Native-scale fallback is tested by the host integration contract.
        DlssNrConstants input{};input.Mode=0;input.Width=1920;input.Height=1080;input.DirectResolveFlags=ShaderFlag;
        for(uint32_t pass : {0u,1u})for(uint32_t mode=0;mode<5;++mode) {
            input.Passthrough=pass;input.ReversibleMode=mode;require(InputEncode(input,1920,1080));
        }
        input.Mode=1;require(!InputEncode(input,1920,1080));input.Mode=2;require(!InputEncode(input,1920,1080));input.Mode=0;
        input.ReversibleMode=5;require(!InputEncode(input,1920,1080));input.ReversibleMode=0;
        input.Passthrough=2;require(!InputEncode(input,1920,1080));input.Passthrough=0;
        input.DirectResolveFlags=0;require(!InputEncode(input,1920,1080));input.DirectResolveFlags=ShaderFlag|4;
        require(!InputEncode(input,1920,1080));input.DirectResolveFlags=ShaderFlag;
        require(!InputEncode(input,1921,1080) && !InputEncode(input,1920,1081));
        require(!InputEncode(input,1919,1080) && !InputEncode(input,1920,1079));
        input.Width=0;require(!InputEncode(input,0,1080));input.Width=1920;
        input.Height=0;require(!InputEncode(input,1920,0));input.Width=input.Height=1;require(InputEncode(input,1,1));
        DlssNrConstants exposure{};exposure.Mode=3;exposure.Width=exposure.Height=64;
        exposure.ExposureSourceWidth=3840;exposure.ExposureSourceHeight=2160;exposure.DirectResolveFlags=ShaderFlag;
        require(ExposureStage(exposure,3840,2160)==1);
        require(ExposureStage(exposure,3841,2160)==0 && ExposureStage(exposure,3840,2161)==0);
        exposure.Width=63;require(ExposureStage(exposure,3840,2160)==0);exposure.Width=64;
        exposure.Mode=11;exposure.Width=exposure.Height=1;require(ExposureStage(exposure,64,64)==2);
        require(ExposureStage(exposure,63,64)==0 && ExposureStage(exposure,64,63)==0);
        exposure.Width=2;require(ExposureStage(exposure,64,64)==0);exposure.Width=1;
        exposure.Mode=0;require(ExposureStage(exposure,64,64)==0);exposure.Mode=11;
        exposure.ExposureSourceWidth=0;require(ExposureStage(exposure,64,64)==0);exposure.ExposureSourceWidth=3840;
        exposure.ExposureSourceHeight=0;require(ExposureStage(exposure,64,64)==0);exposure.ExposureSourceHeight=2160;
        exposure.DirectResolveFlags=0;require(ExposureStage(exposure,64,64)==0);exposure.DirectResolveFlags=ShaderFlag|4;
        require(ExposureStage(exposure,64,64)==0);
        DlssNrConstants area{};area.Mode=2;area.Width=2496;area.Height=1404;area.DirectResolveFlags=ShaderFlag;
        require(AreaDownsample(area,3840,2160) && AreaDownsample(area,2496,2160) && AreaDownsample(area,3840,1404));
        require(!AreaDownsample(area,2496,1404) && !AreaDownsample(area,1920,1080));
        require(!AreaDownsample(area,0,2160) && !AreaDownsample(area,3840,0));
        area.Transfer=1;require(!AreaDownsample(area,3840,2160));area.Transfer=0;
        area.Mode=32;require(!AreaDownsample(area,3840,2160));area.Mode=2;
        area.DirectResolveFlags=0;require(!AreaDownsample(area,3840,2160));area.DirectResolveFlags=ShaderFlag|4;
        require(!AreaDownsample(area,3840,2160));area.DirectResolveFlags=ShaderFlag;
        area.Width=0;require(!AreaDownsample(area,3840,2160));area.Width=1;area.Height=0;
        require(!AreaDownsample(area,3840,2160));area.Height=1;require(AreaDownsample(area,1,2));
        DlssNrConstants low{};low.Mode=18;low.Transfer=1;low.Width=312;low.Height=176;low.DirectResolveFlags=ShaderFlag;
        require(LowResidual(low,2496,1404));
        low.Mode=34;require(!LowResidual(low,2496,1404));low.Mode=18;
        low.Transfer=0;require(!LowResidual(low,2496,1404));low.Transfer=1;
        low.Transfer=9;require(!LowResidual(low,2496,1404));low.Transfer=1;
        low.DirectResolveFlags=0;require(!LowResidual(low,2496,1404));low.DirectResolveFlags=ShaderFlag|4;
        require(!LowResidual(low,2496,1404));low.DirectResolveFlags=ShaderFlag;
        require(!LowResidual(low,0,1404) && !LowResidual(low,2496,0));
        low.Width=313;require(LowResidual(low,2497,1404) && !LowResidual(low,2496,1404));
        low.Width=312;require(LowResidual(low,2496,1404)); // 2496 is exactly divisible by eight.
        low.Height=175;require(!LowResidual(low,2496,1404));low.Height=176;
        low.Width=311;require(!LowResidual(low,2496,1404));low.Width=0;require(!LowResidual(low,2496,1404));
        low.Width=low.Height=1;require(LowResidual(low,1,1) && LowResidual(low,8,8) && !LowResidual(low,9,8));
        DlssNr::GuideRegion region {3,5,2560,1440};
        require(ReuseDepth(true,true,1920,1080,1920,1080,region,region));
        require(!ReuseDepth(false,true,1920,1080,1920,1080,region,region));
        require(!ReuseDepth(true,false,1920,1080,1920,1080,region,region));
        require(!ReuseDepth(true,true,1921,1080,1920,1080,region,region));
        require(!ReuseDepth(true,true,1920,1081,1920,1080,region,region));
        require(!ReuseDepth(true,true,0,1080,0,1080,region,region));
        require(!ReuseDepth(true,true,1920,0,1920,0,region,region));
        for(auto field : {&DlssNr::GuideRegion::x,&DlssNr::GuideRegion::y,
                          &DlssNr::GuideRegion::width,&DlssNr::GuideRegion::height}) {
            auto changed=region;++(changed.*field);
            require(!ReuseDepth(true,true,1920,1080,1920,1080,changed,region));
        }
        region.width=0;require(!ReuseDepth(true,true,1920,1080,1920,1080,region,region));
        region.width=2560;region.height=0;
        require(!ReuseDepth(true,true,1920,1080,1920,1080,region,region));
        DlssNrConstants resolve{};resolve.Mode=1;resolve.Transfer=9;resolve.Width=3840;resolve.Height=2160;
        resolve.ResidualHistoryValid=1;resolve.ApplyModel=1;resolve.DirectResolveFlags=ShaderFlag;
        require(NormalResolve(resolve,1920,1080) && NormalResolve(resolve,3840,1080) && NormalResolve(resolve,1920,2160));
        require(!NormalResolve(resolve,3840,2160) && !NormalResolve(resolve,7680,4320));
        require(!NormalResolve(resolve,0,1080) && !NormalResolve(resolve,1920,0) && !NormalResolve(resolve,7680,1080));
        for(auto field : {&DlssNrConstants::DebugView,&DlssNrConstants::CompareMode,&DlssNrConstants::ShowSkinMask}) {
            resolve.*field=1;require(!NormalResolve(resolve,1920,1080));resolve.*field=0;
        }
        resolve.ApplyModel=0;require(!NormalResolve(resolve,1920,1080));resolve.ApplyModel=1;
        resolve.Transfer=8;require(!NormalResolve(resolve,1920,1080));resolve.Transfer=9;
        resolve.Mode=18;require(!NormalResolve(resolve,1920,1080));resolve.Mode=1;
        resolve.ResidualHistoryValid=2;require(!NormalResolve(resolve,1920,1080));resolve.ResidualHistoryValid=1;
        resolve.DirectResolveFlags|=4;require(!NormalResolve(resolve,1920,1080));resolve.DirectResolveFlags=ShaderFlag;
        for(uint32_t mode=0;mode<12;++mode) {
            resolve.ReversibleMode=mode;
            for(uint32_t pass : {0u,1u,2u}) {
                resolve.Passthrough=pass;require(SoftKneeResolve(resolve)==(pass==0 && mode==0));
            }
            resolve.ReversibleMode=mode;resolve.Passthrough=1;require(NormalColorProfile(resolve)==(mode<=4?1:0));
            resolve.Passthrough=0;require(NormalColorProfile(resolve)==(mode==2?2:mode==4?3:0));
            resolve.Passthrough=2;require(NormalColorProfile(resolve)==0);
        }
        for(uint32_t mode : {2u,4u}) {
            resolve.ReversibleMode=mode;resolve.Passthrough=0;resolve.ReplaceDetailStrength=.5f;
            resolve.ModelWorkScale=.5f;require(NormalColorProfile(resolve)==0);
            resolve.Passthrough=1;require(NormalColorProfile(resolve)==0);
            resolve.ModelWorkScale=.999f;require(NormalColorProfile(resolve)==1);
            resolve.ModelWorkScale=1;require(NormalColorProfile(resolve)==1);
            resolve.ModelWorkScale=0;require(NormalColorProfile(resolve)==1);
            resolve.ModelWorkScale=.5f;resolve.ReplaceDetailStrength=0;require(NormalColorProfile(resolve)==1);
        }
        resolve.Width=resolve.Height=1;require(!NormalResolve(resolve,1,1)); // A rounded 1x1 is not reduced.
        for(uint32_t mode=0;mode<=10;++mode) {
            cfg.DlssNrTransfer.value=mode;
            require(!Enabled(cfg));
        }
        {
            // Direct DLSS SR (SuperiorMode 0). Mode 1 is untouched: only the value 0 selects the new one, whatever else is read.
            for (uint32_t mode : { 1u, 2u, 3u, 99u, UINT32_MAX })
                require(ClampMode(mode) == ModeResidualDlaa && !DirectSrSelected(mode));
            require(ClampMode(0) == ModeDirectSr && DirectSrSelected(0));
            // Out-of-range or NaN readings fall back to the default; the others clamp to 0..1.
            require(DirectSrSharpness(NAN) == DefaultDirectSrSharpness && DirectSrSharpness(INFINITY) == DefaultDirectSrSharpness);
            require(DirectSrSharpness(-1.f) == 0.f && DirectSrSharpness(2.f) == 1.f && DirectSrSharpness(.3f) == .3f);
            require(NativeDetail(NAN) == 0.f && NativeDetail(-3.f) == 0.f && NativeDetail(7.f) == 1.f && NativeDetail(.5f) == .5f);

            DirectSrInput in;
            in.workW = 2496; in.workH = 1404; in.width = 3840; in.height = 2160; in.haveDepth = true;
            // The default and every other value of the mode keep mode 1 and report nothing to change.
            for (uint32_t mode : { 1u, 2u, 99u })
            {
                in.mode = mode;
                require(DirectSrDecision(in) == DirectSrWhy::NotSelected && !DirectSrWanted(in));
            }
            in.mode = 0;
            require(DirectSrDecision(in) == DirectSrWhy::Running && DirectSrWanted(in));
            in.haveDepth = false;
            require(DirectSrDecision(in) == DirectSrWhy::NoDepth && DirectSrWanted(in)); // the depth may come back
            in.haveDepth = true;
            in.compressed = true;
            require(DirectSrDecision(in) == DirectSrWhy::Compressed && !DirectSrWanted(in));
            in.compressed = false;
            in.supersampled = true;
            require(DirectSrDecision(in) == DirectSrWhy::AtNative);
            in.supersampled = false;
            for (auto size : { std::pair<unsigned, unsigned>{ 3840, 2160 }, { 4000, 2160 }, { 2496, 2400 }, { 0, 1404 }, { 2496, 0 } })
            {
                auto at = in;
                at.workW = size.first; at.workH = size.second;
                require(DirectSrDecision(at) == DirectSrWhy::AtNative && !DirectSrWanted(at));
            }
            require(BelowNative(3840, 1404, 3840, 2160) && BelowNative(2496, 2160, 3840, 2160));
            in.savedPreset = 0;
            require(DirectSrDecision(in) == DirectSrWhy::NoPrivateDlss);
            in.savedPreset = 11;
            require(DirectSrDecision(in) == DirectSrWhy::Running);
            in.srUnavailable = true;
            require(DirectSrDecision(in) == DirectSrWhy::SrUnavailable && !DirectSrWanted(in));
            in.srUnavailable = false;
            // A failed Direct creation is latched by the caller: the decision then says why and no Direct generation is built.
            in.createFailed = true;
            require(DirectSrDecision(in) == DirectSrWhy::CreateFailed && !DirectSrWanted(in));
            in.createFailed = false;
            require(DirectSrWanted(in));
            // Below a third of the output size Direct is refused with its own reason: 34% passes, 33% does not.
            {
                auto tiny = in;
                tiny.workW = 1306; tiny.workH = 734; // 34.01% / 33.98%: the tinyer axis decides
                require(DirectSrDecision(tiny) == DirectSrWhy::TooSmall && !DirectSrWanted(tiny));
                tiny.workW = 1306; tiny.workH = 735; // 34.01% on both
                require(DirectSrDecision(tiny) == DirectSrWhy::Running);
                tiny.workW = 1280; tiny.workH = 720; // 33.3%
                require(DirectSrDecision(tiny) == DirectSrWhy::TooSmall);
                tiny.workW = 2496; tiny.workH = 700; // one narrow axis is enough
                require(DirectSrDecision(tiny) == DirectSrWhy::TooSmall);
            }
            for (auto why : { DirectSrWhy::Compressed, DirectSrWhy::AtNative, DirectSrWhy::NoPrivateDlss,
                              DirectSrWhy::SrUnavailable, DirectSrWhy::NoDepth, DirectSrWhy::TooSmall,
                              DirectSrWhy::CreateFailed, DirectSrWhy::Starting })
                require(DirectSrWhyText(why)[0] != 0);
            require(DirectSrWhyText(DirectSrWhy::Running)[0] == 0 && DirectSrWhyText(DirectSrWhy::NotSelected)[0] == 0);

            // The model: CNN asks for E (no D/E switch, so no resident second feature), K stays, cheaper = D.
            require(DirectSrPreset(1, false) == CnnE && DirectSrPreset(11, false) == TransformerK);
            require(DirectSrPreset(1, true) == CnnD && DirectSrPreset(11, true) == CnnD);
            require(DirectSrPreset(0, false) == NoPrivateDlss && DirectSrPreset(0, true) == NoPrivateDlss);
            require(DirectSrNeedsGhostField(TransformerK, false) && !DirectSrNeedsGhostField(TransformerK, true));
            require(!DirectSrNeedsGhostField(CnnE, false) && !DirectSrNeedsGhostField(CnnD, false));

            // NGX quality value for work -> output.
            require(DirectSrPerfQuality(2496, 1404, 3840, 2160) == 2);  // 65%
            require(DirectSrPerfQuality(2227, 1253, 3840, 2160) == 1);  // 58%
            require(DirectSrPerfQuality(1920, 1080, 3840, 2160) == 0);  // 50%
            require(DirectSrPerfQuality(1280, 720, 3840, 2160) == 3);   // 33%
            require(DirectSrPerfQuality(3840, 2160, 3840, 2160) == 5);  // DLAA
            require(DirectSrPerfQuality(2381, 1340, 3840, 2160) == 2 && DirectSrPerfQuality(2380, 1339, 3840, 2160) == 1);
            require(DirectSrPerfQuality(2380, 1300, 3840, 2160) == 1); // the smaller axis decides
            require(DirectSrPerfQuality(1536, 864, 3840, 2160) == 0 && DirectSrPerfQuality(1535, 863, 3840, 2160) == 3);

            // R2 jitter: inside +-0.5, near zero mean over a window, not repeating over 16 frames, wraps on its index.
            double sumX = 0, sumY = 0;
            for (uint64_t i = 0; i < 4096; ++i)
            {
                const auto j = JitterAt(i);
                require(j.x >= -.5f && j.x < .5f && j.y >= -.5f && j.y < .5f);
                sumX += j.x; sumY += j.y;
                require(i < 16 || j.x != JitterAt(i - 16).x || j.y != JitterAt(i - 16).y);
            }
            require(std::abs(sumX / 4096) < .02 && std::abs(sumY / 4096) < .02);
            require(JitterAt(JitterWrap).x == JitterAt(0).x && JitterAt(JitterWrap + 5).y == JitterAt(5).y);
            for (uint64_t i = 0; i < 64; ++i)
            {
                const auto h = HaltonAt(i);
                require(h.x > -.5f && h.x < .5f && h.y > -.5f && h.y < .5f);
                require(h.x == HaltonAt(i + 16).x && h.y == HaltonAt(i + 16).y);
            }
            const auto active = [](bool enabled, bool before, bool hold, unsigned w, unsigned h)
            { return DirectSrJitterWhy(enabled, before, hold, w, h, 3840, 2160); };
            require(active(true, false, false, 2496, 1404) == JitterWhy::Active);
            require(active(false, false, false, 2496, 1404) == JitterWhy::UserOff);
            require(active(true, true, false, 2496, 1404) == JitterWhy::BeforeSr);
            require(active(true, false, true, 2496, 1404) == JitterWhy::Hold);
            require(active(true, false, false, 3840, 2160) == JitterWhy::AtNative);
            require(active(true, false, false, 1500, 843) == JitterWhy::LowScale); // 39%
            require(active(true, false, false, 1536, 864) == JitterWhy::Active);   // 40%
            // More than one Neural Rendering pass reads the jittered picture against an unjittered guide: no jitter.
            require(DirectSrJitterWhy(true, false, false, 2496, 1404, 3840, 2160, 1) == JitterWhy::Active);
            require(DirectSrJitterWhy(true, false, false, 2496, 1404, 3840, 2160, 2) == JitterWhy::MultiPass);
            require(DirectSrJitterWhy(true, false, false, 2496, 1404, 3840, 2160, 3) == JitterWhy::MultiPass);
            {
                const auto multi = DirectSrJitter(true, false, false, 2496, 1404, 3840, 2160, 7, 2);
                require(multi.x == 0.f && multi.y == 0.f);
                const auto single = DirectSrJitter(true, false, false, 2496, 1404, 3840, 2160, 7, 1);
                require(single.x == JitterAt(7).x && single.y == JitterAt(7).y);
            }
            for (auto why : { JitterWhy::Active, JitterWhy::UserOff, JitterWhy::BeforeSr, JitterWhy::AtNative, JitterWhy::Hold,
                              JitterWhy::LowScale, JitterWhy::MultiPass })
                require(JitterWhyText(why)[0] != 0);
            const auto off = DirectSrJitter(false, false, false, 2496, 1404, 3840, 2160, 7);
            require(off.x == 0.f && off.y == 0.f);
            const auto held = DirectSrJitter(true, false, true, 2496, 1404, 3840, 2160, 7);
            require(held.x == 0.f && held.y == 0.f);
            const auto full = DirectSrJitter(true, false, false, 2496, 1404, 3840, 2160, 7);
            require(full.x == JitterAt(7).x && full.y == JitterAt(7).y);
            const auto low = DirectSrJitter(true, false, false, 1536, 864, 3840, 2160, 7);
            require(std::abs(low.x) < std::abs(full.x) || JitterAt(7).x == 0.f);
            require(std::abs(low.x - JitterAt(7).x * .35f) < 1e-6f);
        }
        // What the private DLSS is created with. Residual DLAA must keep exactly the release values; Direct DLSS SR upscales
        // to the output with the quality its ratio asks for, and flags neither HDR nor auto exposure (a [0,1] carrier).
        {
            const auto m1 = PrivateCreationFor(false, 2496, 1404, 3840, 2160, false);
            require(m1.outW == 2496 && m1.outH == 1404 && m1.perfQuality == 5);
            require(m1.mvLowRes && m1.autoExposure && m1.isHdr && !m1.depthInverted);
            require(PrivateCreationFor(false, 2496, 1404, 3840, 2160, true).depthInverted);
            const auto d = PrivateCreationFor(true, 2496, 1404, 3840, 2160, false);
            require(d.outW == 3840 && d.outH == 2160 && d.perfQuality == DirectSrPerfQuality(2496, 1404, 3840, 2160));
            require(d.mvLowRes && !d.autoExposure && !d.isHdr && !d.depthInverted);
            require(PrivateCreationFor(true, 2496, 1404, 3840, 2160, true).depthInverted);
        }
        std::cout << "Superior policy PASS: Main/Small/Default/legacy presets on 310.8 and 310.9, mixed gain blocks "
                     "and schedules, No DLSS / CNN D-E / Transformer K, guides and PSO guards\n";
    }catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}
}
