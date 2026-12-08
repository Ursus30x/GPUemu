#include <Uefi.h>
#include <stddef.h>
#include <Protocol/PciIo.h>
#include <Protocol/GraphicsOutput.h>
#include <Protocol/Gop3D.h>
#include <Library/UefiLib.h>
#include <Library/DebugLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/FrameBufferBltLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/UefiBootServicesTableLib.h> // gBS
#include <Library/DevicePathLib.h>
#include <Library/TimerLib.h>
#include <IndustryStandard/Acpi.h>
#include <IndustryStandard/Pci.h>


#include "math3d.h"
#include "fps_counter.h"

#define WAIT_FOR_KEYPRESS() Status = gBS->WaitForEvent(1, &gST->ConIn->WaitForKey, NULL); \
    if (!EFI_ERROR(Status)) { \
        Status = gST->ConIn->ReadKeyStroke(gST->ConIn, &Key); \
    }

// ============================================================================
// SIMT UBO Conversion Helper
// ============================================================================
// Converts a scalar Mat4 into SIMT-vectorized format (1024 bytes, 16 lanes)
typedef struct {
    // Each SimtFloat contains 16 lanes worth of data (16 floats = 64 bytes each)
    float data[16 * 16];  // 4 rows x 4 cols x 16 lanes = 256 floats = 1024 bytes
} SimtMat4UBO;

void Mat4_ToSimtUBO(Mat4 *scalar_mat4, SimtMat4UBO *simt_ubo) {
    // Layout: [Col 0: [Row 0 (16 lanes), Row 1 (16 lanes), ...], Col 1: [...], ...]
    int base_offset = 0;
    
    for (int col = 0; col < 4; col++) {
        for (int row = 0; row < 4; row++) {
            float value = scalar_mat4->m[row][col];
            
            // Write to all 16 lanes for this specific row in this specific column
            for (int lane = 0; lane < 16; lane++) {
                simt_ubo->data[base_offset + lane] = value;
            }
            // Advance by 16 floats (64 bytes) to the next row
            base_offset += 16;
        }
    }
}

STATIC EFI_GRAPHICS_OUTPUT_PROTOCOL *mGraphicsOutput = NULL;
STATIC GOP_3D_PROTOCOL              *mGOP3D          = NULL;


STATIC UINT64  mTimerFreq      = 0;
STATIC UINT64  mLastTick       = 0;
STATIC UINT64  mTotalTicks     = 0;
STATIC UINT64  mTimerMask      = 0;
STATIC BOOLEAN mTimerCountsUp  = TRUE;
STATIC BOOLEAN mTimerInit      = FALSE;

VOID GetTimeSeconds(OUT float *TimeOut) {
    if (!mTimerInit) {
        UINT64 StartVal = 0;
        UINT64 EndVal   = 0;

        mTimerFreq = GetPerformanceCounterProperties(&StartVal, &EndVal);

        // Safety Fallback
        if (mTimerFreq == 0) mTimerFreq = 1000000;

        // Determine Direction and Mask
        if (EndVal > StartVal) {
            mTimerCountsUp = TRUE;
            mTimerMask = EndVal;
        } else {
            mTimerCountsUp = FALSE;
            mTimerMask = StartVal;
        }

        mLastTick = GetPerformanceCounter();
        mTimerInit = TRUE;
    }

    UINT64 CurrentTick = GetPerformanceCounter();
    UINT64 Delta = 0;

    if (mTimerCountsUp) {
        // Handle UP counter wrap (Current < Last)
        // Using bitwise & with Mask handles the overflow math automatically
        // IF the counter is a power-of-two size (standard).
        Delta = (CurrentTick - mLastTick) & mTimerMask;
    } else {
        // Handle DOWN counter wrap
        Delta = (mLastTick - CurrentTick) & mTimerMask;
    }

    // Accumulate the small delta
    mTotalTicks += Delta;
    mLastTick    = CurrentTick;

    // Convert Total Ticks to Seconds
    *TimeOut = (float)mTotalTicks / (float)mTimerFreq;
}




VOID Test3DTrianglesSimt(){
    EFI_INPUT_KEY Key;

    // --- Data Definitions ---
    #include "mvp.h"

    #include "simple_fs.h"

    Vec3 vertices[] = {
        {-0.5, -0.5,  0.5, 0xFF0000}, { 0.5, -0.5,  0.5, 0xFF0000}, { 0.5,  0.5,  0.5, 0xFF0000}, {-0.5,  0.5,  0.5, 0x0000FF},
        {-0.5, -0.5, -0.5,0x0000FF}, { 0.5, -0.5, -0.5, 0x0000FF}, { 0.5,  0.5, -0.5,  0x00FFFF}, {-0.5,  0.5, -0.5,  0x00FFFF}
    };
    Triangle indices[] = {
        {0, 1, 2}, {0, 2, 3}, {1, 5, 6}, {1, 6, 2},
        {5, 4, 7}, {5, 7, 6}, {4, 0, 3}, {4, 3, 7},
        {3, 2, 6}, {3, 6, 7}, {4, 5, 1}, {4, 1, 0}
    };

    UINT32 IndexCount = (sizeof(indices) / sizeof(Triangle)) * 2;

    // --- Static Asset Transfer ---
    mGOP3D->GpuSetMode(mGOP3D, 1);

    VRAMADDR hVBO = GPU_NULL_ADDR, hIBO = GPU_NULL_ADDR, hVS = GPU_NULL_ADDR, hFS = GPU_NULL_ADDR;
    VRAMADDR hMVP1 = GPU_NULL_ADDR;
    VRAMADDR hMVP2 = GPU_NULL_ADDR;

    mGOP3D->GpuCmdBegin(mGOP3D);
    mGOP3D->GpuCmdTransferBuffer(mGOP3D, Gop3dBufferTypeVertex, vertices, sizeof(vertices), &hVBO);
    mGOP3D->GpuCmdTransferBuffer(mGOP3D, Gop3dBufferTypeIndex,  indices,    sizeof(indices),    &hIBO);
    mGOP3D->GpuCmdTransferBuffer(mGOP3D, Gop3dBufferTypeShaderCode, bin_vertex_shader, sizeof(bin_vertex_shader), &hVS);
    mGOP3D->GpuCmdTransferBuffer(mGOP3D, Gop3dBufferTypeShaderCode, bin_fragment_shader, sizeof(bin_fragment_shader), &hFS);
    mGOP3D->GpuCmdEnd(mGOP3D);
    mGOP3D->GpuSubmitCmd(mGOP3D);

    float angle = 0.0f;
    Print(L"Animating... Press Key to Exit.\n");

    // --- START BENCHMARK ---
    FpsCounterStart();

    // Reset timer base for this run
    mTimerInit = FALSE;

    while (gST->ConIn->ReadKeyStroke(gST->ConIn, &Key) == EFI_NOT_READY) {
        float time;

        GetTimeSeconds(&time);

        float rotation_period = 2.0;
        angle = (2.0 * PI * time) / rotation_period;

        Mat4 ry1, ry2, rx, trans1, trans2, proj;
        Mat4 model1, mvp1, model2, mvp2;

        // Model 1 transformations
        Mat4_RotateY(angle, &ry1);
        Mat4_Translate(-0.5, 0.0f, 5.0f, &trans1); // Shift Left

        // Model 2 transformations
        Mat4_RotateY(-angle * 1.5f, &ry2); // Rotate opposite and slightly faster
        Mat4_Translate(0.5f, 0.0f, 5.0f, &trans2); // Shift Right
        
        // Shared transformations
        Mat4_RotateX(0.2f, &rx);
        Mat4_Perspective(PI/3.0f, 640.0f/480.0f, 1.0f, 10.0f, &proj);

        // Build Model 1 Matrix
        Mat4_Mul(&ry1, &rx, &model1);
        Mat4_Mul(&trans1, &model1, &model1);
        Mat4_Mul(&proj, &model1, &mvp1);

        // Build Model 2 Matrix
        Mat4_Mul(&ry2, &rx, &model2);
        Mat4_Mul(&trans2, &model2, &model2);
        Mat4_Mul(&proj, &model2, &mvp2);

        // Convert scalar Mat4 to SIMT-vectorized format
        SimtMat4UBO simt_mvp1, simt_mvp2;
        Mat4_ToSimtUBO(&mvp1, &simt_mvp1);
        Mat4_ToSimtUBO(&mvp2, &simt_mvp2);

        // --- RENDER ---
        mGOP3D->GpuCmdBegin(mGOP3D);

        // Upload/Update Model 1 UBO
        if(hMVP1 == GPU_NULL_ADDR){
            mGOP3D->GpuCmdTransferBuffer(mGOP3D, Gop3dBufferTypeUniform, &simt_mvp1, sizeof(SimtMat4UBO), &hMVP1);
        }
        else{
            mGOP3D->GpuCmdUpdateBuffer(mGOP3D, Gop3dBufferTypeUniform, &simt_mvp1, sizeof(SimtMat4UBO), &hMVP1);
        }

        // Upload/Update Model 2 UBO
        if(hMVP2 == GPU_NULL_ADDR){
            mGOP3D->GpuCmdTransferBuffer(mGOP3D, Gop3dBufferTypeUniform, &simt_mvp2, sizeof(SimtMat4UBO), &hMVP2);
        }
        else{
            mGOP3D->GpuCmdUpdateBuffer(mGOP3D, Gop3dBufferTypeUniform, &simt_mvp2, sizeof(SimtMat4UBO), &hMVP2);
        }

        mGOP3D->GpuCmdClearFrame(mGOP3D, 0xFF000000);
        
        mGOP3D->GpuCmdBindVertShader(mGOP3D, hVS, sizeof(bin_vertex_shader));
        mGOP3D->GpuCmdBindFragShader(mGOP3D, hFS, sizeof(bin_fragment_shader));
        mGOP3D->GpuCmdBindVBO(mGOP3D, hVBO, 8);
        mGOP3D->GpuCmdBindIBO(mGOP3D, hIBO, 12);

        // Configure vertex attributes: Location 0 (Position), Location 2 (Color)
        mGOP3D->GpuCmdVertexAttribPointer(mGOP3D, 0, 3, Gop3dAttribFloat, FALSE, sizeof(Vec3), (UINT32)OFFSET_OF(Vec3, x));
        mGOP3D->GpuCmdEnableVertexAttribArray(mGOP3D, 0);
        mGOP3D->GpuCmdVertexAttribPointer(mGOP3D, 2, 4, Gop3dAttribUbyteNorm, TRUE, sizeof(Vec3), (UINT32)OFFSET_OF(Vec3, color));
        mGOP3D->GpuCmdEnableVertexAttribArray(mGOP3D, 2);
        mGOP3D->GpuCmdDisableVertexAttribArray(mGOP3D, 1);
        mGOP3D->GpuCmdDisableVertexAttribArray(mGOP3D, 3);

        // Draw Model 1
        mGOP3D->GpuCmdBindUBO(mGOP3D, hMVP1, sizeof(SimtMat4UBO));
        mGOP3D->GpuCmdDraw(mGOP3D, Gop3dTopologyTriangles, IndexCount);

        // Draw Model 2
        mGOP3D->GpuCmdBindUBO(mGOP3D, hMVP2, sizeof(SimtMat4UBO));
        mGOP3D->GpuCmdDraw(mGOP3D, Gop3dTopologyTriangles, IndexCount);

        mGOP3D->GpuCmdEnd(mGOP3D);
        mGOP3D->GpuPresent(mGOP3D);

        // --- TICK ---
        FpsCounterTick();
    }

    // --- STOP & SHOW STATS ---
    FpsCounterStop();
    mGOP3D->GpuCmdSync(mGOP3D);

    mGOP3D->GpuFreeBuffer(mGOP3D, &hVBO);
    mGOP3D->GpuFreeBuffer(mGOP3D, &hIBO);
    mGOP3D->GpuFreeBuffer(mGOP3D, &hFS);
    mGOP3D->GpuFreeBuffer(mGOP3D, &hVS);
    mGOP3D->GpuFreeBuffer(mGOP3D, &hMVP1);
    mGOP3D->GpuFreeBuffer(mGOP3D, &hMVP2);

    mGOP3D->GpuSetMode(mGOP3D, 0);

    FpsCounterShowStats();
}

VOID TestComputeShader() {

    #include "vec_add.h"
    VRAMADDR hCS = GPU_NULL_ADDR;
    VRAMADDR hSSBO_A = GPU_NULL_ADDR;
    VRAMADDR hSSBO_B = GPU_NULL_ADDR;
    VRAMADDR hSSBO_C = GPU_NULL_ADDR;

    float input_a[16];
    float input_b[16];
    float output_c[16];

    Print(L"=== GOP3D Compute Shader Test (Vector Add) ===\n");

    for (UINT32 i = 0; i < 16; i++) {
        input_a[i] = (float)(i + 1);
        input_b[i] = (float)((i + 1) * 10);
        output_c[i] = 0.0f;
    }

    // Print Inputs
    Print(L"[INPUT DATA]\n");
    for (UINT32 i = 0; i < 16; i++) {
        Print(L"  [%02d] A = %d, B = %d  ", i, (INT32)input_a[i], (INT32)input_b[i]);
    }

    mGOP3D->GpuSetMode(mGOP3D, 1);

    Print(L"\n[CMD] Recording Compute Command Batch (1, 1, 1)...\n");
    mGOP3D->GpuCmdBegin(mGOP3D);
    mGOP3D->GpuCmdTransferBuffer(mGOP3D, Gop3dBufferTypeShaderCode, (VOID*)bin_compute_shader, sizeof(bin_compute_shader), &hCS);
    mGOP3D->GpuCmdTransferBuffer(mGOP3D, Gop3dBufferTypeSSBO, input_a, sizeof(input_a), &hSSBO_A);
    mGOP3D->GpuCmdTransferBuffer(mGOP3D, Gop3dBufferTypeSSBO, input_b, sizeof(input_b), &hSSBO_B);
    mGOP3D->GpuCmdTransferBuffer(mGOP3D, Gop3dBufferTypeSSBO, output_c, sizeof(output_c), &hSSBO_C);

    mGOP3D->GpuCmdBindCompShader(mGOP3D, hCS, sizeof(bin_compute_shader));
    mGOP3D->GpuCmdBindSSBO(mGOP3D, 0, hSSBO_A, sizeof(input_a));
    mGOP3D->GpuCmdBindSSBO(mGOP3D, 1, hSSBO_B, sizeof(input_b));
    mGOP3D->GpuCmdBindSSBO(mGOP3D, 2, hSSBO_C, sizeof(output_c));
    mGOP3D->GpuCmdDispatchCompute(mGOP3D, 1, 1, 1);
    mGOP3D->GpuCmdEnd(mGOP3D);

    Print(L"[CMD] Submitting GPU commands (GpuSubmitCmd + GpuCmdSync)...\n");
    mGOP3D->GpuSubmitCmd(mGOP3D);
    mGOP3D->GpuCmdSync(mGOP3D);

    Print(L"[VRAM] Reading back compute shader results from SSBO C...\n");
    mGOP3D->GpuCmdReadBuffer(mGOP3D, hSSBO_C, output_c, sizeof(output_c));

    Print(L"[OUTPUT DATA]\n");
    UINT32 pass_count = 0;
    for (UINT32 i = 0; i < 16; i++) {
        Print(L"  [%02d] C = %d  ", i, (INT32)output_c[i]);
        if ((INT32)output_c[i] == (INT32)(input_a[i] + input_b[i])) {
            pass_count++;
        }
    }
    Print(L"\n");
    if (pass_count == 16) {
        Print(L"==> Compute Shader Test PASSED (%u/16 matches) <==\n", pass_count);
    } else {
        Print(L"==> Compute Shader Test FAILED (%u/16 matches) <==\n", pass_count);
    }

    Print(L"[VRAM] Freeing allocated GPU buffers...\n");
    mGOP3D->GpuFreeBuffer(mGOP3D, &hCS);
    mGOP3D->GpuFreeBuffer(mGOP3D, &hSSBO_A);
    mGOP3D->GpuFreeBuffer(mGOP3D, &hSSBO_B);
    mGOP3D->GpuFreeBuffer(mGOP3D, &hSSBO_C);

    mGOP3D->GpuSetMode(mGOP3D, 0);

    Print(L"GOP3D: Compute Shader Dispatch Complete.\n");
}

