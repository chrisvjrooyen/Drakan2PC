#pragma once

namespace gsr::framegen {

// How much of the HUD covers each pixel of the window image, from that image and the same without the HUD: the smallest
// share that explains the difference, final = hud + (1 - alpha) * world with hud between 0 and alpha. The largest of
// the pixels around it is taken, so that the soft edges and the odd pixel in the world's own colour belong to it too.
inline constexpr const char* kInterfaceShader = R"(
Texture2D<float4> Image : register(t0);
Texture2D<float4> World : register(t1);
float main(float4 pos : SV_Position) : SV_Target
{
    int2 size;
    Image.GetDimensions(size.x, size.y);
    float alpha = 0;
    [unroll] for (int y = -1; y <= 1; ++y)
        [unroll] for (int x = -1; x <= 1; ++x)
        {
            int3 p = int3(clamp(int2(pos.xy) + int2(x, y), 0, size - 1), 0);
            float3 world = World.Load(p).rgb, change = Image.Load(p).rgb - world;
            float3 share = change > 0 ? change / max(1 - world, 1.0 / 16) : -change / max(world, 1.0 / 16);
            if (any(abs(change) > 2.5 / 255)) // less is rounding
                alpha = max(alpha, max(share.r, max(share.g, share.b)));
        }
    return saturate(alpha);
}
)";

} // namespace gsr::framegen
