#include "harness.h"

// 2x2x2 RGBA8 3D volume encoding (x, y, z) into (R, G, B), inspired by SamplerTest:
//   z=0: (0,0,0)=Black, (1,0,0)=Red,  (0,1,0)=Green, (1,1,0)=Yellow
//   z=1: (0,0,1)=Blue,  (1,0,1)=Mag,  (0,1,1)=Cyan,  (1,1,1)=White
STATIC CONST UINT8 gVol2x2x2Rgba[2 * 2 * 2 * 4] = {
    // z = 0 slice
      0,   0,   0, 255,  255,   0,   0, 255,
      0, 255,   0, 255,  255, 255,   0, 255,
    // z = 1 slice
      0,   0, 255, 255,  255,   0, 255, 255,
      0, 255, 255, 255,  255, 255, 255, 255
};

STATIC inline UINT32 Sampler3dFbWidth(CONST SAMPLER_FIXTURE *Fix) {
    return (Fix->OffscreenFb.Image.Width > 0) ? Fix->OffscreenFb.Image.Width : 640;
}

STATIC inline UINT32 Sampler3dFbHeight(CONST SAMPLER_FIXTURE *Fix) {
    return (Fix->OffscreenFb.Image.Height > 0) ? Fix->OffscreenFb.Image.Height : 480;
}

// ============================================================================
// 1. 3D Nearest Neighbor Filtering
// ============================================================================

GPU_SAMPLER_TEST(Test_Sampler_3DNearest, "test-sampler.3d.nearest", "3D volume sampling with nearest neighbor filtering across all 8 voxels")
{
    UINT32 W = Sampler3dFbWidth(Fix);
    UINT32 H = Sampler3dFbHeight(Fix);

    GPU_ASSERT(
        Fix->SetTexture3D(Fix, gVol2x2x2Rgba, 2, 2, 2, 4,
                          Gop3dFilterNearest, Gop3dWrapClamp, Gop3dWrapClamp, Gop3dWrapClamp),
        "Failed to upload 2x2x2 3D volume texture"
    );

    // Slice z = 0 (w = 0.25)
    Fix->DrawSlice3D(Fix, 0.0f, 1.0f, 0.0f, 1.0f, 0.25f);
    GPU_ASSERT(SamplerPixelNear(Fix->ReadPixel(Fix, W / 4,       H / 4),         0,   0,   0, 1), "Voxel (0,0,0) must be black");
    GPU_ASSERT(SamplerPixelNear(Fix->ReadPixel(Fix, (3 * W) / 4, H / 4),       255,   0,   0, 1), "Voxel (1,0,0) must be red");
    GPU_ASSERT(SamplerPixelNear(Fix->ReadPixel(Fix, W / 4,       (3 * H) / 4),   0, 255,   0, 1), "Voxel (0,1,0) must be green");
    GPU_ASSERT(SamplerPixelNear(Fix->ReadPixel(Fix, (3 * W) / 4, (3 * H) / 4), 255, 255,   0, 1), "Voxel (1,1,0) must be yellow");

    // Slice z = 1 (w = 0.75)
    Fix->DrawSlice3D(Fix, 0.0f, 1.0f, 0.0f, 1.0f, 0.75f);
    GPU_ASSERT(SamplerPixelNear(Fix->ReadPixel(Fix, W / 4,       H / 4),         0,   0, 255, 1), "Voxel (0,0,1) must be blue");
    GPU_ASSERT(SamplerPixelNear(Fix->ReadPixel(Fix, (3 * W) / 4, H / 4),       255,   0, 255, 1), "Voxel (1,0,1) must be magenta");
    GPU_ASSERT(SamplerPixelNear(Fix->ReadPixel(Fix, W / 4,       (3 * H) / 4),   0, 255, 255, 1), "Voxel (0,1,1) must be cyan");
    GPU_ASSERT(SamplerPixelNear(Fix->ReadPixel(Fix, (3 * W) / 4, (3 * H) / 4), 255, 255, 255, 1), "Voxel (1,1,1) must be white");

    // Sharp transition across W = 0.5 boundary (no trilinear blending under nearest)
    Fix->DrawSlice3D_UW(Fix, 0.0f, 1.0f, 0.25f, 0.0f, 1.0f);
    GPU_ASSERT(SamplerPixelNear(Fix->ReadPixel(Fix, W / 4, (H / 2) - 4), 0, 0,   0, 1), "Pixel just before W=0.5 must stay z=0 (black)");
    GPU_ASSERT(SamplerPixelNear(Fix->ReadPixel(Fix, W / 4, (H / 2) + 4), 0, 0, 255, 1), "Pixel just after W=0.5 must jump to z=1 (blue)");

    return GPU_TEST_PASS();
}

