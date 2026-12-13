#include "harness.h"

// 2x2 RGBA test texture with four distinct quadrant colors:
//   (0,0) = Red   (255,   0,   0)   (1,0) = Green (  0, 255,   0)
//   (0,1) = Blue  (  0,   0, 255)   (1,1) = White (255, 255, 255)
STATIC CONST UINT8 gTex2x2Rgba[2 * 2 * 4] = {
    255,   0,   0, 255,    0, 255,   0, 255,
      0,   0, 255, 255,  255, 255, 255, 255
};

STATIC inline UINT32 SamplerFbWidth(CONST SAMPLER_FIXTURE *Fix) {
    return (Fix->OffscreenFb.Image.Width > 0) ? Fix->OffscreenFb.Image.Width : 640;
}

STATIC inline UINT32 SamplerFbHeight(CONST SAMPLER_FIXTURE *Fix) {
    return (Fix->OffscreenFb.Image.Height > 0) ? Fix->OffscreenFb.Image.Height : 480;
}

// ============================================================================
// 1. 2D Nearest Neighbor Filtering
// ============================================================================

GPU_SAMPLER_TEST(Test_Sampler_2DNearest, "test-sampler.2d.nearest", "2D texture sampling with nearest neighbor filtering")
{
    UINT32 W = SamplerFbWidth(Fix);
    UINT32 H = SamplerFbHeight(Fix);

    GPU_ASSERT(
        Fix->SetTexture2D(Fix, gTex2x2Rgba, 2, 2, 4, Gop3dFilterNearest, Gop3dWrapClamp, Gop3dWrapClamp),
        "Failed to upload 2x2 RGBA 2D texture"
    );

    Fix->DrawQuad2D(Fix, 0.0f, 1.0f, 0.0f, 1.0f);

    // Quadrant centers
    UINT32 TL = Fix->ReadPixel(Fix, W / 4,       H / 4);
    UINT32 TR = Fix->ReadPixel(Fix, (3 * W) / 4, H / 4);
    UINT32 BL = Fix->ReadPixel(Fix, W / 4,       (3 * H) / 4);
    UINT32 BR = Fix->ReadPixel(Fix, (3 * W) / 4, (3 * H) / 4);

    GPU_ASSERT(SamplerPixelNear(TL, 255,   0,   0, 1), "Top-left quadrant must sample pure red");
    GPU_ASSERT(SamplerPixelNear(TR,   0, 255,   0, 1), "Top-right quadrant must sample pure green");
    GPU_ASSERT(SamplerPixelNear(BL,   0,   0, 255, 1), "Bottom-left quadrant must sample pure blue");
    GPU_ASSERT(SamplerPixelNear(BR, 255, 255, 255, 1), "Bottom-right quadrant must sample pure white");

    // Verify sharp nearest-neighbor transition right next to the U=0.5 seam (no linear blending)
    UINT32 JustLeft  = Fix->ReadPixel(Fix, (W / 2) - 4, H / 4);
    UINT32 JustRight = Fix->ReadPixel(Fix, (W / 2) + 4, H / 4);
    GPU_ASSERT(SamplerPixelNear(JustLeft,  255,   0, 0, 1), "Pixel just left of seam must stay pure red under nearest filtering");
    GPU_ASSERT(SamplerPixelNear(JustRight,   0, 255, 0, 1), "Pixel just right of seam must stay pure green under nearest filtering");

    return GPU_TEST_PASS();
}

// ============================================================================
// 2. 2D Bilinear Filtering
// ============================================================================

