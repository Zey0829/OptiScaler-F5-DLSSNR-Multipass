# Credits

This fork was itself forked from [wilsjo2/OptiScaler-DLSSNR-PreSR-Multipass](https://github.com/wilsjo2/OptiScaler-DLSSNR-PreSR-Multipass), which builds on [Dagherbou/OptiScaler_DLSSNR](https://github.com/Dagherbou/OptiScaler_DLSSNR) and [OptiScaler](https://github.com/optiscaler/OptiScaler). OptiScaler began with [PotatoOfDoom's CyberFSR2](https://github.com/PotatoOfDoom/CyberFSR2).

Colour processing is derived from [RenoDX by clshortfuse](https://github.com/clshortfuse/renodx). See the [RenoDX attribution and licence](../Licenses/RenoDX_ATTRIBUTION.txt) for details.

## Upstream fixes (late November 2026)

Three rounds of fixes are ported from [upstream OptiScaler](https://github.com/optiscaler/OptiScaler) (GPL-3.0) and
adapted to this fork: the release/0.9 port-back wave, COMDAT folding off and the Streamline loader-lock hang; device, NGX
and feature lifetime, the upscaler and frame generation crash sweep and the HUD fix crashes; the DLSS file paths, the DXGI
and DirectX 11 frame generation wave, ReShade and Special K loading, loading at the game's start, and RCAS. By cdozdil
(`19dc6b89`, `19e61cf8`, `2db37a74`, `35bbbc5e`, `5f1682ef`, `80df3dda`, `ace69e3e`, `c406f0d4`, `d57e3eb9`, `e4b0d5fb`, `8c871fcf`, `89454148`, `9c233668`, `299f835b`, `567111a2`, `16511c09`, `1636f16c`, `c86091a9`, `b051ab74`, `8a72f5cf`, `c3b6009f`, `d1943a2f`, `7c261a8c`, `d57e3eb9`, `7a094c0f`, `bfe6fd6b`, `4fedfcc2`, `f216e787`, `10a3f9d6`, `d948ff83`, `da75a9b3`, `5f8af501`, `31d7ff67`, `5b23d086`, `6bcce9ca`, `4ef89e92`, `655924e1`, `8dda6985`, `fb380513`, `e5898939`, `2a40e206`, `b4a47344`, `ba62a6fa`, `52f2df0e`, `8fc1fdf0`, `75e04c3e`, `3e32aacd`, `291ac894`, `2c25fcfe`, `75e34d90`, `e110915f`, `7dd4c228`, `00f300f4`, `ce091cfc`, `82569a55`, `161669ae`, `09d401f9`, `3922d9f6`, `33c1ec0e`, `cb5bdc85`, `ceeafe35`, `c30e387b`, `24e1892d`, `559fca7e`, `7723b4f2`, `cf9dde54`), and the XeLL device selection with ReShade by williamstosh (`14f8e39a`, upstream #1333). The NGX client count,
the single feature-path builder, the per-chain frame counter, the TLS-callback check before the exe entry hook and the
host tests are this fork's own.

## Optional FSR 4 shader overrides

The optional `get_compatible_fsr4.ps1` downloader fetches precompiled DLLs from [zgauthier2000/fsr4-shader-performance-overrides](https://github.com/zgauthier2000/fsr4-shader-performance-overrides) (GPL-2.0-or-later). That project patches AMD's FidelityFX upscaler DLL (AMD's notice, MIT) with its own shader rewrites. No patched DLL is redistributed in this package; see [FSR4-OVERRIDES.md](FSR4-OVERRIDES.md).

## DLSS-NR exposure controls

Automatic exposure from the HDR frame, the wider exposure Trim range and the Trim Anchor points are @mattjaas's work, from [wilsjo2's PR #77](https://github.com/wilsjo2/OptiScaler-DLSSNR-PreSR-Multipass/pull/77), adapted onto this fork's code.

## Superior Scaling

The Superior Scaling Enlargement mode (custom Area downsample, private DLSS stabilisation of the NR residual, guided
residual reconstruction and its calibrated frequency gains) is @mattjaas's work, from
[PR #230](https://github.com/janblade/OptiScaler-F5-DLSSNR-Multipass/pull/230), integrated into this fork's pipeline
and reviewed here. Their commits are kept in this fork's history.

## Depth buffer detection

The rules the native depth finder uses to pick the scene's depth buffer (how draws are weighed, the aspect-ratio test, which frames are ignored, the snapshot taken before a clear) are adapted from the [Generic Depth add-on in ReShade](https://github.com/crosire/reshade/blob/main/examples/09-depth/generic_depth_addon.cpp) by Patrick Mours (BSD-3-Clause). See the [licence](../Licenses/ReShade_GenericDepth_LICENSE.txt).

## Motion and trust mask

The optical flow for the native input producer is our own (a luma pyramid, block matching and a few Lucas-Kanade steps), written from the standard method; the public descriptions of the ReShade optical-flow shaders were read for ideas and none of their code is used. The flow upgrade (trying the last frame's flow and the neighbouring coarse cells as candidates, a deeper pyramid, and smoothing that follows the picture's edges) took its ideas from the public description of [LumeniteFX](https://github.com/umar-afzaal/LumeniteFX)'s LumaFlow (its licence reserves all rights, so none of its code or constants are used; its own notice names AMD FidelityFX Optical Flow, Zenteon's motion vectors and Video++ as its sources). The trust mask follows the checks of the validation in [DLSS5-Feeder](https://github.com/jlrouzies-fr/DLSS5-Feeder)'s DLSS5_Feed.fx (MIT, Copyright (c) 2026 Jean-Laurent ROUZIES): reproject with the motion, and distrust a pixel where the depth, the motion or the luma there disagrees with here. See the [licence](../Licenses/DLSS5Feeder_LICENSE.txt). The same-frame scene-cut detector and the perceptual luma of the native flow took their ideas from the source of [AMD FidelityFX Optical Flow](https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK) (MIT, Copyright (C) 2024 Advanced Micro Devices, Inc.): brightness histograms in a 3x3 grid of tiles, smoothed and compared with the last frame's by a symmetric KL divergence, tried over sideways shifts so a brightness change is not a cut; a luma that follows the CIE lightness curve for HDR input (after dividing by a white point), with gamma-encoded SDR used as it is; and no motion winning a near tie on the finest level (kept behind a setting, off). They are written here from those ideas (the detector over a logarithmic luma and a wider range of shifts), and none of AMD's code is used.

## Shutdown safety

Process-exit hardening (a heap-leaked state singleton, an atomic shutdown flag, an `ExitProcess`-aware
`DllMain`, and safe feature teardown during shutdown) is adapted from [wilsjo2's fork](https://github.com/wilsjo2/OptiScaler-DLSSNR-PreSR-Multipass), commit [`dac290ed`](https://github.com/wilsjo2/OptiScaler-DLSSNR-PreSR-Multipass/commit/dac290ed17ed88962a7f9ee63a41b7500a0fc923).

## Built-in MFG unlock

The provider-recognition helper in `OptiScaler/framegen/mfgunlock/Provider.h` is adapted from [KleberMotta's fork](https://github.com/KleberMotta/OptiScaler-DLSS5-MFG-RTX40) (MIT), a port of the MFG Unlock ReShade addon by [Dreamt](https://github.com/ImDreamt/MFGAdaUnlock-RenoDx) and [mavismmg](https://github.com/mavismmg/MFGAdaUnlock-RenoDx). The structural locators use MinHook's Hacker Disassembler Engine 64 to verify x64 branch and string-reference anchors. License notices for both are reproduced in [MFGUnlock_LICENSE.txt](../Licenses/MFGUnlock_LICENSE.txt). The PE image, transaction and checker framework is original to this fork. Design ideas from [dashdogy's MFG-Unlocker](https://github.com/dashdogy/MFG-Unlocker) are independently implemented; no source code was copied.

## KCD2 HDR compatibility

The binary quirk patch that keeps Kingdom Come: Deliverance II's native HDR10 output working with frame generation active is adapted from [wilsjo2's fork](https://github.com/wilsjo2/OptiScaler-DLSSNR-PreSR-Multipass), commit [`34dfe6d9`](https://github.com/wilsjo2/OptiScaler-DLSSNR-PreSR-Multipass/commit/34dfe6d9757837d79a8931b04af0e3955cbe29a7) ("Keep KCD2 HDR output compatible with native DLSSG").

## XeFG Dynamic MFG

Dynamic MFG for the XeFG output (the multiplier picked every frame to follow a target frame rate, and "Use as FPS limit") is ported from [upstream OptiScaler](https://github.com/optiscaler/OptiScaler) (GPL-3.0), by Michael Robles (@dashdogy), commits `b7536f77` and `071bb0a6`, with the menu from FakeMichau's `b35346e9`. Its count controllers are taken as they are; the hooks are adapted to this fork's frame cap (one cap value fed to every limiter path, PlanCap keeping who holds it).

## Streamline dual-runtime isolation

The fix keeping the game's own Streamline plugins (Common, Reflex, PCL) separate from OptiScaler's
private DLSS Frame Generation runtime when NVIDIA's override selection would otherwise point both
at the same already-loaded module is adapted from [wilsjo2's fork](https://github.com/wilsjo2/OptiScaler-DLSSNR-PreSR-Multipass), commit [`ae9a50fa`](https://github.com/wilsjo2/OptiScaler-DLSSNR-PreSR-Multipass/commit/ae9a50fa12b1e81600d0394108d523dad8b7fd23) ("Isolate game Streamline plugins from active DLSSG output").

## Upstream nightly fixes (late October 2026)

Four fixes are ported from [upstream OptiScaler](https://github.com/optiscaler/OptiScaler) (GPL-3.0) and adapted to this fork:
the FSR 4 INT8 list for RDNA1 (FakeMichau, `ab379b25`); accepting DXGI success statuses such as
`DXGI_STATUS_OCCLUDED` when swapchains are created (felipegakkeku, `6a7b0336`); offering the driver's FSR 4 frame
generation on Vulkan only with real FP8 (FakeMichau, the Vulkan half of `65ee5d64` and `b19cfd29`); and keeping a
swapchain on another window out of frame generation (cdozdil, release/0.9 `192a59bb` and `0fc1ef63`, the other-window
part only). The rules behind them, the per-chain wrapper handling and the host tests are this fork's own.

## Custom providers and the plugin API (November 2026)

Custom upscaler, frame generation and ray reconstruction providers (`custom\<name>\<kind>` folders for ffx, ffx_vk,
ffx_fg, ffx_fg_vk, dlss, dlssg and dlssd), the plugin API with `plugin_sdk` (MIT) and provider registration by ASI
plugins, regular upscalers in place of DLSSD, and the FidelityFX SDK 2.4 per-feature DLLs with the fallback to the older
DLL are ported from [upstream OptiScaler](https://github.com/optiscaler/OptiScaler) (GPL-3.0) and adapted to this fork:
FakeMichau (`de2626f1`, `63463bde`, `760ae412`, `941ce6a1`, `e6a4c3e8`, `db646bcb`, `df8a8f13`, `9e9a7190`, `74ae2c65`,
`a0161cd9`, `6febb35b`), cdozdil (`c2a40331`, `6ce1b1a4`) and Michael Robles (@dashdogy; `9302028e`, `91ab9fe3`,
`5f69a25d`). The provider lookup, the menu pages and cards, and the hooks onto this fork's NGX, FFX and Streamline layers
are this fork's own.

## Contributions by @dacampsss (November 2026)

Four features are @dacampsss's (Daltro Augusto) work, merged through take-over PRs that keep their commits and authorship:
the realtime picture Adjustments of the F5LUT stack ([PR #370](https://github.com/janblade/OptiScaler-F5-DLSSNR-Multipass/pull/370),
merged as #384), the DLSS preset controls with DLSS w/Dx12
([PR #369](https://github.com/janblade/OptiScaler-F5-DLSSNR-Multipass/pull/369), merged as #381), and an honest Final Image
Composition on SDR frames ([PR #371](https://github.com/janblade/OptiScaler-F5-DLSSNR-Multipass/pull/371), merged as #380), and
the GPU and CPU hardware rows of the FPS overlay ([PR #368](https://github.com/janblade/OptiScaler-F5-DLSSNR-Multipass/pull/368),
merged as #386), whose sensor readers come from Optiscaler-Venom by LorenzoKy.
The integration into this fork's layers, the HDR colour rework of the Adjustments, the security rework of the hardware rows
(bounded, read-only sensor readers; the AMD CPU metrics reader removed) and the review fixes are this fork's own.

## Inter font

The menu's Modern style uses [Inter](https://github.com/rsms/inter) by Rasmus Andersson and the Inter Project
Authors (v4.1, Regular), embedded in the DLL under the SIL Open Font License 1.1. See the
[licence](../Licenses/Inter_OFL.txt).

## Compact view and menu themes

The Compact view and the themed menu are drawn with [RmlUi](https://github.com/mikke89/RmlUi) 6.3 by Michael R. P. Ragazzon and the RmlUi contributors ([licence](../Licenses/RmlUi_LICENSE.txt)), and theme pictures with [lunasvg](https://github.com/sammycage/lunasvg) 3.5.0 and plutovg by Samuel Ugochukwu ([lunasvg licence](../Licenses/lunasvg_LICENSE.txt), [plutovg licence](../Licenses/plutovg_LICENSE.txt)), all MIT. Fonts that come with a theme are under the SIL Open Font License; the licence is in that theme's `fonts` folder.

## LUT looks

The files in `OptiScaler\LUTs` are baked for the DLSS-NR LUT feature from the [PixelManager OCIO config by Joe Genco](https://github.com/Joegenco/PixelManager), which bundles these projects. Each file names its source in its header.

- `AgX-Blender*.cube`: [Eary Chow's AgX](https://github.com/EaryChow/AgX), after [Troy James Sobotka's AgX](https://github.com/sobotka/AgX).
- `AgX-Kraken*.cube`: [Troy James Sobotka's AgX](https://github.com/sobotka/AgX).
- `AgX-Resolve*.cube`: [Troy James Sobotka's AgX Resolve](https://github.com/sobotka/AgX-Resolve).
- `JP2499DRT*.cube`: [Juan Pablo Zambrano's DRT DCTLs](https://github.com/JuanPabloZambrano/DCTL).
- `identity_33.cube`, `shift_33.cube`: made for this project.

None of these repositories states a licence, so they are included with credit only, as PixelManager itself does. If an author would rather they were not distributed, open an issue and the file will be removed. The GPL-3.0 and AGPL-3.0 projects PixelManager also bundles (OpenDRT and JzDT, flim) are deliberately not included.

## Highlight guard: brightening only

Bounding the Composed path's Highlight guard to brightening only, leaving darkening uncapped, is
@mattjaas's work, from [wilsjo2's PR #94](https://github.com/wilsjo2/OptiScaler-DLSSNR-PreSR-Multipass/pull/94),
adapted onto this fork's code. This fork's Replace-mode guard (`ApplyReplaceGuard`) is unrelated to
that PR and keeps its own, still-symmetric bound for a different reason.

## Motion and Detail Reuse ideas

Several ideas in the optical flow and in Detail Reuse come from reading [AeonSR](https://github.com/BarbatosAWLS/AeonSR) (MIT, Barbatos AWLS, commit `85a26f8`): a brightness-proof matching cost, matching only within a pixel's own surface, a whole-picture motion candidate in the flow, rejecting moved detail where the motion at its source disagrees, and rounding away sub-step differences when steadying reused frames. They are implemented from the ideas in this fork's own code; no AeonSR code was copied.

## Fake HDR (SDR look pass)

The Fake HDR compute pass (`OptiScaler/shaders/fakehdr/`) is reimplemented from [MagpieExtras' FakeHDR.hlsl](https://github.com/Blinue/MagpieExtras/blob/main/FakeHDR.hlsl) (GPL-3.0), itself a port of FakeHDR.fx by CeeJay.dk (ReShade Shaders). The tap pattern, the bloom mix and the contrast curve are the shader's; the manual bilinear sampling, the compute pass and its integration into OptiScaler's output chain are this fork's own.

## Edit cache (experimental, set in the ini only)

The edit cache (`EditCache` in the ini: the model one frame in N, its change to the picture carried along the game's motion in between, checked against a fingerprint of the frame and its surroundings, dropped pixels filled from their own surface, and a crossfade when the model runs again) follows the design notes of [Skynizz's optiscaler-dlss5](https://github.com/Skynizz/optiscaler-dlss5) (GPL-3.0), edit-cache.md. It is written here from those notes, and none of its code is used. The vector chain read once from the model's frame, the crossfade that follows the interval and the check of the crossfade against the picture are this fork's own, measured offline.

## Compress screen edges

The layout and mapping behind Compress screen edges (the sharp middle, the squeezed edges, and the rational curve that packs and unpacks them) are adapted from [Yuri Grib / @BeliyG3's Optimizer FPS for DLSS5](https://github.com/BeliyG3/optimizer-fps-dlss5/tree/64902dd6a02460e5f6b778504ec2a4005faf4d9c) (MIT, Copyright (c) 2026 Yuri Grib), pinned at commit `64902dd6`. The way to apply it to NR (pack the colour, depth and motion, run the model on the packed picture, unpack the model's input and answer through the same resampling) follows [wilsjo2's fork](https://github.com/wilsjo2/OptiScaler-DLSSNR-PreSR-Multipass), v0.8.9 (OptiScaler-DLSSNR-PreSR-Multipass, commit [`be229250`](https://github.com/wilsjo2/OptiScaler-DLSSNR-PreSR-Multipass/commit/be2292501f)), adapted onto this fork's own NR code. See the [licence](../Licenses/PeripheralWarp_LICENSE.txt).

The smooth curve and area packing for Compress screen edges (`SpatialSmoothCurve`, `SpatialAutoAdjustCenter`, `SpatialAreaPacking`) are TechvibeCoder07's work from [PR #364](https://github.com/janblade/OptiScaler-F5-DLSSNR-Multipass/pull/364), taken over in pieces onto release/0.1.41: the curve with no jump in curvature at the border of the sharp middle, the smaller middles of the named layouts with it, and the area-averaged packed colour. Putting area packing behind its own switch (the PR replaced the 5-tap filter for everyone) and carrying it in the colour filter word are this fork's own.

Direct DLSS SR for Superior Scaling (`SuperiorMode = 0`: the private DLSS super-resolves the edit to the output size, with a sub-pixel shift each frame) is also TechvibeCoder07's idea from [PR #364](https://github.com/janblade/OptiScaler-F5-DLSSNR-Multipass/pull/364), ported by hand onto new shader variants so that Residual DLAA stays byte for byte what it was; see [Superior-Scaling-port.md](Superior-Scaling-port.md).

## XeSS in Unreal Engine games: scene depth and motion vectors

Taking the scene depth and render resolution motion vectors from Intel's UE XeSS plugin (finding its velocity flattening by the texture name, the scene depth copy in queue order, the frame generation depth state) is ported from [upstream OptiScaler](https://github.com/optiscaler/OptiScaler) (GPL-3.0), by FakeMichau, commit `7e941561`. Adapted onto this fork: its own retire list for textures the GPU can still read (including the copy texture when it grows), one device only, an undone hook install on failure, `[XeSS] UnrealDepth` to turn it off, and the instruction decoding split out and host tested.

## Status page

The Status page (System, Detected, Hooks and Init Flags: what OptiScaler found and runs, dense enough for one screenshot) is ported from [upstream OptiScaler](https://github.com/optiscaler/OptiScaler)'s Status tab (GPL-3.0), by TheRazerMD and FakeMichau, commits `d63306ea`, `434b9555`, `76511542`, `2a382e1f`, `deb645a1`, `c220ad9e`, `76028322` and `fc44c2be`. It is drawn with this fork's menu cards, its words are in a host-tested rules header, and a card for this fork's own features (Neural Rendering, Optical F5Low, F5Low frame generation, HDR output, memory protection) is added.

## Neural (BaBa) sharpening

The sharpening network and its trained weights (Model A and B, the residual scaling, the edge response and the aliasing and firefly limits) are Barbatos Bachiko's [Barbatos Neural Sharpening](https://github.com/BarbatosAWLS/Reshade-Shaders) 2.1, `BaBa_Sharpen_Neural.fx` and `ModelAB_weights.fxh` (MIT), weights copied verbatim at commit `8ad93fee`. Bringing it to OptiScaler's sharpening slot, with its handling of HDR input, was done by kedaitinh12 in [optiscaler/OptiScaler#1316](https://github.com/optiscaler/OptiScaler/pull/1316) (`aadd60053`). Later upstream work on the same shader is by cdozdil (the network's answer for a flat patch subtracted, `71a71830a`; motion vectors read per axis, `34c47e8f9`; the flat patch as a piecewise linear function, `a54ce46fa`) and LorenzoKy (luma read once into a groupshared tile, alpha carried through, motion checked on both axes, `988f8dab2`; the GPU time showing the shader that ran, `f4a29dfe4`). This fork's version is written from all of these, with committed blobs for D3D12, D3D11 and Vulkan, and its own addition: a neighbour may look at most 4 times as bright to the network as the pixel itself, so one highlight does not change the pixels around it. See the [licence](../Licenses/BaBaNeuralSharpen_LICENSE.txt).

## OptiSharpen sharpening

The sharpening network, its trained weights (Natural-D10 and Crisp-D10-p50) and the shaders are cdozdil's work from [upstream OptiScaler](https://github.com/optiscaler/OptiScaler) (GPL-3.0), commits `ff9f07ab6`, `ab1f3d492`, `6c4f57a96` and `6de775c5a`; the `opti_sharpen_*.hlsl` files are copied unchanged from `6de775c5a`. Wiring it into this fork's sharpening (D3D11, D3D12 and Vulkan pipelines made on first use, the fallback from half precision to fp32 to RCAS, menu and ini) is kedaitinh12's, from [PR #437](https://github.com/janblade/OptiScaler-F5-DLSSNR-Multipass/pull/437).

## Chinese UI font

The embedded fallback font `OptiScaler/menu/font/Zh-Regular.ttf` (RCDATA id 200) is a subset of **Noto Sans SC** 2.04 (SIL Open Font License 1.1; (c) 2014-2021 Adobe, with Reserved Font Name 'Source'), instanced at weight 400 and cut down to GB2312 plus the CJK punctuation and the characters the translation table uses. See the [licence](../Licenses/NotoSansSC_OFL.txt). It can be rebuilt with `tools/make_font_subset.py --source <NotoSansSC-VF.ttf>`. The full Microsoft YaHei face the overlay prefers is read from the player's Windows and is not included.

## OptiScaler contributors

These credits are retained from the original OptiScaler README:

- @PotatoOfDoom for CyberFSR2.
- @Artur for DLSS Enabler and help with the NVNGX API.
- @LukeFZ and @Nukem for their mods and shared knowledge.
- @FakeMichau for support, testing and features.
- @QM for testing and access to games.
- @TheRazerMD for testing and support.
- @Cryio, @krispy, @krisshietala, @Lordubuntu, @scz and @Veeqo for the earlier compatibility matrix.
- The DLSS2FSR community for its support.

This project uses [FreeType](https://gitlab.freedesktop.org/freetype/freetype), licensed under the [FTL](https://gitlab.freedesktop.org/freetype/freetype/-/blob/master/docs/FTL.TXT). Other notices are in [Licenses](../Licenses).

## NVFP4, INT8 and FP8 engine sets

The three engine sets of the Kernels page run Neural Rendering's Model A on the host source of [wilsjo2's OptiScaler NR v0.10.3.2](https://github.com/wilsjo2/OptiScaler-DLSSNR-PreSR-Multipass), which is his work under GPL-3.0 (tag `v0.10.3.2`). That source is in `OptiScaler/dlssnr/engine_nvfp4/wilsjo/`, copied unchanged (`SOURCE.txt` there names the commit and every file's blob id); our plugin around it is `shim.cpp`. The kernels and weights come with his release and are not part of this project or its downloads: a set uses the `nvfp4` folder of his release, which the player puts into the OptiScaler folder, and the set's file list only checks it by size and CRC32. This project makes no claim about their licence.

## Upstream sponsorship

The original OptiScaler project credits [SignPath.io](https://signpath.io/) for Windows code signing and the [SignPath Foundation](https://signpath.org/) for its certificate.

To support the original developers: [cdozdil on GitHub Sponsors](https://github.com/sponsors/cdozdil?frequency=one-time) and [nitec on Buy Me a Coffee](https://buymeacoffee.com/nitec).
