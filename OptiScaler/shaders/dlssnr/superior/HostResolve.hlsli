// v59's radius-one estimator, folded into janblade's existing final composition.
// t0: working proxy, t1: decoded signed DLSS residual (or raw NR with GuideHeight=1), t5: Low64 field.
// Direct DLSS SR (DLSSNR_SUPERIOR_DIRECT_SR, GuideHeight 2): t0 working proxy, t1 the private DLSS's output-size carrier,
// t2 the untouched frame, t5 the working-resolution NR answer when GuideWidth != 0 (guards untouched areas such as a HUD).
// No exposure, colour encoding or tone-mapping logic belongs in this include.
#if defined(VK_MODE)
// Binding 8 is the live shader's depth fade slot; the Superior resolve leaves the fade out and uses it for the low field.
[[vk::binding(8, 0)]]
#endif
Texture2D<float4> gSuperiorLow : register(t5);
#if defined(DLSSNR_SUPERIOR_HOST_PACKED)
#include "WarpMap.hlsli"
#if defined(DLSSNR_SUPERIOR_HOST_CACHED)
static uint2 gSuperiorPixel;
#endif
float2 SuperiorPackedUv(float2 uv)
{
#if defined(DLSSNR_SUPERIOR_HOST_CACHED)
    return float2(gMotion.Load(int3(gSuperiorPixel.x, 1, 0)).x,
                  gMotion.Load(int3(gSuperiorPixel.y, 2, 0)).x);
#else
    return SuperiorArithmeticPackedUv(uv);
#endif
}
#endif
float3 SuperiorShapeEdit(float3 edit, float2 uvq)
{
    return gGuideWidth != 0u
        ? gMvScaleX * edit + (gMvScaleY - gMvScaleX) * gSuperiorLow.SampleLevel(gLinear, uvq, 0).rgb
        : edit;
}
float3 SuperiorGuidedEdit(float2 uvq, float3 nativeGuide)
{
    // Non-temporal fallback (e.g. an above-native ordinary grid with reduced packed NR).
    // Packed temporal reconstruction instead uses the direct warped query below.
    // Non-finite NR or proxy values (an Inf from a pass) must not reach the frame. SanitizeFinite3 returns finite
    // values unchanged, so finite results are bit-identical.
#if !defined(DLSSNR_SUPERIOR_GUIDED_RAW)
    if (gGuideHeight != 0u)
        return SuperiorShapeEdit(SanitizeFinite3(gModel.SampleLevel(gLinear, uvq, 0).rgb -
                                                 gSource.SampleLevel(gLinear, uvq, 0).rgb, 0.0), uvq);
#endif
    uint srcW, srcH;
    gSource.GetDimensions(srcW, srcH);
#if defined(DLSSNR_SUPERIOR_HOST_PACKED)
    // Map the native query directly to the packed lattice; no bilinear intermediate images.
    uvq = SuperiorPackedUv(uvq);
#endif
    float3 fallbackAnswer = gModel.SampleLevel(gLinear, saturate(uvq), 0).rgb;
#if defined(DLSSNR_SUPERIOR_GUIDED_RAW)
    fallbackAnswer -= gSource.SampleLevel(gLinear, saturate(uvq), 0).rgb;
#endif
    const float3 fallback = SanitizeFinite3(fallbackAnswer, 0.0);
    const float spatialSigma = max(abs(3.0), 1e-4);
    // CPU computes the cubic Model-resolution policy once per frame. Exposure
    // meter dimensions are unused by this final Superior composition stage.
    const float suppliedRange2 = asfloat(gExposureSourceWidth);
    const float invRange2 = isfinite(suppliedRange2) && suppliedRange2 > 0.0
        ? suppliedRange2 : 1.0 / (0.015 * 0.015);
    const float invSpatial2 = 1.0 / (spatialSigma * spatialSigma);
    const float gaussianExp2 = 0.7213475204444817;
    const float2 sourcePos = uvq * float2(srcW, srcH) - 0.5;
    const int2 base = int2(floor(sourcePos + 0.5));
    float3 weighted = 0.0;
    float weightSum = 0.0;
#if defined(DLSSNR_SUPERIOR_HOST_SDR)
    [loop]
#else
    [unroll]
#endif
    for (int oy = -1; oy <= 1; ++oy)
    {
#if defined(DLSSNR_SUPERIOR_HOST_SDR)
        [loop]
#else
        [unroll]
#endif
        for (int ox = -1; ox <= 1; ++ox)
        {
            const int2 p = clamp(base + int2(ox, oy), int2(0, 0), int2((int)srcW - 1, (int)srcH - 1));
            // A non-finite proxy tap gets ~zero range weight, a non-finite residual tap contributes nothing.
            const float3 rawProxy = gSource.Load(int3(p, 0)).rgb;
            const float3 proxy = SanitizeFinite3(rawProxy, 1e4);
            float3 answer = gModel.Load(int3(p, 0)).rgb;
#if defined(DLSSNR_SUPERIOR_GUIDED_RAW)
            answer -= rawProxy;
#endif
            const float3 residual = SanitizeFinite3(answer, 0.0);
            const float3 colourDelta = proxy - nativeGuide;
            const float rangeDistance2 = dot(colourDelta, colourDelta) * (1.0 / 3.0);
            const float2 spatialDelta = float2(p) - sourcePos;
            const float spatialDistance2 = dot(spatialDelta, spatialDelta);
            const float wRange = exp2(-gaussianExp2 * rangeDistance2 * invRange2);
            const float wSpatial = exp2(-gaussianExp2 * spatialDistance2 * invSpatial2);
            const float w = wRange * wSpatial;
            weighted += residual * w;
            weightSum += w;
        }
    }
    float3 edit = weightSum > 1e-8 ? weighted / weightSum : fallback;
    return SuperiorShapeEdit(edit, uvq);
}