// ============================================================================
// 2. 3D Trilinear Filtering
// ============================================================================

GPU_SAMPLER_TEST(Test_Sampler_3DLinear, "test-sampler.3d.linear", "3D volume sampling with trilinear filtering across U, V, and W")
{
    UINT32 W = Sampler3dFbWidth(Fix);
    UINT32 H = Sampler3dFbHeight(Fix);

    GPU_ASSERT(
        Fix->SetTexture3D(Fix, gVol2x2x2Rgba, 2, 2, 2, 4,
                          Gop3dFilterLinear, Gop3dWrapClamp, Gop3dWrapClamp, Gop3dWrapClamp),
        "Failed to upload 2x2x2 3D volume texture for trilinear filtering"
    );

    // Slice at exact voxel center w = 0.25 (z = 0)
    Fix->DrawSlice3D(Fix, 0.0f, 1.0f, 0.0f, 1.0f, 0.25f);
    GPU_ASSERT(SamplerPixelNear(Fix->ReadPixel(Fix, W / 4, H / 4),   0,   0, 0, 3), "Trilinear (0.25, 0.25, 0.25) must be black");
    GPU_ASSERT(SamplerPixelNear(Fix->ReadPixel(Fix, W / 2, H / 4), 128,   0, 0, 6), "Trilinear U midpoint (0.5, 0.25, 0.25) must be (~128, 0, 0)");
    GPU_ASSERT(SamplerPixelNear(Fix->ReadPixel(Fix, W / 4, H / 2),   0, 128, 0, 6), "Trilinear V midpoint (0.25, 0.5, 0.25) must be (0, ~128, 0)");
    GPU_ASSERT(SamplerPixelNear(Fix->ReadPixel(Fix, W / 2, H / 2), 128, 128, 0, 6), "Trilinear UV center (0.5, 0.5, 0.25) must be (~128, ~128, 0)");

    // Slice at exact depth midpoint w = 0.50 (halfway between z = 0 and z = 1)
    Fix->DrawSlice3D(Fix, 0.0f, 1.0f, 0.0f, 1.0f, 0.50f);
    GPU_ASSERT(SamplerPixelNear(Fix->ReadPixel(Fix, W / 4,       H / 4),         0,   0, 128, 6), "Trilinear W midpoint (0.25, 0.25, 0.5) must be (0, 0, ~128)");
    GPU_ASSERT(SamplerPixelNear(Fix->ReadPixel(Fix, W / 2,       H / 2),       128, 128, 128, 6), "Trilinear 3D center (0.5, 0.5, 0.5) must average all 8 voxels");
    GPU_ASSERT(SamplerPixelNear(Fix->ReadPixel(Fix, (3 * W) / 4, (3 * H) / 4), 255, 255, 128, 6), "Trilinear (0.75, 0.75, 0.5) must be (255, 255, ~128)");

    return GPU_TEST_PASS();
}

// ============================================================================
// 3. 3D Wrap Mode: Repeat (Nearest + Linear across [-1, 3])
// ============================================================================

