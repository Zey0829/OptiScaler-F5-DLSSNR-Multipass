// Direct DLSS SR (SuperiorMode 0) carrier encode: the signed NR edit at the Model resolution, packed into a soft-shouldered
// carrier strictly inside (0, 1) (SDR DLSS, no IsHDR flag), after a small proxy-guided 1-pixel anti-speckle. The private DLSS
// then super-resolves this carrier to the output size and HostResolve.hlsli (SUPERIOR_DIRECT_SR) decodes it.
// A separate entry from PrivateCarrier.hlsl's PrivateEncode, which stays exactly as Residual DLAA uses it.
#include "PrivateCarrier.hlsl"

// C1 carrier: linear with 1.5x gain for |edit| <= 0.20 (maps to 0.20..0.80), then a smooth hyperbolic shoulder that never
// reaches 0 or 1, so no shadow or highlight edit clips. Exact inverse: SuperiorDecodeCarrier in HostResolve.hlsli.
float3 DirectCarrier(float3 edit)
{
    const float3 a = abs(edit);
    const float3 lin = 1.5 * a;
    const float3 u = max(a - 0.20, 0.0);
    const float3 ku = 1.5 * u;
    const float3 shoulder = 0.30 + 0.20 * (ku / (0.20 + ku));
    const float3 mag = lerp(lin, shoulder, step(0.20, a));
    return clamp(0.5 + sign(edit) * mag, 0.0, 1.0);
}

[numthreads(8, 8, 1)] void PrivateEncodeDirect(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= gWidth || id.y >= gHeight)
        return;
    const int2 hi = int2((int)gWidth - 1, (int)gHeight - 1);
    const int2 pC = int2(id.xy);
    const int2 pL = max(pC + int2(-1, 0), int2(0, 0));
    const int2 pR = min(pC + int2(1, 0), hi);
    const int2 pU = max(pC + int2(0, -1), int2(0, 0));
    const int2 pD = min(pC + int2(0, 1), hi);
    const float3 proxyC = SanitizeFinite3(gSource.Load(int3(pC, 0)).rgb, 0);
    const float3 proxyL = SanitizeFinite3(gSource.Load(int3(pL, 0)).rgb, proxyC);
    const float3 proxyR = SanitizeFinite3(gSource.Load(int3(pR, 0)).rgb, proxyC);
    const float3 proxyU = SanitizeFinite3(gSource.Load(int3(pU, 0)).rgb, proxyC);
    const float3 proxyD = SanitizeFinite3(gSource.Load(int3(pD, 0)).rgb, proxyC);
    // t1 holds the NR answer in the encoding specialization.
    const float3 eC = SanitizeFinite3(gUnusedPrivateModel.Load(int3(pC, 0)).rgb, proxyC) - proxyC;
    const float3 eL = SanitizeFinite3(gUnusedPrivateModel.Load(int3(pL, 0)).rgb, proxyL) - proxyL;
    const float3 eR = SanitizeFinite3(gUnusedPrivateModel.Load(int3(pR, 0)).rgb, proxyR) - proxyR;
    const float3 eU = SanitizeFinite3(gUnusedPrivateModel.Load(int3(pU, 0)).rgb, proxyU) - proxyU;
    const float3 eD = SanitizeFinite3(gUnusedPrivateModel.Load(int3(pD, 0)).rgb, proxyD) - proxyD;

    // Gentle proxy-guided anti-speckle: a one-pixel spike in the edit is pulled toward its neighbours that look like it in
    // the picture, never across a silhouette (a neighbour with a different proxy colour does not count).
    const float invSig2 = 1.0 / (3.0 * 0.045 * 0.045);
    const float3 dpL = proxyL - proxyC, dpR = proxyR - proxyC, dpU = proxyU - proxyC, dpD = proxyD - proxyC;
    const float wL = exp2(-dot(dpL, dpL) * invSig2);
    const float wR = exp2(-dot(dpR, dpR) * invSig2);
    const float wU = exp2(-dot(dpU, dpU) * invSig2);
    const float wD = exp2(-dot(dpD, dpD) * invSig2);
    const float3 sL = wL > 0.25 ? eL : eC;
    const float3 sR = wR > 0.25 ? eR : eC;
    const float3 sU = wU > 0.25 ? eU : eC;
    const float3 sD = wD > 0.25 ? eD : eC;
    const float3 eMin4 = min(min(sL, sR), min(sU, sD));
    const float3 eMax4 = max(max(sL, sR), max(sU, sD));
    const float mL = wL > 0.25 ? wL : 0.0;
    const float mR = wR > 0.25 ? wR : 0.0;
    const float mU = wU > 0.25 ? wU : 0.0;
    const float mD = wD > 0.25 ? wD : 0.0;
    const float mSum = mL + mR + mU + mD;
    const float3 eAvg = mSum > 1e-4 ? (mL * eL + mR * eR + mU * eU + mD * eD) / mSum : eC;
    const float3 kY = float3(0.2126, 0.7152, 0.0722);
    const float3 dC = eC - eAvg;
    const float dY = dot(dC, kY);
    const float thresh = 0.25 * dY * dY;
    const float sameSign = ((wL > 0.25 && dot(eL - eAvg, kY) * dY > thresh) ? 1.0 : 0.0) +
                           ((wR > 0.25 && dot(eR - eAvg, kY) * dY > thresh) ? 1.0 : 0.0) +
                           ((wU > 0.25 && dot(eU - eAvg, kY) * dY > thresh) ? 1.0 : 0.0) +
                           ((wD > 0.25 && dot(eD - eAvg, kY) * dY > thresh) ? 1.0 : 0.0);
    const float isolated = saturate(1.0 - 0.70 * sameSign);
    const float peak = max(abs(dY), max(abs(dC.r), max(abs(dC.g), abs(dC.b))));
    const float smallToMed = 1.0 - smoothstep(0.015, 0.040, peak);
    precise float3 edit = lerp(eC, clamp(eC, eMin4, eMax4), isolated * smallToMed * 0.60);
    gTarget[id.xy] = float4(DirectCarrier(edit), 1);

    // The exact motion for the private DLSS, as PrivateEncode writes it.
    const float2 uv = (float2(id.xy) + .5) / float2(gWidth, gHeight);
    const uint2 extent = uint2(gTransferStrength, gColourStrength);
    const uint2 source = min(uint2(uv * extent), extent - 1) + uint2(gCompareSwap, gTransfer);
    const float2 mv = gOriginal.Load(int3(source, 0)).xy * float2(gMvScaleX, gMvScaleY);
    gKeep[id.xy] = float4(all(isfinite(mv)) ? mv : float2(0, 0), 0, 1);
}
