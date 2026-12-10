#include "harness.h"

#define PIXEL_CENTER_TO_NDC_X(Px) ((((float)(Px) + 0.5f) / 640.0f) * 2.0f - 1.0f)
#define PIXEL_CENTER_TO_NDC_Y(Py) (1.0f - (((float)(Py) + 0.5f) / 480.0f) * 2.0f)

GPU_RASTER_TEST(Test_Raster_TriangleStrip, "test-raster.primitive.triangle_strip", "Rasterizes connected quad using triangle strip topology")
{
    CONST RASTER_VERTEX StripVerts[4] = {
        { -0.6f, -0.6f, 0.0f, 0xFFFF0000, 0.0f, 0.0f }, // 0: Bottom-Left
        {  0.6f, -0.6f, 0.0f, 0xFFFF0000, 1.0f, 0.0f }, // 1: Bottom-Right
        { -0.6f,  0.6f, 0.0f, 0xFFFF0000, 0.0f, 1.0f }, // 2: Top-Left
        {  0.6f,  0.6f, 0.0f, 0xFFFF0000, 1.0f, 1.0f }  // 3: Top-Right
    };

    Fix->DrawVertices(Fix, Gop3dTopologyTriangleStrip, StripVerts, 4);

    // Triangle 0 (0, 1, 2) covers bottom-left; Triangle 1 (2, 1, 3) covers top-right
    UINT32 Tri0Pixel = Fix->ReadPixel(Fix, 220, 300) & 0x00FFFFFF;
    UINT32 Tri1Pixel = Fix->ReadPixel(Fix, 420, 180) & 0x00FFFFFF;
    UINT32 OutPixel  = Fix->ReadPixel(Fix,  20,  20) & 0x00FFFFFF;

    GPU_ASSERT(Tri0Pixel == 0x00FF0000, "Triangle strip first triangle must be rasterized red");
    GPU_ASSERT(Tri1Pixel == 0x00FF0000, "Triangle strip second triangle must be rasterized red");
    GPU_ASSERT(OutPixel  == 0x00000000, "Pixel outside triangle strip must remain clear color");

    return GPU_TEST_PASS();
}

GPU_RASTER_TEST(Test_Raster_TriangleFan, "test-raster.primitive.triangle_fan", "Rasterizes closed quad sectors using triangle fan topology")
{
    CONST RASTER_VERTEX FanVerts[6] = {
        {  0.0f,  0.0f, 0.0f, 0xFF0000FF, 0.5f, 0.5f }, // Hub center
        { -0.6f, -0.6f, 0.0f, 0xFF0000FF, 0.0f, 0.0f }, // Bottom-Left
        {  0.6f, -0.6f, 0.0f, 0xFF0000FF, 1.0f, 0.0f }, // Bottom-Right
        {  0.6f,  0.6f, 0.0f, 0xFF0000FF, 1.0f, 1.0f }, // Top-Right
        { -0.6f,  0.6f, 0.0f, 0xFF0000FF, 0.0f, 1.0f }, // Top-Left
        { -0.6f, -0.6f, 0.0f, 0xFF0000FF, 0.0f, 0.0f }  // Close fan
    };

    Fix->DrawVertices(Fix, Gop3dTopologyTriangleFan, FanVerts, 6);

    UINT32 BottomSector = Fix->ReadPixel(Fix, 320, 320) & 0x00FFFFFF;
    UINT32 RightSector  = Fix->ReadPixel(Fix, 440, 240) & 0x00FFFFFF;
    UINT32 TopSector    = Fix->ReadPixel(Fix, 320, 160) & 0x00FFFFFF;
    UINT32 LeftSector   = Fix->ReadPixel(Fix, 200, 240) & 0x00FFFFFF;
    UINT32 OutPixel     = Fix->ReadPixel(Fix,  20,  20) & 0x00FFFFFF;

    GPU_ASSERT(BottomSector == 0x000000FF, "Triangle fan bottom sector must be blue");
    GPU_ASSERT(RightSector  == 0x000000FF, "Triangle fan right sector must be blue");
    GPU_ASSERT(TopSector    == 0x000000FF, "Triangle fan top sector must be blue");
    GPU_ASSERT(LeftSector   == 0x000000FF, "Triangle fan left sector must be blue");
    GPU_ASSERT(OutPixel     == 0x00000000, "Pixel outside triangle fan must remain clear color");

    return GPU_TEST_PASS();
}