#if defined(DLSSNR_SUPERIOR_DIRECT_SR)
// ---- Direct DLSS SR (SuperiorMode 0): t1 holds the private DLSS's output-size carrier, see SuperiorDirectSrEdit ----------
// Exact inverse of PrivateEncodeDirect.hlsl::DirectCarrier (C1 linear 1.5x inside |edit|<=0.20 + smooth hyperbolic shoulder).
float3 SuperiorDecodeCarrier(float3 encoded)
{
    const float3 s = SanitizeFinite3(encoded, 0.5) - 0.5;
    const float3 a = abs(s);
    const float3 lin = a * (1.0 / 1.5);
    const float3 t = min(max(a - 0.30, 0.0) * (1.0 / 0.20), 0.96);
    const float3 shoulder = 0.20 + (0.20 / 1.5) * (t / (1.0 - t));
    const float3 mag = lerp(lin, shoulder, step(0.30, a));
    return sign(s) * mag;
}
// Perceptual [0,1] edge-detection guide for Stage 1 (guided edge snap).
// In SDR (gPassthrough != 0) this matches nativeRaw bit-for-bit; in HDR it is a monotone Reinhard-gamma2 curve
// that stays unclipped across highlights for reliable geometric edge weights.
float3 SuperiorDirectSrGuide(float3 origNorm)
{
    const float3 pos = max(SanitizeFinite3(origNorm, 0.0), 0.0);
    return gPassthrough != 0u ? saturate(pos) : sqrt(pos / (1.0 + pos));
}