VOID TestBarrierComputeShader(VOID) {
    #include "barrier_reduction.h"
    VRAMADDR hCS = GPU_NULL_ADDR;
    VRAMADDR hSSBO_In = GPU_NULL_ADDR;
    VRAMADDR hSSBO_Out = GPU_NULL_ADDR;

    float input_data[16];
    float output_data[1];

    Print(L"\n=== GOP3D Compute Shader Test (Barrier Parallel Reduction) ===\n");

    for (UINT32 i = 0; i < 16; i++) {
        input_data[i] = (float)(i + 1);
    }
    output_data[0] = 0.0f;

    Print(L"[INPUT DATA] 16 elements: 1..16 (Expected Sum = 136)\n");

    mGOP3D->GpuSetMode(mGOP3D, 1);

    Print(L"[CMD] Recording Barrier Compute Command Batch (1, 1, 1)...\n");
    mGOP3D->GpuCmdBegin(mGOP3D);
    mGOP3D->GpuCmdTransferBuffer(mGOP3D, Gop3dBufferTypeShaderCode, (VOID*)bin_barrier_reduction_shader, sizeof(bin_barrier_reduction_shader), &hCS);
    mGOP3D->GpuCmdTransferBuffer(mGOP3D, Gop3dBufferTypeSSBO, input_data, sizeof(input_data), &hSSBO_In);
    mGOP3D->GpuCmdTransferBuffer(mGOP3D, Gop3dBufferTypeSSBO, output_data, sizeof(output_data), &hSSBO_Out);

    mGOP3D->GpuCmdBindCompShader(mGOP3D, hCS, sizeof(bin_barrier_reduction_shader));
    mGOP3D->GpuCmdBindSSBO(mGOP3D, 0, hSSBO_In, sizeof(input_data));
    mGOP3D->GpuCmdBindSSBO(mGOP3D, 1, hSSBO_Out, sizeof(output_data));
    mGOP3D->GpuCmdDispatchCompute(mGOP3D, 1, 1, 1);
    mGOP3D->GpuCmdEnd(mGOP3D);

    Print(L"[CMD] Submitting GPU commands (GpuSubmitCmd + GpuCmdSync)...\n");
    mGOP3D->GpuSubmitCmd(mGOP3D);
    mGOP3D->GpuCmdSync(mGOP3D);

    Print(L"[VRAM] Reading back reduction result from SSBO Out...\n");
    mGOP3D->GpuCmdReadBuffer(mGOP3D, hSSBO_Out, output_data, sizeof(output_data));

    Print(L"[OUTPUT DATA] Reduced Sum = %d\n", (INT32)output_data[0]);

    if ((INT32)output_data[0] == 136) {
        Print(L"==> Barrier Parallel Reduction Test PASSED (Sum = 136) <==\n");
    } else {
        Print(L"==> Barrier Parallel Reduction Test FAILED (Sum = %d, Expected 136) <==\n", (INT32)output_data[0]);
    }

    Print(L"[VRAM] Freeing allocated GPU buffers...\n");
    mGOP3D->GpuFreeBuffer(mGOP3D, &hCS);
    mGOP3D->GpuFreeBuffer(mGOP3D, &hSSBO_In);
    mGOP3D->GpuFreeBuffer(mGOP3D, &hSSBO_Out);

    mGOP3D->GpuSetMode(mGOP3D, 0);

    Print(L"GOP3D: Barrier Compute Shader Test Complete.\n");
}

VOID TestShaderArt() {
    EFI_INPUT_KEY Key;

    Vec3 vertices[] = {
        {-1.0f, -1.0f, 0.0f, 0xFFFF00},
        { 1.0f, -1.0f, 0.0f, 0xFFFF00},
        {-1.0f,  1.0f, 0.0f, 0xFFFF00},
        { 1.0f,  1.0f, 0.0f, 0xFFFF00}
    };

    Triangle indices[] = {
        {0, 1, 2},
        {1, 3, 2}
    };

    UINT32 IndexCount = 6;

    // --- Data Definitions ---
    #include "simple_vs.h"        
    #include "art.h"

    mGOP3D->GpuSetMode(mGOP3D, 1);

    VRAMADDR hVBO = GPU_NULL_ADDR, hIBO = GPU_NULL_ADDR, hVS = GPU_NULL_ADDR, hFS = GPU_NULL_ADDR, hMVP1 = GPU_NULL_ADDR;

    mGOP3D->GpuCmdBegin(mGOP3D);
    mGOP3D->GpuCmdTransferBuffer(mGOP3D, Gop3dBufferTypeVertex, vertices, sizeof(vertices), &hVBO);
    mGOP3D->GpuCmdTransferBuffer(mGOP3D, Gop3dBufferTypeIndex,  indices,    sizeof(indices),    &hIBO);
    mGOP3D->GpuCmdTransferBuffer(mGOP3D, Gop3dBufferTypeShaderCode, bin_vertex_shader, sizeof(bin_vertex_shader), &hVS);
    mGOP3D->GpuCmdTransferBuffer(mGOP3D, Gop3dBufferTypeShaderCode, bin_fragment_shader, sizeof(bin_fragment_shader), &hFS);
    mGOP3D->GpuCmdEnd(mGOP3D);
    mGOP3D->GpuSubmitCmd(mGOP3D);

    Print(L"Rendering Full Screen Quad... Press Key to Exit.\n");
    FpsCounterStart();
    mTimerInit = FALSE;


    struct  UniformBuffer {
        float iTime[16];
    } uniform;

    float time = 0.0f;
    while (gST->ConIn->ReadKeyStroke(gST->ConIn, &Key) == EFI_NOT_READY) {
        GetTimeSeconds(&time);
        for(UINT32 i = 0; i<16; i++)
        {
            uniform.iTime[i] = time;
        }

        mGOP3D->GpuCmdBegin(mGOP3D);

        if(hMVP1 == GPU_NULL_ADDR){
            mGOP3D->GpuCmdTransferBuffer(mGOP3D, Gop3dBufferTypeUniform, &uniform, sizeof(struct UniformBuffer), &hMVP1);
        } else {
            mGOP3D->GpuCmdUpdateBuffer(mGOP3D, Gop3dBufferTypeUniform, &uniform, sizeof(struct UniformBuffer), &hMVP1);
        }

        mGOP3D->GpuCmdClearFrame(mGOP3D, 0xFF000000);

        mGOP3D->GpuCmdBindVertShader(mGOP3D, hVS, sizeof(bin_vertex_shader));
        mGOP3D->GpuCmdBindFragShader(mGOP3D, hFS, sizeof(bin_fragment_shader));
        mGOP3D->GpuCmdBindVBO(mGOP3D, hVBO, 4);
        mGOP3D->GpuCmdBindIBO(mGOP3D, hIBO, 2);

        // Configure vertex attributes: Location 0 (Position)
        mGOP3D->GpuCmdVertexAttribPointer(mGOP3D, 0, 3, Gop3dAttribFloat, FALSE, sizeof(Vec3), (UINT32)OFFSET_OF(Vec3, x));
        mGOP3D->GpuCmdEnableVertexAttribArray(mGOP3D, 0);
        mGOP3D->GpuCmdDisableVertexAttribArray(mGOP3D, 1);
        mGOP3D->GpuCmdDisableVertexAttribArray(mGOP3D, 2);
        mGOP3D->GpuCmdDisableVertexAttribArray(mGOP3D, 3);

        mGOP3D->GpuCmdBindUBO(mGOP3D, hMVP1, sizeof(struct UniformBuffer));
        mGOP3D->GpuCmdDraw(mGOP3D, Gop3dTopologyTriangles, IndexCount);

        mGOP3D->GpuCmdEnd(mGOP3D);
        mGOP3D->GpuPresent(mGOP3D);

        FpsCounterTick();
    }

    // --- Cleanup ---
    FpsCounterStop();
    mGOP3D->GpuCmdSync(mGOP3D);
    mGOP3D->GpuFreeBuffer(mGOP3D, &hVBO);
    mGOP3D->GpuFreeBuffer(mGOP3D, &hIBO);
    mGOP3D->GpuFreeBuffer(mGOP3D, &hFS);
    mGOP3D->GpuFreeBuffer(mGOP3D, &hVS);
    mGOP3D->GpuFreeBuffer(mGOP3D, &hMVP1);
    mGOP3D->GpuSetMode(mGOP3D, 0);
    FpsCounterShowStats();
}
VOID Test3DObszar()
{
    EFI_INPUT_KEY Key;
    #include "sampler_vs.h"

    #include "sampler_fs.h"

    #include "image.h"

  
    Vec3 vertices[] = {
        // --- Front Face (z=+0.7) ---
        {-0.7f, -0.7f,  0.7f, 0x0D00D0, 0.0f, 0.0f},
        { 0.7f, -0.7f,  0.7f, 0xFD0000, 1.0f, 0.0f},
        { 0.7f,  0.7f,  0.7f, 0xFFDF00, 1.0f, 1.0f},
        {-0.7f,  0.7f,  0.7f, 0x00FF00, 0.0f, 1.0f},

        // --- Back Face (z=-0.7) ---
        { 0.7f, -0.7f, -0.7f, 0x00D000, 0.0f, 0.0f},
        {-0.7f, -0.7f, -0.7f, 0xFFD000, 1.0f, 0.0f},
        {-0.7f,  0.7f, -0.7f, 0xDFFF00, 1.0f, 1.0f},
        { 0.7f,  0.7f, -0.7f, 0xD0FF00, 0.0f, 1.0f},

        // --- Left Face (x=-0.7) ---
        {-0.7f, -0.7f, -0.7f, 0x000000, 0.0f, 0.0f},
        {-0.7f, -0.7f,  0.7f, 0xFD0000, 1.0f, 0.0f},
        {-0.7f,  0.7f,  0.7f, 0xFFFD00, 1.0f, 1.0f},
        {-0.7f,  0.7f, -0.7f, 0x00FF00, 0.0f, 1.0f},

        // --- Right Face (x=+0.7) ---
        { 0.7f, -0.7f,  0.7f, 0x000000, 0.0f, 0.0f},
        { 0.7f, -0.7f, -0.7f, 0xFF0D00, 1.0f, 0.0f},
        { 0.7f,  0.7f, -0.7f, 0xFFFF00, 1.0f, 1.0f},
        { 0.7f,  0.7f,  0.7f, 0x00FF00, 0.0f, 1.0f},

        // --- Top Face (y=+0.7) ---
        {-0.7f,  0.7f,  0.7f, 0x000000, 0.0f, 0.0f},
        { 0.7f,  0.7f,  0.7f, 0xFF0000, 1.0f, 0.0f},
        { 0.7f,  0.7f, -0.7f, 0xFFFF00, 1.0f, 1.0f},
        {-0.7f,  0.7f, -0.7f, 0x00FF00, 0.0f, 1.0f},

        // --- Bottom Face (y=-0.7) ---
        {-0.7f, -0.7f, -0.7f, 0x000000, 0.0f, 0.0f},
        { 0.7f, -0.7f, -0.7f, 0xFF0000, 1.0f, 0.0f},
        { 0.7f, -0.7f,  0.7f, 0xFFFF00, 1.0f, 1.0f},
        {-0.7f, -0.7f,  0.7f, 0x00FF00, 0.0f, 1.0f}
    };

    // Indices adjusted for the 24-vertex layout (4 vertices per face offset)
    Triangle indices[] = {
        // Front
        {0, 1, 2}, {0, 2, 3},
        // Back
        {4, 5, 6}, {4, 6, 7},
        // Left
        {8, 9, 10}, {8, 10, 11},
        // Right
        {12, 13, 14}, {12, 14, 15},
        // Top
        {16, 17, 18}, {16, 18, 19},
        // Bottom
        {20, 21, 22}, {20, 22, 23}
    };
    UINT32 IndexCount = (sizeof(indices) / sizeof(Triangle)) * 2;

    // --- Static Asset Transfer ---
    mGOP3D->GpuSetMode(mGOP3D, 1);

    VRAMADDR hVBO = GPU_NULL_ADDR, hIBO = GPU_NULL_ADDR, hVS = GPU_NULL_ADDR, hFS = GPU_NULL_ADDR, hTexData = GPU_NULL_ADDR, hTexDesc = GPU_NULL_ADDR;
    VRAMADDR hMVP1 = GPU_NULL_ADDR;

    GOP_3D_TEXTURE_DESC tex_desc;
    SetMem(&tex_desc, sizeof(tex_desc), 0);
    tex_desc.DataAddr = GPU_NULL_ADDR;
    tex_desc.Width = 200;
    tex_desc.Height = 200;
    tex_desc.Channels = 3;
    tex_desc.Filter = Gop3dFilterLinear;
    tex_desc.Wrap = Gop3dWrapRepeat;

    mGOP3D->GpuCmdBegin(mGOP3D);
    mGOP3D->GpuCmdTransferBuffer(mGOP3D, Gop3dBufferTypeVertex, vertices, sizeof(vertices), &hVBO);
    mGOP3D->GpuCmdTransferBuffer(mGOP3D, Gop3dBufferTypeIndex,  indices,    sizeof(indices),    &hIBO);
    mGOP3D->GpuCmdTransferBuffer(mGOP3D, Gop3dBufferTypeShaderCode, bin_vertex_shader, sizeof(bin_vertex_shader), &hVS);
    mGOP3D->GpuCmdTransferBuffer(mGOP3D, Gop3dBufferTypeShaderCode, bin_fragment_shader, sizeof(bin_fragment_shader), &hFS);
    mGOP3D->GpuCmdTransferBuffer(mGOP3D, Gop3dBufferTypeTexture, image, sizeof(image), &hTexData);

    tex_desc.DataAddr = hTexData;
    mGOP3D->GpuCmdTransferBuffer(mGOP3D, Gop3dBufferTypeTextureDesc, &tex_desc, sizeof(tex_desc), &hTexDesc);
    mGOP3D->GpuCmdEnd(mGOP3D);
    mGOP3D->GpuSubmitCmd(mGOP3D);

    float angle = 0.0f;
    Print(L"Animating... Press Key to Exit.\n");

    // --- START BENCHMARK ---
    FpsCounterStart();

    // Reset timer base for this run
    mTimerInit = FALSE;

    while (gST->ConIn->ReadKeyStroke(gST->ConIn, &Key) == EFI_NOT_READY) {
        float time;

        GetTimeSeconds(&time);

        float rotation_period = 2.0;
        angle = (2.0 * PI * time) / rotation_period;

        Mat4 ry, rx, trans, proj;
        Mat4 model1, mvp1;

        Mat4_RotateY(angle, &ry);
        Mat4_RotateX(0.2f, &rx);
        Mat4_Translate(0.0f, 0.0f, 5.0f, &trans);
        Mat4_Perspective(PI/3.0f, 640.0f/480.0f, 1.0f, 10.0f, &proj);

        Mat4_Mul(&ry, &rx, &model1);
        Mat4_Mul(&trans, &model1, &model1);
        Mat4_Mul(&proj, &model1, &mvp1);

        // Convert scalar Mat4 to SIMT-vectorized format
        SimtMat4UBO simt_mvp1;
        Mat4_ToSimtUBO(&mvp1, &simt_mvp1);

        // --- RENDER ---
        mGOP3D->GpuCmdBegin(mGOP3D);

        if(hMVP1 == GPU_NULL_ADDR){
            mGOP3D->GpuCmdTransferBuffer(mGOP3D, Gop3dBufferTypeUniform, &simt_mvp1, sizeof(SimtMat4UBO), &hMVP1);
        }
        else{
            mGOP3D->GpuCmdUpdateBuffer(mGOP3D, Gop3dBufferTypeUniform, &simt_mvp1, sizeof(SimtMat4UBO), &hMVP1);
        }

        mGOP3D->GpuCmdClearFrame(mGOP3D, 0xFF000000);
        
        mGOP3D->GpuCmdBindVertShader(mGOP3D, hVS, sizeof(bin_vertex_shader));
        mGOP3D->GpuCmdBindFragShader(mGOP3D, hFS, sizeof(bin_fragment_shader));
        mGOP3D->GpuCmdBindVBO(mGOP3D, hVBO, 24);
        mGOP3D->GpuCmdBindIBO(mGOP3D, hIBO, 12);
        mGOP3D->GpuCmdBindTexture(mGOP3D, 1, hTexDesc);

        // Configure vertex attributes: Location 0 (Position), Location 1 (TexCoord)
        mGOP3D->GpuCmdVertexAttribPointer(mGOP3D, 0, 3, Gop3dAttribFloat, FALSE, sizeof(Vec3), (UINT32)OFFSET_OF(Vec3, x));
        mGOP3D->GpuCmdEnableVertexAttribArray(mGOP3D, 0);
        mGOP3D->GpuCmdVertexAttribPointer(mGOP3D, 1, 2, Gop3dAttribFloat, FALSE, sizeof(Vec3), (UINT32)OFFSET_OF(Vec3, u));
        mGOP3D->GpuCmdEnableVertexAttribArray(mGOP3D, 1);
        mGOP3D->GpuCmdDisableVertexAttribArray(mGOP3D, 2);
        mGOP3D->GpuCmdDisableVertexAttribArray(mGOP3D, 3);

        mGOP3D->GpuCmdBindUBO(mGOP3D, hMVP1, sizeof(SimtMat4UBO));
        mGOP3D->GpuCmdDraw(mGOP3D, Gop3dTopologyTriangles, IndexCount);


        mGOP3D->GpuCmdEnd(mGOP3D);
        mGOP3D->GpuPresent(mGOP3D);

        // --- TICK ---
        FpsCounterTick();
    }

    // --- STOP & SHOW STATS ---
    FpsCounterStop();
    mGOP3D->GpuCmdSync(mGOP3D);

    mGOP3D->GpuFreeBuffer(mGOP3D, &hVBO);
    mGOP3D->GpuFreeBuffer(mGOP3D, &hIBO);
    mGOP3D->GpuFreeBuffer(mGOP3D, &hFS);
    mGOP3D->GpuFreeBuffer(mGOP3D, &hVS);
    mGOP3D->GpuFreeBuffer(mGOP3D, &hTexData);
    mGOP3D->GpuFreeBuffer(mGOP3D, &hTexDesc);
    mGOP3D->GpuFreeBuffer(mGOP3D, &hMVP1);

    mGOP3D->GpuSetMode(mGOP3D, 0);

    FpsCounterShowStats();
}