GPU_SAMPLER_TEST(Test_Sampler_3DWrapRepeat, "test-sampler.3d.wrap_repeat", "3D volume sampling with repeat wrap mode across U, V, and W")
{
    UINT32 W = Sampler3dFbWidth(Fix);
    UINT32 H = Sampler3dFbHeight(Fix);

    // Nearest + Repeat across U and W (v = 0.25 -> G = 0)
    GPU_ASSERT(
        Fix->SetTexture3D(Fix, gVol2x2x2Rgba, 2, 2, 2, 4,
                          Gop3dFilterNearest, Gop3dWrapRepeat, Gop3dWrapRepeat, Gop3dWrapRepeat),
        "Failed to upload 3D volume for Repeat wrap test"
    );
    Fix->DrawSlice3D_UW(Fix, -1.0f, 3.0f, 0.25f, -1.0f, 3.0f);

    // (-0.75, 0.25, -0.75) -> repeat (0.25, 0.25, 0.25) -> (0, 0, 0)
    GPU_ASSERT(SamplerPixelNear(Fix->ReadPixel(Fix, (1 * W) / 16,  (1 * H) / 16),    0, 0,   0, 1), "3D Repeat (-0.75, 0.25, -0.75) must wrap to black");
    // (-0.25, 0.25, -0.75) -> repeat (0.75, 0.25, 0.25) -> (255, 0, 0)
    GPU_ASSERT(SamplerPixelNear(Fix->ReadPixel(Fix, (3 * W) / 16,  (1 * H) / 16),  255, 0,   0, 1), "3D Repeat (-0.25, 0.25, -0.75) must wrap to red");
    // (-0.75, 0.25, -0.25) -> repeat (0.25, 0.25, 0.75) -> (0, 0, 255)
    GPU_ASSERT(SamplerPixelNear(Fix->ReadPixel(Fix, (1 * W) / 16,  (3 * H) / 16),    0, 0, 255, 1), "3D Repeat (-0.75, 0.25, -0.25) must wrap along W to blue");
    // (+2.75, 0.25, +2.75) -> repeat (0.75, 0.25, 0.75) -> (255, 0, 255)
    GPU_ASSERT(SamplerPixelNear(Fix->ReadPixel(Fix, (15 * W) / 16, (15 * H) / 16), 255, 0, 255, 1), "3D Repeat (+2.75, 0.25, +2.75) must tile to magenta");

    // Linear + Repeat across tile seam (u = 1.0, v = 0.25, w = 1.0) -> blends R(0/255) and B(0/255) -> (~128, 0, ~128)
    GPU_ASSERT(
        Fix->SetTexture3D(Fix, gVol2x2x2Rgba, 2, 2, 2, 4,
                          Gop3dFilterLinear, Gop3dWrapRepeat, Gop3dWrapRepeat, Gop3dWrapRepeat),
        "Failed to upload 3D volume for Linear Repeat wrap test"
    );
    Fix->DrawSlice3D_UW(Fix, -1.0f, 3.0f, 0.25f, -1.0f, 3.0f);
    GPU_ASSERT(SamplerPixelNear(Fix->ReadPixel(Fix, W / 2, H / 2), 128, 0, 128, 8), "3D Linear Repeat across (u=1, w=1) seam must blend to (~128, 0, ~128)");

    return GPU_TEST_PASS();
}

// ============================================================================
// 4. 3D Wrap Mode: Clamp (Nearest + Linear across [-1, 3])
// ============================================================================

GPU_SAMPLER_TEST(Test_Sampler_3DWrapClamp, "test-sampler.3d.wrap_clamp", "3D volume sampling with clamp-to-edge wrap mode across U, V, and W")
{
    UINT32 W = Sampler3dFbWidth(Fix);
    UINT32 H = Sampler3dFbHeight(Fix);

    GPU_ASSERT(
        Fix->SetTexture3D(Fix, gVol2x2x2Rgba, 2, 2, 2, 4,
                          Gop3dFilterNearest, Gop3dWrapClamp, Gop3dWrapClamp, Gop3dWrapClamp),
        "Failed to upload 3D volume for Clamp wrap test"
    );
    Fix->DrawSlice3D_UW(Fix, -1.0f, 3.0f, 0.25f, -1.0f, 3.0f);

    // u < 0, w < 0 -> (0, 0, 0)
    GPU_ASSERT(SamplerPixelNear(Fix->ReadPixel(Fix, (2 * W) / 16,  (2 * H) / 16),    0, 0,   0, 1), "3D Clamp (-0.5, 0.25, -0.5) must clamp to black");
    // u > 1, w < 0 -> (255, 0, 0)
    GPU_ASSERT(SamplerPixelNear(Fix->ReadPixel(Fix, (12 * W) / 16, (2 * H) / 16),  255, 0,   0, 1), "3D Clamp (+2.0, 0.25, -0.5) must clamp to red");
    // u < 0, w > 1 -> (0, 0, 255)
    GPU_ASSERT(SamplerPixelNear(Fix->ReadPixel(Fix, (2 * W) / 16,  (12 * H) / 16),   0, 0, 255, 1), "3D Clamp (-0.5, 0.25, +2.0) must clamp to blue");
    // u > 1, w > 1 -> (255, 0, 255)
    GPU_ASSERT(SamplerPixelNear(Fix->ReadPixel(Fix, (14 * W) / 16, (14 * H) / 16), 255, 0, 255, 1), "3D Clamp (+2.5, 0.25, +2.5) must clamp to magenta");

    // Verify V clamping as well (v = +2.0 -> G = 255, w = +2.0 -> B = 255)
    Fix->DrawSlice3D(Fix, -1.0f, 3.0f, -1.0f, 3.0f, 2.0f);
    GPU_ASSERT(SamplerPixelNear(Fix->ReadPixel(Fix, (14 * W) / 16, (14 * H) / 16), 255, 255, 255, 1), "3D Clamp (+2.5, +2.5, +2.0) must clamp to white");

    // Linear + Clamp stays pure corner color outside [0, 1]
    GPU_ASSERT(
        Fix->SetTexture3D(Fix, gVol2x2x2Rgba, 2, 2, 2, 4,
                          Gop3dFilterLinear, Gop3dWrapClamp, Gop3dWrapClamp, Gop3dWrapClamp),
        "Failed to upload 3D volume for Linear Clamp wrap test"
    );
    Fix->DrawSlice3D(Fix, -1.0f, 3.0f, -1.0f, 3.0f, -0.5f);
    GPU_ASSERT(SamplerPixelNear(Fix->ReadPixel(Fix, (2 * W) / 16, (2 * H) / 16), 0, 0, 0, 2), "3D Linear Clamp (-0.5, -0.5, -0.5) must stay pure black");

    return GPU_TEST_PASS();
}

