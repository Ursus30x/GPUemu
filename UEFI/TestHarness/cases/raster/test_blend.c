#include "harness.h"

GPU_RASTER_TEST(Test_Raster_BlendAlpha, "test-raster.blend.alpha", "Verifies alpha blending with background clear color")
{
    // Clear background to blue (0x0000FF)
    Fix->SetClearColor(Fix, 0xFF0000FF);

    // Enable standard alpha blending
    Fix->SetBlend(Fix, TRUE, Gop3dBlendFactorSrcAlpha, Gop3dBlendFactorOneMinusSrcAlpha);

    // Draw default green quad
    Fix->DrawQuad(Fix);

    // Verify center pixel color rendered quad color
    UINT32 CenterPixel = Fix->ReadPixel(Fix, 320, 240);
    GPU_ASSERT((CenterPixel & 0x00FFFFFF) == 0x0000FF00, "Center pixel must match rendered quad color");

    // Corner pixel outside quad should remain blue background
    UINT32 CornerPixel = Fix->ReadPixel(Fix, 10, 10);
    GPU_ASSERT((CornerPixel & 0x00FFFFFF) == 0x000000FF, "Corner pixel outside quad must match background clear color (blue)");

    return GPU_TEST_PASS();
}

STATIC inline BOOLEAN ChannelNear(UINT32 Actual, UINT32 Expected, UINT32 Tol) {
    UINT32 Diff = (Actual > Expected) ? (Actual - Expected) : (Expected - Actual);
    return Diff <= Tol;
}

GPU_RASTER_TEST(Test_Raster_BlendAlphaPartial, "test-raster.blend.alpha_partial", "Verifies partial alpha blending (50% red over blue)")
{
    CONST RASTER_VERTEX HalfAlphaRedQuad[4] = {
        { -0.6f, -0.6f, 0.0f, 0x80FF0000, 0.0f, 0.0f },
        {  0.6f, -0.6f, 0.0f, 0x80FF0000, 1.0f, 0.0f },
        {  0.6f,  0.6f, 0.0f, 0x80FF0000, 1.0f, 1.0f },
        { -0.6f,  0.6f, 0.0f, 0x80FF0000, 0.0f, 1.0f }
    };

    Fix->SetClearColor(Fix, 0xFF0000FF);
    Fix->SetBlend(Fix, TRUE, Gop3dBlendFactorSrcAlpha, Gop3dBlendFactorOneMinusSrcAlpha);
    Fix->SetBlendOp(Fix, Gop3dBlendOpAdd);
    Fix->DrawVertices(Fix, Gop3dTopologyQuads, HalfAlphaRedQuad, 4);

    UINT32 Center = Fix->ReadPixel(Fix, 320, 240);
    UINT32 R = (Center >> 16) & 0xFF;
    UINT32 G = (Center >> 8)  & 0xFF;
    UINT32 B =  Center        & 0xFF;

    GPU_ASSERT(ChannelNear(R, 128, 2), "Blended red channel must be ~128");
    GPU_ASSERT(G == 0,                 "Blended green channel must be 0");
    GPU_ASSERT(ChannelNear(B, 127, 2), "Blended blue channel must be ~127");

    UINT32 Corner = Fix->ReadPixel(Fix, 10, 10) & 0x00FFFFFF;
    GPU_ASSERT(Corner == 0x000000FF, "Corner outside quad must remain pure blue");

    return GPU_TEST_PASS();
}

GPU_RASTER_TEST(Test_Raster_BlendOps, "test-raster.blend.ops", "Verifies ADD, SUBTRACT, REVERSE_SUBTRACT, MIN, and MAX blend equations")
{
    // Destination clear color: R=100 (0x64), G=150 (0x96), B=200 (0xC8)
    CONST UINT32 DstColor = 0xFF6496C8;
    // Source quad color: R=50 (0x32), G=200 (0xC8), B=100 (0x64)
    CONST UINT32 SrcColor = 0xFF32C864;

    CONST RASTER_VERTEX SrcQuad[4] = {
        { -0.5f, -0.5f, 0.0f, SrcColor, 0.0f, 0.0f },
        {  0.5f, -0.5f, 0.0f, SrcColor, 1.0f, 0.0f },
        {  0.5f,  0.5f, 0.0f, SrcColor, 1.0f, 1.0f },
        { -0.5f,  0.5f, 0.0f, SrcColor, 0.0f, 1.0f }
    };

    CONST struct {
        GOP_3D_BLEND_OP Op;
        UINT32          ExpR;
        UINT32          ExpG;
        UINT32          ExpB;
        CONST CHAR8    *ErrMsg;
    } Cases[5] = {
        { Gop3dBlendOpAdd,             150, 255, 255, "BlendOp ADD failed (expected clamping at 255)" },
        { Gop3dBlendOpSubtract,          0,  50,   0, "BlendOp SUBTRACT failed (expected clamping at 0)" },
        { Gop3dBlendOpReverseSubtract,  50,   0, 100, "BlendOp REVERSE_SUBTRACT failed" },
        { Gop3dBlendOpMin,              50, 150, 100, "BlendOp MIN failed" },
        { Gop3dBlendOpMax,             100, 200, 200, "BlendOp MAX failed" }
    };

    Fix->SetClearColor(Fix, DstColor);
    Fix->SetBlend(Fix, TRUE, Gop3dBlendFactorOne, Gop3dBlendFactorOne);

    for (UINTN i = 0; i < 5; i++) {
        Fix->SetBlendOp(Fix, Cases[i].Op);
        Fix->DrawVertices(Fix, Gop3dTopologyQuads, SrcQuad, 4);

        UINT32 Pixel = Fix->ReadPixel(Fix, 320, 240);
        UINT32 R = (Pixel >> 16) & 0xFF;
        UINT32 G = (Pixel >> 8)  & 0xFF;
        UINT32 B =  Pixel        & 0xFF;

        GPU_ASSERT(ChannelNear(R, Cases[i].ExpR, 2) &&
                   ChannelNear(G, Cases[i].ExpG, 2) &&
                   ChannelNear(B, Cases[i].ExpB, 2),
                   Cases[i].ErrMsg);
    }

    return GPU_TEST_PASS();
}
