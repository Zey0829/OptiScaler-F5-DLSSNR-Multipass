// Direct DLSS SR (SuperiorMode 0): the exact area downscale of the output-size proxy to the Model resolution, with the
// footprint moved by this frame's sub-pixel jitter. The Neural Rendering model then sees the picture sampled at the
// jittered position and the private DLSS is told the same jitter, so it can fill in the pixels between. With no jitter
// the dispatcher uses the unshifted area pass of the frozen shader (dlssnr_superior_area) instead, so this shader only
// ever runs with a jitter.
// Standalone on purpose: the frozen v59 shader is pinned by hash and not edited.
// Constants (same 256-byte buffer as every Superior pass, offsets pinned in Fields.h): Width / Height = Model resolution,
// MvScaleX / MvScaleY = the jitter in Model-resolution pixels (Fields::SetAreaJitter).
#if defined(VK_MODE)
[[vk::binding(0, 0)]]
cbuffer Params : register(b0, space0)
#else
cbuffer Params : register(b0)
#endif
{
    uint  gMode;
    float gWhitePoint;
    uint  gWidth;
    uint  gHeight;
    float gTransferStrength;
    float gColourStrength;
    uint  gDebugView;
    float gMaxRatio;
    uint  gPassthrough;
    float gMvScaleX;
    float gMvScaleY;
};
Texture2D<float4> gSource : register(t0);
RWTexture2D<float4> gTarget : register(u0);

[numthreads(8, 8, 1)] void AreaJitterMain(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= gWidth || id.y >= gHeight)
        return;
    uint srcW, srcH;
    gSource.GetDimensions(srcW, srcH);
    const float2 scale = float2(srcW, srcH) / float2(gWidth, gHeight);
    const float2 shift = float2(isfinite(gMvScaleX) ? gMvScaleX : 0.0, isfinite(gMvScaleY) ? gMvScaleY : 0.0) * scale;
    const float x0 = float(id.x) * scale.x + shift.x;
    const float x1 = float(id.x + 1) * scale.x + shift.x;
    const float y0 = float(id.y) * scale.y + shift.y;
    const float y1 = float(id.y + 1) * scale.y + shift.y;
    const float area = (x1 - x0) * (y1 - y0);
    const int i0 = (int)floor(x0), i1 = (int)ceil(x1) - 1;
    const int j0 = (int)floor(y0), j1 = (int)ceil(y1) - 1;
    float3 acc = 0.0;
    for (int j = j0; j <= j1; ++j)
    {
        const int jj = clamp(j, 0, (int)srcH - 1);
        const float wy = max(min(y1, float(j) + 1.0) - max(y0, float(j)), 0.0);
        for (int i = i0; i <= i1; ++i)
        {
            const int ii = clamp(i, 0, (int)srcW - 1);
            const float wx = max(min(x1, float(i) + 1.0) - max(x0, float(i)), 0.0);
            acc += gSource.Load(int3(ii, jj, 0)).rgb * (wx * wy);
        }
    }
    const int cx = clamp((int)floor((float(id.x) + 0.5) * scale.x + shift.x), 0, (int)srcW - 1);
    const int cy = clamp((int)floor((float(id.y) + 0.5) * scale.y + shift.y), 0, (int)srcH - 1);
    gTarget[id.xy] = float4(acc / area, gSource.Load(int3(cx, cy, 0)).a);
}