// ============================================================================
// 5. 3D Wrap Mode: Mirror (Nearest + Linear across [-1, 3])
// ============================================================================

GPU_SAMPLER_TEST(Test_Sampler_3DWrapMirror, "test-sampler.3d.wrap_mirror", "3D volume sampling with mirrored repeat wrap mode across U, V, and W")
{
    UINT32 W = Sampler3dFbWidth(Fix);
    UINT32 H = Sampler3dFbHeight(Fix);

    GPU_ASSERT(
        Fix->SetTexture3D(Fix, gVol2x2x2Rgba, 2, 2, 2, 4,
                          Gop3dFilterNearest, Gop3dWrapMirror, Gop3dWrapMirror, Gop3dWrapMirror),
        "Failed to upload 3D volume for Mirror wrap test"
    );
    Fix->DrawSlice3D_UW(Fix, -1.0f, 3.0f, 0.25f, -1.0f, 3.0f);

    // At w = 0.25 (Y = 5*H/16, z = 0, G = 0, B = 0):
    //   u = -0.75 -> mirror 0.75 (Red)
    //   u = -0.25 -> mirror 0.25 (Black)
    //   u = +1.25 -> mirror 0.75 (Red)
    //   u = +1.75 -> mirror 0.25 (Black)
    UINT32 Yw0 = (5 * H) / 16;
    GPU_ASSERT(SamplerPixelNear(Fix->ReadPixel(Fix, (1 * W) / 16,  Yw0), 255, 0, 0, 1), "3D Mirror u=-0.75 must reflect to red");
    GPU_ASSERT(SamplerPixelNear(Fix->ReadPixel(Fix, (3 * W) / 16,  Yw0),   0, 0, 0, 1), "3D Mirror u=-0.25 must reflect to black");
    GPU_ASSERT(SamplerPixelNear(Fix->ReadPixel(Fix, (9 * W) / 16,  Yw0), 255, 0, 0, 1), "3D Mirror u=+1.25 must reflect to red");
    GPU_ASSERT(SamplerPixelNear(Fix->ReadPixel(Fix, (11 * W) / 16, Yw0),   0, 0, 0, 1), "3D Mirror u=+1.75 must reflect to black");

    // Along W at u = 0.25 (X = 5*W/16, R = 0, G = 0):
    //   w = -0.75 -> mirror 0.75 (Blue)
    //   w = +1.25 -> mirror 0.75 (Blue)
    //   w = +1.75 -> mirror 0.25 (Black)
    UINT32 Xu0 = (5 * W) / 16;
    GPU_ASSERT(SamplerPixelNear(Fix->ReadPixel(Fix, Xu0, (1 * H) / 16),  0, 0, 255, 1), "3D Mirror w=-0.75 must reflect along W to blue");
    GPU_ASSERT(SamplerPixelNear(Fix->ReadPixel(Fix, Xu0, (9 * H) / 16),  0, 0, 255, 1), "3D Mirror w=+1.25 must reflect along W to blue");
    GPU_ASSERT(SamplerPixelNear(Fix->ReadPixel(Fix, Xu0, (11 * H) / 16), 0, 0,   0, 1), "3D Mirror w=+1.75 must reflect along W to black");

    // Linear + Mirror at seam (u = 1.0, v = 0.25, w = 1.0) -> stays pure magenta (255, 0, 255)
    GPU_ASSERT(
        Fix->SetTexture3D(Fix, gVol2x2x2Rgba, 2, 2, 2, 4,
                          Gop3dFilterLinear, Gop3dWrapMirror, Gop3dWrapMirror, Gop3dWrapMirror),
        "Failed to upload 3D volume for Linear Mirror wrap test"
    );
    Fix->DrawSlice3D_UW(Fix, -1.0f, 3.0f, 0.25f, -1.0f, 3.0f);
    GPU_ASSERT(SamplerPixelNear(Fix->ReadPixel(Fix, W / 2, H / 2), 255, 0, 255, 4), "3D Linear Mirror at (u=1, w=1) seam must stay magenta");

    return GPU_TEST_PASS();
}