// Direct DLSS SR resolve (gGuideHeight == 2):
// Output-size (Model resolution -> output) DLSS SR super-resolved C1 residual carrier over stationary output-size nativeRaw,
// enhanced by carrier-only sharpness (the guided edge snap in Quality mode + clean carrier deconvolution;
// 1px isolated-spike anti-speckle runs upstream at work resolution in PrivateEncode, and nativeRaw is never RCAS'd):
float3 SuperiorDirectSrEdit(float2 uvq, float3 nativeRaw, float normScale, float origLuma)
{
    const float2 suv = saturate(uvq);
    uint srW, srH;
    gModel.GetDimensions(srW, srH);
    if (srW == 0u || srH == 0u)
        return 0.0;

    const bool cmpZoom = (gCompareMode == 1u);
    const int2 hi = int2((int)srW - 1, (int)srH - 1);
    const int2 center = clamp(int2(suv * float2(srW, srH)), int2(0, 0), hi);
    const float2 srInv = rcp(float2(srW, srH));
    const float3 cC = SanitizeFinite3(cmpZoom ? gModel.SampleLevel(gLinear, suv, 0).rgb
                                              : gModel.Load(int3(center, 0)).rgb, 0.5);

    const float detailStrength = isfinite(gMvScaleX) ? saturate(gMvScaleX) : 0.0;
    const float rawSharp = asfloat(gExposureSourceWidth);
    const float nrSharp = isfinite(rawSharp) ? saturate(rawSharp) : 0.65;

    // Fast early-out on neutral carrier pixels (untouched HUD/static areas): skips HUD reads, Option 5 & decode.
    const float3 dev = abs(cC - 0.5);
    const float maxDev = max(dev.r, max(dev.g, dev.b));
    [branch] if (maxDev <= 0.0004 && detailStrength <= 0.001)
        return 0.0;

    // Smooth untouched-pixel / 2D HUD guard (Quality mode only, only on low-deviation pixels, zero seam at 0.025).
    float editKeep = 1.0;
    [branch] if (gGuideWidth != 0u && maxDev < 0.025)
    {
        const float3 pWork = SanitizeFinite3(gSource.SampleLevel(gLinear, suv, 0).rgb, 0.5);
        const float3 aWork = SanitizeFinite3(gSuperiorLow.SampleLevel(gLinear, suv, 0).rgb, pWork);
        const float3 nrDiff = abs(aWork - pWork);
        const float activityKeep = smoothstep(0.001, 0.007, max(nrDiff.r, max(nrDiff.g, nrDiff.b)));
        editKeep = lerp(activityKeep, 1.0, smoothstep(0.012, 0.025, maxDev));
        [branch] if (editKeep <= 0.001 && detailStrength <= 0.001)
            return 0.0;
    }

    const float3 kY = float3(0.2126, 0.7152, 0.0722);
    const bool fastResolve = isfinite(gMvScaleY) && (gMvScaleY < 0.5);
    const bool runOpt5 = (nrSharp > 0.001) && (editKeep > 0.001);
    const bool needOrigCross = (runOpt5 && !fastResolve) || (detailStrength > 0.001);

    // Shared 4-tap cardinal load of untouched output-size gOriginal (sanitized; CompareMode==1 uses aligned SampleLevel).
    float3 oL = 0.0, oR = 0.0, oU = 0.0, oD = 0.0;
    float3 gC = nativeRaw;
    [branch] if (needOrigCross)
    {
        const float invNorm = normScale > 1e-6 ? rcp(normScale) : 1.0;
        const int2 origHi = int2((int)gWidth - 1, (int)gHeight - 1);
        const int2 op = clamp(int2(suv * float2(gWidth, gHeight)), int2(0, 0), origHi);
        if (cmpZoom)
        {
            const float2 origInv = rcp(float2(max(gWidth, 1u), max(gHeight, 1u)));
            oL = max(SanitizeFinite3(OriginalInPassDomain(gOriginal.SampleLevel(gLinear, saturate(suv + float2(-origInv.x, 0.0)), 0)).rgb * invNorm, 0.0), 0.0);
            oR = max(SanitizeFinite3(OriginalInPassDomain(gOriginal.SampleLevel(gLinear, saturate(suv + float2( origInv.x, 0.0)), 0)).rgb * invNorm, 0.0), 0.0);
            oU = max(SanitizeFinite3(OriginalInPassDomain(gOriginal.SampleLevel(gLinear, saturate(suv + float2(0.0, -origInv.y)), 0)).rgb * invNorm, 0.0), 0.0);
            oD = max(SanitizeFinite3(OriginalInPassDomain(gOriginal.SampleLevel(gLinear, saturate(suv + float2(0.0,  origInv.y)), 0)).rgb * invNorm, 0.0), 0.0);
            if (gPassthrough == 0u && runOpt5 && !fastResolve)
            {
                const float3 oC = max(SanitizeFinite3(OriginalInPassDomain(gOriginal.SampleLevel(gLinear, suv, 0)).rgb * invNorm, 0.0), 0.0);
                gC = SuperiorDirectSrGuide(oC);
            }
        }
        else
        {
            oL = max(SanitizeFinite3(OriginalInPassDomain(gOriginal.Load(int3(max(op + int2(-1, 0), int2(0, 0)), 0))).rgb * invNorm, 0.0), 0.0);
            oR = max(SanitizeFinite3(OriginalInPassDomain(gOriginal.Load(int3(min(op + int2( 1, 0), origHi), 0))).rgb * invNorm, 0.0), 0.0);
            oU = max(SanitizeFinite3(OriginalInPassDomain(gOriginal.Load(int3(max(op + int2(0, -1), int2(0, 0)), 0))).rgb * invNorm, 0.0), 0.0);
            oD = max(SanitizeFinite3(OriginalInPassDomain(gOriginal.Load(int3(min(op + int2(0,  1), origHi), 0))).rgb * invNorm, 0.0), 0.0);
            if (gPassthrough == 0u && runOpt5 && !fastResolve)
            {
                const float3 oC = max(SanitizeFinite3(OriginalInPassDomain(gOriginal.Load(int3(op, 0))).rgb * invNorm, 0.0), 0.0);
                gC = SuperiorDirectSrGuide(oC);
            }
        }
    }

    float3 edit = 0.0;
    [branch] if (runOpt5 && fastResolve)
    {
        // Route 3 Performance fast-path: 5-tap carrier-only luma deconvolution
        // (5 total fetches, zero gOriginal loads, zero Stage 1 exp2).
        const int2 pL = max(center + int2(-1, 0), int2(0, 0));
        const int2 pR = min(center + int2( 1, 0), hi);
        const int2 pU = max(center + int2(0, -1), int2(0, 0));
        const int2 pD = min(center + int2(0,  1), hi);

        const float3 cL = SanitizeFinite3(cmpZoom ? gModel.SampleLevel(gLinear, saturate(suv + float2(-srInv.x, 0.0)), 0).rgb : gModel.Load(int3(pL, 0)).rgb, cC);
        const float3 cR = SanitizeFinite3(cmpZoom ? gModel.SampleLevel(gLinear, saturate(suv + float2( srInv.x, 0.0)), 0).rgb : gModel.Load(int3(pR, 0)).rgb, cC);
        const float3 cU = SanitizeFinite3(cmpZoom ? gModel.SampleLevel(gLinear, saturate(suv + float2(0.0, -srInv.y)), 0).rgb : gModel.Load(int3(pU, 0)).rgb, cC);
        const float3 cD = SanitizeFinite3(cmpZoom ? gModel.SampleLevel(gLinear, saturate(suv + float2(0.0,  srInv.y)), 0).rgb : gModel.Load(int3(pD, 0)).rgb, cC);

        const float3 cBlur4 = 0.25 * (cL + cR + cU + cD);
        const float3 cMin4 = min(cC, min(min(cL, cR), min(cU, cD)));
        const float3 cMax4 = max(cC, max(max(cL, cR), max(cU, cD)));

        const float3 cHigh = cC - cBlur4;
        const float hY = dot(cHigh, kY);
        const float3 hBal = hY + (cHigh - hY) * 0.05;
        const float core = smoothstep(0.008, 0.022, abs(hY));
        const float deconvGain = (1.15 * pow(nrSharp, 0.72)) * core;
        float3 shDamp = saturate(1.0 - max(abs(cC - 0.5) - 0.30, 0.0) * (1.0 / 0.20));
        shDamp *= shDamp;
        const float3 ringMargin = min(0.16 * (cMax4 - cMin4), 0.022) * nrSharp * shDamp;
        const float3 cDeconv = saturate(clamp(cC + hBal * (deconvGain * shDamp), cMin4 - ringMargin, cMax4 + ringMargin));
        edit = SuperiorDecodeCarrier(cDeconv);
    }
    else if (runOpt5)
    {
        const int2 pL = max(center + int2(-1, 0), int2(0, 0));
        const int2 pR = min(center + int2( 1, 0), hi);
        const int2 pU = max(center + int2(0, -1), int2(0, 0));
        const int2 pD = min(center + int2(0,  1), hi);

        const float3 cL = SanitizeFinite3(cmpZoom ? gModel.SampleLevel(gLinear, saturate(suv + float2(-srInv.x, 0.0)), 0).rgb : gModel.Load(int3(pL, 0)).rgb, cC);
        const float3 cR = SanitizeFinite3(cmpZoom ? gModel.SampleLevel(gLinear, saturate(suv + float2( srInv.x, 0.0)), 0).rgb : gModel.Load(int3(pR, 0)).rgb, cC);
        const float3 cU = SanitizeFinite3(cmpZoom ? gModel.SampleLevel(gLinear, saturate(suv + float2(0.0, -srInv.y)), 0).rgb : gModel.Load(int3(pU, 0)).rgb, cC);
        const float3 cD = SanitizeFinite3(cmpZoom ? gModel.SampleLevel(gLinear, saturate(suv + float2(0.0,  srInv.y)), 0).rgb : gModel.Load(int3(pD, 0)).rgb, cC);

        const float3 gL = SuperiorDirectSrGuide(oL);
        const float3 gR = SuperiorDirectSrGuide(oR);
        const float3 gU = SuperiorDirectSrGuide(oU);
        const float3 gD = SuperiorDirectSrGuide(oD);

        // Stage 1: Axis-asymmetric guided edge snap.
        const float invSig2 = 1.0 / (3.0 * 0.045 * 0.045);
        const float3 dL = gL - gC;
        const float3 dR = gR - gC;
        const float3 dU = gU - gC;
        const float3 dD = gD - gC;
        const float wL = exp2(-dot(dL, dL) * invSig2);
        const float wR = exp2(-dot(dR, dR) * invSig2);
        const float wU = exp2(-dot(dU, dU) * invSig2);
        const float wD = exp2(-dot(dD, dD) * invSig2);
        const float nx = abs(wL - wR);
        const float ny = abs(wU - wD);
        const float edgeAsym = smoothstep(0.15, 0.65, max(nx, ny));
        const float wNormSum = max(nx * (wL + wR) + ny * (wU + wD), 1e-5);
        const float3 cSameSide = (nx * (wL * cL + wR * cR) + ny * (wU * cU + wD * cD)) / wNormSum;
        const float3 cSnapped = lerp(cC, cSameSide, edgeAsym * (0.45 * nrSharp));

        // Stage 2: 3x3 Isotropic Anti-Ringing Carrier Deconvolution (restores work->native NR micro-detail).
        const float3 cUL = SanitizeFinite3(cmpZoom ? gModel.SampleLevel(gLinear, saturate(suv + float2(-srInv.x, -srInv.y)), 0).rgb : gModel.Load(int3(int2(pL.x, pU.y), 0)).rgb, cC);
        const float3 cUR = SanitizeFinite3(cmpZoom ? gModel.SampleLevel(gLinear, saturate(suv + float2( srInv.x, -srInv.y)), 0).rgb : gModel.Load(int3(int2(pR.x, pU.y), 0)).rgb, cC);
        const float3 cDL = SanitizeFinite3(cmpZoom ? gModel.SampleLevel(gLinear, saturate(suv + float2(-srInv.x,  srInv.y)), 0).rgb : gModel.Load(int3(int2(pL.x, pD.y), 0)).rgb, cC);
        const float3 cDR = SanitizeFinite3(cmpZoom ? gModel.SampleLevel(gLinear, saturate(suv + float2( srInv.x,  srInv.y)), 0).rgb : gModel.Load(int3(int2(pR.x, pD.y), 0)).rgb, cC);

        const float3 cMin4 = min(min(cL, cR), min(cU, cD));
        const float3 cMax4 = max(max(cL, cR), max(cU, cD));
        const float3 cBlur = (2.0 * (cL + cR + cU + cD) + (cUL + cUR + cDL + cDR)) * (1.0 / 12.0);
        const float3 cMin3 = min(cSnapped, min(cMin4, min(min(cUL, cUR), min(cDL, cDR))));
        const float3 cMax3 = max(cSnapped, max(cMax4, max(max(cUL, cUR), max(cDL, cDR))));

        const float3 cHigh = cSnapped - cBlur;
        const float hY = dot(cHigh, kY);
        const float3 hBal = hY + (cHigh - hY) * 0.05;
        const float core = smoothstep(0.008, 0.022, abs(hY));
        const float deconvGain = (1.15 * pow(nrSharp, 0.72)) * core;
        float3 shDamp = saturate(1.0 - max(abs(cSnapped - 0.5) - 0.30, 0.0) * (1.0 / 0.20));
        shDamp *= shDamp;
        const float3 ringMargin = min(0.16 * (cMax3 - cMin3), 0.022) * nrSharp * shDamp;
        const float3 cDeconv = saturate(clamp(cSnapped + hBal * (deconvGain * shDamp), cMin3 - ringMargin, cMax3 + ringMargin));
        edit = SuperiorDecodeCarrier(cDeconv);
    }
    else
    {
        edit = SuperiorDecodeCarrier(cC);
    }

    // Optional edge-safe native micro-contrast lift (0% default -> completely skipped via [branch], reuses oL/oR/oU/oD).
    [branch] if (detailStrength > 0.001)
    {
        const float safeOrigY = isfinite(origLuma) ? max(origLuma, 0.0) : 0.0;
        const float yL = dot(oL, kY);
        const float yR = dot(oR, kY);
        const float yU = dot(oU, kY);
        const float yD = dot(oD, kY);
        const float yAvg = 0.25 * (yL + yR + yU + yD);
        const float yRange = max(safeOrigY, max(max(yL, yR), max(yU, yD))) - min(safeOrigY, min(min(yL, yR), min(yU, yD)));
        const float yHigh = safeOrigY - yAvg;
        const float edgeGuard = 1.0 - smoothstep(0.14, 0.38, yRange);
        const float boostScale = (gPassthrough == 0u && gReversibleMode == 7u) ? 0.55 : 0.35;
        const float lift = clamp(yHigh * (detailStrength * boostScale * edgeGuard), -0.06, 0.06);
        edit += isfinite(lift) ? lift : 0.0;
    }

    return SanitizeFinite3(edit * editKeep, 0.0);
}
#endif