GPU_SAMPLER_TEST(Test_Sampler_2DLinear, "test-sampler.2d.linear", "2D texture sampling with bilinear filtering")
{
    UINT32 W = SamplerFbWidth(Fix);
    UINT32 H = SamplerFbHeight(Fix);

    GPU_ASSERT(
        Fix->SetTexture2D(Fix, gTex2x2Rgba, 2, 2, 4, Gop3dFilterLinear, Gop3dWrapClamp, Gop3dWrapClamp),
        "Failed to upload 2x2 RGBA 2D texture for linear filtering"
    );

    Fix->DrawQuad2D(Fix, 0.0f, 1.0f, 0.0f, 1.0f);

    // Exact texel centers (0.25, 0.25) etc. must match unblended texels
    GPU_ASSERT(SamplerPixelNear(Fix->ReadPixel(Fix, W / 4,       H / 4),       255,   0,   0, 3), "Linear center (0.25, 0.25) must be red");
    GPU_ASSERT(SamplerPixelNear(Fix->ReadPixel(Fix, (3 * W) / 4, H / 4),         0, 255,   0, 3), "Linear center (0.75, 0.25) must be green");
    GPU_ASSERT(SamplerPixelNear(Fix->ReadPixel(Fix, W / 4,       (3 * H) / 4),   0,   0, 255, 3), "Linear center (0.25, 0.75) must be blue");
    GPU_ASSERT(SamplerPixelNear(Fix->ReadPixel(Fix, (3 * W) / 4, (3 * H) / 4), 255, 255, 255, 3), "Linear center (0.75, 0.75) must be white");

    // Midpoint between Red (0,0) and Green (1,0) at (0.5, 0.25) -> (~128, ~128, 0)
    GPU_ASSERT(SamplerPixelNear(Fix->ReadPixel(Fix, W / 2, H / 4), 128, 128, 0, 6), "Horizontal bilinear midpoint must average red and green");

    // Midpoint between Red (0,0) and Blue (0,1) at (0.25, 0.5) -> (~128, 0, ~128)
    GPU_ASSERT(SamplerPixelNear(Fix->ReadPixel(Fix, W / 4, H / 2), 128, 0, 128, 6), "Vertical bilinear midpoint must average red and blue");

    // Full 4-texel bilinear center at (0.5, 0.5) -> avg(R, G, B, W) = (128, 128, 128)
    GPU_ASSERT(SamplerPixelNear(Fix->ReadPixel(Fix, W / 2, H / 2), 128, 128, 128, 6), "Center bilinear sample must average all four texels");

    return GPU_TEST_PASS();
}

// ============================================================================
// 3. 2D Wrap Mode: Repeat (UV in [-1, 3])
// ============================================================================