// ============================================================================
// 6. 3D 16x16x16 RGB Gradient Volume
// ============================================================================

GPU_SAMPLER_TEST(Test_Sampler_3DVolumeGradient, "test-sampler.3d.volume_gradient", "16x16x16 3D RGB gradient volume sampling (inspired by SamplerTest)")
{
    UINT32 W = Sampler3dFbWidth(Fix);
    UINT32 H = Sampler3dFbHeight(Fix);

    STATIC UINT8 Volume16[16 * 16 * 16 * 4];
    for (UINT32 z = 0; z < 16; z++) {
        for (UINT32 y = 0; y < 16; y++) {
            for (UINT32 x = 0; x < 16; x++) {
                UINT32 Idx = ((z * 16 + y) * 16 + x) * 4;
                Volume16[Idx + 0] = (UINT8)((x * 255) / 15);
                Volume16[Idx + 1] = (UINT8)((y * 255) / 15);
                Volume16[Idx + 2] = (UINT8)((z * 255) / 15);
                Volume16[Idx + 3] = 255;
            }
        }
    }

    GPU_ASSERT(
        Fix->SetTexture3D(Fix, Volume16, 16, 16, 16, 4,
                          Gop3dFilterLinear, Gop3dWrapClamp, Gop3dWrapClamp, Gop3dWrapClamp),
        "Failed to upload 16x16x16 gradient 3D volume"
    );

    // Sample diagonal plane: u in [0, 1] along X, v in [0, 1] along Y, w = 0.50 (mid-depth)
    Fix->DrawSlice3D(Fix, 0.0f, 1.0f, 0.0f, 1.0f, 0.5f);

    UINT32 P0 = Fix->ReadPixel(Fix, W / 4,       H / 4);       // (0.25, 0.25, 0.50) -> (~60, ~60, ~128)
    UINT32 P1 = Fix->ReadPixel(Fix, W / 2,       H / 2);       // (0.50, 0.50, 0.50) -> (~128, ~128, ~128)
    UINT32 P2 = Fix->ReadPixel(Fix, (3 * W) / 4, (3 * H) / 4); // (0.75, 0.75, 0.50) -> (~195, ~195, ~128)

    GPU_ASSERT(SamplerPixelNear(P0,  60,  60, 128, 12), "16^3 volume sample at (0.25, 0.25, 0.5) out of expected range");
    GPU_ASSERT(SamplerPixelNear(P1, 128, 128, 128, 12), "16^3 volume sample at (0.50, 0.50, 0.5) out of expected range");
    GPU_ASSERT(SamplerPixelNear(P2, 195, 195, 128, 12), "16^3 volume sample at (0.75, 0.75, 0.5) out of expected range");

    // Verify monotonic increase across R and G
    UINT32 R0 = (P0 >> 16) & 0xFF, R1 = (P1 >> 16) & 0xFF, R2 = (P2 >> 16) & 0xFF;
    UINT32 G0 = (P0 >> 8)  & 0xFF, G1 = (P1 >> 8)  & 0xFF, G2 = (P2 >> 8)  & 0xFF;
    GPU_ASSERT(R0 < R1 && R1 < R2, "Red gradient must increase monotonically along U");
    GPU_ASSERT(G0 < G1 && G1 < G2, "Green gradient must increase monotonically along V");

    return GPU_TEST_PASS();
}
