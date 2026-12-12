#include "harness.h"

GPU_RASTER_TEST(Test_Raster_DepthTestLess, "test-raster.depth.test_less", "Verifies nearer geometry wins depth test regardless of draw order")
{
    // Smaller near red quad at z = 0.2 covering [-0.4, 0.4] x [-0.4, 0.4]
    CONST RASTER_VERTEX NearRedQuad[4] = {
        { -0.4f, -0.4f, 0.2f, 0xFFFF0000, 0.0f, 0.0f },
        {  0.4f, -0.4f, 0.2f, 0xFFFF0000, 1.0f, 0.0f },
        {  0.4f,  0.4f, 0.2f, 0xFFFF0000, 1.0f, 1.0f },
        { -0.4f,  0.4f, 0.2f, 0xFFFF0000, 0.0f, 1.0f }
    };

    // Larger far green quad at z = 0.8 covering [-0.8, 0.8] x [-0.8, 0.8]
    CONST RASTER_VERTEX FarGreenQuad[4] = {
        { -0.8f, -0.8f, 0.8f, 0xFF00FF00, 0.0f, 0.0f },
        {  0.8f, -0.8f, 0.8f, 0xFF00FF00, 1.0f, 0.0f },
        {  0.8f,  0.8f, 0.8f, 0xFF00FF00, 1.0f, 1.0f },
        { -0.8f,  0.8f, 0.8f, 0xFF00FF00, 0.0f, 1.0f }
    };

    Fix->SetDepthWrite(Fix, TRUE);

    // Pass A: Draw near first, then far — near must remain visible in overlap
    Fix->DrawVertices(Fix, Gop3dTopologyQuads, NearRedQuad, 4);
    Fix->DrawVerticesNoClear(Fix, Gop3dTopologyQuads, FarGreenQuad, 4);

    UINT32 OverlapA = Fix->ReadPixel(Fix, 320, 240) & 0x00FFFFFF;
    UINT32 OuterA   = Fix->ReadPixel(Fix, 100, 240) & 0x00FFFFFF;
    GPU_ASSERT(OverlapA == 0x00FF0000, "Near quad drawn first must occlude far quad drawn second");
    GPU_ASSERT(OuterA   == 0x0000FF00, "Non-overlapping region of far quad must remain green");

    // Pass B: Draw far first, then near — near must overwrite far in overlap
    Fix->DrawVertices(Fix, Gop3dTopologyQuads, FarGreenQuad, 4);
    Fix->DrawVerticesNoClear(Fix, Gop3dTopologyQuads, NearRedQuad, 4);

    UINT32 OverlapB = Fix->ReadPixel(Fix, 320, 240) & 0x00FFFFFF;
    UINT32 OuterB   = Fix->ReadPixel(Fix, 100, 240) & 0x00FFFFFF;
    GPU_ASSERT(OverlapB == 0x00FF0000, "Near quad drawn second must overwrite far quad");
    GPU_ASSERT(OuterB   == 0x0000FF00, "Non-overlapping region of far quad must stay green");

    return GPU_TEST_PASS();
}

GPU_RASTER_TEST(Test_Raster_DepthWriteDisable, "test-raster.depth.write_disable", "Verifies disabling depth writes allows subsequent farther draw to pass")
{
    CONST RASTER_VERTEX NearRedQuad[4] = {
        { -0.6f, -0.6f, 0.2f, 0xFFFF0000, 0.0f, 0.0f },
        {  0.6f, -0.6f, 0.2f, 0xFFFF0000, 1.0f, 0.0f },
        {  0.6f,  0.6f, 0.2f, 0xFFFF0000, 1.0f, 1.0f },
        { -0.6f,  0.6f, 0.2f, 0xFFFF0000, 0.0f, 1.0f }
    };

    CONST RASTER_VERTEX MidGreenQuad[4] = {
        { -0.4f, -0.4f, 0.5f, 0xFF00FF00, 0.0f, 0.0f },
        {  0.4f, -0.4f, 0.5f, 0xFF00FF00, 1.0f, 0.0f },
        {  0.4f,  0.4f, 0.5f, 0xFF00FF00, 1.0f, 1.0f },
        { -0.4f,  0.4f, 0.5f, 0xFF00FF00, 0.0f, 1.0f }
    };

    // Draw near quad with depth write disabled (color written, depth stays FLT_MAX)
    Fix->SetDepthWrite(Fix, FALSE);
    Fix->DrawVertices(Fix, Gop3dTopologyQuads, NearRedQuad, 4);

    // Draw farther quad with depth write enabled — should still pass depth test
    Fix->SetDepthWrite(Fix, TRUE);
    Fix->DrawVerticesNoClear(Fix, Gop3dTopologyQuads, MidGreenQuad, 4);

    UINT32 CenterPixel = Fix->ReadPixel(Fix, 320, 240) & 0x00FFFFFF;
    UINT32 OuterPixel  = Fix->ReadPixel(Fix, 160, 240) & 0x00FFFFFF;

    GPU_ASSERT(CenterPixel == 0x0000FF00, "Farther quad must overwrite center when prior draw had depth write disabled");
    GPU_ASSERT(OuterPixel  == 0x00FF0000, "Outer border of first draw must still have written color");

    return GPU_TEST_PASS();
}