VOID Test3DVolumeSimt()
{
    EFI_INPUT_KEY Key;
    #include "volume3d_vs.h"
    #include "volume3d_fs.h"

    Vec3 vertices[] = {
        // --- Front Face (z=+0.7) ---
        {-0.7f, -0.7f,  0.7f, 0x0D00D0, 0.0f, 0.0f},
        { 0.7f, -0.7f,  0.7f, 0xFD0000, 1.0f, 0.0f},
        { 0.7f,  0.7f,  0.7f, 0xFFDF00, 1.0f, 1.0f},
        {-0.7f,  0.7f,  0.7f, 0x00FF00, 0.0f, 1.0f},

        // --- Back Face (z=-0.7) ---
        { 0.7f, -0.7f, -0.7f, 0x00D000, 0.0f, 0.0f},
        {-0.7f, -0.7f, -0.7f, 0xFFD000, 1.0f, 0.0f},
        {-0.7f,  0.7f, -0.7f, 0xDFFF00, 1.0f, 1.0f},
        { 0.7f,  0.7f, -0.7f, 0xD0FF00, 0.0f, 1.0f},

        // --- Left Face (x=-0.7) ---
        {-0.7f, -0.7f, -0.7f, 0x000000, 0.0f, 0.0f},
        {-0.7f, -0.7f,  0.7f, 0xFD0000, 1.0f, 0.0f},
        {-0.7f,  0.7f,  0.7f, 0xFFFD00, 1.0f, 1.0f},
        {-0.7f,  0.7f, -0.7f, 0x00FF00, 0.0f, 1.0f},

        // --- Right Face (x=+0.7) ---
        { 0.7f, -0.7f,  0.7f, 0x000000, 0.0f, 0.0f},
        { 0.7f, -0.7f, -0.7f, 0xFF0D00, 1.0f, 0.0f},
        { 0.7f,  0.7f, -0.7f, 0xFFFF00, 1.0f, 1.0f},
        { 0.7f,  0.7f,  0.7f, 0x00FF00, 0.0f, 1.0f},

        // --- Top Face (y=+0.7) ---
        {-0.7f,  0.7f,  0.7f, 0x000000, 0.0f, 0.0f},
        { 0.7f,  0.7f,  0.7f, 0xFF0000, 1.0f, 0.0f},
        { 0.7f,  0.7f, -0.7f, 0xFFFF00, 1.0f, 1.0f},
        {-0.7f,  0.7f, -0.7f, 0x00FF00, 0.0f, 1.0f},

        // --- Bottom Face (y=-0.7) ---
        {-0.7f, -0.7f, -0.7f, 0x000000, 0.0f, 0.0f},
        { 0.7f, -0.7f, -0.7f, 0xFF0000, 1.0f, 0.0f},
        { 0.7f, -0.7f,  0.7f, 0xFFFF00, 1.0f, 1.0f},
        {-0.7f, -0.7f,  0.7f, 0x00FF00, 0.0f, 1.0f}
    };

    Triangle indices[] = {
        {0, 1, 2}, {0, 2, 3},
        {4, 5, 6}, {4, 6, 7},
        {8, 9, 10}, {8, 10, 11},
        {12, 13, 14}, {12, 14, 15},
        {16, 17, 18}, {16, 18, 19},
        {20, 21, 22}, {20, 22, 23}
    };
    UINT32 IndexCount = (sizeof(indices) / sizeof(Triangle)) * 2;

    // Build procedural 4x4x4 3D Volume texture
    UINT8 vol3d[4 * 4 * 4 * 4];
    for (UINT32 z = 0; z < 4; z++) {
        for (UINT32 y = 0; y < 4; y++) {
            for (UINT32 x = 0; x < 4; x++) {
                UINT32 idx = ((z * 4 + y) * 4 + x) * 4;
                vol3d[idx + 0] = (UINT8)(x * 85);
                vol3d[idx + 1] = (UINT8)(y * 85);
                vol3d[idx + 2] = (UINT8)(z * 85);
                vol3d[idx + 3] = 255;
            }
        }
    }

    mGOP3D->GpuSetMode(mGOP3D, 1);

    VRAMADDR hVBO = GPU_NULL_ADDR, hIBO = GPU_NULL_ADDR, hVS = GPU_NULL_ADDR, hFS = GPU_NULL_ADDR, hTexData = GPU_NULL_ADDR, hTexDesc = GPU_NULL_ADDR;
    VRAMADDR hMVP1 = GPU_NULL_ADDR;

    GOP_3D_TEXTURE_DESC tex_desc;
    SetMem(&tex_desc, sizeof(tex_desc), 0);
    tex_desc.DataAddr = GPU_NULL_ADDR;
    tex_desc.Width = 4;
    tex_desc.Height = 4;
    tex_desc.Depth = 4;
    tex_desc.Channels = 4;
    tex_desc.Dimention = Gop3dTexture3D;
    tex_desc.Filter = Gop3dFilterLinear;
    tex_desc.Wrap = Gop3dWrapRepeat;
    tex_desc.WrapU = Gop3dWrapRepeat;
    tex_desc.WrapV = Gop3dWrapRepeat;
    tex_desc.WrapW = Gop3dWrapRepeat;
    tex_desc.NumMipLevels = 1;
    tex_desc.MaxAnisotropy = 1.0f;
    tex_desc.MinLod = 0.0f;
    tex_desc.MaxLod = 0.0f;

    Gop3dCalculateMipMapOffsets(&tex_desc);

    mGOP3D->GpuCmdBegin(mGOP3D);
    mGOP3D->GpuCmdTransferBuffer(mGOP3D, Gop3dBufferTypeVertex, vertices, sizeof(vertices), &hVBO);
    mGOP3D->GpuCmdTransferBuffer(mGOP3D, Gop3dBufferTypeIndex,  indices,    sizeof(indices),    &hIBO);
    mGOP3D->GpuCmdTransferBuffer(mGOP3D, Gop3dBufferTypeShaderCode, bin_volume_vs, sizeof(bin_volume_vs), &hVS);
    mGOP3D->GpuCmdTransferBuffer(mGOP3D, Gop3dBufferTypeShaderCode, bin_volume_3d_fs, sizeof(bin_volume_3d_fs), &hFS);
    mGOP3D->GpuCmdTransferBuffer(mGOP3D, Gop3dBufferTypeTexture, vol3d, sizeof(vol3d), &hTexData);

    tex_desc.DataAddr = hTexData;
    mGOP3D->GpuCmdTransferBuffer(mGOP3D, Gop3dBufferTypeTextureDesc, &tex_desc, sizeof(tex_desc), &hTexDesc);
    mGOP3D->GpuCmdEnd(mGOP3D);
    mGOP3D->GpuSubmitCmd(mGOP3D);

    float angle = 0.0f;
    Print(L"Animating 3D Volume Texture Demo... Press Key to Exit.\n");

    FpsCounterStart();
    mTimerInit = FALSE;

    while (gST->ConIn->ReadKeyStroke(gST->ConIn, &Key) == EFI_NOT_READY) {
        float time;
        GetTimeSeconds(&time);

        float rotation_period = 2.0f;
        angle = (2.0f * PI * time) / rotation_period;

        Mat4 ry, rx, trans, proj;
        Mat4 model1, mvp1;

        Mat4_RotateY(angle, &ry);
        Mat4_RotateX(0.3f, &rx);
        Mat4_Translate(0.0f, 0.0f, 4.5f, &trans);
        Mat4_Perspective(PI/3.0f, 640.0f/480.0f, 1.0f, 10.0f, &proj);

        Mat4_Mul(&ry, &rx, &model1);
        Mat4_Mul(&trans, &model1, &model1);
        Mat4_Mul(&proj, &model1, &mvp1);

        SimtMat4UBO simt_mvp1;
        Mat4_ToSimtUBO(&mvp1, &simt_mvp1);

        // --- RENDER ---
        mGOP3D->GpuCmdBegin(mGOP3D);

        if (hMVP1 == GPU_NULL_ADDR) {
            mGOP3D->GpuCmdTransferBuffer(mGOP3D, Gop3dBufferTypeUniform, &simt_mvp1, sizeof(SimtMat4UBO), &hMVP1);
        } else {
            mGOP3D->GpuCmdUpdateBuffer(mGOP3D, Gop3dBufferTypeUniform, &simt_mvp1, sizeof(SimtMat4UBO), &hMVP1);
        }

        mGOP3D->GpuCmdClearFrame(mGOP3D, 0xFF050515);
        
        mGOP3D->GpuCmdBindVertShader(mGOP3D, hVS, sizeof(bin_volume_vs));
        mGOP3D->GpuCmdBindFragShader(mGOP3D, hFS, sizeof(bin_volume_3d_fs));
        mGOP3D->GpuCmdBindVBO(mGOP3D, hVBO, 24);
        mGOP3D->GpuCmdBindIBO(mGOP3D, hIBO, 12);
        mGOP3D->GpuCmdBindTexture(mGOP3D, 1, hTexDesc);

        // Configure vertex attributes: Location 0 (Position), Location 1 (TexCoord)
        mGOP3D->GpuCmdVertexAttribPointer(mGOP3D, 0, 3, Gop3dAttribFloat, FALSE, sizeof(Vec3), (UINT32)OFFSET_OF(Vec3, x));
        mGOP3D->GpuCmdEnableVertexAttribArray(mGOP3D, 0);
        mGOP3D->GpuCmdVertexAttribPointer(mGOP3D, 1, 2, Gop3dAttribFloat, FALSE, sizeof(Vec3), (UINT32)OFFSET_OF(Vec3, u));
        mGOP3D->GpuCmdEnableVertexAttribArray(mGOP3D, 1);
        mGOP3D->GpuCmdDisableVertexAttribArray(mGOP3D, 2);
        mGOP3D->GpuCmdDisableVertexAttribArray(mGOP3D, 3);

        mGOP3D->GpuCmdBindUBO(mGOP3D, hMVP1, sizeof(SimtMat4UBO));
        mGOP3D->GpuCmdDraw(mGOP3D, Gop3dTopologyTriangles, IndexCount);

        mGOP3D->GpuCmdEnd(mGOP3D);
        mGOP3D->GpuPresent(mGOP3D);

        FpsCounterTick();
    }

    FpsCounterStop();
    mGOP3D->GpuCmdSync(mGOP3D);

    mGOP3D->GpuFreeBuffer(mGOP3D, &hVBO);
    mGOP3D->GpuFreeBuffer(mGOP3D, &hIBO);
    mGOP3D->GpuFreeBuffer(mGOP3D, &hFS);
    mGOP3D->GpuFreeBuffer(mGOP3D, &hVS);
    mGOP3D->GpuFreeBuffer(mGOP3D, &hTexData);
    mGOP3D->GpuFreeBuffer(mGOP3D, &hTexDesc);
    mGOP3D->GpuFreeBuffer(mGOP3D, &hMVP1);

    mGOP3D->GpuSetMode(mGOP3D, 0);

    FpsCounterShowStats();
}