GPU_RASTER_TEST(Test_Raster_Quads, "test-raster.primitive.quads", "Rasterizes quad topology split into two triangles")
{
    CONST RASTER_VERTEX QuadVerts[4] = {
        { -0.5f, -0.5f, 0.0f, 0xFF00FF00, 0.0f, 0.0f }, // Bottom-Left
        {  0.5f, -0.5f, 0.0f, 0xFF00FF00, 1.0f, 0.0f }, // Bottom-Right
        {  0.5f,  0.5f, 0.0f, 0xFF00FF00, 1.0f, 1.0f }, // Top-Right
        { -0.5f,  0.5f, 0.0f, 0xFF00FF00, 0.0f, 1.0f }  // Top-Left
    };

    Fix->DrawVertices(Fix, Gop3dTopologyQuads, QuadVerts, 4);

    UINT32 Half0Pixel = Fix->ReadPixel(Fix, 400, 300) & 0x00FFFFFF;
    UINT32 Half1Pixel = Fix->ReadPixel(Fix, 240, 180) & 0x00FFFFFF;
    UINT32 OutPixel   = Fix->ReadPixel(Fix,  20,  20) & 0x00FFFFFF;

    GPU_ASSERT(Half0Pixel == 0x0000FF00, "Quad first triangle half must be green");
    GPU_ASSERT(Half1Pixel == 0x0000FF00, "Quad second triangle half must be green");
    GPU_ASSERT(OutPixel   == 0x00000000, "Pixel outside quad must remain clear color");

    return GPU_TEST_PASS();
}

GPU_RASTER_TEST(Test_Raster_Lines, "test-raster.primitive.lines", "Rasterizes independent line segments")
{
    float NdcYTop = PIXEL_CENTER_TO_NDC_Y(120);
    float NdcYBot = PIXEL_CENTER_TO_NDC_Y(360);

    CONST RASTER_VERTEX LineVerts[4] = {
        { -0.5f, NdcYTop, 0.0f, 0xFFFF0000, 0.0f, 0.0f }, // Line 0: Red
        {  0.5f, NdcYTop, 0.0f, 0xFFFF0000, 1.0f, 0.0f },
        { -0.5f, NdcYBot, 0.0f, 0xFF0000FF, 0.0f, 0.0f }, // Line 1: Blue
        {  0.5f, NdcYBot, 0.0f, 0xFF0000FF, 1.0f, 0.0f }
    };

    Fix->DrawVertices(Fix, Gop3dTopologyLines, LineVerts, 4);

    UINT32 TopLine   = Fix->ReadPixel(Fix, 320, 120) & 0x00FFFFFF;
    UINT32 BotLine   = Fix->ReadPixel(Fix, 320, 360) & 0x00FFFFFF;
    UINT32 MidGap    = Fix->ReadPixel(Fix, 320, 240) & 0x00FFFFFF;
    UINT32 LeftOfTop = Fix->ReadPixel(Fix,  80, 120) & 0x00FFFFFF;

    GPU_ASSERT(TopLine   == 0x00FF0000, "Line 0 must rasterize red segment at (320, 120)");
    GPU_ASSERT(BotLine   == 0x000000FF, "Line 1 must rasterize blue segment at (320, 360)");
    GPU_ASSERT(MidGap    == 0x00000000, "Region between lines must remain clear color");
    GPU_ASSERT(LeftOfTop == 0x00000000, "Pixel past line endpoint must remain clear color");

    return GPU_TEST_PASS();
}

GPU_RASTER_TEST(Test_Raster_LineStrip, "test-raster.primitive.line_strip", "Rasterizes connected L-shaped line strip without closing edge")
{
    float NdcXLeft  = PIXEL_CENTER_TO_NDC_X(160);
    float NdcXRight = PIXEL_CENTER_TO_NDC_X(480);
    float NdcYTop   = PIXEL_CENTER_TO_NDC_Y(120);
    float NdcYBot   = PIXEL_CENTER_TO_NDC_Y(360);

    CONST RASTER_VERTEX StripVerts[3] = {
        { NdcXLeft,  NdcYTop, 0.0f, 0xFF00FF00, 0.0f, 0.0f },
        { NdcXRight, NdcYTop, 0.0f, 0xFF00FF00, 0.5f, 0.0f },
        { NdcXRight, NdcYBot, 0.0f, 0xFF00FF00, 1.0f, 1.0f }
    };

    Fix->DrawVertices(Fix, Gop3dTopologyLineStrip, StripVerts, 3);

    UINT32 HorizSeg = Fix->ReadPixel(Fix, 320, 120) & 0x00FFFFFF;
    UINT32 VertSeg  = Fix->ReadPixel(Fix, 480, 240) & 0x00FFFFFF;
    UINT32 OpenSide = Fix->ReadPixel(Fix, 160, 240) & 0x00FFFFFF;
    UINT32 DiagMid  = Fix->ReadPixel(Fix, 320, 240) & 0x00FFFFFF;

    GPU_ASSERT(HorizSeg == 0x0000FF00, "Line strip horizontal segment must be green");
    GPU_ASSERT(VertSeg  == 0x0000FF00, "Line strip vertical segment must be green");
    GPU_ASSERT(OpenSide == 0x00000000, "Unconnected side must remain clear color");
    GPU_ASSERT(DiagMid  == 0x00000000, "Open diagonal must not be closed by line strip");

    return GPU_TEST_PASS();
}

