#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <string>
#include "DlssNr_GuidedShaping.h"
#include "DlssNr_InterPassSchedule.h"

namespace DlssNr::SuperiorScaling
{
// Runtime state, defined with the D3D12 pipeline (DlssNr_Dx12.cpp). Status: the last thing worth telling the user.
std::string Status();
// Why Superior is not running this session (empty while it runs); the ordinary path uses Matched residual meanwhile.
// Selecting Superior again retries. SrUnavailable: the NGX DLSS SR runtime itself could not be used here; Superior
// then runs without its private DLSS (like No DLSS) until it is selected again.
std::string Unavailable();
bool SrUnavailable();
// The game's NGX D3D12 runtime is shutting down: every NGX handle is about to be destroyed by NGX itself.
void NgxDx12Shutdown();
constexpr uint32_t Transfer = 11u;
// Where Superior cannot run (no NGX DLSS SR, no depth, or on native Vulkan the cases in DlssNr_SuperiorVkRule.h), the
// ordinary path runs Matched residual.
constexpr uint32_t FallbackTransfer = 1u;
constexpr uint32_t ShaderFlag = 65536u;
constexpr uint32_t LowGroupHeight = 16u;
inline bool Enabled(uint32_t transfer) { return transfer == Transfer; }
template <class C> inline bool Enabled(const C& cfg) { return Enabled(cfg.DlssNrTransfer.value_or_default()); }
constexpr unsigned NoPrivateDlss = 0, CnnPreference = 1, CnnD = 4, CnnE = 5, TransformerK = 11;
// Only the running K model builds the shared pre-DLSS bias/post-DLSS repair field.
constexpr bool NeedsGhostField(unsigned actualPreset) { return actualPreset == TransformerK; }
inline unsigned Preset(unsigned preset)
{
    return preset == NoPrivateDlss || preset == TransformerK ? preset : CnnPreference;
}
// Preserve the saved CNN/Transformer preference. CNN switches from D to E only
// below the range-sigma threshold; compression itself does not choose the model.
inline unsigned PrivatePreset(unsigned saved, float rangeSigma)
{
    const auto preference = Preset(saved);
    return preference == CnnPreference ? (rangeSigma < .01f ? CnnE : CnnD) : preference;
}
inline float GuidedRange(float scale)
{
    const float t = std::isfinite(scale) ? std::clamp((scale - .5f) * 2.f, 0.f, 1.f) : 0.f;
    return .015f - .012f * t * t * t;
}
// CNN's D or E is picked once from the scale it starts at, also under Auto: following a moving render size would
// recreate the private DLSS and reset history. A changed setting picks again, and so does NR or NGX shutdown (a new
// device or runtime). Recreating resources must not unlatch it.
struct PrivatePresetChoice
{
    unsigned preference = 0, selected = CnnD;
    float manualScale = 0.f;
    bool automatic = false, valid = false;
    unsigned Select(unsigned saved, bool isAuto, float configuredScale, float effectiveScale)
    {
        configuredScale = std::isfinite(configuredScale) ? configuredScale : 1.f;
        const unsigned wanted = Preset(saved);
        if (!valid || preference != wanted || automatic != isAuto || manualScale != configuredScale)
        {
            preference = wanted;
            automatic = isAuto;
            manualScale = configuredScale;
            selected = PrivatePreset(wanted, GuidedRange(effectiveScale));
            valid = true;
        }
        return selected;
    }
};
inline bool PrivatePresetChanged(unsigned previous, unsigned requested) { return previous != requested; }

// ---- Direct DLSS SR ([DlssNr] SuperiorMode = 0) ---------------------------------------------------------------------
// Mode 1 (Residual DLAA) is the existing Superior Scaling; everything above this line is its own and unchanged. Mode 0
// lets the private DLSS super-resolve the answer from the Model resolution to the output size instead of steadying it
// at the Model resolution. Any value that is not 0 reads as mode 1, at every reader.
constexpr uint32_t ModeDirectSr = 0u, ModeResidualDlaa = 1u;
inline uint32_t ClampMode(uint32_t mode) { return mode == ModeDirectSr ? ModeDirectSr : ModeResidualDlaa; }
inline bool DirectSrSelected(uint32_t mode) { return ClampMode(mode) == ModeDirectSr; }

// A value 0..1 from the ini; a missing, hand-edited or NaN value reads as `fallback`.
inline float ClampUnit(float value, float fallback)
{
    return std::isfinite(value) ? std::clamp(value, 0.0f, 1.0f) : fallback;
}
constexpr float DefaultDirectSrSharpness = 0.65f;
inline float DirectSrSharpness(float value) { return ClampUnit(value, DefaultDirectSrSharpness); }
inline float NativeDetail(float value) { return ClampUnit(value, 0.0f); }

// Why Direct DLSS SR is not what runs. Everything but Running means mode 1 (or its raw fallback) does, and the menu
// says so.
enum class DirectSrWhy : uint8_t
{
    Running,
    NotSelected,   // SuperiorMode is not 0
    Compressed,    // Compress screen edges is on (its packed picture is not supported)
    AtNative,      // the Model resolution is 100% or more (also supersampling)
    NoPrivateDlss, // the private DLSS preset is No DLSS
    SrUnavailable, // NVIDIA's DLSS super resolution cannot be used here
    NoDepth,       // the game gives no depth this frame
    TooSmall,      // the Model resolution is under 34% (the DLSS has no mode that small)
    CreateFailed,  // the private DLSS could not be built for Direct DLSS SR (latched until SuperiorMode is changed)
    Starting       // Direct DLSS SR is wanted and its DLSS is being built (or the old one is still retiring)
};
struct DirectSrInput
{
    uint32_t mode = ModeResidualDlaa;
    unsigned savedPreset = 1u;
    bool srUnavailable = false, haveDepth = false, compressed = false, supersampled = false, createFailed = false;
    unsigned workW = 0, workH = 0, width = 0, height = 0;
};
// Below 100% means smaller than the frame in at least one direction and not larger in the other.
inline bool BelowNative(unsigned workW, unsigned workH, unsigned width, unsigned height)
{
    return workW && workH && width && height && workW <= width && workH <= height && (workW < width || workH < height);
}
// Under a third of the output size the DLSS has no mode (Ultra Performance is 33.3%).
constexpr float MinDirectScale = 0.34f;
inline DirectSrWhy DirectSrDecision(const DirectSrInput& in)
{
    if (!DirectSrSelected(in.mode))
        return DirectSrWhy::NotSelected;
    if (in.compressed)
        return DirectSrWhy::Compressed;
    if (in.supersampled || !BelowNative(in.workW, in.workH, in.width, in.height))
        return DirectSrWhy::AtNative;
    if (std::min(float(in.workW) / float(in.width), float(in.workH) / float(in.height)) < MinDirectScale)
        return DirectSrWhy::TooSmall;
    if (Preset(in.savedPreset) == NoPrivateDlss)
        return DirectSrWhy::NoPrivateDlss;
    if (in.srUnavailable)
        return DirectSrWhy::SrUnavailable;
    if (in.createFailed)
        return DirectSrWhy::CreateFailed;
    return in.haveDepth ? DirectSrWhy::Running : DirectSrWhy::NoDepth;
}
// Whether a Direct DLSS SR generation is built (the depth may come and go frame by frame, so it is not part of this).
inline bool DirectSrWanted(DirectSrInput in)
{
    in.haveDepth = true;
    return DirectSrDecision(in) == DirectSrWhy::Running;
}
// The line the menu shows under the mode. Empty while Direct DLSS SR runs.
inline const char* DirectSrWhyText(DirectSrWhy why)
{
    switch (why)
    {
    case DirectSrWhy::Compressed:
        return "Direct DLSS SR does not run with Compress screen edges. Using Residual DLAA.";
    case DirectSrWhy::AtNative:
        return "Direct DLSS SR needs a Model resolution below 100%. Using Residual DLAA.";
    case DirectSrWhy::NoPrivateDlss:
        return "Direct DLSS SR needs a CNN or Transformer model. Using Residual DLAA.";
    case DirectSrWhy::SrUnavailable:
        return "Direct DLSS SR needs NVIDIA's DLSS here. Using Residual DLAA.";
    case DirectSrWhy::NoDepth:
        return "Direct DLSS SR needs the game's depth, which this frame has none of. Neural Rendering runs without "
               "DLSS.";
    case DirectSrWhy::TooSmall:
        return "Direct DLSS SR needs at least 34% Model resolution. Using Residual DLAA.";
    case DirectSrWhy::CreateFailed:
        return "Direct DLSS SR could not be set up here. Using Residual DLAA until the mode is changed.";
    case DirectSrWhy::Starting:
        return "Direct DLSS SR is starting. Neural Rendering runs without DLSS until it is ready.";
    default:
        return "";
    }
}
// The model Direct DLSS SR asks for: a CNN preference runs E (sharper, and no resident second feature or motion probe
// as Residual DLAA keeps for its D/E switch), Transformer stays K, and the cheaper variant always runs the fast CNN D.
inline unsigned DirectSrPreset(unsigned saved, bool perf)
{
    const auto preference = Preset(saved);
    if (preference == NoPrivateDlss)
        return NoPrivateDlss;
    if (perf)
        return CnnD;
    return preference == CnnPreference ? CnnE : preference;
}
// The disocclusion field (Transformer K only) costs a pass the cheaper variant leaves out.
constexpr bool DirectSrNeedsGhostField(unsigned actualPreset, bool perf)
{
    return !perf && actualPreset == TransformerK;
}
// NGX's PerfQualityValue for the creation of a feature that upscales work -> out: 0 max performance, 1 balanced,
// 2 max quality, 3 ultra performance, 5 DLAA (UltraQuality is left out on purpose).
inline int DirectSrPerfQuality(unsigned workW, unsigned workH, unsigned outW, unsigned outH)
{
    if (!BelowNative(workW, workH, outW, outH))
        return 5;
    const float scale = std::min(float(workW) / float(outW), float(workH) / float(outH));
    return scale >= 0.62f ? 2 : scale >= 0.54f ? 1 : scale >= 0.40f ? 0 : 3;
}

// The sub-pixel jitter of Direct DLSS SR: the model input is taken this far (in pixels of the Model resolution) from
// where it sits, and the private DLSS is told. R2 quasi-random sequence (M. Roberts, plastic constant), never repeats
// in a short window and has no 16-frame beat. Off while the picture is held or before the game's upscaler (the guides
// would not match), at 100% and above, and below 40% Model resolution (the shift would blur more than it adds). A
// Halton (2, 3) sequence stays possible behind JitterAt if this one shimmers.
struct JitterPair
{
    float x = 0.0f, y = 0.0f;
};
enum class JitterWhy : uint8_t
{
    Active,
    UserOff,
    BeforeSr,
    AtNative,
    Hold,
    LowScale,
    MultiPass // more than one Neural Rendering pass: the guides between passes are not shifted
};
inline JitterWhy DirectSrJitterWhy(bool enabled, bool beforeUpscale, bool hold, unsigned workW, unsigned workH,
                                   unsigned nativeW, unsigned nativeH, unsigned passes = 1)
{
    if (!enabled)
        return JitterWhy::UserOff;
    if (beforeUpscale)
        return JitterWhy::BeforeSr;
    if (!BelowNative(workW, workH, nativeW, nativeH))
        return JitterWhy::AtNative;
    if (passes > 1)
        return JitterWhy::MultiPass;
    if (hold)
        return JitterWhy::Hold;
    return std::min(float(workW) / float(nativeW), float(workH) / float(nativeH)) < 0.399f ? JitterWhy::LowScale
                                                                                           : JitterWhy::Active;
}
// Index n, wrapped at 2^24 frames (about 77 hours at 60 fps) so the double arithmetic never loses its fraction.
constexpr uint64_t JitterWrap = 16777216ull;
inline JitterPair JitterAt(uint64_t frameIndex)
{
    constexpr double kPhi2 = 1.32471795724474602596;
    const double n = double((frameIndex % JitterWrap) + 1ull);
    return { float(std::fmod(0.5 + n / kPhi2, 1.0) - 0.5), float(std::fmod(0.5 + n / (kPhi2 * kPhi2), 1.0) - 0.5) };
}
// The alternative: Halton (2, 3), 1-based, centred on zero. Not used.
inline JitterPair HaltonAt(uint64_t frameIndex)
{
    const auto radical = [](uint64_t i, unsigned base)
    {
        double f = 1.0, r = 0.0;
        for (; i > 0; i /= base)
        {
            f /= base;
            r += f * double(i % base);
        }
        return r;
    };
    const uint64_t n = (frameIndex % 16ull) + 1ull;
    return { float(radical(n, 2) - 0.5), float(radical(n, 3) - 0.5) };
}
inline JitterPair DirectSrJitter(bool enabled, bool beforeUpscale, bool hold, unsigned workW, unsigned workH,
                                 unsigned nativeW, unsigned nativeH, uint64_t frameIndex, unsigned passes = 1)
{
    if (DirectSrJitterWhy(enabled, beforeUpscale, hold, workW, workH, nativeW, nativeH, passes) != JitterWhy::Active)
        return {};
    const float scale = std::min(float(workW) / float(nativeW), float(workH) / float(nativeH));
    // Full amplitude from 65% Model resolution, shrinking to about a third of it at 40%.
    const float amp = scale >= 0.65f ? 1.0f : 0.35f + 0.65f * std::max(0.0f, (scale - 0.40f) / 0.25f);
    const auto j = JitterAt(frameIndex);
    return { j.x * amp, j.y * amp };
}
inline const char* JitterWhyText(JitterWhy why)
{
    switch (why)
    {
    case JitterWhy::UserOff:
        return "off (switched off)";
    case JitterWhy::BeforeSr:
        return "off (Neural Rendering runs before the game's upscaler)";
    case JitterWhy::AtNative:
        return "off (Model resolution 100% or more)";
    case JitterWhy::Hold:
        return "off (picture held)";
    case JitterWhy::LowScale:
        return "off (Model resolution under 40%)";
    case JitterWhy::MultiPass:
        return "off (more than one Neural Rendering pass)";
    default:
        return "on";
    }
}

// How the private DLSS is created, in plain values the NGX flags are built from (Pipeline.inl). Residual DLAA keeps the
// values it always had: DLAA at the Model resolution, flagged HDR with auto exposure. Direct DLSS SR upscales to the
// output size, quality value from the Model resolution, and its carrier is a plain [0, 1] picture.
struct PrivateCreation
{
    unsigned outW = 0, outH = 0;
    int perfQuality = 5; // NGX PerfQualityValue: 5 = DLAA
    bool mvLowRes = true, autoExposure = true, isHdr = true, depthInverted = false;
};
inline PrivateCreation PrivateCreationFor(bool direct, unsigned workW, unsigned workH, unsigned width, unsigned height,
                                          bool depthInverted)
{
    PrivateCreation c;
    c.depthInverted = depthInverted;
    if (!direct)
    {
        c.outW = workW;
        c.outH = workH;
        return c;
    }
    c.outW = width;
    c.outH = height;
    c.perfQuality = DirectSrPerfQuality(workW, workH, width, height);
    c.autoExposure = c.isHdr = false;
    return c;
}

// What the menu shows about Direct DLSS SR, written by the D3D12 resolve (DlssNr_Dx12.cpp), read by the menu.
struct DirectSrLive
{
    DirectSrWhy why = DirectSrWhy::NotSelected;
    bool running = false, perf = false;
    JitterWhy jitter = JitterWhy::UserOff;
    unsigned preset = 0, workW = 0, workH = 0, outW = 0, outH = 0;
};
DirectSrLive DirectSr();

// Final Superior composition does not use meter dimensions. Pass inverse range
// variance as float bits without growing the 256-byte composition ABI.
template <class P> inline void SetGuidedRange(P& p, float scale)
{
    const float sigma = GuidedRange(scale);
    const float inverse = 1.f / (sigma * sigma);
    std::memcpy(&p.ExposureSourceWidth, &inverse, sizeof(inverse));
}
// Superior Scaling is selectable on every route: where it cannot run (see DlssNr_SuperiorVkRule.h for native Vulkan)
// the ordinary path runs Matched residual and the status line under the combo says why.
inline bool CanSelectUpscaleMode(unsigned mode, float scale)
{
    return mode == Transfer || mode == 0u || (mode <= 2u && scale < .999f);
}
// -1 keeps the generic PSO. Specialization changes no user setting or colour calculation.
// The fallback resolve PSO slot (DlssNr_Dx12::_superiorResolve, 9 slots). The raw (non-temporal) resolve compiles
// to the same bytecode for SDR and HDR: one blob, one PSO (slot 2). Guided raw: the No DLSS / not-yet-ready
// private path, unpacked 6, packed 7, packed with the cached warp 8.
inline unsigned ResolveIndex(bool rawAnswer, bool guidedRaw, bool packed, bool cachedWarp, bool sdr)
{
    return guidedRaw   ? (packed ? (cachedWarp ? 8u : 7u) : 6u)
           : packed    ? 4u + (sdr ? 1u : 0u)
           : rawAnswer ? 2u
                       : (sdr ? 1u : 0u);
}
inline int NormalResolveVariant(bool rawAnswer, bool packed, unsigned passthrough, unsigned mapping, unsigned debugView,
                                unsigned compareMode, unsigned applyModel)
{
    if (rawAnswer || debugView || compareMode || !applyModel)
        return -1;
    const int variant = passthrough     ? (mapping == 0u ? 0 : -1)
                        : mapping == 0u ? 1
                        : mapping == 2u ? 2
                        : mapping == 4u ? 3
                        : mapping == 6u ? 4
                                        : -1;
    return variant < 0 ? -1 : variant + (packed ? 5 : 0);
}
// How Superior Scaling resolved a composed frame. None: the ordinary resolve ran (Superior not selected, at 100%
// without stabilization, or given up on); Raw: its own resolve on NR's answer (No DLSS, or the private DLSS still
// building); NoDepth: the private DLSS is ready but the frame has no game depth, so the raw answer is resolved;
// PrivateDlss: the private DLSS's steadied residual; DirectSr: the private DLSS's super-resolved answer (SuperiorMode
// 0).
enum class Resolve : unsigned char
{
    None,
    Raw,
    NoDepth,
    PrivateDlss,
    DirectSr
};

// What the log and the menu report as the resolve: it moves only after `kFrames` frames in a row agree, so a path
// whose depth comes and goes frame by frame does not write a log line (and flip the menu line) on every frame.
struct ResolveHold
{
    static constexpr unsigned kFrames = 30;
    Resolve shown = Resolve::None;
    Resolve candidate = Resolve::None;
    unsigned run = 0;