GPU_SAMPLER_TEST(Test_Sampler_2DWrapRepeat, "test-sampler.2d.wrap_repeat", "2D texture sampling with repeat wrap mode across [-1, 3]")
{
    UINT32 W = SamplerFbWidth(Fix);
    UINT32 H = SamplerFbHeight(Fix);

    // Nearest + Repeat
    GPU_ASSERT(
        Fix->SetTexture2D(Fix, gTex2x2Rgba, 2, 2, 4, Gop3dFilterNearest, Gop3dWrapRepeat, Gop3dWrapRepeat),
        "Failed to upload 2D texture for Repeat wrap test"
    );
    Fix->DrawQuad2D(Fix, -1.0f, 3.0f, -1.0f, 3.0f);

    // For UV in [-1, 3] across [0, W]:
    //   X = W * 1/16 -> u = -0.75 -> repeat 0.25 (col 0)
    //   X = W * 3/16 -> u = -0.25 -> repeat 0.75 (col 1)
    //   X = W * 5/16 -> u = +0.25 -> repeat 0.25 (col 0)
    //   X = W * 9/16 -> u = +1.25 -> repeat 0.25 (col 0)
    //   X = W * 15/16 -> u = +2.75 -> repeat 0.75 (col 1)
    UINT32 YRow0Neg = (1 * H) / 16;  // v = -0.75 -> row 0
    UINT32 YRow1Neg = (3 * H) / 16;  // v = -0.25 -> row 1
    UINT32 YRow0Pos = (9 * H) / 16;  // v = +1.25 -> row 0
    UINT32 YRow1Pos = (15 * H) / 16; // v = +2.75 -> row 1

    GPU_ASSERT(SamplerPixelNear(Fix->ReadPixel(Fix, (1 * W) / 16,  YRow0Neg), 255,   0,   0, 1), "Repeat (-0.75, -0.75) must wrap to red (0,0)");
    GPU_ASSERT(SamplerPixelNear(Fix->ReadPixel(Fix, (3 * W) / 16,  YRow0Neg),   0, 255,   0, 1), "Repeat (-0.25, -0.75) must wrap to green (1,0)");
    GPU_ASSERT(SamplerPixelNear(Fix->ReadPixel(Fix, (1 * W) / 16,  YRow1Neg),   0,   0, 255, 1), "Repeat (-0.75, -0.25) must wrap to blue (0,1)");
    GPU_ASSERT(SamplerPixelNear(Fix->ReadPixel(Fix, (9 * W) / 16,  YRow0Pos), 255,   0,   0, 1), "Repeat (+1.25, +1.25) must tile to red (0,0)");
    GPU_ASSERT(SamplerPixelNear(Fix->ReadPixel(Fix, (15 * W) / 16, YRow1Pos), 255, 255, 255, 1), "Repeat (+2.75, +2.75) must tile to white (1,1)");

    // Linear + Repeat: at integer seam u = 1.0 (X = W/2), v = 0.25 (Y = 5*H/16),
    // linear repeat wraps across col 1 (Green) and col 0 (Red) -> (~128, ~128, 0)
    GPU_ASSERT(
        Fix->SetTexture2D(Fix, gTex2x2Rgba, 2, 2, 4, Gop3dFilterLinear, Gop3dWrapRepeat, Gop3dWrapRepeat),
        "Failed to upload 2D texture for Linear Repeat wrap test"
    );
    Fix->DrawQuad2D(Fix, -1.0f, 3.0f, -1.0f, 3.0f);
    GPU_ASSERT(SamplerPixelNear(Fix->ReadPixel(Fix, W / 2, (5 * H) / 16), 128, 128, 0, 8), "Linear repeat across tile seam (1.0, 0.25) must blend green and red");

    return GPU_TEST_PASS();
}

// ============================================================================
// 4. 2D Wrap Mode: Clamp (UV in [-1, 3])
// ============================================================================

GPU_SAMPLER_TEST(Test_Sampler_2DWrapClamp, "test-sampler.2d.wrap_clamp", "2D texture sampling with clamp-to-edge wrap mode across [-1, 3]")
{
    UINT32 W = SamplerFbWidth(Fix);
    UINT32 H = SamplerFbHeight(Fix);

    GPU_ASSERT(
        Fix->SetTexture2D(Fix, gTex2x2Rgba, 2, 2, 4, Gop3dFilterNearest, Gop3dWrapClamp, Gop3dWrapClamp),
        "Failed to upload 2D texture for Clamp wrap test"
    );
    Fix->DrawQuad2D(Fix, -1.0f, 3.0f, -1.0f, 3.0f);

    // Negative coordinates clamp to (0, 0) = Red
    GPU_ASSERT(SamplerPixelNear(Fix->ReadPixel(Fix, (1 * W) / 16,  (1 * H) / 16),  255,   0,   0, 1), "Clamp (-0.75, -0.75) must clamp to red (0,0)");
    GPU_ASSERT(SamplerPixelNear(Fix->ReadPixel(Fix, (3 * W) / 16,  (3 * H) / 16),  255,   0,   0, 1), "Clamp (-0.25, -0.25) must clamp to red (0,0)");
    // u > 1, v < 0 clamps to (1, 0) = Green
    GPU_ASSERT(SamplerPixelNear(Fix->ReadPixel(Fix, (11 * W) / 16, (2 * H) / 16),    0, 255,   0, 1), "Clamp (+1.75, -0.50) must clamp to green (1,0)");
    // u < 0, v > 1 clamps to (0, 1) = Blue
    GPU_ASSERT(SamplerPixelNear(Fix->ReadPixel(Fix, (2 * W) / 16,  (11 * H) / 16),   0,   0, 255, 1), "Clamp (-0.50, +1.75) must clamp to blue (0,1)");
    // u > 1, v > 1 clamps to (1, 1) = White
    GPU_ASSERT(SamplerPixelNear(Fix->ReadPixel(Fix, (13 * W) / 16, (13 * H) / 16), 255, 255, 255, 1), "Clamp (+2.25, +2.25) must clamp to white (1,1)");

    // Linear + Clamp must stay pure edge color outside [0, 1] without wrapping across opposite edge
    GPU_ASSERT(
        Fix->SetTexture2D(Fix, gTex2x2Rgba, 2, 2, 4, Gop3dFilterLinear, Gop3dWrapClamp, Gop3dWrapClamp),
        "Failed to upload 2D texture for Linear Clamp wrap test"
    );
    Fix->DrawQuad2D(Fix, -1.0f, 3.0f, -1.0f, 3.0f);
    GPU_ASSERT(SamplerPixelNear(Fix->ReadPixel(Fix, (2 * W) / 16,  (2 * H) / 16),  255,   0,   0, 2), "Linear clamp (-0.5, -0.5) must stay pure red");
    GPU_ASSERT(SamplerPixelNear(Fix->ReadPixel(Fix, (14 * W) / 16, (14 * H) / 16), 255, 255, 255, 2), "Linear clamp (+2.5, +2.5) must stay pure white");

    return GPU_TEST_PASS();
}