VOID TestSmokeVolume3D(VOID)
{
    EFI_INPUT_KEY Key;

    // Shader header files compiled from GLSL/SPIR-V
    #include "smoke_vs.h"
    #include "smoke_fs.h"

    // Full-screen quad geometry
    Vec3 vertices[] = {
        {-1.0f, -1.0f, 0.0f, 0xFFFFFFFF, 0.0f, 0.0f},
        { 1.0f, -1.0f, 0.0f, 0xFFFFFFFF, 1.0f, 0.0f},
        {-1.0f,  1.0f, 0.0f, 0xFFFFFFFF, 0.0f, 1.0f},
        { 1.0f,  1.0f, 0.0f, 0xFFFFFFFF, 1.0f, 1.0f}
    };

    Triangle indices[] = {
        {0, 1, 2},
        {1, 3, 2}
    };
    UINT32 IndexCount = 6;

    // --- Procedural 3D Volume Texture Generation (32x32x32 RGBA8) ---

    #include "smoke_volume.h"
    // --- GPU Mode Initialization & Asset Allocations ---
    mGOP3D->GpuSetMode(mGOP3D, 1);

    VRAMADDR hVBO = GPU_NULL_ADDR, hIBO = GPU_NULL_ADDR, hVS = GPU_NULL_ADDR, hFS = GPU_NULL_ADDR, hTexData = GPU_NULL_ADDR, hTexDesc = GPU_NULL_ADDR, hUBO = GPU_NULL_ADDR;

    // --- 3D Texture Descriptor Setup ---
    GOP_3D_TEXTURE_DESC tex_desc;
    SetMem(&tex_desc, sizeof(tex_desc), 0);
    tex_desc.DataAddr     = GPU_NULL_ADDR;
    tex_desc.Width        = VOL_SIZE;
    tex_desc.Height       = VOL_SIZE;
    tex_desc.Depth        = VOL_SIZE;
    tex_desc.Channels     = 4;
    tex_desc.Dimention    = Gop3dTexture3D;
    tex_desc.Filter       = Gop3dFilterLinear;
    tex_desc.Wrap         = Gop3dWrapRepeat;
    tex_desc.WrapU        = Gop3dWrapRepeat;
    tex_desc.WrapV        = Gop3dWrapRepeat;
    tex_desc.WrapW        = Gop3dWrapRepeat;
    tex_desc.NumMipLevels = 1;
    tex_desc.MaxAnisotropy= 1.0f;

    Gop3dCalculateMipMapOffsets(&tex_desc);

    mGOP3D->GpuCmdBegin(mGOP3D);
    mGOP3D->GpuCmdTransferBuffer(mGOP3D, Gop3dBufferTypeVertex, vertices, sizeof(vertices), &hVBO);
    mGOP3D->GpuCmdTransferBuffer(mGOP3D, Gop3dBufferTypeIndex, indices, sizeof(indices), &hIBO);
    mGOP3D->GpuCmdTransferBuffer(mGOP3D, Gop3dBufferTypeShaderCode, bin_vertex_shader, sizeof(bin_vertex_shader), &hVS);
    mGOP3D->GpuCmdTransferBuffer(mGOP3D, Gop3dBufferTypeShaderCode, bin_fragment_shader, sizeof(bin_fragment_shader), &hFS);
    mGOP3D->GpuCmdTransferBuffer(mGOP3D, Gop3dBufferTypeTexture, vol3d, sizeof(vol3d), &hTexData);

    tex_desc.DataAddr = hTexData;
    mGOP3D->GpuCmdTransferBuffer(mGOP3D, Gop3dBufferTypeTextureDesc, &tex_desc, sizeof(tex_desc), &hTexDesc);
    mGOP3D->GpuCmdEnd(mGOP3D);
    mGOP3D->GpuSubmitCmd(mGOP3D);

    // Uniform buffer struct carrying vectorized SIMT lanes for u_Time
    struct UniformBuffer {
        float u_Time[16];
    } uniform;

    Print(L"Rendering OpenGL 3D Texture Volume Demo... Press any key to exit.\n");

    FpsCounterStart();
    mTimerInit = FALSE;

    // --- Render Loop ---
    while (gST->ConIn->ReadKeyStroke(gST->ConIn, &Key) == EFI_NOT_READY) {
        float time = 0.0f;
        GetTimeSeconds(&time);

        // Populate time uniform across SIMT execution lanes
        for (UINT32 i = 0; i < 16; i++) {
            uniform.u_Time[i] = time;
        }

        mGOP3D->GpuCmdBegin(mGOP3D);

        if (hUBO == GPU_NULL_ADDR) {
            mGOP3D->GpuCmdTransferBuffer(mGOP3D, Gop3dBufferTypeUniform, &uniform, sizeof(struct UniformBuffer), &hUBO);
        } else {
            mGOP3D->GpuCmdUpdateBuffer(mGOP3D, Gop3dBufferTypeUniform, &uniform, sizeof(struct UniformBuffer), &hUBO);
        }

        mGOP3D->GpuCmdClearFrame(mGOP3D, 0xFF1E1E1F); 

        mGOP3D->GpuCmdSetBlendState(mGOP3D, TRUE, Gop3dBlendFactorSrcAlpha, Gop3dBlendFactorOneMinusSrcAlpha);
        mGOP3D->GpuCmdSetDepthWrite(mGOP3D, FALSE);

        // Bind Pipeline States
        mGOP3D->GpuCmdBindVertShader(mGOP3D, hVS, sizeof(bin_vertex_shader));
        mGOP3D->GpuCmdBindFragShader(mGOP3D, hFS, sizeof(bin_fragment_shader));
        mGOP3D->GpuCmdBindVBO(mGOP3D, hVBO, 4);
        mGOP3D->GpuCmdBindIBO(mGOP3D, hIBO, 2);
        mGOP3D->GpuCmdBindTexture(mGOP3D, 1, hTexDesc);
        mGOP3D->GpuCmdBindUBO(mGOP3D, hUBO, sizeof(struct UniformBuffer));

        // Configure vertex attributes: Location 0 (Position), Location 1 (TexCoord)
        mGOP3D->GpuCmdVertexAttribPointer(mGOP3D, 0, 3, Gop3dAttribFloat, FALSE, sizeof(Vec3), (UINT32)OFFSET_OF(Vec3, x));
        mGOP3D->GpuCmdEnableVertexAttribArray(mGOP3D, 0);
        mGOP3D->GpuCmdVertexAttribPointer(mGOP3D, 1, 2, Gop3dAttribFloat, FALSE, sizeof(Vec3), (UINT32)OFFSET_OF(Vec3, u));
        mGOP3D->GpuCmdEnableVertexAttribArray(mGOP3D, 1);
        mGOP3D->GpuCmdDisableVertexAttribArray(mGOP3D, 2);
        mGOP3D->GpuCmdDisableVertexAttribArray(mGOP3D, 3);

        // Draw quad
        mGOP3D->GpuCmdDraw(mGOP3D, Gop3dTopologyTriangles, IndexCount);

        mGOP3D->GpuCmdEnd(mGOP3D);
        mGOP3D->GpuPresent(mGOP3D);

        FpsCounterTick();
    }

    // --- Cleanup ---
    FpsCounterStop();
    mGOP3D->GpuCmdSync(mGOP3D);

    mGOP3D->GpuFreeBuffer(mGOP3D, &hVBO);
    mGOP3D->GpuFreeBuffer(mGOP3D, &hIBO);
    mGOP3D->GpuFreeBuffer(mGOP3D, &hFS);
    mGOP3D->GpuFreeBuffer(mGOP3D, &hVS);
    mGOP3D->GpuFreeBuffer(mGOP3D, &hTexData);
    mGOP3D->GpuFreeBuffer(mGOP3D, &hTexDesc);
    mGOP3D->GpuFreeBuffer(mGOP3D, &hUBO);

    mGOP3D->GpuSetMode(mGOP3D, 0);

    FpsCounterShowStats();
}
VOID TestBlendingSimt() {
    EFI_INPUT_KEY Key;

    // --- Data Definitions ---
    #include "mvp.h"

    #include "simple_fs.h"

    // --- Mesh 1: Solid Opaque Background Cube (Alpha = 0xFF) ---
    Vec3 vertices_opaque[] = {
        {-0.5, -0.5,  0.5, 0xFFFF0000}, { 0.5, -0.5,  0.5, 0xFFFF0000}, { 0.5,  0.5,  0.5, 0xFFFF0000}, {-0.5,  0.5,  0.5, 0xFF0000FF},
        {-0.5, -0.5, -0.5, 0xFF0000FF}, { 0.5, -0.5, -0.5, 0xFF0000FF}, { 0.5,  0.5, -0.5, 0xFF00FFFF}, {-0.5,  0.5, -0.5, 0xFF00FFFF}
    };

    Vec3 vertices_transparent[] = {
        {-0.5, -0.5,  0.5, 0x8000FF00}, { 0.5, -0.5,  0.5, 0x8000FF00}, { 0.5,  0.5,  0.5, 0x8000FF00}, {-0.5,  0.5,  0.5, 0x80FFFF00},
        {-0.5, -0.5, -0.5, 0x80FFFF00}, { 0.5, -0.5, -0.5, 0x80FFFF00}, { 0.5,  0.5, -0.5, 0x8000FFFF}, {-0.5,  0.5, -0.5, 0x8000FFFF}
    };

    Triangle indices[] = {
        {0, 1, 2}, {0, 2, 3}, {1, 5, 6}, {1, 6, 2},
        {5, 4, 7}, {5, 7, 6}, {4, 0, 3}, {4, 3, 7},
        {3, 2, 6}, {3, 6, 7}, {4, 5, 1}, {4, 1, 0}
    };

    UINT32 IndexCount = (sizeof(indices) / sizeof(Triangle)) * 2;

    // --- Static Asset Transfer ---
    mGOP3D->GpuSetMode(mGOP3D, 1);

    VRAMADDR hVBO_Opaque = GPU_NULL_ADDR, hVBO_Transparent = GPU_NULL_ADDR, hIBO = GPU_NULL_ADDR, hVS = GPU_NULL_ADDR, hFS = GPU_NULL_ADDR;
    VRAMADDR hMVP1 = GPU_NULL_ADDR;
    VRAMADDR hMVP2 = GPU_NULL_ADDR;

    mGOP3D->GpuCmdBegin(mGOP3D);
    mGOP3D->GpuCmdTransferBuffer(mGOP3D, Gop3dBufferTypeVertex, vertices_opaque,      sizeof(vertices_opaque),      &hVBO_Opaque);
    mGOP3D->GpuCmdTransferBuffer(mGOP3D, Gop3dBufferTypeVertex, vertices_transparent, sizeof(vertices_transparent), &hVBO_Transparent);
    mGOP3D->GpuCmdTransferBuffer(mGOP3D, Gop3dBufferTypeIndex,  indices,             sizeof(indices),             &hIBO);
    mGOP3D->GpuCmdTransferBuffer(mGOP3D, Gop3dBufferTypeShaderCode, bin_vertex_shader,   sizeof(bin_vertex_shader),   &hVS);
    mGOP3D->GpuCmdTransferBuffer(mGOP3D, Gop3dBufferTypeShaderCode, bin_fragment_shader, sizeof(bin_fragment_shader), &hFS);
    mGOP3D->GpuCmdEnd(mGOP3D);
    mGOP3D->GpuSubmitCmd(mGOP3D);

    float angle = 0.0f;
    Print(L"Testing Alpha Blending & Depth Masking... Press Key to Exit.\n");

    FpsCounterStart();
    mTimerInit = FALSE;

    while (gST->ConIn->ReadKeyStroke(gST->ConIn, &Key) == EFI_NOT_READY) {
        float time;
        GetTimeSeconds(&time);

        float rotation_period = 2.0f;
        angle = (2.0f * PI * time) / rotation_period;

        Mat4 ry1, ry2, rx, trans1, trans2, proj;
        Mat4 model1, mvp1, model2, mvp2;

        // Model 1 (Opaque Background): Slightly behind at z = 5.0f
        Mat4_RotateY(angle, &ry1);
        Mat4_Translate(-0.2f, 0.0f, 5.0f, &trans1);

        // Model 2 (Transparent Foreground): Positioned in front at z = 4.3f to overlap Model 1
        Mat4_RotateY(-angle * 1.5f, &ry2);
        Mat4_Translate(0.2f, 0.0f, 4.3f, &trans2);
        
        Mat4_RotateX(0.2f, &rx);
        Mat4_Perspective(PI / 3.0f, 640.0f / 480.0f, 1.0f, 10.0f, &proj);

        // Build Matrices
        Mat4_Mul(&ry1, &rx, &model1);
        Mat4_Mul(&trans1, &model1, &model1);
        Mat4_Mul(&proj, &model1, &mvp1);

        Mat4_Mul(&ry2, &rx, &model2);
        Mat4_Mul(&trans2, &model2, &model2);
        Mat4_Mul(&proj, &model2, &mvp2);

        SimtMat4UBO simt_mvp1, simt_mvp2;
        Mat4_ToSimtUBO(&mvp1, &simt_mvp1);
        Mat4_ToSimtUBO(&mvp2, &simt_mvp2);

        // --- RENDER PASS ---
        mGOP3D->GpuCmdBegin(mGOP3D);

        if (hMVP1 == GPU_NULL_ADDR) {
            mGOP3D->GpuCmdTransferBuffer(mGOP3D, Gop3dBufferTypeUniform, &simt_mvp1, sizeof(SimtMat4UBO), &hMVP1);
        } else {
            mGOP3D->GpuCmdUpdateBuffer(mGOP3D, Gop3dBufferTypeUniform, &simt_mvp1, sizeof(SimtMat4UBO), &hMVP1);
        }

        if (hMVP2 == GPU_NULL_ADDR) {
            mGOP3D->GpuCmdTransferBuffer(mGOP3D, Gop3dBufferTypeUniform, &simt_mvp2, sizeof(SimtMat4UBO), &hMVP2);
        } else {
            mGOP3D->GpuCmdUpdateBuffer(mGOP3D, Gop3dBufferTypeUniform, &simt_mvp2, sizeof(SimtMat4UBO), &hMVP2);
        }

        mGOP3D->GpuCmdClearFrame(mGOP3D, 0xFF101010); // Clear to dark gray
        
        mGOP3D->GpuCmdBindVertShader(mGOP3D, hVS, sizeof(bin_vertex_shader));
        mGOP3D->GpuCmdBindFragShader(mGOP3D, hFS, sizeof(bin_fragment_shader));
        mGOP3D->GpuCmdBindIBO(mGOP3D, hIBO, 12);

        // Configure vertex attributes: Location 0 (Position), Location 2 (Color)
        mGOP3D->GpuCmdVertexAttribPointer(mGOP3D, 0, 3, Gop3dAttribFloat, FALSE, sizeof(Vec3), (UINT32)OFFSET_OF(Vec3, x));
        mGOP3D->GpuCmdEnableVertexAttribArray(mGOP3D, 0);
        mGOP3D->GpuCmdVertexAttribPointer(mGOP3D, 2, 4, Gop3dAttribUbyteNorm, TRUE, sizeof(Vec3), (UINT32)OFFSET_OF(Vec3, color));
        mGOP3D->GpuCmdEnableVertexAttribArray(mGOP3D, 2);
        mGOP3D->GpuCmdDisableVertexAttribArray(mGOP3D, 1);
        mGOP3D->GpuCmdDisableVertexAttribArray(mGOP3D, 3);

        // ---------------------------------------------------------------------
        // PASS 1: Render Opaque Object (Solid Red/Blue Cube)
        // ---------------------------------------------------------------------
        mGOP3D->GpuCmdSetBlendState(mGOP3D, FALSE, Gop3dBlendFactorOne, Gop3dBlendFactorZero);
        mGOP3D->GpuCmdSetDepthWrite(mGOP3D, TRUE); // Enable Z-buffer updates

        mGOP3D->GpuCmdBindVBO(mGOP3D, hVBO_Opaque, 8);
        mGOP3D->GpuCmdBindUBO(mGOP3D, hMVP1, sizeof(SimtMat4UBO));
        mGOP3D->GpuCmdDraw(mGOP3D, Gop3dTopologyTriangles, IndexCount);

        // ---------------------------------------------------------------------
        // PASS 2: Render Transparent Object with Alpha Blending
        // ---------------------------------------------------------------------
        mGOP3D->GpuCmdSetBlendState(mGOP3D, TRUE, Gop3dBlendFactorSrcAlpha, Gop3dBlendFactorOneMinusSrcAlpha);
        mGOP3D->GpuCmdSetDepthWrite(mGOP3D, FALSE); // Disable Z-writes to avoid blocking subsequent geometry

        mGOP3D->GpuCmdBindVBO(mGOP3D, hVBO_Transparent, 8);
        mGOP3D->GpuCmdBindUBO(mGOP3D, hMVP2, sizeof(SimtMat4UBO));
        mGOP3D->GpuCmdDraw(mGOP3D, Gop3dTopologyTriangles, IndexCount);

        mGOP3D->GpuCmdEnd(mGOP3D);
        mGOP3D->GpuPresent(mGOP3D);

        FpsCounterTick();
    }

    // --- CLEANUP ---
    FpsCounterStop();
    mGOP3D->GpuCmdSync(mGOP3D);

    mGOP3D->GpuFreeBuffer(mGOP3D, &hVBO_Opaque);
    mGOP3D->GpuFreeBuffer(mGOP3D, &hVBO_Transparent);
    mGOP3D->GpuFreeBuffer(mGOP3D, &hIBO);
    mGOP3D->GpuFreeBuffer(mGOP3D, &hFS);
    mGOP3D->GpuFreeBuffer(mGOP3D, &hVS);
    mGOP3D->GpuFreeBuffer(mGOP3D, &hMVP1);
    mGOP3D->GpuFreeBuffer(mGOP3D, &hMVP2);

    mGOP3D->GpuSetMode(mGOP3D, 0);

    FpsCounterShowStats();
}

VOID TestPrimitivesSimt() {
    EFI_INPUT_KEY Key;
    EFI_STATUS Status;

    #include "mvp.h"
    #include "simple_fs.h"

    mGOP3D->GpuSetMode(mGOP3D, 1);

    VRAMADDR hVS = GPU_NULL_ADDR, hFS = GPU_NULL_ADDR, hMVP = GPU_NULL_ADDR;
    VRAMADDR hVBO_Points = GPU_NULL_ADDR, hVBO_Lines = GPU_NULL_ADDR, hVBO_LineStrip = GPU_NULL_ADDR;
    VRAMADDR hVBO_TriStrip = GPU_NULL_ADDR, hVBO_TriFan = GPU_NULL_ADDR, hVBO_Quads = GPU_NULL_ADDR;

    Mat4 identity;
    Mat4_Identity(&identity);
    SimtMat4UBO simt_mvp;
    Mat4_ToSimtUBO(&identity, &simt_mvp);

    Print(L"Testing New Primitives (Points, Lines, LineStrip, TriStrip, TriFan, Quads)...\n");

    // 1. Points
    Vec3 point_verts[] = {
        {-0.6f,  0.5f, 0.5f, 0xFF0000},
        {-0.2f,  0.5f, 0.5f, 0x00FF00},
        { 0.2f,  0.5f, 0.5f, 0x0000FF},
        { 0.6f,  0.5f, 0.5f, 0xFFFF00}
    };

    // 2. Lines
    Vec3 line_verts[] = {
        {-0.8f,  0.2f, 0.5f, 0xFF0000}, {-0.4f,  0.2f, 0.5f, 0x00FF00},
        { 0.4f,  0.2f, 0.5f, 0x0000FF}, { 0.8f,  0.2f, 0.5f, 0xFFFF00}
    };

    // 3. Line Strip
    Vec3 line_strip_verts[] = {
        {-0.8f, -0.1f, 0.5f, 0xFF0000},
        {-0.4f,  0.1f, 0.5f, 0x00FF00},
        { 0.0f, -0.1f, 0.5f, 0x0000FF},
        { 0.4f,  0.1f, 0.5f, 0xFFFF00},
        { 0.8f, -0.1f, 0.5f, 0x00FFFF}
    };

    // 4. Triangle Strip
    Vec3 tri_strip_verts[] = {
        {-0.8f, -0.5f, 0.5f, 0xFF0000},
        {-0.8f, -0.2f, 0.5f, 0x00FF00},
        {-0.5f, -0.5f, 0.5f, 0x0000FF},
        {-0.5f, -0.2f, 0.5f, 0xFFFF00}
    };

    // 5. Triangle Fan
    Vec3 tri_fan_verts[] = {
        { 0.0f, -0.35f, 0.5f, 0xFF0000},
        {-0.2f, -0.5f,  0.5f, 0xFF0000},
        { 0.0f, -0.6f,  0.5f, 0x00FF00},
        { 0.2f, -0.5f,  0.5f, 0x0000FF},
        { 0.1f, -0.2f,  0.5f, 0xFFFF00}
    };

    // 6. Quads
    Vec3 quad_verts[] = {
        { 0.4f, -0.6f, 0.5f, 0xFF0000},
        { 0.8f, -0.6f, 0.5f, 0x00FF00},
        { 0.8f, -0.2f, 0.5f, 0x0000FF},
        { 0.4f, -0.2f, 0.5f, 0xFFFF00}
    };

    mGOP3D->GpuCmdBegin(mGOP3D);
    mGOP3D->GpuCmdTransferBuffer(mGOP3D, Gop3dBufferTypeShaderCode, bin_vertex_shader, sizeof(bin_vertex_shader), &hVS);
    mGOP3D->GpuCmdTransferBuffer(mGOP3D, Gop3dBufferTypeShaderCode, bin_fragment_shader, sizeof(bin_fragment_shader), &hFS);
    mGOP3D->GpuCmdTransferBuffer(mGOP3D, Gop3dBufferTypeUniform, &simt_mvp, sizeof(SimtMat4UBO), &hMVP);
    mGOP3D->GpuCmdTransferBuffer(mGOP3D, Gop3dBufferTypeVertex, point_verts, sizeof(point_verts), &hVBO_Points);
    mGOP3D->GpuCmdTransferBuffer(mGOP3D, Gop3dBufferTypeVertex, line_verts, sizeof(line_verts), &hVBO_Lines);
    mGOP3D->GpuCmdTransferBuffer(mGOP3D, Gop3dBufferTypeVertex, line_strip_verts, sizeof(line_strip_verts), &hVBO_LineStrip);
    mGOP3D->GpuCmdTransferBuffer(mGOP3D, Gop3dBufferTypeVertex, tri_strip_verts, sizeof(tri_strip_verts), &hVBO_TriStrip);
    mGOP3D->GpuCmdTransferBuffer(mGOP3D, Gop3dBufferTypeVertex, tri_fan_verts, sizeof(tri_fan_verts), &hVBO_TriFan);
    mGOP3D->GpuCmdTransferBuffer(mGOP3D, Gop3dBufferTypeVertex, quad_verts, sizeof(quad_verts), &hVBO_Quads);

    mGOP3D->GpuCmdClearFrame(mGOP3D, 0xFF101010);
    mGOP3D->GpuCmdBindVertShader(mGOP3D, hVS, sizeof(bin_vertex_shader));
    mGOP3D->GpuCmdBindFragShader(mGOP3D, hFS, sizeof(bin_fragment_shader));

    // Configure vertex attributes: Location 0 (Position), Location 2 (Color)
    mGOP3D->GpuCmdVertexAttribPointer(mGOP3D, 0, 3, Gop3dAttribFloat, FALSE, sizeof(Vec3), (UINT32)OFFSET_OF(Vec3, x));
    mGOP3D->GpuCmdEnableVertexAttribArray(mGOP3D, 0);
    mGOP3D->GpuCmdVertexAttribPointer(mGOP3D, 2, 4, Gop3dAttribUbyteNorm, TRUE, sizeof(Vec3), (UINT32)OFFSET_OF(Vec3, color));
    mGOP3D->GpuCmdEnableVertexAttribArray(mGOP3D, 2);
    mGOP3D->GpuCmdDisableVertexAttribArray(mGOP3D, 1);
    mGOP3D->GpuCmdDisableVertexAttribArray(mGOP3D, 3);

    // Render Points
    mGOP3D->GpuCmdBindVBO(mGOP3D, hVBO_Points, 4);
    mGOP3D->GpuCmdBindUBO(mGOP3D, hMVP, sizeof(SimtMat4UBO));
    mGOP3D->GpuCmdDraw(mGOP3D, Gop3dTopologyPoints, 4);

    // Render Lines
    mGOP3D->GpuCmdBindVBO(mGOP3D, hVBO_Lines, 4);
    mGOP3D->GpuCmdBindUBO(mGOP3D, hMVP, sizeof(SimtMat4UBO));
    mGOP3D->GpuCmdDraw(mGOP3D, Gop3dTopologyLines, 4);

    // Render Line Strip
    mGOP3D->GpuCmdBindVBO(mGOP3D, hVBO_LineStrip, 5);
    mGOP3D->GpuCmdBindUBO(mGOP3D, hMVP, sizeof(SimtMat4UBO));
    mGOP3D->GpuCmdDraw(mGOP3D, Gop3dTopologyLineStrip, 5);

    // Render Triangle Strip
    mGOP3D->GpuCmdBindVBO(mGOP3D, hVBO_TriStrip, 4);
    mGOP3D->GpuCmdBindUBO(mGOP3D, hMVP, sizeof(SimtMat4UBO));
    mGOP3D->GpuCmdDraw(mGOP3D, Gop3dTopologyTriangleStrip, 4);

    // Render Triangle Fan
    mGOP3D->GpuCmdBindVBO(mGOP3D, hVBO_TriFan, 5);
    mGOP3D->GpuCmdBindUBO(mGOP3D, hMVP, sizeof(SimtMat4UBO));
    mGOP3D->GpuCmdDraw(mGOP3D, Gop3dTopologyTriangleFan, 5);

    // Render Quads
    mGOP3D->GpuCmdBindVBO(mGOP3D, hVBO_Quads, 4);
    mGOP3D->GpuCmdBindUBO(mGOP3D, hMVP, sizeof(SimtMat4UBO));
    mGOP3D->GpuCmdDraw(mGOP3D, Gop3dTopologyQuads, 4);

    mGOP3D->GpuCmdEnd(mGOP3D);
    mGOP3D->GpuPresent(mGOP3D);

    Print(L"Rendered Points, Lines, LineStrip, TriStrip, TriFan, Quads! Press key...\n");
    WAIT_FOR_KEYPRESS();

    mGOP3D->GpuCmdSync(mGOP3D);
    mGOP3D->GpuFreeBuffer(mGOP3D, &hVBO_Points);
    mGOP3D->GpuFreeBuffer(mGOP3D, &hVBO_Lines);
    mGOP3D->GpuFreeBuffer(mGOP3D, &hVBO_LineStrip);
    mGOP3D->GpuFreeBuffer(mGOP3D, &hVBO_TriStrip);
    mGOP3D->GpuFreeBuffer(mGOP3D, &hVBO_TriFan);
    mGOP3D->GpuFreeBuffer(mGOP3D, &hVBO_Quads);
    mGOP3D->GpuFreeBuffer(mGOP3D, &hFS);
    mGOP3D->GpuFreeBuffer(mGOP3D, &hVS);
    mGOP3D->GpuFreeBuffer(mGOP3D, &hMVP);
    mGOP3D->GpuSetMode(mGOP3D, 0);
}