    Resolve Update(Resolve now)
    {
        if (now == shown)
        {
            run = 0;
            return shown;
        }
        run = now == candidate ? run + 1 : 1;
        candidate = now;
        if (run >= kFrames)
        {
            shown = now;
            run = 0;
        }
        return shown;
    }
};

// The composition log's "transfer" words. `transfer` is the setting ([DlssNr] Transfer), `resolve` and `preset` what
// the last frame did. The shared resolve runs Matched residual whenever Superior does not resolve, which the log used
// to print for every Superior frame.
inline std::string TransferLogName(uint32_t transfer, Resolve resolve, unsigned preset)
{
    if (!Enabled(transfer))
        return transfer == 2u ? "NVIDIA residual" : transfer == 1u ? "matched residual" : "classic";

    switch (resolve)
    {
    case Resolve::PrivateDlss:
        return "Superior Scaling (private DLSS preset " + std::to_string(preset) + ")";
    case Resolve::DirectSr:
        return "Superior Scaling (Direct DLSS SR, private DLSS preset " + std::to_string(preset) + ")";
    case Resolve::NoDepth:
        return "Superior Scaling without DLSS (no game depth for the private DLSS)";
    case Resolve::Raw:
        return "Superior Scaling without DLSS";
    default:
        return "matched residual (Superior Scaling selected, not resolving)";
    }
}

// 310.8 has only Main. On 310.9, only A (1) selects Main; Default (0), B (2)
// and the legacy saved value 3 select Small. This is independent of SR's A/K.
inline bool MainOnlyRuntime(unsigned major, unsigned minor) { return major == 310u && minor < 9u; }
inline unsigned EffectiveNrPreset(unsigned requested, bool mainOnly) { return mainOnly || requested == 1u ? 1u : 2u; }
// Calibrated IDs: styles Standard/Natural/Cinematic; presets Default/A/B and legacy Small alias 3.
constexpr float UncalibratedHigh = .950f, UncalibratedLow = .850f;
inline bool Calibrated(unsigned style, unsigned nrPreset) { return style < 3u && nrPreset <= 3u; }
// The preset and style the model actually runs with: the same clamps as PassPreset/PassStyle (PassProfiles.h), so a
// hand-edited ini value above the range gets the calibrated gains of the model that really runs.
template <class C> inline unsigned GainPresetSelection(const C& cfg, unsigned pass)
{
    if (pass == 1 && cfg.DlssNrPass2Preset.has_value())
        return std::min(cfg.DlssNrPass2Preset.value(), 3u);
    if (pass == 2 && cfg.DlssNrPass3Preset.has_value())
        return std::min(cfg.DlssNrPass3Preset.value(), 3u);
    return std::min(cfg.DlssNrPreset.value_or_default(), 3u);
}
template <class C> inline unsigned GainStyleSelection(const C& cfg, unsigned pass)
{
    if (pass == 1 && cfg.DlssNrPass2Style.has_value())
        return std::min(cfg.DlssNrPass2Style.value(), 2u);
    if (pass == 2 && cfg.DlssNrPass3Style.has_value())
        return std::min(cfg.DlssNrPass3Style.value(), 2u);
    if (pass >= 3 && pass < 30 && cfg.DlssNrExtraPasses[pass - 3].style.has_value())
        return std::min(cfg.DlssNrExtraPasses[pass - 3].style.value(), 2u);
    return std::min(cfg.DlssNrStyle.value_or_default(), 2u);
}
// The table a pass's gains are looked up in. A pass an engine set runs as its Model B is the small network whatever
// the DLL's version says (the engine's Model B does not depend on the DLL); any other pass follows the DLL's own rule.
struct GainTable
{
    unsigned preset;
    bool mainOnly;
};
inline GainTable TableFor(unsigned requestedPreset, bool mainOnly, bool engineModelB)
{
    return engineModelB ? GainTable { 2u, false } : GainTable { requestedPreset, mainOnly };
}
inline float High(unsigned style, unsigned nrPreset = 1u, bool mainOnly = false)
{
    if (!Calibrated(style, nrPreset))
        return UncalibratedHigh;
    constexpr float main[] { .8f, .75f, .95f }, smallModel[] { .950f, .900f, .955f };
    return (EffectiveNrPreset(nrPreset, mainOnly) == 2u ? smallModel : main)[style];
}
inline float Low(unsigned style, unsigned nrPreset = 1u, bool mainOnly = false)
{
    if (!Calibrated(style, nrPreset))
        return UncalibratedLow;
    constexpr float main[] { .661f, .787f, .784f }, smallModel[] { .861f, .838f, .861f };
    return (EffectiveNrPreset(nrPreset, mainOnly) == 2u ? smallModel : main)[style];
}

inline float EffectiveBand(float p50, float scale, float structure, float intensity)
{
    const float exponent = std::log2(1.0f / std::clamp(scale, .25f, 1.0f));
    const float value = std::pow(std::max(0.0f, p50), exponent);
    return Profiles::ModelAdjustedGain(std::isfinite(value) ? value : 1.0f, structure, intensity);
}
// v59's exact requested raster; janblade's optional 16-pixel NR grid must not alter Superior.
inline unsigned WorkingExtent(unsigned native, float scale)
{
    return std::max(1u, static_cast<unsigned>(native * scale + .5f));
}
// Hysteresis for a continuously moving scale (Auto model resolution, dynamic resolution). Superior keeps its exact
// raster, but a new raster rebuilds the NR feature and the private DLSS generation, so the scale only moves when the
// ordinary path's own 16-pixel grid cell (the aligned extents, `bucket`) or the frame size changes.
struct ScaleHold
{
    unsigned nativeW = 0, nativeH = 0, bucketW = 0, bucketH = 0;
    float scale = 0.0f;
    float Hold(unsigned w, unsigned h, unsigned alignedW, unsigned alignedH, float requested)
    {
        if (scale <= 0.0f || w != nativeW || h != nativeH || alignedW != bucketW || alignedH != bucketH)
        {
            nativeW = w;
            nativeH = h;
            bucketW = alignedW;
            bucketH = alignedH;
            scale = requested;
        }
        return scale;
    }
};
// Isotropic gain tables use one global linear scale, including actual raster rounding.
inline float ResolutionScale(unsigned nativeW, unsigned nativeH, unsigned modelW, unsigned modelH)
{
    if (!nativeW || !nativeH || !modelW || !modelH)
        return 1.0f;
    return float(std::sqrt((double(modelW) * modelH) / (double(nativeW) * nativeH)));
}
struct FrequencyScales
{
    float high = 1.0f, low = 1.0f;
};
// Compress screen edges changes only low's scale. High/mid retain the ordinary Model resolution raster.
inline FrequencyScales MakeFrequencyScales(unsigned nativeW, unsigned nativeH, unsigned ordinaryW, unsigned ordinaryH,
                                           unsigned modelW, unsigned modelH)
{
    return { ResolutionScale(nativeW, nativeH, ordinaryW, ordinaryH),
             ResolutionScale(nativeW, nativeH, modelW, modelH) };
}
inline InterPass::ScheduleGains BandGains(unsigned style, unsigned preset, bool mainOnly, FrequencyScales scales,
                                          float structure, float intensity)
{
    return { EffectiveBand(High(style, preset, mainOnly), scales.high, structure, intensity),
             EffectiveBand(Low(style, preset, mainOnly), scales.low, structure, intensity) };
}
inline bool NeedsTemporal(unsigned nativeW, unsigned nativeH, unsigned ordinaryW, unsigned ordinaryH, bool compressed,
                          unsigned modelW, unsigned modelH)
{
    if (!nativeW || !nativeH || !ordinaryW || !ordinaryH || !modelW || !modelH)
        return false;
    return ordinaryW < nativeW || ordinaryH < nativeH ||
           (compressed && ordinaryW == nativeW && ordinaryH == nativeH && (modelW < nativeW || modelH < nativeH));
}
// [DlssNr] SuperiorAtNative: the private DLSS also runs at 100% and above. Above 100% the model still supersamples; its
// answer is averaged back to native (the ordinary down-leg) and the private DLSS steadies that native pair, so its
// raster is the frame's. With Compress screen edges only while supersampling (the model raster really is larger than
// the frame): compression unpacks the pair and its own down-leg averages it to native, which the private DLSS then
// steadies the same way; at exactly 100% and below compression keeps its packed rule (NeedsTemporal). Only while a
// private DLSS can run: with No DLSS (or no NGX DLSS SR) 100% and above stay on the ordinary path, as the greyed-out
// checkbox says.
inline bool StabilizeAtNative(bool wanted, float workScale, bool compressed, bool supersampled, unsigned savedPreset,
                              bool srUnavailable)
{
    return wanted && (!compressed || supersampled) && !srUnavailable && Preset(savedPreset) != NoPrivateDlss &&
           std::isfinite(workScale) && workScale >= 1.0f;
}
// Supersampling under StabilizeAtNative: the model raster really is larger than the frame (a scale just above 1 can
// round back to native, where there is no down-leg).
inline bool StabilizeSupersampled(bool atNative, unsigned width, unsigned height, unsigned workWidth,
                                  unsigned workHeight)
{
    return atNative && (workWidth > width || workHeight > height);
}
// Missing render/output metadata falls back to the original valid motion region, before any resample.
inline float MotionScale(float gameScale, unsigned motionExtent, unsigned referenceExtent,
                         unsigned validSourceExtent = 0)
{
    referenceExtent = referenceExtent ? referenceExtent : validSourceExtent;
    return referenceExtent ? gameScale * (float(motionExtent) / float(referenceExtent)) : gameScale;
}

template <class C> inline bool InputEncode(const C& c, uint64_t sourceWidth, uint32_t sourceHeight)
{
    return c.Mode == 0u && c.DirectResolveFlags == ShaderFlag && c.Passthrough <= 1u && c.ReversibleMode <= 4u &&
           c.Width != 0u && c.Height != 0u && sourceWidth == c.Width && sourceHeight == c.Height;
}

// Fixed 64x64 meter and 1x1 white reduction, only for Superior's automatic HDR exposure.
template <class C> inline uint32_t ExposureStage(const C& c, uint64_t sourceWidth, uint32_t sourceHeight)
{
    if (c.DirectResolveFlags != ShaderFlag || c.ExposureSourceWidth == 0u || c.ExposureSourceHeight == 0u)
        return 0u;
    if (c.Mode == 3u && c.Width == 64u && c.Height == 64u && sourceWidth == c.ExposureSourceWidth &&
        sourceHeight == c.ExposureSourceHeight)
        return 1u;
    if (c.Mode == 11u && c.Width == 1u && c.Height == 1u && sourceWidth == 64u && sourceHeight == 64u)
        return 2u;
    return 0u;
}

// Area at the model input only, with the materialized native proxy retained.
template <class C> inline bool AreaDownsample(const C& c, uint64_t sourceWidth, uint32_t sourceHeight)
{
    return c.Mode == 2u && c.Transfer == 0u && c.DirectResolveFlags == ShaderFlag && c.Width != 0u && c.Height != 0u &&
           sourceWidth >= c.Width && sourceHeight >= c.Height && (sourceWidth != c.Width || sourceHeight != c.Height);
}

// Final low field of a decoded signed residual, at the existing ceil(work/8) dimensions.
template <class C> inline bool LowResidual(const C& c, uint64_t sourceWidth, uint32_t sourceHeight)
{
    return c.Mode == 18u && c.Transfer == 1u && c.DirectResolveFlags == ShaderFlag && sourceWidth != 0u &&
           sourceHeight != 0u && c.Width == (sourceWidth - 1u) / 8u + 1u && c.Height == (sourceHeight - 1u) / 8u + 1u;
}

// Reuse only the identical current-frame R32 point-sampled depth, already in SRV state.
template <class R>
inline bool ReuseDepth(bool sameSource, bool r32, uint64_t width, uint32_t height, uint32_t workWidth,
                       uint32_t workHeight, const R& nr, const R& dlaa)
{
    return sameSource && r32 && workWidth != 0u && workHeight != 0u && width == workWidth && height == workHeight &&
           nr.valid() && dlaa.valid() && nr.x == dlaa.x && nr.y == dlaa.y && nr.width == dlaa.width &&
           nr.height == dlaa.height;
}

// Mode 1 / signed Transfer 9 only. The optimized PSO fixes inspector switches and actual reduction.
template <class C> inline bool NormalResolve(const C& c, uint64_t sourceWidth, uint32_t sourceHeight)
{
    return c.Mode == 1u && c.ResidualHistoryValid == 1u && c.Transfer == 9u && c.DebugView == 0u &&
           c.CompareMode == 0u && c.ShowSkinMask == 0u && c.ApplyModel != 0u && c.DirectResolveFlags == ShaderFlag &&
           sourceWidth != 0u && sourceHeight != 0u && sourceWidth <= c.Width && sourceHeight <= c.Height &&
           (sourceWidth != c.Width || sourceHeight != c.Height);
}

// Called after NormalResolve eligibility; only HDR soft knee has this literal PSO.
template <class C> inline bool SoftKneeResolve(const C& c) { return c.Passthrough == 0u && c.ReversibleMode == 0u; }

// Called after NormalResolve eligibility. Zero retains the general normal PSO.
template <class C> inline uint32_t NormalColorProfile(const C& c)
{
    // Retain v50 rounding in the optional replace-mode native-detail restoration.
    if ((c.ReversibleMode == 2u || c.ReversibleMode == 4u) && c.ModelWorkScale > 0.0f && c.ModelWorkScale < .999f &&
        c.ReplaceDetailStrength > 0.0f)
        return 0u;
    if (c.ReversibleMode > 4u)
        return 0u;
    if (c.Passthrough == 1u)
        return 1u; // SDR; its mapping selector remains dynamic.
    if (c.Passthrough != 0u)
        return 0u;
    // HDR soft knee is tried separately, with this general PSO retained as fallback.
    return c.ReversibleMode == 2u ? 2u : c.ReversibleMode == 4u ? 3u : 0u;
}
} // namespace DlssNr::SuperiorScaling
