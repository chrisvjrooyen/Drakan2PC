// Adjacent C++ string literal, included inside the main HLSL initializer.
R"HLSL(
// Point sampling keeps the original continuous address calculation. Wrapping
// a physical centre instead can change its logical cell at fractional scales.
float wrapRTPoint(float c, float dim, uint mode, float mn, float mx)
{
    if (mode == 0u) return c - dim * floor(c / dim);
    if (mode == 1u) return clamp(c, 0.0, dim - 0.001);
    if (mode == 2u) return clamp(c, mn, mx + 0.999);
    return (float)wrapC((int)floor(c), (int)dim, mode, (int)mn, (int)mx) + frac(c);
}

float wrapRTTap(float c, float dim, uint mode, float mn, float mx, float scale)
{
    float halfTap = 0.5 / scale;
    if (mode == 1u) return clamp(c, halfTap, dim - halfTap);
    if (mode == 2u) return clamp(c, mn + halfTap, mx + 1.0 - halfTap);
    int cell = (int)floor(c);
    int wrapped = wrapC(cell, (int)dim, mode, (int)mn, (int)mx);
    return (float)wrapped + (c - floor(c));
}

float4 convertRTAlpha(float4 t)
{
    uint am = (uint)cb_e.z;
    if (am != 0u)
    {
        bool high16 = am == 2u && t.a * 255.0 >= 64.0;
        float a = high16 ? cb_e.w : cb_fog.w;
        if (((cb_d.x >> 12) & 1u) != 0u && !high16 &&
            all(floor(t.rgb * 255.0 + 0.5) == 0.0)) a = 0.0;
        t.a = a / 255.0;
    }
    return t;
}

float4 fetchRTTap(float2 physical, float2 scale)
{
    // Address every physical tap independently in logical GS coordinates.
    // cb_src includes the reduced-world scale as well as the RT allocation.
    float2 p = (physical + 0.5) / scale - cb_src.xy;
    p.x = wrapRTTap(p.x, (float)cb_b.y, cb_b.w & 3u,
                   (float)cb_c.x, (float)cb_c.y, scale.x);
    p.y = wrapRTTap(p.y, (float)cb_b.z, (cb_b.w >> 2) & 3u,
                   (float)cb_c.z, (float)cb_c.w, scale.y);
    return convertRTAlpha(TexA.SampleLevel(SmpPt, (cb_src.xy + p) * cb_src.zw, 0));
}

float4 sampleRT(float2 uv, bool lin)
{
    uint wms = cb_b.w & 3u, wmt = (cb_b.w >> 2) & 3u;
    if (!lin)
    {
        float2 p;
        p.x = wrapRTPoint(uv.x, (float)cb_b.y, wms, (float)cb_c.x, (float)cb_c.y);
        p.y = wrapRTPoint(uv.y, (float)cb_b.z, wmt, (float)cb_c.z, (float)cb_c.w);
        return convertRTAlpha(TexA.SampleLevel(SmpPt, (cb_src.xy + p) * cb_src.zw, 0));
    }
    // Observed shadow/CT32 CLAMP consumers need neither nonlinear alpha nor
    // discontinuous wrapping. Preserve their existing hardware-filter path
    // and native-edge policy, and avoid four fetches for framebuffer copies.
    if ((uint)cb_e.z == 0u && wms == 1u && wmt == 1u)
    {
        float2 p = clamp(uv, float2(0.5, 0.5), float2(cb_b.y, cb_b.z) - 0.5);
        return TexA.SampleLevel(SmpLin, (cb_src.xy + p) * cb_src.zw, 0);
    }
    uint width, height;
    TexA.GetDimensions(width, height);
    float2 scale = float2(width, height) * cb_src.zw;
    float2 p = (cb_src.xy + uv) * scale;
    p -= 0.5;
    float2 base = floor(p), f = p - base;
    float4 a = fetchRTTap(base, scale);
    float4 b = fetchRTTap(base + float2(1, 0), scale);
    float4 c = fetchRTTap(base + float2(0, 1), scale);
    float4 d = fetchRTTap(base + float2(1, 1), scale);
    // TEXA/AEM is nonlinear: expand individual texels before interpolation.
    return lerp(lerp(a, b, f.x), lerp(c, d, f.x), f.y);
}

float4 projectedShadowTap(float2 uv)
{
    // A projected receiver can extend outside the silhouette's view. The mask has no coverage there.
    float2 size = float2(cb_b.y, cb_b.z);
    float2 edge = min(uv, size - uv);
    float coverage = saturate(min(edge.x, edge.y) + 0.5);
    return TexA.SampleLevel(SmpLin, (cb_src.xy + clamp(uv, 0.5, size - 0.5)) * cb_src.zw, 0) * coverage;
}

float4 sampleProjectedShadow(float2 uv, float2 duvdx, float2 duvdy)
{
    // A grazing receiver can compress many mask texels into one pixel. Integrate a bounded footprint so thin
    // silhouette details stay visible across subpixel changes in the receiver's projection.
    float2 radius = clamp(0.25 * (abs(duvdx) + abs(duvdy)), 1.0, 6.0);
    // Most of a receiver lies outside the silhouette's view, where every tap is empty.
    if (any(abs(uv - 0.5 * float2(cb_b.y, cb_b.z)) > 0.5 * float2(cb_b.y, cb_b.z) + radius + 0.5))
        return 0;
    // One evenly spaced tap per rendered mask pixel, up to 8 x 8. With gaps between the taps every edge of a mask
    // rendered at a higher internal resolution shows once per tap, as a second shadow beside the first (issue #57).
    uint width, height;
    TexA.GetDimensions(width, height);
    float2 taps = clamp(ceil(2.0 * radius * float2(width, height) * cb_src.zw - 0.01), 2.0, 8.0);
    float4 sum = 0;
    for (float y = 0.5; y < taps.y; y += 1.0)
        for (float x = 0.5; x < taps.x; x += 1.0)
            sum += projectedShadowTap(uv + radius * (2.0 * float2(x, y) / taps - 1.0));
    return sum / (taps.x * taps.y);
}
)HLSL"