VOID TestPhongLightingSimt(VOID)
{
    EFI_INPUT_KEY Key;

    #include "phong_vs.h"
    #include "phong_fs.h"

    typedef struct {
        float Position[3];
        float Normal[3];
        float Color[4];
        float TexCoord[2];
    } PhongVertex;

    PhongVertex vertices[] = {
        // Front Face (Z = +0.7) -> Normal (0, 0, 1), Color: Red
        {{-0.7f, -0.7f,  0.7f}, {0.0f, 0.0f, 1.0f}, {0.9f, 0.2f, 0.2f, 1.0f}, {0.0f, 0.0f}},
        {{ 0.7f, -0.7f,  0.7f}, {0.0f, 0.0f, 1.0f}, {0.9f, 0.2f, 0.2f, 1.0f}, {1.0f, 0.0f}},
        {{ 0.7f,  0.7f,  0.7f}, {0.0f, 0.0f, 1.0f}, {0.9f, 0.2f, 0.2f, 1.0f}, {1.0f, 1.0f}},
        {{-0.7f,  0.7f,  0.7f}, {0.0f, 0.0f, 1.0f}, {0.9f, 0.2f, 0.2f, 1.0f}, {0.0f, 1.0f}},

        // Back Face (Z = -0.7) -> Normal (0, 0, -1), Color: Green
        {{ 0.7f, -0.7f, -0.7f}, {0.0f, 0.0f, -1.0f}, {0.2f, 0.8f, 0.3f, 1.0f}, {0.0f, 0.0f}},
        {{-0.7f, -0.7f, -0.7f}, {0.0f, 0.0f, -1.0f}, {0.2f, 0.8f, 0.3f, 1.0f}, {1.0f, 0.0f}},
        {{-0.7f,  0.7f, -0.7f}, {0.0f, 0.0f, -1.0f}, {0.2f, 0.8f, 0.3f, 1.0f}, {1.0f, 1.0f}},
        {{ 0.7f,  0.7f, -0.7f}, {0.0f, 0.0f, -1.0f}, {0.2f, 0.8f, 0.3f, 1.0f}, {0.0f, 1.0f}},

        // Left Face (X = -0.7) -> Normal (-1, 0, 0), Color: Blue
        {{-0.7f, -0.7f, -0.7f}, {-1.0f, 0.0f, 0.0f}, {0.2f, 0.4f, 0.9f, 1.0f}, {0.0f, 0.0f}},
        {{-0.7f, -0.7f,  0.7f}, {-1.0f, 0.0f, 0.0f}, {0.2f, 0.4f, 0.9f, 1.0f}, {1.0f, 0.0f}},
        {{-0.7f,  0.7f,  0.7f}, {-1.0f, 0.0f, 0.0f}, {0.2f, 0.4f, 0.9f, 1.0f}, {1.0f, 1.0f}},
        {{-0.7f,  0.7f, -0.7f}, {-1.0f, 0.0f, 0.0f}, {0.2f, 0.4f, 0.9f, 1.0f}, {0.0f, 1.0f}},

        // Right Face (X = +0.7) -> Normal (1, 0, 0), Color: Yellow
        {{ 0.7f, -0.7f,  0.7f}, {1.0f, 0.0f, 0.0f}, {0.9f, 0.8f, 0.1f, 1.0f}, {0.0f, 0.0f}},
        {{ 0.7f, -0.7f, -0.7f}, {1.0f, 0.0f, 0.0f}, {0.9f, 0.8f, 0.1f, 1.0f}, {1.0f, 0.0f}},
        {{ 0.7f,  0.7f, -0.7f}, {1.0f, 0.0f, 0.0f}, {0.9f, 0.8f, 0.1f, 1.0f}, {1.0f, 1.0f}},
        {{ 0.7f,  0.7f,  0.7f}, {1.0f, 0.0f, 0.0f}, {0.9f, 0.8f, 0.1f, 1.0f}, {0.0f, 1.0f}},

        // Top Face (Y = +0.7) -> Normal (0, 1, 0), Color: Magenta
        {{-0.7f,  0.7f,  0.7f}, {0.0f, 1.0f, 0.0f}, {0.9f, 0.3f, 0.9f, 1.0f}, {0.0f, 0.0f}},
        {{ 0.7f,  0.7f,  0.7f}, {0.0f, 1.0f, 0.0f}, {0.9f, 0.3f, 0.9f, 1.0f}, {1.0f, 0.0f}},
        {{ 0.7f,  0.7f, -0.7f}, {0.0f, 1.0f, 0.0f}, {0.9f, 0.3f, 0.9f, 1.0f}, {1.0f, 1.0f}},
        {{-0.7f,  0.7f, -0.7f}, {0.0f, 1.0f, 0.0f}, {0.9f, 0.3f, 0.9f, 1.0f}, {0.0f, 1.0f}},

        // Bottom Face (Y = -0.7) -> Normal (0, -1, 0), Color: Cyan
        {{-0.7f, -0.7f, -0.7f}, {0.0f, -1.0f, 0.0f}, {0.2f, 0.9f, 0.9f, 1.0f}, {0.0f, 0.0f}},
        {{ 0.7f, -0.7f, -0.7f}, {0.0f, -1.0f, 0.0f}, {0.2f, 0.9f, 0.9f, 1.0f}, {1.0f, 0.0f}},
        {{ 0.7f, -0.7f,  0.7f}, {0.0f, -1.0f, 0.0f}, {0.2f, 0.9f, 0.9f, 1.0f}, {1.0f, 1.0f}},
        {{-0.7f, -0.7f,  0.7f}, {0.0f, -1.0f, 0.0f}, {0.2f, 0.9f, 0.9f, 1.0f}, {0.0f, 1.0f}}
    };

    Triangle indices[] = {
        {0, 1, 2}, {0, 2, 3},
        {4, 5, 6}, {4, 6, 7},
        {8, 9, 10}, {8, 10, 11},
        {12, 13, 14}, {12, 14, 15},
        {16, 17, 18}, {16, 18, 19},
        {20, 21, 22}, {20, 22, 23}
    };
    UINT32 IndexCount = (sizeof(indices) / sizeof(Triangle)) * 2;

    mGOP3D->GpuSetMode(mGOP3D, 1);

    VRAMADDR hVBO = GPU_NULL_ADDR, hIBO = GPU_NULL_ADDR, hVS = GPU_NULL_ADDR, hFS = GPU_NULL_ADDR, hMVP = GPU_NULL_ADDR;

    mGOP3D->GpuCmdBegin(mGOP3D);
    mGOP3D->GpuCmdTransferBuffer(mGOP3D, Gop3dBufferTypeVertex, vertices, sizeof(vertices), &hVBO);
    mGOP3D->GpuCmdTransferBuffer(mGOP3D, Gop3dBufferTypeIndex, indices, sizeof(indices), &hIBO);
    mGOP3D->GpuCmdTransferBuffer(mGOP3D, Gop3dBufferTypeShaderCode, bin_phong_vs, sizeof(bin_phong_vs), &hVS);
    mGOP3D->GpuCmdTransferBuffer(mGOP3D, Gop3dBufferTypeShaderCode, bin_phong_fs, sizeof(bin_phong_fs), &hFS);
    mGOP3D->GpuCmdEnd(mGOP3D);
    mGOP3D->GpuSubmitCmd(mGOP3D);

    Print(L"Rendering Blinn-Phong Lit 3D Cube with Normals... Press Key to Exit.\n");

    FpsCounterStart();
    mTimerInit = FALSE;

    while (gST->ConIn->ReadKeyStroke(gST->ConIn, &Key) == EFI_NOT_READY) {
        float time;
        GetTimeSeconds(&time);

        float rotation_period = 3.0f;
        float angle = (2.0f * PI * time) / rotation_period;

        Mat4 ry, rx, trans, proj;
        Mat4 model, mvp;

        Mat4_RotateY(angle, &ry);
        Mat4_RotateX(angle * 0.7f, &rx);
        Mat4_Translate(0.0f, 0.0f, 4.0f, &trans);
        Mat4_Perspective(PI / 3.0f, 640.0f / 480.0f, 1.0f, 10.0f, &proj);

        Mat4_Mul(&ry, &rx, &model);
        Mat4_Mul(&trans, &model, &model);
        Mat4_Mul(&proj, &model, &mvp);

        SimtMat4UBO simt_mvp;
        Mat4_ToSimtUBO(&mvp, &simt_mvp);

        mGOP3D->GpuCmdBegin(mGOP3D);

        if (hMVP == GPU_NULL_ADDR) {
            mGOP3D->GpuCmdTransferBuffer(mGOP3D, Gop3dBufferTypeUniform, &simt_mvp, sizeof(SimtMat4UBO), &hMVP);
        } else {
            mGOP3D->GpuCmdUpdateBuffer(mGOP3D, Gop3dBufferTypeUniform, &simt_mvp, sizeof(SimtMat4UBO), &hMVP);
        }

        mGOP3D->GpuCmdClearFrame(mGOP3D, 0xFF121218);

        mGOP3D->GpuCmdBindVertShader(mGOP3D, hVS, sizeof(bin_phong_vs));
        mGOP3D->GpuCmdBindFragShader(mGOP3D, hFS, sizeof(bin_phong_fs));
        mGOP3D->GpuCmdBindVBO(mGOP3D, hVBO, 24);
        mGOP3D->GpuCmdBindIBO(mGOP3D, hIBO, 12);

        // Attribute 0: Position (3 floats)
        mGOP3D->GpuCmdVertexAttribPointer(mGOP3D, 0, 3, Gop3dAttribFloat, FALSE, sizeof(PhongVertex), (UINT32)OFFSET_OF(PhongVertex, Position));
        mGOP3D->GpuCmdEnableVertexAttribArray(mGOP3D, 0);

        // Attribute 1: Normal (3 floats)
        mGOP3D->GpuCmdVertexAttribPointer(mGOP3D, 1, 3, Gop3dAttribFloat, FALSE, sizeof(PhongVertex), (UINT32)OFFSET_OF(PhongVertex, Normal));
        mGOP3D->GpuCmdEnableVertexAttribArray(mGOP3D, 1);

        // Attribute 2: Color (4 floats)
        mGOP3D->GpuCmdVertexAttribPointer(mGOP3D, 2, 4, Gop3dAttribFloat, FALSE, sizeof(PhongVertex), (UINT32)OFFSET_OF(PhongVertex, Color));
        mGOP3D->GpuCmdEnableVertexAttribArray(mGOP3D, 2);

        // Attribute 3: TexCoord (2 floats)
        mGOP3D->GpuCmdVertexAttribPointer(mGOP3D, 3, 2, Gop3dAttribFloat, FALSE, sizeof(PhongVertex), (UINT32)OFFSET_OF(PhongVertex, TexCoord));
        mGOP3D->GpuCmdEnableVertexAttribArray(mGOP3D, 3);

        mGOP3D->GpuCmdBindUBO(mGOP3D, hMVP, sizeof(SimtMat4UBO));
        mGOP3D->GpuCmdDraw(mGOP3D, Gop3dTopologyTriangles, IndexCount);

        mGOP3D->GpuCmdEnd(mGOP3D);
        mGOP3D->GpuPresent(mGOP3D);

        FpsCounterTick();
    }

    FpsCounterStop();
    mGOP3D->GpuCmdSync(mGOP3D);

    mGOP3D->GpuFreeBuffer(mGOP3D, &hVBO);
    mGOP3D->GpuFreeBuffer(mGOP3D, &hIBO);
    mGOP3D->GpuFreeBuffer(mGOP3D, &hFS);
    mGOP3D->GpuFreeBuffer(mGOP3D, &hVS);
    mGOP3D->GpuFreeBuffer(mGOP3D, &hMVP);

    mGOP3D->GpuSetMode(mGOP3D, 0);

    FpsCounterShowStats();
}


#define TORUS_RINGS  32
#define TORUS_SIDES  16
#define TORUS_NUM_VERTICES ((TORUS_RINGS + 1) * (TORUS_SIDES + 1))
#define TORUS_NUM_TRIS     (TORUS_RINGS * TORUS_SIDES * 2)

// Combined UBO: MVP + Model + LightPos + ViewPos
// In SIMT layout, each scalar float is broadcast to 16 lanes
typedef struct {
    float data[(16 + 16 + 4 + 4) * 16];  // 40 floats * 16 lanes = 640 floats = 2560 bytes
} TorusUBO;

STATIC void TorusUBO_Pack(
    Mat4   *mvp,
    Mat4   *model,
    float   lightX, float lightY, float lightZ,
    float   viewX,  float viewY,  float viewZ,
    TorusUBO *ubo
)
{
    int idx = 0;

    // Pack MVP matrix (mat4 = 4 columns x 4 rows, each broadcast to 16 lanes)
    for (int col = 0; col < 4; col++) {
        for (int row = 0; row < 4; row++) {
            float value = mvp->m[row][col];
            for (int lane = 0; lane < 16; lane++) {
                ubo->data[idx++] = value;
            }
        }
    }

    // Pack Model matrix
    for (int col = 0; col < 4; col++) {
        for (int row = 0; row < 4; row++) {
            float value = model->m[row][col];
            for (int lane = 0; lane < 16; lane++) {
                ubo->data[idx++] = value;
            }
        }
    }

    // Pack lightPos (vec4, w = 0)
    float lightVec[4] = { lightX, lightY, lightZ, 0.0f };
    for (int c = 0; c < 4; c++) {
        for (int lane = 0; lane < 16; lane++) {
            ubo->data[idx++] = lightVec[c];
        }
    }

    // Pack viewPos (vec4, w = 0)
    float viewVec[4] = { viewX, viewY, viewZ, 0.0f };
    for (int c = 0; c < 4; c++) {
        for (int lane = 0; lane < 16; lane++) {
            ubo->data[idx++] = viewVec[c];
        }
    }
}