GPU_RASTER_TEST(Test_Raster_Points, "test-raster.primitive.points", "Rasterizes individual points at exact pixel centers")
{
    float NdcXLeft  = PIXEL_CENTER_TO_NDC_X(160);
    float NdcXRight = PIXEL_CENTER_TO_NDC_X(480);
    float NdcYMid   = PIXEL_CENTER_TO_NDC_Y(240);

    CONST RASTER_VERTEX PointVerts[2] = {
        { NdcXLeft,  NdcYMid, 0.0f, 0xFFFF0000, 0.0f, 0.0f }, // Point 0: Red at (160, 240)
        { NdcXRight, NdcYMid, 0.0f, 0xFF0000FF, 0.0f, 0.0f }  // Point 1: Blue at (480, 240)
    };

    Fix->DrawVertices(Fix, Gop3dTopologyPoints, PointVerts, 2);

    UINT32 PtLeft   = Fix->ReadPixel(Fix, 160, 240) & 0x00FFFFFF;
    UINT32 PtRight  = Fix->ReadPixel(Fix, 480, 240) & 0x00FFFFFF;
    UINT32 Neighbor = Fix->ReadPixel(Fix, 162, 240) & 0x00FFFFFF;
    UINT32 Midpoint = Fix->ReadPixel(Fix, 320, 240) & 0x00FFFFFF;

    GPU_ASSERT(PtLeft   == 0x00FF0000, "Point 0 must rasterize red pixel at (160, 240)");
    GPU_ASSERT(PtRight  == 0x000000FF, "Point 1 must rasterize blue pixel at (480, 240)");
    GPU_ASSERT(Neighbor == 0x00000000, "Pixel outside 1px point radius must remain clear color");
    GPU_ASSERT(Midpoint == 0x00000000, "Midpoint between points must remain clear color");

    return GPU_TEST_PASS();
}

GPU_RASTER_TEST(Test_Raster_DegenerateTriangles, "test-raster.primitive.degenerate_triangles", "Rejects zero-area collinear and collapsed triangles without drawing")
{
    CONST RASTER_VERTEX DegenVerts[6] = {
        // Collinear horizontal triangle (zero area)
        { -0.5f, 0.0f, 0.0f, 0xFFFF0000, 0.0f, 0.0f },
        {  0.0f, 0.0f, 0.0f, 0xFFFF0000, 0.5f, 0.0f },
        {  0.5f, 0.0f, 0.0f, 0xFFFF0000, 1.0f, 0.0f },
        // Collapsed single-point triangle (zero area)
        {  0.2f, 0.2f, 0.0f, 0xFFFF0000, 0.0f, 0.0f },
        {  0.2f, 0.2f, 0.0f, 0xFFFF0000, 0.0f, 0.0f },
        {  0.2f, 0.2f, 0.0f, 0xFFFF0000, 0.0f, 0.0f }
    };

    Fix->SetClearColor(Fix, 0xFF0000FF);
    Fix->DrawVertices(Fix, Gop3dTopologyTriangles, DegenVerts, 6);

    UINT32 CollinearMid  = Fix->ReadPixel(Fix, 320, 240) & 0x00FFFFFF;
    UINT32 CollinearLeft = Fix->ReadPixel(Fix, 200, 240) & 0x00FFFFFF;
    UINT32 CollapsedPt   = Fix->ReadPixel(Fix, 384, 192) & 0x00FFFFFF;

    GPU_ASSERT(CollinearMid  == 0x000000FF, "Zero-area collinear triangle must not overwrite framebuffer");
    GPU_ASSERT(CollinearLeft == 0x000000FF, "Zero-area collinear edge must not overwrite framebuffer");
    GPU_ASSERT(CollapsedPt   == 0x000000FF, "Zero-area collapsed triangle must not overwrite framebuffer");

    return GPU_TEST_PASS();
}