// ============================================================================
// 5. 2D Wrap Mode: Mirror (UV in [-1, 3])
// ============================================================================

GPU_SAMPLER_TEST(Test_Sampler_2DWrapMirror, "test-sampler.2d.wrap_mirror", "2D texture sampling with mirrored repeat wrap mode across [-1, 3]")
{
    UINT32 W = SamplerFbWidth(Fix);
    UINT32 H = SamplerFbHeight(Fix);

    GPU_ASSERT(
        Fix->SetTexture2D(Fix, gTex2x2Rgba, 2, 2, 4, Gop3dFilterNearest, Gop3dWrapMirror, Gop3dWrapMirror),
        "Failed to upload 2D texture for Mirror wrap test"
    );
    Fix->DrawQuad2D(Fix, -1.0f, 3.0f, -1.0f, 3.0f);

    // Along v = 0.25 (Y = 5*H/16, row 0: col 0 = Red, col 1 = Green):
    //   u = -0.75 -> mirror(odd -1) = 0.75 (Green)
    //   u = -0.25 -> mirror(odd -1) = 0.25 (Red)
    //   u = +0.25 -> mirror(even 0) = 0.25 (Red)
    //   u = +0.75 -> mirror(even 0) = 0.75 (Green)
    //   u = +1.25 -> mirror(odd  1) = 0.75 (Green)
    //   u = +1.75 -> mirror(odd  1) = 0.25 (Red)
    //   u = +2.25 -> mirror(even 2) = 0.25 (Red)
    UINT32 YRow0 = (5 * H) / 16;
    GPU_ASSERT(SamplerPixelNear(Fix->ReadPixel(Fix, (1 * W) / 16,  YRow0),   0, 255, 0, 1), "Mirror u=-0.75 must reflect to green (col 1)");
    GPU_ASSERT(SamplerPixelNear(Fix->ReadPixel(Fix, (3 * W) / 16,  YRow0), 255,   0, 0, 1), "Mirror u=-0.25 must reflect to red (col 0)");
    GPU_ASSERT(SamplerPixelNear(Fix->ReadPixel(Fix, (5 * W) / 16,  YRow0), 255,   0, 0, 1), "Mirror u=+0.25 must sample red (col 0)");
    GPU_ASSERT(SamplerPixelNear(Fix->ReadPixel(Fix, (7 * W) / 16,  YRow0),   0, 255, 0, 1), "Mirror u=+0.75 must sample green (col 1)");
    GPU_ASSERT(SamplerPixelNear(Fix->ReadPixel(Fix, (9 * W) / 16,  YRow0),   0, 255, 0, 1), "Mirror u=+1.25 must reflect to green (col 1)");
    GPU_ASSERT(SamplerPixelNear(Fix->ReadPixel(Fix, (11 * W) / 16, YRow0), 255,   0, 0, 1), "Mirror u=+1.75 must reflect to red (col 0)");
    GPU_ASSERT(SamplerPixelNear(Fix->ReadPixel(Fix, (13 * W) / 16, YRow0), 255,   0, 0, 1), "Mirror u=+2.25 must sample red (col 0)");

    // Verify mirroring along V axis too: u = 0.25 (col 0: row 0 = Red, row 1 = Blue), v = 1.25 -> mirror 0.75 (Blue)
    GPU_ASSERT(SamplerPixelNear(Fix->ReadPixel(Fix, (5 * W) / 16, (9 * H) / 16), 0, 0, 255, 1), "Mirror v=+1.25 must reflect to blue (row 1)");

    // Linear + Mirror at seam u = 1.0 (X = W/2, Y = 5*H/16): mirrors back into col 1 (Green), not Red
    GPU_ASSERT(
        Fix->SetTexture2D(Fix, gTex2x2Rgba, 2, 2, 4, Gop3dFilterLinear, Gop3dWrapMirror, Gop3dWrapMirror),
        "Failed to upload 2D texture for Linear Mirror wrap test"
    );
    Fix->DrawQuad2D(Fix, -1.0f, 3.0f, -1.0f, 3.0f);
    GPU_ASSERT(SamplerPixelNear(Fix->ReadPixel(Fix, W / 2, YRow0), 0, 255, 0, 4), "Linear mirror at boundary u=1.0 must stay pure green");

    return GPU_TEST_PASS();
}