VOID TestTorusPhongSimt(VOID)
{
    EFI_INPUT_KEY Key;

    #include "torus_vs.h"
    #include "torus_fs.h"

    // Torus vertex: Position (3 floats), Normal (3 floats), Color (3 floats)
    typedef struct {
        float Position[3];
        float Normal[3];
        float Color[3];
    } TorusVertex;

    // Generate torus mesh
    TorusVertex torusVerts[TORUS_NUM_VERTICES];
    Triangle    torusIndices[TORUS_NUM_TRIS];

    float R = 1.0f;  // Major radius
    float r = 0.4f;  // Minor radius

    int vIdx = 0;
    for (int ring = 0; ring <= TORUS_RINGS; ring++) {
        float u = (float)ring / TORUS_RINGS * 2.0f * PI;
        float cu, su;
        Cos(u, &cu);
        Sin(u, &su);

        for (int side = 0; side <= TORUS_SIDES; side++) {
            float v = (float)side / TORUS_SIDES * 2.0f * PI;
            float cv, sv;
            Cos(v, &cv);
            Sin(v, &sv);

            // Position
            torusVerts[vIdx].Position[0] = (R + r * cv) * cu;
            torusVerts[vIdx].Position[1] = r * sv;
            torusVerts[vIdx].Position[2] = (R + r * cv) * su;

            // Normal
            torusVerts[vIdx].Normal[0] = cv * cu;
            torusVerts[vIdx].Normal[1] = sv;
            torusVerts[vIdx].Normal[2] = cv * su;

            // Color — vivid rainbow based on ring angle, modulated by tube angle
            // HSV-to-RGB approximation: hue = u, saturation = 1, value = 0.7 + 0.3*cv
            float hue = (float)ring / TORUS_RINGS * 6.0f;  // 0..6 for full rainbow
            int hi = (int)hue % 6;
            float frac = hue - (int)hue;
            float r2 = 0.0f, g2 = 0.0f, b2 = 0.0f;
            switch (hi) {
                case 0: r2 = 1.0f;   g2 = frac;  b2 = 0.0f;   break;
                case 1: r2 = 1.0f-frac; g2 = 1.0f; b2 = 0.0f; break;
                case 2: r2 = 0.0f;   g2 = 1.0f;  b2 = frac;   break;
                case 3: r2 = 0.0f;   g2 = 1.0f-frac; b2 = 1.0f; break;
                case 4: r2 = frac;   g2 = 0.0f;  b2 = 1.0f;   break;
                case 5: r2 = 1.0f;   g2 = 0.0f;  b2 = 1.0f-frac; break;
            }
            torusVerts[vIdx].Color[0] = r2;
            torusVerts[vIdx].Color[1] = g2;
            torusVerts[vIdx].Color[2] = b2;

            vIdx++;
        }
    }

    int iIdx = 0;
    for (int ring = 0; ring < TORUS_RINGS; ring++) {
        for (int side = 0; side < TORUS_SIDES; side++) {
            int current = ring * (TORUS_SIDES + 1) + side;
            int next = current + TORUS_SIDES + 1;

            torusIndices[iIdx].a = current;
            torusIndices[iIdx].b = next;
            torusIndices[iIdx].c = current + 1;
            iIdx++;

            torusIndices[iIdx].a = current + 1;
            torusIndices[iIdx].b = next;
            torusIndices[iIdx].c = next + 1;
            iIdx++;
        }
    }

    UINT32 IndexCount = TORUS_NUM_TRIS * 2;  // Triangle count * 2 for the draw API

    mGOP3D->GpuSetMode(mGOP3D, 1);

    VRAMADDR hVBO = GPU_NULL_ADDR, hIBO = GPU_NULL_ADDR;
    VRAMADDR hVS  = GPU_NULL_ADDR, hFS  = GPU_NULL_ADDR;
    VRAMADDR hUBO = GPU_NULL_ADDR;

    mGOP3D->GpuCmdBegin(mGOP3D);
    mGOP3D->GpuCmdTransferBuffer(mGOP3D, Gop3dBufferTypeVertex, torusVerts, sizeof(torusVerts), &hVBO);
    mGOP3D->GpuCmdTransferBuffer(mGOP3D, Gop3dBufferTypeIndex,  torusIndices, sizeof(torusIndices), &hIBO);
    mGOP3D->GpuCmdTransferBuffer(mGOP3D, Gop3dBufferTypeShaderCode, bin_torus_vs, sizeof(bin_torus_vs), &hVS);
    mGOP3D->GpuCmdTransferBuffer(mGOP3D, Gop3dBufferTypeShaderCode, bin_torus_fs, sizeof(bin_torus_fs), &hFS);
    mGOP3D->GpuCmdEnd(mGOP3D);
    mGOP3D->GpuSubmitCmd(mGOP3D);

    Print(L"Rendering Blinn-Phong Lit 3D Torus... Press Key to Exit.\n");

    FpsCounterStart();
    mTimerInit = FALSE;

    while (gST->ConIn->ReadKeyStroke(gST->ConIn, &Key) == EFI_NOT_READY) {
        float time;
        GetTimeSeconds(&time);

        float rotation_period = 3.0f;
        float angle = (2.0f * PI * time) / rotation_period;

        Mat4 ry, rx, trans, proj;
        Mat4 model, view_model, mvp;

        Mat4_RotateY(angle, &ry);
        Mat4_RotateX(angle * 0.8f, &rx);
        Mat4_Translate(0.0f, 0.0f, 4.0f, &trans);
        Mat4_Perspective(PI / 4.0f, 640.0f / 480.0f, 0.1f, 100.0f, &proj);

        // model = RotY * RotX
        Mat4_Mul(&ry, &rx, &model);
        // view_model = translate * model
        Mat4_Mul(&trans, &model, &view_model);
        // mvp = proj * view_model
        Mat4_Mul(&proj, &view_model, &mvp);

        // Dynamic light orbiting the torus
        float lightSin, lightCos;
        Sin(time, &lightSin);
        Cos(time, &lightCos);

        TorusUBO ubo;
        TorusUBO_Pack(
            &mvp, &model,
            3.0f * lightCos, 3.0f, 3.0f * lightSin,  // lightPos
            0.0f, 0.0f, 8.5f,                         // viewPos (camera)
            &ubo
        );

        mGOP3D->GpuCmdBegin(mGOP3D);

        if (hUBO == GPU_NULL_ADDR) {
            mGOP3D->GpuCmdTransferBuffer(mGOP3D, Gop3dBufferTypeUniform, &ubo, sizeof(TorusUBO), &hUBO);
        } else {
            mGOP3D->GpuCmdUpdateBuffer(mGOP3D, Gop3dBufferTypeUniform, &ubo, sizeof(TorusUBO), &hUBO);
        }

        mGOP3D->GpuCmdClearFrame(mGOP3D, 0xFF14141E);

        mGOP3D->GpuCmdBindVertShader(mGOP3D, hVS, sizeof(bin_torus_vs));
        mGOP3D->GpuCmdBindFragShader(mGOP3D, hFS, sizeof(bin_torus_fs));
        mGOP3D->GpuCmdBindVBO(mGOP3D, hVBO, TORUS_NUM_VERTICES);
        mGOP3D->GpuCmdBindIBO(mGOP3D, hIBO, TORUS_NUM_TRIS);

        // Attribute 0: Position (3 floats)
        mGOP3D->GpuCmdVertexAttribPointer(mGOP3D, 0, 3, Gop3dAttribFloat, FALSE, sizeof(TorusVertex), (UINT32)OFFSET_OF(TorusVertex, Position));
        mGOP3D->GpuCmdEnableVertexAttribArray(mGOP3D, 0);

        // Attribute 1: Normal (3 floats)
        mGOP3D->GpuCmdVertexAttribPointer(mGOP3D, 1, 3, Gop3dAttribFloat, FALSE, sizeof(TorusVertex), (UINT32)OFFSET_OF(TorusVertex, Normal));
        mGOP3D->GpuCmdEnableVertexAttribArray(mGOP3D, 1);

        // Attribute 2: Color (3 floats)
        mGOP3D->GpuCmdVertexAttribPointer(mGOP3D, 2, 3, Gop3dAttribFloat, FALSE, sizeof(TorusVertex), (UINT32)OFFSET_OF(TorusVertex, Color));
        mGOP3D->GpuCmdEnableVertexAttribArray(mGOP3D, 2);

        // Disable unused attributes
        mGOP3D->GpuCmdDisableVertexAttribArray(mGOP3D, 3);

        mGOP3D->GpuCmdBindUBO(mGOP3D, hUBO, sizeof(TorusUBO));
        mGOP3D->GpuCmdDraw(mGOP3D, Gop3dTopologyTriangles, IndexCount);

        mGOP3D->GpuCmdEnd(mGOP3D);
        mGOP3D->GpuPresent(mGOP3D);

        FpsCounterTick();
    }

    FpsCounterStop();
    mGOP3D->GpuCmdSync(mGOP3D);

    mGOP3D->GpuFreeBuffer(mGOP3D, &hVBO);
    mGOP3D->GpuFreeBuffer(mGOP3D, &hIBO);
    mGOP3D->GpuFreeBuffer(mGOP3D, &hFS);
    mGOP3D->GpuFreeBuffer(mGOP3D, &hVS);
    mGOP3D->GpuFreeBuffer(mGOP3D, &hUBO);

    mGOP3D->GpuSetMode(mGOP3D, 0);

    FpsCounterShowStats();
}

typedef struct {
    float Position[3];
    float Normal[3];
    float Color[3];
} TorusDepthVertex;

STATIC
VOID
GenerateTorusMesh(
    OUT TorusDepthVertex *TorusVerts,
    OUT Triangle         *TorusIndices
)
{
    float R = 1.0f;  // Major radius
    float r = 0.4f;  // Minor radius

    int vIdx = 0;
    for (int ring = 0; ring <= TORUS_RINGS; ring++) {
        float u = (float)ring / TORUS_RINGS * 2.0f * PI;
        float cu, su;
        Cos(u, &cu);
        Sin(u, &su);

        for (int side = 0; side <= TORUS_SIDES; side++) {
            float v = (float)side / TORUS_SIDES * 2.0f * PI;
            float cv, sv;
            Cos(v, &cv);
            Sin(v, &sv);

            TorusVerts[vIdx].Position[0] = (R + r * cv) * cu;
            TorusVerts[vIdx].Position[1] = r * sv;
            TorusVerts[vIdx].Position[2] = (R + r * cv) * su;

            TorusVerts[vIdx].Normal[0] = cv * cu;
            TorusVerts[vIdx].Normal[1] = sv;
            TorusVerts[vIdx].Normal[2] = cv * su;

            float hue = (float)ring / TORUS_RINGS * 6.0f;
            int hi = (int)hue % 6;
            float frac = hue - (int)hue;
            float r2 = 0.0f, g2 = 0.0f, b2 = 0.0f;
            switch (hi) {
                case 0: r2 = 1.0f;      g2 = frac;      b2 = 0.0f;      break;
                case 1: r2 = 1.0f-frac; g2 = 1.0f;      b2 = 0.0f;      break;
                case 2: r2 = 0.0f;      g2 = 1.0f;      b2 = frac;      break;
                case 3: r2 = 0.0f;      g2 = 1.0f-frac; b2 = 1.0f;      break;
                case 4: r2 = frac;      g2 = 0.0f;      b2 = 1.0f;      break;
                case 5: r2 = 1.0f;      g2 = 0.0f;      b2 = 1.0f-frac; break;
            }
            TorusVerts[vIdx].Color[0] = r2;
            TorusVerts[vIdx].Color[1] = g2;
            TorusVerts[vIdx].Color[2] = b2;

            vIdx++;
        }
    }

    int iIdx = 0;
    for (int ring = 0; ring < TORUS_RINGS; ring++) {
        for (int side = 0; side < TORUS_SIDES; side++) {
            int current = ring * (TORUS_SIDES + 1) + side;
            int next = current + TORUS_SIDES + 1;

            TorusIndices[iIdx].a = current;
            TorusIndices[iIdx].b = next;
            TorusIndices[iIdx].c = current + 1;
            iIdx++;

            TorusIndices[iIdx].a = current + 1;
            TorusIndices[iIdx].b = next;
            TorusIndices[iIdx].c = next + 1;
            iIdx++;
        }
    }
}

STATIC
VOID
BuildTorusFrameUBO(
    IN  float     Time,
    OUT TorusUBO *Ubo
)
{
    float rotation_period = 3.0f;
    float angle = (2.0f * PI * Time) / rotation_period;

    Mat4 ry, rx, trans, proj;
    Mat4 model, view_model, mvp;

    Mat4_RotateY(angle, &ry);
    Mat4_RotateX(angle * 0.8f, &rx);
    Mat4_Translate(0.0f, 0.0f, 4.0f, &trans);
    Mat4_Perspective(PI / 4.0f, 640.0f / 480.0f, 0.1f, 100.0f, &proj);

    Mat4_Mul(&ry, &rx, &model);
    Mat4_Mul(&trans, &model, &view_model);
    Mat4_Mul(&proj, &view_model, &mvp);

    float lightSin, lightCos;
    Sin(Time, &lightSin);
    Cos(Time, &lightCos);

    TorusUBO_Pack(
        &mvp, &model,
        3.0f * lightCos, 3.0f, 3.0f * lightSin,  // lightPos
        0.0f, 0.0f, 8.5f,                         // viewPos (camera)
        Ubo
    );
}

STATIC
EFI_STATUS
FindArekZBufferAddr(
    OUT VRAMADDR *ZBufferAddr
)
{
    EFI_STATUS Status;
    EFI_HANDLE *Handles = NULL;
    UINTN HandleCount = 0;

    if (ZBufferAddr == NULL) {
        return EFI_INVALID_PARAMETER;
    }
    *ZBufferAddr = GPU_NULL_ADDR;

    Status = gBS->LocateHandleBuffer(
        ByProtocol,
        &gEfiPciIoProtocolGuid,
        NULL,
        &HandleCount,
        &Handles
    );
    if (EFI_ERROR(Status)) {
        return Status;
    }

    EFI_STATUS Result = EFI_NOT_FOUND;
    for (UINTN i = 0; i < HandleCount; i++) {
        EFI_PCI_IO_PROTOCOL *PciIo = NULL;
        Status = gBS->HandleProtocol(Handles[i], &gEfiPciIoProtocolGuid, (VOID **)&PciIo);
        if (EFI_ERROR(Status) || PciIo == NULL) {
            continue;
        }

        UINT16 VendorId = 0;
        UINT16 DeviceId = 0;
        PciIo->Pci.Read(PciIo, EfiPciIoWidthUint16, PCI_VENDOR_ID_OFFSET, 1, &VendorId);
        PciIo->Pci.Read(PciIo, EfiPciIoWidthUint16, PCI_DEVICE_ID_OFFSET, 1, &DeviceId);

        if (VendorId == 0x6969 && DeviceId == 0x2137) {
            UINT32 Addr = 0;
            Status = PciIo->Mem.Read(PciIo, EfiPciIoWidthUint32, 0, 0x2C, 1, &Addr);
            if (!EFI_ERROR(Status) && Addr != 0) {
                *ZBufferAddr = (VRAMADDR)Addr;
                Result = EFI_SUCCESS;
            }
            break;
        }
    }

    if (Handles != NULL) {
        FreePool(Handles);
    }
    return Result;
}

STATIC
VOID
ConvertDepthBufferToBgra(
    IN  CONST float *DepthBuf,
    OUT UINT32      *BgraBuf,
    IN  UINT32       PixelCount
)
{
    // Fixed depth normalization window avoids per-frame palette shifts from
    // outlier edge depths entering/leaving view.
    const float MinZ = 0.960f;
    const float MaxZ = 0.982f;
    const float Range = MaxZ - MinZ;

    for (UINT32 i = 0; i < PixelCount; i++) {
        float z = DepthBuf[i];
        if (!(z == z && z < 1e6f)) {
            BgraBuf[i] = 0xFF000000u;
            continue;
        }

        float t = (z - MinZ) / Range;
        if (t < 0.0f) t = 0.0f;
        if (t > 1.0f) t = 1.0f;

        UINT8 Gray = (UINT8)((1.0f - t) * 255.0f + 0.5f);
        BgraBuf[i] = 0xFF000000u | ((UINT32)Gray << 16) | ((UINT32)Gray << 8) | (UINT32)Gray;
    }
}

