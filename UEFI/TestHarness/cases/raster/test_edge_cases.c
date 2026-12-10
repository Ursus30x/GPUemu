#include "harness.h"

GPU_RASTER_TEST(Test_Raster_EdgeViewportClamp, "test-raster.edge.viewport_clamp", "Clamps oversized triangle extending past all viewport edges and band seams")
{
    CONST RASTER_VERTEX OversizedTri[3] = {
        { -4.0f, -4.0f, 0.0f, 0xFF00FF00, 0.0f, 0.0f },
        {  4.0f, -4.0f, 0.0f, 0xFF00FF00, 1.0f, 0.0f },
        {  0.0f,  4.0f, 0.0f, 0xFF00FF00, 0.5f, 1.0f }
    };

    Fix->SetClearColor(Fix, 0xFFFF0000);
    Fix->DrawVertices(Fix, Gop3dTopologyTriangles, OversizedTri, 3);

    // Check all 4 viewport corners, center, and worker band seam rows
    CONST UINT32 SampleCoords[][2] = {
        {   0,   0 },
        { 639,   0 },
        {   0, 479 },
        { 639, 479 },
        { 320, 119 },
        { 320, 120 },
        { 320, 239 },
        { 320, 240 },
        { 320, 359 },
        { 320, 360 }
    };

    for (UINTN i = 0; i < sizeof(SampleCoords) / sizeof(SampleCoords[0]); i++) {
        UINT32 Pixel = Fix->ReadPixel(Fix, SampleCoords[i][0], SampleCoords[i][1]) & 0x00FFFFFF;
        GPU_ASSERT(Pixel == 0x0000FF00, "Oversized triangle must cover all viewport corners and band seams");
    }

    return GPU_TEST_PASS();
}

GPU_RASTER_TEST(Test_Raster_EdgePartialOffscreen, "test-raster.edge.partial_offscreen", "Rasterizes triangle partially extending past right and bottom viewport bounds")
{
    CONST RASTER_VERTEX PartialTri[3] = {
        { 0.5f,  0.5f, 0.0f, 0xFF0000FF, 0.0f, 1.0f }, // Screen (480, 120)
        { 1.5f, -0.5f, 0.0f, 0xFF0000FF, 1.0f, 0.5f }, // Screen (800, 360) - off right
        { 0.5f, -1.5f, 0.0f, 0xFF0000FF, 0.0f, 0.0f }  // Screen (480, 600) - off bottom
    };

    Fix->DrawVertices(Fix, Gop3dTopologyTriangles, PartialTri, 3);

    UINT32 InsideMid   = Fix->ReadPixel(Fix, 560, 360) & 0x00FFFFFF;
    UINT32 InsideEdge  = Fix->ReadPixel(Fix, 639, 360) & 0x00FFFFFF;
    UINT32 OutsideLeft = Fix->ReadPixel(Fix, 400, 360) & 0x00FFFFFF;
    UINT32 OutsideTop  = Fix->ReadPixel(Fix, 100, 100) & 0x00FFFFFF;

    GPU_ASSERT(InsideMid   == 0x000000FF, "On-screen interior of partially offscreen triangle must be blue");
    GPU_ASSERT(InsideEdge  == 0x000000FF, "Viewport right boundary covered by triangle must be blue");
    GPU_ASSERT(OutsideLeft == 0x00000000, "Pixel left of partially offscreen triangle must remain clear");
    GPU_ASSERT(OutsideTop  == 0x00000000, "Pixel outside partially offscreen triangle must remain clear");

    return GPU_TEST_PASS();
}

GPU_RASTER_TEST(Test_Raster_EdgeFullyOffscreen, "test-raster.edge.fully_offscreen", "Rejects triangle completely outside viewport without modifying framebuffer")
{
    CONST RASTER_VERTEX OffscreenTri[3] = {
        { 2.0f, 2.0f, 0.0f, 0xFFFF0000, 0.0f, 0.0f },
        { 3.0f, 2.0f, 0.0f, 0xFFFF0000, 1.0f, 0.0f },
        { 2.5f, 3.0f, 0.0f, 0xFFFF0000, 0.5f, 1.0f }
    };

    Fix->SetClearColor(Fix, 0xFF0000FF);
    Fix->DrawVertices(Fix, Gop3dTopologyTriangles, OffscreenTri, 3);

    UINT32 TopLeft     = Fix->ReadPixel(Fix,   0,   0) & 0x00FFFFFF;
    UINT32 TopRight    = Fix->ReadPixel(Fix, 639,   0) & 0x00FFFFFF;
    UINT32 Center      = Fix->ReadPixel(Fix, 320, 240) & 0x00FFFFFF;
    UINT32 BottomRight = Fix->ReadPixel(Fix, 639, 479) & 0x00FFFFFF;

    GPU_ASSERT(TopLeft     == 0x000000FF, "Fully offscreen triangle must not touch top-left pixel");
    GPU_ASSERT(TopRight    == 0x000000FF, "Fully offscreen triangle must not touch top-right pixel");
    GPU_ASSERT(Center      == 0x000000FF, "Fully offscreen triangle must not touch center pixel");
    GPU_ASSERT(BottomRight == 0x000000FF, "Fully offscreen triangle must not touch bottom-right pixel");

    return GPU_TEST_PASS();
}