// ============================================================================
// 6. 2D Channel Layouts (1, 2, 3, and 4 channels)
// ============================================================================

GPU_SAMPLER_TEST(Test_Sampler_2DChannels, "test-sampler.2d.channels", "2D texture sampling across 1-, 2-, 3-, and 4-channel formats")
{
    UINT32 W = SamplerFbWidth(Fix);
    UINT32 H = SamplerFbHeight(Fix);

    // 1-channel (grayscale): 128 expands to (128, 128, 128)
    CONST UINT8 Tex1Ch[4] = { 128, 128, 128, 128 };
    GPU_ASSERT(Fix->SetTexture2D(Fix, Tex1Ch, 2, 2, 1, Gop3dFilterNearest, Gop3dWrapClamp, Gop3dWrapClamp), "Failed to upload 1-channel texture");
    Fix->DrawQuad2D(Fix, 0.0f, 1.0f, 0.0f, 1.0f);
    GPU_ASSERT(SamplerPixelNear(Fix->ReadPixel(Fix, W / 2, H / 2), 128, 128, 128, 2), "1-channel texture must replicate gray across R, G, B");

    // 2-channel (RG): (200, 80) -> (200, 80, 0)
    CONST UINT8 Tex2Ch[8] = { 200, 80, 200, 80, 200, 80, 200, 80 };
    GPU_ASSERT(Fix->SetTexture2D(Fix, Tex2Ch, 2, 2, 2, Gop3dFilterNearest, Gop3dWrapClamp, Gop3dWrapClamp), "Failed to upload 2-channel texture");
    Fix->DrawQuad2D(Fix, 0.0f, 1.0f, 0.0f, 1.0f);
    GPU_ASSERT(SamplerPixelNear(Fix->ReadPixel(Fix, W / 2, H / 2), 200, 80, 0, 2), "2-channel texture must map R, G and zero B");

    // 3-channel (RGB, same format as SamplerTest): (50, 150, 220)
    CONST UINT8 Tex3Ch[12] = { 50, 150, 220, 50, 150, 220, 50, 150, 220, 50, 150, 220 };
    GPU_ASSERT(Fix->SetTexture2D(Fix, Tex3Ch, 2, 2, 3, Gop3dFilterNearest, Gop3dWrapClamp, Gop3dWrapClamp), "Failed to upload 3-channel texture");
    Fix->DrawQuad2D(Fix, 0.0f, 1.0f, 0.0f, 1.0f);
    GPU_ASSERT(SamplerPixelNear(Fix->ReadPixel(Fix, W / 2, H / 2), 50, 150, 220, 2), "3-channel RGB texture must preserve all three channels");

    return GPU_TEST_PASS();
}