VOID TestDepthBufferView(VOID)
{
    EFI_INPUT_KEY Key;
    VRAMADDR ZBufferAddr = GPU_NULL_ADDR;
    GOP_3D_FRAMEBUFFER RenderFb;
    GOP_3D_FRAMEBUFFER DepthFb;
    UINT32 Width = mGraphicsOutput->Mode->Info->HorizontalResolution;
    UINT32 Height = mGraphicsOutput->Mode->Info->VerticalResolution;
    UINT32 PixelCount = Width * Height;
    UINT32 PixelBytes = PixelCount * sizeof(UINT32);

    ZeroMem(&RenderFb, sizeof(RenderFb));
    ZeroMem(&DepthFb, sizeof(DepthFb));

    EFI_STATUS Status = FindArekZBufferAddr(&ZBufferAddr);
    if (EFI_ERROR(Status) || ZBufferAddr == GPU_NULL_ADDR) {
        Print(L"Failed to read REG_ZBUFFER_ADDR: %r\n", Status);
        return;
    }

    float *DepthHostBuf = AllocatePool(PixelBytes);
    UINT32 *DepthColorBuf = AllocatePool(PixelBytes);
    if (DepthHostBuf == NULL || DepthColorBuf == NULL) {
        Print(L"Failed to allocate host depth visualization buffers\n");
        if (DepthHostBuf != NULL) FreePool(DepthHostBuf);
        if (DepthColorBuf != NULL) FreePool(DepthColorBuf);
        return;
    }

    #include "torus_vs.h"
    #include "torus_fs.h"

    TorusDepthVertex torusVerts[TORUS_NUM_VERTICES];
    Triangle         torusIndices[TORUS_NUM_TRIS];
    GenerateTorusMesh(torusVerts, torusIndices);

    UINT32 IndexCount = TORUS_NUM_TRIS * 2;  // Triangle count * 2 for the draw API

    mGOP3D->GpuSetMode(mGOP3D, 1);

    Status = mGOP3D->GpuCreateFramebuffer(mGOP3D, &RenderFb);
    if (!EFI_ERROR(Status)) {
        Status = mGOP3D->GpuCreateFramebuffer(mGOP3D, &DepthFb);
    }
    if (EFI_ERROR(Status)) {
        Print(L"Failed to create offscreen/depth framebuffers: %r\n", Status);
        if (RenderFb.Image.Addr != GPU_NULL_ADDR) {
            mGOP3D->GpuDestroyFramebuffer(mGOP3D, &RenderFb);
        }
        if (DepthFb.Image.Addr != GPU_NULL_ADDR) {
            mGOP3D->GpuDestroyFramebuffer(mGOP3D, &DepthFb);
        }
        FreePool(DepthHostBuf);
        FreePool(DepthColorBuf);
        mGOP3D->GpuSetMode(mGOP3D, 0);
        return;
    }

    VRAMADDR hVBO = GPU_NULL_ADDR, hIBO = GPU_NULL_ADDR;
    VRAMADDR hVS  = GPU_NULL_ADDR, hFS  = GPU_NULL_ADDR;
    VRAMADDR hUBO = GPU_NULL_ADDR;

    mGOP3D->GpuCmdBegin(mGOP3D);
    mGOP3D->GpuCmdTransferBuffer(mGOP3D, Gop3dBufferTypeVertex, torusVerts, sizeof(torusVerts), &hVBO);
    mGOP3D->GpuCmdTransferBuffer(mGOP3D, Gop3dBufferTypeIndex,  torusIndices, sizeof(torusIndices), &hIBO);
    mGOP3D->GpuCmdTransferBuffer(mGOP3D, Gop3dBufferTypeShaderCode, bin_torus_vs, sizeof(bin_torus_vs), &hVS);
    mGOP3D->GpuCmdTransferBuffer(mGOP3D, Gop3dBufferTypeShaderCode, bin_torus_fs, sizeof(bin_torus_fs), &hFS);
    mGOP3D->GpuCmdEnd(mGOP3D);
    mGOP3D->GpuSubmitCmd(mGOP3D);
    mGOP3D->GpuCmdSync(mGOP3D);

    Print(L"Rendering 3D Torus Depth Buffer (Z-Buffer) as Display Target... Press Key to Exit.\n");

    FpsCounterStart();
    mTimerInit = FALSE;

    while (gST->ConIn->ReadKeyStroke(gST->ConIn, &Key) == EFI_NOT_READY) {
        float time;
        GetTimeSeconds(&time);

        TorusUBO ubo;
        BuildTorusFrameUBO(time, &ubo);

        mGOP3D->GpuCmdBegin(mGOP3D);
        mGOP3D->GpuCmdSetRenderFrameBuffer(mGOP3D, &RenderFb);

        if (hUBO == GPU_NULL_ADDR) {
            mGOP3D->GpuCmdTransferBuffer(mGOP3D, Gop3dBufferTypeUniform, &ubo, sizeof(TorusUBO), &hUBO);
        } else {
            mGOP3D->GpuCmdUpdateBuffer(mGOP3D, Gop3dBufferTypeUniform, &ubo, sizeof(TorusUBO), &hUBO);
        }

        mGOP3D->GpuCmdClearFrame(mGOP3D, 0xFF14141E);

        mGOP3D->GpuCmdBindVertShader(mGOP3D, hVS, sizeof(bin_torus_vs));
        mGOP3D->GpuCmdBindFragShader(mGOP3D, hFS, sizeof(bin_torus_fs));
        mGOP3D->GpuCmdBindVBO(mGOP3D, hVBO, TORUS_NUM_VERTICES);
        mGOP3D->GpuCmdBindIBO(mGOP3D, hIBO, TORUS_NUM_TRIS);

        mGOP3D->GpuCmdVertexAttribPointer(mGOP3D, 0, 3, Gop3dAttribFloat, FALSE, sizeof(TorusDepthVertex), (UINT32)OFFSET_OF(TorusDepthVertex, Position));
        mGOP3D->GpuCmdEnableVertexAttribArray(mGOP3D, 0);

        mGOP3D->GpuCmdVertexAttribPointer(mGOP3D, 1, 3, Gop3dAttribFloat, FALSE, sizeof(TorusDepthVertex), (UINT32)OFFSET_OF(TorusDepthVertex, Normal));
        mGOP3D->GpuCmdEnableVertexAttribArray(mGOP3D, 1);

        mGOP3D->GpuCmdVertexAttribPointer(mGOP3D, 2, 3, Gop3dAttribFloat, FALSE, sizeof(TorusDepthVertex), (UINT32)OFFSET_OF(TorusDepthVertex, Color));
        mGOP3D->GpuCmdEnableVertexAttribArray(mGOP3D, 2);

        mGOP3D->GpuCmdDisableVertexAttribArray(mGOP3D, 3);

        mGOP3D->GpuCmdBindUBO(mGOP3D, hUBO, sizeof(TorusUBO));
        mGOP3D->GpuCmdDraw(mGOP3D, Gop3dTopologyTriangles, IndexCount);

        mGOP3D->GpuCmdEnd(mGOP3D);
        mGOP3D->GpuSubmitCmd(mGOP3D);
        mGOP3D->GpuCmdSync(mGOP3D);

        mGOP3D->GpuCmdReadBuffer(mGOP3D, ZBufferAddr, DepthHostBuf, PixelBytes);
        ConvertDepthBufferToBgra(DepthHostBuf, DepthColorBuf, PixelCount);

        mGOP3D->GpuCmdBegin(mGOP3D);
        mGOP3D->GpuCmdUpdateBuffer(mGOP3D, Gop3dBufferTypeUniform, DepthColorBuf, PixelBytes, &DepthFb.Image.Addr);
        mGOP3D->GpuCmdSetDisplayFrameBuffer(mGOP3D, &DepthFb);
        mGOP3D->GpuCmdEnd(mGOP3D);
        mGOP3D->GpuPresent(mGOP3D);
        mGOP3D->GpuCmdSync(mGOP3D);

        FpsCounterTick();
    }

    FpsCounterStop();
    mGOP3D->GpuCmdSync(mGOP3D);

    mGOP3D->GpuFreeBuffer(mGOP3D, &hVBO);
    mGOP3D->GpuFreeBuffer(mGOP3D, &hIBO);
    mGOP3D->GpuFreeBuffer(mGOP3D, &hFS);
    mGOP3D->GpuFreeBuffer(mGOP3D, &hVS);
    mGOP3D->GpuFreeBuffer(mGOP3D, &hUBO);

    mGOP3D->GpuDestroyFramebuffer(mGOP3D, &RenderFb);
    mGOP3D->GpuDestroyFramebuffer(mGOP3D, &DepthFb);
    FreePool(DepthHostBuf);
    FreePool(DepthColorBuf);

    mGOP3D->GpuSetMode(mGOP3D, 0);

    FpsCounterShowStats();
}

#include "guest_room_model.h"

VOID TestGuestRoomObj(VOID)
{
    EFI_INPUT_KEY Key;

    #include "torus_vs.h"
    #include "torus_fs.h"

    UINT32 IndexCount = GUEST_ROOM_NUM_TRIS * 3;

    mGOP3D->GpuSetMode(mGOP3D, 1);

    VRAMADDR hVBO = GPU_NULL_ADDR, hIBO = GPU_NULL_ADDR;
    VRAMADDR hVS  = GPU_NULL_ADDR, hFS  = GPU_NULL_ADDR;
    VRAMADDR hUBO = GPU_NULL_ADDR;

    mGOP3D->GpuCmdBegin(mGOP3D);
    mGOP3D->GpuCmdTransferBuffer(mGOP3D, Gop3dBufferTypeVertex, (VOID *)gGuestRoomVerts, sizeof(gGuestRoomVerts), &hVBO);
    mGOP3D->GpuCmdTransferBuffer(mGOP3D, Gop3dBufferTypeIndex,  (VOID *)gGuestRoomTris,  sizeof(gGuestRoomTris),  &hIBO);
    mGOP3D->GpuCmdTransferBuffer(mGOP3D, Gop3dBufferTypeShaderCode, bin_torus_vs, sizeof(bin_torus_vs), &hVS);
    mGOP3D->GpuCmdTransferBuffer(mGOP3D, Gop3dBufferTypeShaderCode, bin_torus_fs, sizeof(bin_torus_fs), &hFS);
    mGOP3D->GpuCmdEnd(mGOP3D);
    mGOP3D->GpuSubmitCmd(mGOP3D);

    Print(L"Rendering Guest Room OBJ Scene (%d verts, %d tris)... Press Key to Exit.\n",
          GUEST_ROOM_NUM_VERTICES, GUEST_ROOM_NUM_TRIS);

    FpsCounterStart();
    mTimerInit = FALSE;

    while (gST->ConIn->ReadKeyStroke(gST->ConIn, &Key) == EFI_NOT_READY) {
        float time;
        GetTimeSeconds(&time);

        float sway;
        Sin(time * 0.8f, &sway);
        float angleY = (135.0f + 30.0f * sway) * (PI / 180.0f);
        float angleX = -24.0f * (PI / 180.0f);

        Mat4 center, ry, rx, trans, proj;
        Mat4 tmp, model, view_model, mvp;

        Mat4_Translate(0.0f, -1.3f, 0.0f, &center);
        Mat4_RotateY(angleY, &ry);
        Mat4_RotateX(angleX, &rx);
        Mat4_Translate(0.0f, 0.0f, 19.0f, &trans);
        Mat4_Perspective(PI / 4.0f, 640.0f / 480.0f, 12.0f, 45.0f, &proj);

        Mat4_Mul(&ry, &center, &tmp);
        Mat4_Mul(&rx, &tmp, &model);
        Mat4_Mul(&trans, &model, &view_model);
        Mat4_Mul(&proj, &view_model, &mvp);

        float lightSin, lightCos;
        Sin(time, &lightSin);
        Cos(time, &lightCos);

        TorusUBO ubo;
        TorusUBO_Pack(
            &mvp, &model,
            4.0f * lightCos, 6.0f, -10.0f + 3.0f * lightSin,
            0.0f, 0.0f, -19.0f,
            &ubo
        );

        mGOP3D->GpuCmdBegin(mGOP3D);

        if (hUBO == GPU_NULL_ADDR) {
            mGOP3D->GpuCmdTransferBuffer(mGOP3D, Gop3dBufferTypeUniform, &ubo, sizeof(TorusUBO), &hUBO);
        } else {
            mGOP3D->GpuCmdUpdateBuffer(mGOP3D, Gop3dBufferTypeUniform, &ubo, sizeof(TorusUBO), &hUBO);
        }

        mGOP3D->GpuCmdClearFrame(mGOP3D, 0xFF14141E);

        mGOP3D->GpuCmdBindVertShader(mGOP3D, hVS, sizeof(bin_torus_vs));
        mGOP3D->GpuCmdBindFragShader(mGOP3D, hFS, sizeof(bin_torus_fs));
        mGOP3D->GpuCmdBindVBO(mGOP3D, hVBO, GUEST_ROOM_NUM_VERTICES);
        mGOP3D->GpuCmdBindIBO(mGOP3D, hIBO, GUEST_ROOM_NUM_TRIS);

        mGOP3D->GpuCmdVertexAttribPointer(mGOP3D, 0, 3, Gop3dAttribFloat, FALSE, sizeof(GuestRoomVertex), (UINT32)OFFSET_OF(GuestRoomVertex, Position));
        mGOP3D->GpuCmdEnableVertexAttribArray(mGOP3D, 0);

        mGOP3D->GpuCmdVertexAttribPointer(mGOP3D, 1, 3, Gop3dAttribFloat, FALSE, sizeof(GuestRoomVertex), (UINT32)OFFSET_OF(GuestRoomVertex, Normal));
        mGOP3D->GpuCmdEnableVertexAttribArray(mGOP3D, 1);

        mGOP3D->GpuCmdVertexAttribPointer(mGOP3D, 2, 3, Gop3dAttribFloat, FALSE, sizeof(GuestRoomVertex), (UINT32)OFFSET_OF(GuestRoomVertex, Color));
        mGOP3D->GpuCmdEnableVertexAttribArray(mGOP3D, 2);

        mGOP3D->GpuCmdDisableVertexAttribArray(mGOP3D, 3);

        mGOP3D->GpuCmdBindUBO(mGOP3D, hUBO, sizeof(TorusUBO));
        mGOP3D->GpuCmdDraw(mGOP3D, Gop3dTopologyTriangles, IndexCount);

        mGOP3D->GpuCmdEnd(mGOP3D);
        mGOP3D->GpuPresent(mGOP3D);

        FpsCounterTick();
    }

    FpsCounterStop();
    mGOP3D->GpuCmdSync(mGOP3D);

    mGOP3D->GpuFreeBuffer(mGOP3D, &hVBO);
    mGOP3D->GpuFreeBuffer(mGOP3D, &hIBO);
    mGOP3D->GpuFreeBuffer(mGOP3D, &hFS);
    mGOP3D->GpuFreeBuffer(mGOP3D, &hVS);
    mGOP3D->GpuFreeBuffer(mGOP3D, &hUBO);

    mGOP3D->GpuSetMode(mGOP3D, 0);

    FpsCounterShowStats();
}

#define MESH_SCENE_NUM_OBJECTS      4
#define MESH_SCENE_PATCH_RINGS      4
#define MESH_SCENE_PATCH_SIDES      4
#define MESH_SCENE_MESHLETS_PER_OBJ (MESH_SCENE_PATCH_RINGS * MESH_SCENE_PATCH_SIDES)
#define MESH_SCENE_TOTAL_MESHLETS   (MESH_SCENE_NUM_OBJECTS * MESH_SCENE_MESHLETS_PER_OBJ)

#define MESHLET_SUB_RINGS           2
#define MESHLET_SUB_SIDES           4
#define MESHLET_VERTS               ((MESHLET_SUB_RINGS + 1) * (MESHLET_SUB_SIDES + 1))
#define MESHLET_TRIS                (MESHLET_SUB_RINGS * MESHLET_SUB_SIDES * 2)

#define MESH_SCENE_TOTAL_VERTS      (MESH_SCENE_TOTAL_MESHLETS * MESHLET_VERTS)
#define MESH_SCENE_TOTAL_TRIS       (MESH_SCENE_TOTAL_MESHLETS * MESHLET_TRIS)

typedef struct {
    UINT32 vertex_offset;
    UINT32 vertex_count;
    UINT32 primitive_offset;
    UINT32 primitive_count;
    float  bounding_sphere[4];
    float  cone_axis[3];
    float  cone_cutoff;
} MeshSceneDescriptor;

typedef struct {
    float pos[3];
    float hue;
    float normal[3];
    float pad;
} MeshSceneVertex;

typedef struct {
    UINT32 i0, i1, i2, pad;
} MeshSceneTri;

typedef struct {
    float mvp[4][16];
    float model[4][16];
    float view_dir[4];
    float mode_info[4];
} MeshSceneUniforms;

STATIC VOID Mat4_ToColMajor(Mat4 *src, float dst[16])
{
    int idx = 0;
    for (int col = 0; col < 4; col++) {
        for (int row = 0; row < 4; row++) {
            dst[idx++] = src->m[row][col];
        }
    }
}

STATIC VOID BuildTorusMeshletObject(
    UINT32               objIdx,
    float                majorR,
    float                minorR,
    MeshSceneDescriptor *outDescs,
    MeshSceneVertex     *outVerts,
    MeshSceneTri        *outTris
)
{
    for (UINT32 pr = 0; pr < MESH_SCENE_PATCH_RINGS; pr++) {
        for (UINT32 ps = 0; ps < MESH_SCENE_PATCH_SIDES; ps++) {
            UINT32 meshletId = objIdx * MESH_SCENE_MESHLETS_PER_OBJ + pr * MESH_SCENE_PATCH_SIDES + ps;
            UINT32 vBase     = meshletId * MESHLET_VERTS;
            UINT32 pBase     = meshletId * MESHLET_TRIS;

            float cx = 0.0f, cy = 0.0f, cz = 0.0f;
            float nx = 0.0f, ny = 0.0f, nz = 0.0f;

            UINT32 localV = 0;
            for (UINT32 sr = 0; sr <= MESHLET_SUB_RINGS; sr++) {
                float uFrac = ((float)(pr * MESHLET_SUB_RINGS + sr)) /
                              ((float)(MESH_SCENE_PATCH_RINGS * MESHLET_SUB_RINGS));
                float u = uFrac * 2.0f * PI;
                float cu, su;
                Cos(u, &cu);
                Sin(u, &su);

                for (UINT32 ss = 0; ss <= MESHLET_SUB_SIDES; ss++) {
                    float vFrac = ((float)(ps * MESHLET_SUB_SIDES + ss)) /
                                  ((float)(MESH_SCENE_PATCH_SIDES * MESHLET_SUB_SIDES));
                    float v = vFrac * 2.0f * PI;
                    float cv, sv;
                    Cos(v, &cv);
                    Sin(v, &sv);

                    float px = (majorR + minorR * cv) * cu;
                    float py = minorR * sv;
                    float pz = (majorR + minorR * cv) * su;

                    float vnx = cv * cu;
                    float vny = sv;
                    float vnz = cv * su;

                    outVerts[vBase + localV].pos[0]    = px;
                    outVerts[vBase + localV].pos[1]    = py;
                    outVerts[vBase + localV].pos[2]    = pz;
                    outVerts[vBase + localV].hue       = uFrac;
                    outVerts[vBase + localV].normal[0] = vnx;
                    outVerts[vBase + localV].normal[1] = vny;
                    outVerts[vBase + localV].normal[2] = vnz;
                    outVerts[vBase + localV].pad       = 0.0f;

                    cx += px;
                    cy += py;
                    cz += pz;
                    nx += vnx;
                    ny += vny;
                    nz += vnz;
                    localV++;
                }
            }

            float invV = 1.0f / (float)MESHLET_VERTS;
            cx *= invV;
            cy *= invV;
            cz *= invV;
            nx *= invV;
            ny *= invV;
            nz *= invV;

            UINT32 localP = 0;
            for (UINT32 sr = 0; sr < MESHLET_SUB_RINGS; sr++) {
                for (UINT32 ss = 0; ss < MESHLET_SUB_SIDES; ss++) {
                    UINT32 cur  = sr * (MESHLET_SUB_SIDES + 1) + ss;
                    UINT32 next = cur + (MESHLET_SUB_SIDES + 1);

                    outTris[pBase + localP].i0  = cur;
                    outTris[pBase + localP].i1  = next;
                    outTris[pBase + localP].i2  = cur + 1;
                    outTris[pBase + localP].pad = 0;
                    localP++;

                    outTris[pBase + localP].i0  = cur + 1;
                    outTris[pBase + localP].i1  = next;
                    outTris[pBase + localP].i2  = next + 1;
                    outTris[pBase + localP].pad = 0;
                    localP++;
                }
            }

            outDescs[meshletId].vertex_offset       = vBase;
            outDescs[meshletId].vertex_count        = MESHLET_VERTS;
            outDescs[meshletId].primitive_offset    = pBase;
            outDescs[meshletId].primitive_count     = MESHLET_TRIS;
            outDescs[meshletId].bounding_sphere[0]  = cx;
            outDescs[meshletId].bounding_sphere[1]  = cy;
            outDescs[meshletId].bounding_sphere[2]  = cz;
            outDescs[meshletId].bounding_sphere[3]  = minorR * 1.5f;
            outDescs[meshletId].cone_axis[0]        = nx;
            outDescs[meshletId].cone_axis[1]        = ny;
            outDescs[meshletId].cone_axis[2]        = nz;
            // Conservative cone cutoff (~0.55) for a 1/4-ring x 1/4-tube torus patch
            outDescs[meshletId].cone_cutoff         = 0.55f;
        }
    }
}