GPU_RASTER_TEST(Test_Raster_EdgeWindingOrders, "test-raster.edge.winding_orders", "Rasterizes both CCW and CW triangles cleanly")
{
    CONST RASTER_VERTEX WindingVerts[6] = {
        // Left triangle: CCW (Red), screen x in [64, 256], y in [120, 360]
        { -0.8f, -0.5f, 0.0f, 0xFFFF0000, 0.0f, 0.0f },
        { -0.2f, -0.5f, 0.0f, 0xFFFF0000, 1.0f, 0.0f },
        { -0.5f,  0.5f, 0.0f, 0xFFFF0000, 0.5f, 1.0f },
        // Right triangle: CW (Green), screen x in [384, 576], y in [120, 360]
        {  0.2f, -0.5f, 0.0f, 0xFF00FF00, 0.0f, 0.0f },
        {  0.5f,  0.5f, 0.0f, 0xFF00FF00, 0.5f, 1.0f },
        {  0.8f, -0.5f, 0.0f, 0xFF00FF00, 1.0f, 0.0f }
    };

    Fix->DrawVertices(Fix, Gop3dTopologyTriangles, WindingVerts, 6);

    UINT32 LeftCcw  = Fix->ReadPixel(Fix, 160, 280) & 0x00FFFFFF;
    UINT32 RightCw  = Fix->ReadPixel(Fix, 480, 280) & 0x00FFFFFF;
    UINT32 MidGap   = Fix->ReadPixel(Fix, 320, 240) & 0x00FFFFFF;

    GPU_ASSERT(LeftCcw == 0x00FF0000, "CCW triangle must rasterize red");
    GPU_ASSERT(RightCw == 0x0000FF00, "CW triangle must rasterize green");
    GPU_ASSERT(MidGap  == 0x00000000, "Gap between CCW and CW triangles must remain clear");

    return GPU_TEST_PASS();
}

GPU_RASTER_TEST(Test_Raster_FillRulesSharedEdge, "test-raster.fill_rules.shared_edge", "Verifies gap-free coverage along shared diagonal edge between adjacent triangles")
{
    // Two triangles forming [-0.5, 0.5] x [-0.5, 0.5] sharing diagonal (-0.5,-0.5) -> (0.5,0.5)
    CONST RASTER_VERTEX SharedEdgeVerts[6] = {
        { -0.5f, -0.5f, 0.0f, 0xFF00FF00, 0.0f, 0.0f }, // BL
        {  0.5f, -0.5f, 0.0f, 0xFF00FF00, 1.0f, 0.0f }, // BR
        {  0.5f,  0.5f, 0.0f, 0xFF00FF00, 1.0f, 1.0f }, // TR

        { -0.5f, -0.5f, 0.0f, 0xFF00FF00, 0.0f, 0.0f }, // BL
        {  0.5f,  0.5f, 0.0f, 0xFF00FF00, 1.0f, 1.0f }, // TR
        { -0.5f,  0.5f, 0.0f, 0xFF00FF00, 0.0f, 1.0f }  // TL
    };

    Fix->SetClearColor(Fix, 0xFFFF0000);
    Fix->DrawVertices(Fix, Gop3dTopologyTriangles, SharedEdgeVerts, 6);

    // Sample 31 points directly along the shared diagonal from (160, 360) to (480, 120)
    for (UINT32 Step = 1; Step < 32; Step++) {
        UINT32 Px = 160 + Step * 10;
        UINT32 Py = 360 - (Step * 240) / 32;
        UINT32 Pixel = Fix->ReadPixel(Fix, Px, Py) & 0x00FFFFFF;
        GPU_ASSERT(Pixel == 0x0000FF00, "Shared diagonal edge must have no uncovered gap pixels");
    }

    UINT32 OutPixel = Fix->ReadPixel(Fix, 20, 20) & 0x00FFFFFF;
    GPU_ASSERT(OutPixel == 0x00FF0000, "Pixel outside shared-edge quad must remain clear color");

    return GPU_TEST_PASS();
}