// ============================================================================
// 7. 2D Mipmap Level Selection (Mip 0 = Red, Mip 1 = Green, Mip 2 = Blue)
// ============================================================================

GPU_SAMPLER_TEST(Test_Sampler_2DMipmap, "test-sampler.2d.mipmap", "2D mipmap LOD selection under magnification and minification")
{
    UINT32 W = SamplerFbWidth(Fix);
    UINT32 H = SamplerFbHeight(Fix);

    // 16x16 (768B) + 8x8 (192B) + 4x4 (48B) = 1008 bytes (RGB8)
    UINT8 MipChain[16 * 16 * 3 + 8 * 8 * 3 + 4 * 4 * 3];
    UINT32 Offset = 0;

    // Level 0 (16x16): Red
    for (UINT32 i = 0; i < 16 * 16; i++) {
        MipChain[Offset++] = 255;
        MipChain[Offset++] = 0;
        MipChain[Offset++] = 0;
    }
    // Level 1 (8x8): Green
    for (UINT32 i = 0; i < 8 * 8; i++) {
        MipChain[Offset++] = 0;
        MipChain[Offset++] = 255;
        MipChain[Offset++] = 0;
    }
    // Level 2 (4x4): Blue
    for (UINT32 i = 0; i < 4 * 4; i++) {
        MipChain[Offset++] = 0;
        MipChain[Offset++] = 0;
        MipChain[Offset++] = 255;
    }

    GPU_ASSERT(
        Fix->SetTexture2DMipmap(Fix, MipChain, sizeof(MipChain), 16, 16, 3, 3,
                                Gop3dFilterNearestMipmapNearest, Gop3dWrapRepeat, Gop3dWrapRepeat),
        "Failed to upload 3-level 2D mipmap chain"
    );

    // Sample well inside the lower-left triangle interior so all lanes in the
    // 4x4 SIMT stamp are active for finite-difference LOD derivatives.
    UINT32 SampleX = W / 4;
    UINT32 SampleY = (3 * H) / 4;

    // Magnification (UV [0, 1] over WxH -> LOD <= 0 -> mip level 0 = Red)
    Fix->DrawQuad2D(Fix, 0.0f, 1.0f, 0.0f, 1.0f);
    GPU_ASSERT(SamplerPixelNear(Fix->ReadPixel(Fix, SampleX, SampleY), 255, 0, 0, 2), "Magnified quad must select mip level 0 (red)");

    // Minification -> LOD ~ 1.0 -> mip level 1 (Green)
    Fix->DrawQuad2D(Fix, 0.0f, (float)W / 16.0f, 0.0f, (float)H / 16.0f);
    GPU_ASSERT(SamplerPixelNear(Fix->ReadPixel(Fix, SampleX, SampleY), 0, 255, 0, 2), "Minified quad (LOD 1) must select mip level 1 (green)");

    // Stronger minification -> LOD ~ 2.0 -> mip level 2 (Blue)
    Fix->DrawQuad2D(Fix, 0.0f, (float)W / 8.0f, 0.0f, (float)H / 8.0f);
    GPU_ASSERT(SamplerPixelNear(Fix->ReadPixel(Fix, SampleX, SampleY), 0, 0, 255, 2), "Minified quad (LOD 2) must select mip level 2 (blue)");

    return GPU_TEST_PASS();
}