VOID TestMeshShaderScene(VOID)
{
    EFI_INPUT_KEY Key;

    #include "mesh_scene_ts.h"
    #include "mesh_scene_ms.h"
    #include "phong_fs.h"

    STATIC MeshSceneDescriptor sMeshlets[MESH_SCENE_TOTAL_MESHLETS];
    STATIC MeshSceneVertex     sVerts[MESH_SCENE_TOTAL_VERTS];
    STATIC MeshSceneTri        sTris[MESH_SCENE_TOTAL_TRIS];

    // Object 0: Central Torus (R = 0.85, r = 0.32)
    BuildTorusMeshletObject(0, 0.85f, 0.32f, sMeshlets, sVerts, sTris);
    // Object 1: Outer Gyroscope Ring (R = 1.45, r = 0.16)
    BuildTorusMeshletObject(1, 1.45f, 0.16f, sMeshlets, sVerts, sTris);
    // Object 2: Orbiting Satellite 1 (R = 0.38, r = 0.16)
    BuildTorusMeshletObject(2, 0.38f, 0.16f, sMeshlets, sVerts, sTris);
    // Object 3: Orbiting Satellite 2 (R = 0.38, r = 0.16)
    BuildTorusMeshletObject(3, 0.38f, 0.16f, sMeshlets, sVerts, sTris);

    mGOP3D->GpuSetMode(mGOP3D, 1);

    VRAMADDR hTS        = GPU_NULL_ADDR;
    VRAMADDR hMS        = GPU_NULL_ADDR;
    VRAMADDR hFS        = GPU_NULL_ADDR;
    VRAMADDR hSceneSSBO = GPU_NULL_ADDR;
    VRAMADDR hDescSSBO  = GPU_NULL_ADDR;
    VRAMADDR hVertSSBO  = GPU_NULL_ADDR;
    VRAMADDR hTriSSBO   = GPU_NULL_ADDR;

    mGOP3D->GpuCmdBegin(mGOP3D);
    mGOP3D->GpuCmdTransferBuffer(mGOP3D, Gop3dBufferTypeShaderCode, bin_mesh_scene_ts, sizeof(bin_mesh_scene_ts), &hTS);
    mGOP3D->GpuCmdTransferBuffer(mGOP3D, Gop3dBufferTypeShaderCode, bin_mesh_scene_ms, sizeof(bin_mesh_scene_ms), &hMS);
    mGOP3D->GpuCmdTransferBuffer(mGOP3D, Gop3dBufferTypeShaderCode, bin_phong_fs,      sizeof(bin_phong_fs),      &hFS);
    mGOP3D->GpuCmdTransferBuffer(mGOP3D, Gop3dBufferTypeSSBO,       sMeshlets,         sizeof(sMeshlets),         &hDescSSBO);
    mGOP3D->GpuCmdTransferBuffer(mGOP3D, Gop3dBufferTypeSSBO,       sVerts,            sizeof(sVerts),            &hVertSSBO);
    mGOP3D->GpuCmdTransferBuffer(mGOP3D, Gop3dBufferTypeSSBO,       sTris,             sizeof(sTris),             &hTriSSBO);
    mGOP3D->GpuCmdEnd(mGOP3D);
    mGOP3D->GpuSubmitCmd(mGOP3D);

    Print(L"==================================================================\n");
    Print(L"  3D Task + Mesh Shader Scene: 4 Objects, 64 Meshlets, 1024 Tris  \n");
    Print(L"  Controls: [C] Toggle Task Cone Culling | [V] Toggle Color Mode  \n");
    Print(L"            Press any other key to exit scene.                    \n");
    Print(L"==================================================================\n");

    BOOLEAN cullEnabled = TRUE;
    BOOLEAN smoothColor = FALSE;

    FpsCounterStart();
    mTimerInit = FALSE;

    while (TRUE) {
        if (gST->ConIn->ReadKeyStroke(gST->ConIn, &Key) == EFI_SUCCESS) {
            if (Key.UnicodeChar == L'c' || Key.UnicodeChar == L'C') {
                cullEnabled = !cullEnabled;
            } else if (Key.UnicodeChar == L'v' || Key.UnicodeChar == L'V') {
                smoothColor = !smoothColor;
            } else {
                break;
            }
        }

        float time = 0.0f;
        GetTimeSeconds(&time);
        float angle = (2.0f * PI * time) / 4.0f;

        Mat4 proj;
        Mat4_Perspective(PI / 3.5f, 640.0f / 480.0f, 0.2f, 50.0f, &proj);

        MeshSceneUniforms uniforms;
        SetMem(&uniforms, sizeof(uniforms), 0);

        // Object 0: Central Torus
        {
            Mat4 ry, rx, trans, model, viewModel, mvp;
            Mat4_RotateY(angle * 1.1f, &ry);
            Mat4_RotateX(angle * 0.8f, &rx);
            Mat4_Translate(0.0f, 0.0f, 4.6f, &trans);
            Mat4_Mul(&ry, &rx, &model);
            Mat4_Mul(&trans, &model, &viewModel);
            Mat4_Mul(&proj, &viewModel, &mvp);
            Mat4_ToColMajor(&mvp,   uniforms.mvp[0]);
            Mat4_ToColMajor(&model, uniforms.model[0]);
        }

        // Object 1: Counter-Rotating Outer Gyroscope Ring
        {
            Mat4 ry, rx, trans, model, viewModel, mvp;
            Mat4_RotateY(-angle * 0.9f, &ry);
            Mat4_RotateX(angle * 1.3f + 1.0f, &rx);
            Mat4_Translate(0.0f, 0.0f, 4.6f, &trans);
            Mat4_Mul(&rx, &ry, &model);
            Mat4_Mul(&trans, &model, &viewModel);
            Mat4_Mul(&proj, &viewModel, &mvp);
            Mat4_ToColMajor(&mvp,   uniforms.mvp[1]);
            Mat4_ToColMajor(&model, uniforms.model[1]);
        }

        // Orbiting Satellites 2 & 3
        float orbitS, orbitC;
        Sin(angle * 1.2f, &orbitS);
        Cos(angle * 1.2f, &orbitC);

        {
            Mat4 ry, rx, trans, model, viewModel, mvp;
            Mat4_RotateY(angle * 2.2f, &ry);
            Mat4_RotateX(angle * 1.7f, &rx);
            Mat4_Translate(2.1f * orbitC, 1.15f * orbitS, 4.6f + 0.6f * orbitS, &trans);
            Mat4_Mul(&ry, &rx, &model);
            Mat4_Mul(&trans, &model, &viewModel);
            Mat4_Mul(&proj, &viewModel, &mvp);
            Mat4_ToColMajor(&mvp,   uniforms.mvp[2]);
            Mat4_ToColMajor(&model, uniforms.model[2]);
        }

        {
            Mat4 ry, rx, trans, model, viewModel, mvp;
            Mat4_RotateY(-angle * 2.2f, &ry);
            Mat4_RotateX(-angle * 1.7f, &rx);
            Mat4_Translate(-2.1f * orbitC, -1.15f * orbitS, 4.6f - 0.6f * orbitS, &trans);
            Mat4_Mul(&ry, &rx, &model);
            Mat4_Mul(&trans, &model, &viewModel);
            Mat4_Mul(&proj, &viewModel, &mvp);
            Mat4_ToColMajor(&mvp,   uniforms.mvp[3]);
            Mat4_ToColMajor(&model, uniforms.model[3]);
        }

        uniforms.view_dir[0]  = 0.0f;
        uniforms.view_dir[1]  = 0.0f;
        uniforms.view_dir[2]  = -1.0f;
        uniforms.view_dir[3]  = cullEnabled ? 1.0f : 0.0f;

        uniforms.mode_info[0] = smoothColor ? 1.0f : 0.0f;
        uniforms.mode_info[1] = time;
        uniforms.mode_info[2] = (float)MESH_SCENE_TOTAL_MESHLETS;
        uniforms.mode_info[3] = 0.0f;

        mGOP3D->GpuCmdBegin(mGOP3D);

        if (hSceneSSBO == GPU_NULL_ADDR) {
            mGOP3D->GpuCmdTransferBuffer(mGOP3D, Gop3dBufferTypeSSBO, &uniforms, sizeof(uniforms), &hSceneSSBO);
        } else {
            mGOP3D->GpuCmdUpdateBuffer(mGOP3D, Gop3dBufferTypeSSBO, &uniforms, sizeof(uniforms), &hSceneSSBO);
        }

        mGOP3D->GpuCmdClearFrame(mGOP3D, 0xFF10121C);
        mGOP3D->GpuCmdSetBlendState(mGOP3D, FALSE, Gop3dBlendFactorOne, Gop3dBlendFactorZero);
        mGOP3D->GpuCmdSetDepthWrite(mGOP3D, TRUE);

        mGOP3D->GpuCmdBindTaskShader(mGOP3D, hTS, sizeof(bin_mesh_scene_ts));
        mGOP3D->GpuCmdBindMeshShader(mGOP3D, hMS, sizeof(bin_mesh_scene_ms));
        mGOP3D->GpuCmdBindFragShader(mGOP3D, hFS, sizeof(bin_phong_fs));

        mGOP3D->GpuCmdBindSSBO(mGOP3D, 0, hSceneSSBO, sizeof(uniforms));
        mGOP3D->GpuCmdBindSSBO(mGOP3D, 1, hDescSSBO,  sizeof(sMeshlets));
        mGOP3D->GpuCmdBindSSBO(mGOP3D, 2, hVertSSBO,  sizeof(sVerts));
        mGOP3D->GpuCmdBindSSBO(mGOP3D, 3, hTriSSBO,   sizeof(sTris));

        // Dispatch 4 Task Shader workgroups (4 * 16 = 64 meshlets)
        mGOP3D->GpuCmdDrawMeshTasks(mGOP3D, MESH_SCENE_NUM_OBJECTS, 1, 1);

        mGOP3D->GpuCmdEnd(mGOP3D);
        mGOP3D->GpuPresent(mGOP3D);

        FpsCounterTick();
    }

    FpsCounterStop();
    mGOP3D->GpuCmdSync(mGOP3D);

    mGOP3D->GpuFreeBuffer(mGOP3D, &hTS);
    mGOP3D->GpuFreeBuffer(mGOP3D, &hMS);
    mGOP3D->GpuFreeBuffer(mGOP3D, &hFS);
    mGOP3D->GpuFreeBuffer(mGOP3D, &hSceneSSBO);
    mGOP3D->GpuFreeBuffer(mGOP3D, &hDescSSBO);
    mGOP3D->GpuFreeBuffer(mGOP3D, &hVertSSBO);
    mGOP3D->GpuFreeBuffer(mGOP3D, &hTriSSBO);

    mGOP3D->GpuSetMode(mGOP3D, 0);

    FpsCounterShowStats();
}

EFI_STATUS EFIAPI Test() {
    EFI_STATUS Status;
    EFI_INPUT_KEY Key;

    DEBUG((EFI_D_INFO, "TestGop start\n"));

    Status = gBS->LocateProtocol(
        &gEfiGraphicsOutputProtocolGuid,
        NULL,
        (VOID **)&mGraphicsOutput
    );

    Status = gBS->LocateProtocol(
        &gGop3dProtocolGuid,
        NULL,
        (VOID **)&mGOP3D
    );

    if (EFI_ERROR(Status)) {
        Print(L"Failed to locate GOP: %r\n", Status);
        return Status;
    }
    Print(L"====================================================\n");
    Print(L"   GPUemu UEFI SPIR-V SIMT JIT Shader Application   \n");
    Print(L"====================================================\n");
    // Print GOP information
    Print(L"GOP Located Successfully!\n");
    Print(L"Current Mode: %d\n", mGraphicsOutput->Mode->Mode);
    Print(L"Resolution: %dx%d\n",
          mGraphicsOutput->Mode->Info->HorizontalResolution,
          mGraphicsOutput->Mode->Info->VerticalResolution);
    Print(L"Pixel Format: %d\n", mGraphicsOutput->Mode->Info->PixelFormat);
    
#define RUN_SPIRV_DEMO(DemoCall) \
    do { \
        mGOP3D->GpuInit(mGOP3D); \
        DemoCall; \
        mGOP3D->GpuDestroy(mGOP3D); \
    } while (0)

    Print(L"Press key for SPIR-V Guest Room OBJ Demo...\n");
    WAIT_FOR_KEYPRESS()
    RUN_SPIRV_DEMO(TestGuestRoomObj());
    WAIT_FOR_KEYPRESS()

    Print(L"Press key for SPIR-V Depth Buffer (Z-Buffer) Visualization Demo...\n");
    WAIT_FOR_KEYPRESS()
    RUN_SPIRV_DEMO(TestDepthBufferView());
    WAIT_FOR_KEYPRESS()

    Print(L"Press key for SPIR-V 3D Task + Mesh Shader Multi-Object Scene...\n");
    RUN_SPIRV_DEMO(TestMeshShaderScene());
    WAIT_FOR_KEYPRESS()

    Print(L"Press key for SPIR-V Compute Shader Test (Vector Add)...\n");
    RUN_SPIRV_DEMO(TestComputeShader());
    Print(L"Press key for SPIR-V Barrier Compute Shader Test (Parallel Reduction)...\n");
    WAIT_FOR_KEYPRESS()
    RUN_SPIRV_DEMO(TestBarrierComputeShader());
    Print(L"Press key for SPIR-V Primitives Demo (Points, Lines, LineStrip, TriStrip, TriFan, Quads)...\n");

    WAIT_FOR_KEYPRESS()

    RUN_SPIRV_DEMO(TestPrimitivesSimt());

    Print(L"Press key for SPIR-V 3D SIMT Triangles Demo...\n");

    WAIT_FOR_KEYPRESS()

    RUN_SPIRV_DEMO(Test3DTrianglesSimt());

    WAIT_FOR_KEYPRESS()

    RUN_SPIRV_DEMO(TestShaderArt());

    WAIT_FOR_KEYPRESS()

    RUN_SPIRV_DEMO(Test3DObszar());

    WAIT_FOR_KEYPRESS()

    RUN_SPIRV_DEMO(TestBlendingSimt());

    WAIT_FOR_KEYPRESS()

    Print(L"Press key for SPIR-V 3D Volume Texture & Anisotropic Demo...\n");

    RUN_SPIRV_DEMO(Test3DVolumeSimt());

    WAIT_FOR_KEYPRESS()

    RUN_SPIRV_DEMO(TestSmokeVolume3D());

    WAIT_FOR_KEYPRESS()

    Print(L"Press key for SPIR-V Blinn-Phong Lighting & Vertex Normals Demo...\n");

    RUN_SPIRV_DEMO(TestPhongLightingSimt());

    WAIT_FOR_KEYPRESS()

    Print(L"Press key for SPIR-V Blinn-Phong Torus Lighting Demo...\n");

    RUN_SPIRV_DEMO(TestTorusPhongSimt());

    WAIT_FOR_KEYPRESS()

#undef RUN_SPIRV_DEMO

    DEBUG((EFI_D_INFO, "Test end\n"));
    return EFI_SUCCESS;
}


/*==========================================================================*/
/*                               MAIN APP ENTRY                             */
/*==========================================================================*/


EFI_STATUS EFIAPI SpirvAppEntry(
    IN EFI_HANDLE ImageHandle,
    IN EFI_SYSTEM_TABLE *SystemTable) {

    EFI_STATUS Status;

    Status = Test();

    ASSERT_EFI_ERROR(Status);

    return Status;
}

EFI_STATUS EFIAPI SpirvAppEntryUnload (IN  EFI_HANDLE  ImageHandle) {
    return EFI_SUCCESS;
}