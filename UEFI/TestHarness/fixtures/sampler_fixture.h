#ifndef __SAMPLER_FIXTURE_H__
#define __SAMPLER_FIXTURE_H__

#include "common_fixture.h"
#include "../res/shaders/sampler_2d_vs.h"
#include "../res/shaders/sampler_2d_fs.h"
#include "../res/shaders/sampler_3d_vs.h"
#include "../res/shaders/sampler_3d_fs.h"

// ============================================================================
// Vertex, Index & UBO Definitions for 2D/3D Texture Sampling
// ============================================================================

typedef struct {
    float x, y, z;
    float u, v;
} SAMPLER_VERTEX_2D;

typedef struct {
    float x, y, z;
    float u, v, w;
} SAMPLER_VERTEX_3D;

typedef struct {
    UINT32 a, b, c;
} SAMPLER_INDEX_TRIANGLE;

typedef struct {
    float data[16 * 16]; // 4x4 matrix broadcast across 16 SIMT lanes (1024 bytes)
} SAMPLER_SIMT_MAT4_UBO;

STATIC CONST SAMPLER_INDEX_TRIANGLE gSamplerQuadIndices[2] = {
    { 0, 1, 2 },
    { 0, 2, 3 }
};

STATIC inline VOID SamplerBuildIdentityUbo(OUT SAMPLER_SIMT_MAT4_UBO *SimtUbo) {
    ZeroMem(SimtUbo, sizeof(SAMPLER_SIMT_MAT4_UBO));
    for (UINT32 Diag = 0; Diag < 4; Diag++) {
        UINT32 BaseOffset = (Diag * 4 + Diag) * 16;
        for (UINT32 Lane = 0; Lane < 16; Lane++) {
            SimtUbo->data[BaseOffset + Lane] = 1.0f;
        }
    }
}

STATIC inline BOOLEAN SamplerChannelNear(UINT32 Actual, UINT32 Expected, UINT32 Tol) {
    UINT32 Diff = (Actual > Expected) ? (Actual - Expected) : (Expected - Actual);
    return Diff <= Tol;
}

STATIC inline BOOLEAN SamplerPixelNear(UINT32 Pixel, UINT32 ExpR, UINT32 ExpG, UINT32 ExpB, UINT32 Tol) {
    UINT32 R = (Pixel >> 16) & 0xFF;
    UINT32 G = (Pixel >> 8)  & 0xFF;
    UINT32 B =  Pixel        & 0xFF;
    return SamplerChannelNear(R, ExpR, Tol) &&
           SamplerChannelNear(G, ExpG, Tol) &&
           SamplerChannelNear(B, ExpB, Tol);
}

// ============================================================================
// SAMPLER_FIXTURE Definition & Operations
// ============================================================================

typedef struct _SAMPLER_FIXTURE {
    GOP_3D_PROTOCOL    *Gop3D;
    GOP_3D_FRAMEBUFFER OffscreenFb;

    VRAMADDR hVs2D;
    VRAMADDR hFs2D;
    VRAMADDR hVs3D;
    VRAMADDR hFs3D;
    VRAMADDR hUbo;
    VRAMADDR hIboQuad;

    VRAMADDR hTexData;
    VRAMADDR hTexDesc;

    UINT32   ClearColor;

    BOOLEAN (*SetTexture2D)(
        struct _SAMPLER_FIXTURE *Fix,
        CONST VOID              *Data,
        UINT32                   Width,
        UINT32                   Height,
        UINT32                   Channels,
        GOP_3D_FILTER_MODE       Filter,
        GOP_3D_WRAP_MODE         WrapU,
        GOP_3D_WRAP_MODE         WrapV
        );
    BOOLEAN (*SetTexture2DMipmap)(
        struct _SAMPLER_FIXTURE *Fix,
        CONST VOID              *Data,
        UINT32                   TotalBytes,
        UINT32                   Width,
        UINT32                   Height,
        UINT32                   Channels,
        UINT32                   NumMipLevels,
        GOP_3D_FILTER_MODE       Filter,
        GOP_3D_WRAP_MODE         WrapU,
        GOP_3D_WRAP_MODE         WrapV
        );
    BOOLEAN (*SetTexture3D)(
        struct _SAMPLER_FIXTURE *Fix,
        CONST VOID              *Data,
        UINT32                   Width,
        UINT32                   Height,
        UINT32                   Depth,
        UINT32                   Channels,
        GOP_3D_FILTER_MODE       Filter,
        GOP_3D_WRAP_MODE         WrapU,
        GOP_3D_WRAP_MODE         WrapV,
        GOP_3D_WRAP_MODE         WrapW
        );
    VOID (*DrawQuad2DBounds)(
        struct _SAMPLER_FIXTURE *Fix,
        float MinX, float MaxX, float MinY, float MaxY,
        float MinU, float MaxU, float MinV, float MaxV
        );
    VOID (*DrawQuad2D)(
        struct _SAMPLER_FIXTURE *Fix,
        float MinU, float MaxU, float MinV, float MaxV
        );
    VOID (*DrawQuad3D)(
        struct _SAMPLER_FIXTURE *Fix,
        CONST SAMPLER_VERTEX_3D Verts[4]
        );
    VOID (*DrawSlice3D)(
        struct _SAMPLER_FIXTURE *Fix,
        float MinU, float MaxU, float MinV, float MaxV, float ConstW
        );
    VOID (*DrawSlice3D_UW)(
        struct _SAMPLER_FIXTURE *Fix,
        float MinU, float MaxU, float ConstV, float MinW, float MaxW
        );
    UINT32 (*ReadPixel)(struct _SAMPLER_FIXTURE *Fix, UINT32 X, UINT32 Y);
} SAMPLER_FIXTURE;

STATIC inline VOID SamplerFixtureFreeTexture(SAMPLER_FIXTURE *Fix) {
    if (Fix == NULL || Fix->Gop3D == NULL) {
        return;
    }

    GOP_3D_PROTOCOL *Gop3D = Fix->Gop3D;
    Gop3D->GpuCmdSync(Gop3D);

    if (Fix->hTexDesc != GPU_NULL_ADDR) {
        Gop3D->GpuCmdBegin(Gop3D);
        Gop3D->GpuCmdBindTexture(Gop3D, 1, GPU_NULL_ADDR);
        Gop3D->GpuCmdEnd(Gop3D);
        Gop3D->GpuSubmitCmd(Gop3D);
        Gop3D->GpuCmdSync(Gop3D);

        Gop3D->GpuFreeBuffer(Gop3D, &Fix->hTexDesc);
        Fix->hTexDesc = GPU_NULL_ADDR;
    }

    if (Fix->hTexData != GPU_NULL_ADDR) {
        Gop3D->GpuFreeBuffer(Gop3D, &Fix->hTexData);
        Fix->hTexData = GPU_NULL_ADDR;
    }
}

STATIC inline BOOLEAN SamplerFixtureUploadTextureInternal(
    SAMPLER_FIXTURE          *Fix,
    CONST VOID               *Data,
    UINT32                    TotalBytes,
    UINT32                    Width,
    UINT32                    Height,
    UINT32                    Depth,
    UINT32                    Channels,
    GOP_3D_TEXTURE_DEMENSION  Dimension,
    UINT32                    NumMipLevels,
    GOP_3D_FILTER_MODE        Filter,
    GOP_3D_WRAP_MODE          WrapU,
    GOP_3D_WRAP_MODE          WrapV,
    GOP_3D_WRAP_MODE          WrapW
    )
{
    if (Fix == NULL || Fix->Gop3D == NULL || Data == NULL || TotalBytes == 0) {
        return FALSE;
    }

    SamplerFixtureFreeTexture(Fix);

    GOP_3D_PROTOCOL *Gop3D = Fix->Gop3D;
    GOP_3D_TEXTURE_DESC Desc;
    ZeroMem(&Desc, sizeof(Desc));

    Desc.Width         = Width;
    Desc.Height        = Height;
    Desc.Depth         = Depth;
    Desc.Channels      = Channels;
    Desc.Dimention     = Dimension;
    Desc.Filter        = Filter;
    // Keep global Wrap at Gop3dWrapRepeat (0) so per-axis WrapU/WrapV/WrapW take effect independently
    Desc.Wrap          = Gop3dWrapRepeat;
    Desc.WrapU         = WrapU;
    Desc.WrapV         = WrapV;
    Desc.WrapW         = WrapW;
    Desc.NumMipLevels  = (NumMipLevels > 0) ? NumMipLevels : 1;
    Desc.MaxAnisotropy = 1.0f;
    Desc.MinLod        = 0.0f;
    Desc.MaxLod        = (Desc.NumMipLevels > 1) ? (float)(Desc.NumMipLevels - 1) : 0.0f;
    Desc.LodBias       = 0.0f;
    Gop3dCalculateMipMapOffsets(&Desc);

    Gop3D->GpuCmdBegin(Gop3D);
    if (EFI_ERROR(Gop3D->GpuCmdTransferBuffer(Gop3D, Gop3dBufferTypeTexture, (VOID*)Data, TotalBytes, &Fix->hTexData))) {
        Gop3D->GpuCmdEnd(Gop3D);
        return FALSE;
    }
    Desc.DataAddr = Fix->hTexData;
    if (EFI_ERROR(Gop3D->GpuCmdTransferBuffer(Gop3D, Gop3dBufferTypeTextureDesc, &Desc, sizeof(Desc), &Fix->hTexDesc))) {
        Gop3D->GpuCmdEnd(Gop3D);
        return FALSE;
    }
    Gop3D->GpuCmdEnd(Gop3D);
    Gop3D->GpuSubmitCmd(Gop3D);
    Gop3D->GpuCmdSync(Gop3D);

    return (Fix->hTexData != GPU_NULL_ADDR && Fix->hTexDesc != GPU_NULL_ADDR);
}

STATIC inline BOOLEAN SamplerFixtureSetTexture2D(
    SAMPLER_FIXTURE    *Fix,
    CONST VOID         *Data,
    UINT32              Width,
    UINT32              Height,
    UINT32              Channels,
    GOP_3D_FILTER_MODE  Filter,
    GOP_3D_WRAP_MODE    WrapU,
    GOP_3D_WRAP_MODE    WrapV
    )
{
    UINT32 TotalBytes = Width * Height * Channels;
    return SamplerFixtureUploadTextureInternal(
        Fix, Data, TotalBytes,
        Width, Height, 1, Channels,
        Gop3dTexture2D, 1, Filter,
        WrapU, WrapV, Gop3dWrapClamp
    );
}

STATIC inline BOOLEAN SamplerFixtureSetTexture2DMipmap(
    SAMPLER_FIXTURE    *Fix,
    CONST VOID         *Data,
    UINT32              TotalBytes,
    UINT32              Width,
    UINT32              Height,
    UINT32              Channels,
    UINT32              NumMipLevels,
    GOP_3D_FILTER_MODE  Filter,
    GOP_3D_WRAP_MODE    WrapU,
    GOP_3D_WRAP_MODE    WrapV
    )
{
    return SamplerFixtureUploadTextureInternal(
        Fix, Data, TotalBytes,
        Width, Height, 1, Channels,
        Gop3dTexture2D, NumMipLevels, Filter,
        WrapU, WrapV, Gop3dWrapClamp
    );
}

STATIC inline BOOLEAN SamplerFixtureSetTexture3D(
    SAMPLER_FIXTURE    *Fix,
    CONST VOID         *Data,
    UINT32              Width,
    UINT32              Height,
    UINT32              Depth,
    UINT32              Channels,
    GOP_3D_FILTER_MODE  Filter,
    GOP_3D_WRAP_MODE    WrapU,
    GOP_3D_WRAP_MODE    WrapV,
    GOP_3D_WRAP_MODE    WrapW
    )
{
    UINT32 TotalBytes = Width * Height * Depth * Channels;
    return SamplerFixtureUploadTextureInternal(
        Fix, Data, TotalBytes,
        Width, Height, Depth, Channels,
        Gop3dTexture3D, 1, Filter,
        WrapU, WrapV, WrapW
    );
}

STATIC inline VOID SamplerFixtureDrawQuad2DBounds(
    SAMPLER_FIXTURE *Fix,
    float MinX, float MaxX, float MinY, float MaxY,
    float MinU, float MaxU, float MinV, float MaxV
    )
{
    if (Fix == NULL || Fix->Gop3D == NULL || Fix->hTexDesc == GPU_NULL_ADDR) {
        return;
    }

    // Screen Y=0 maps to NDC Y=+1, so MinV is placed at MaxY (top) and MaxV at MinY (bottom)
    SAMPLER_VERTEX_2D Verts[4] = {
        { MinX, MaxY, 0.5f, MinU, MinV }, // Top-Left
        { MaxX, MaxY, 0.5f, MaxU, MinV }, // Top-Right
        { MaxX, MinY, 0.5f, MaxU, MaxV }, // Bottom-Right
        { MinX, MinY, 0.5f, MinU, MaxV }  // Bottom-Left
    };

    GOP_3D_PROTOCOL *Gop3D = Fix->Gop3D;
    VRAMADDR TempVbo = GPU_NULL_ADDR;

    Gop3D->GpuCmdBegin(Gop3D);
    Gop3D->GpuCmdTransferBuffer(Gop3D, Gop3dBufferTypeVertex, Verts, sizeof(Verts), &TempVbo);
    Gop3D->GpuCmdClearFrame(Gop3D, Fix->ClearColor);
    Gop3D->GpuCmdSetBlendState(Gop3D, FALSE, Gop3dBlendFactorOne, Gop3dBlendFactorZero);
    Gop3D->GpuCmdSetBlendOp(Gop3D, Gop3dBlendOpAdd);
    Gop3D->GpuCmdSetDepthWrite(Gop3D, TRUE);

    Gop3D->GpuCmdBindVertShader(Gop3D, Fix->hVs2D, sizeof(gSampler2dVsCode));
    Gop3D->GpuCmdBindFragShader(Gop3D, Fix->hFs2D, sizeof(gSampler2dFsCode));
    Gop3D->GpuCmdBindVBO(Gop3D, TempVbo, 4);
    Gop3D->GpuCmdBindIBO(Gop3D, Fix->hIboQuad, 2);
    Gop3D->GpuCmdBindUBO(Gop3D, Fix->hUbo, sizeof(SAMPLER_SIMT_MAT4_UBO));
    Gop3D->GpuCmdBindTexture(Gop3D, 1, Fix->hTexDesc);

    Gop3D->GpuCmdVertexAttribPointer(Gop3D, 0, 3, Gop3dAttribFloat, FALSE, sizeof(SAMPLER_VERTEX_2D), (UINT32)OFFSET_OF(SAMPLER_VERTEX_2D, x));
    Gop3D->GpuCmdEnableVertexAttribArray(Gop3D, 0);
    Gop3D->GpuCmdVertexAttribPointer(Gop3D, 1, 2, Gop3dAttribFloat, FALSE, sizeof(SAMPLER_VERTEX_2D), (UINT32)OFFSET_OF(SAMPLER_VERTEX_2D, u));
    Gop3D->GpuCmdEnableVertexAttribArray(Gop3D, 1);
    Gop3D->GpuCmdDisableVertexAttribArray(Gop3D, 2);
    Gop3D->GpuCmdDisableVertexAttribArray(Gop3D, 3);

    Gop3D->GpuCmdDraw(Gop3D, Gop3dTopologyTriangles, 6);
    Gop3D->GpuCmdEnd(Gop3D);
    Gop3D->GpuPresent(Gop3D);
    Gop3D->GpuCmdSync(Gop3D);

    if (TempVbo != GPU_NULL_ADDR) {
        Gop3D->GpuFreeBuffer(Gop3D, &TempVbo);
    }
}

STATIC inline VOID SamplerFixtureDrawQuad2D(
    SAMPLER_FIXTURE *Fix,
    float MinU, float MaxU, float MinV, float MaxV
    )
{
    SamplerFixtureDrawQuad2DBounds(Fix, -1.0f, 1.0f, -1.0f, 1.0f, MinU, MaxU, MinV, MaxV);
}

STATIC inline VOID SamplerFixtureDrawQuad3D(
    SAMPLER_FIXTURE         *Fix,
    CONST SAMPLER_VERTEX_3D  Verts[4]
    )
{
    if (Fix == NULL || Fix->Gop3D == NULL || Fix->hTexDesc == GPU_NULL_ADDR || Verts == NULL) {
        return;
    }

    GOP_3D_PROTOCOL *Gop3D = Fix->Gop3D;
    VRAMADDR TempVbo = GPU_NULL_ADDR;

    Gop3D->GpuCmdBegin(Gop3D);
    Gop3D->GpuCmdTransferBuffer(Gop3D, Gop3dBufferTypeVertex, (VOID*)Verts, 4 * sizeof(SAMPLER_VERTEX_3D), &TempVbo);
    Gop3D->GpuCmdClearFrame(Gop3D, Fix->ClearColor);
    Gop3D->GpuCmdSetBlendState(Gop3D, FALSE, Gop3dBlendFactorOne, Gop3dBlendFactorZero);
    Gop3D->GpuCmdSetBlendOp(Gop3D, Gop3dBlendOpAdd);
    Gop3D->GpuCmdSetDepthWrite(Gop3D, TRUE);

    Gop3D->GpuCmdBindVertShader(Gop3D, Fix->hVs3D, sizeof(gSampler3dVsCode));
    Gop3D->GpuCmdBindFragShader(Gop3D, Fix->hFs3D, sizeof(gSampler3dFsCode));
    Gop3D->GpuCmdBindVBO(Gop3D, TempVbo, 4);
    Gop3D->GpuCmdBindIBO(Gop3D, Fix->hIboQuad, 2);
    Gop3D->GpuCmdBindUBO(Gop3D, Fix->hUbo, sizeof(SAMPLER_SIMT_MAT4_UBO));
    Gop3D->GpuCmdBindTexture(Gop3D, 1, Fix->hTexDesc);

    Gop3D->GpuCmdVertexAttribPointer(Gop3D, 0, 3, Gop3dAttribFloat, FALSE, sizeof(SAMPLER_VERTEX_3D), (UINT32)OFFSET_OF(SAMPLER_VERTEX_3D, x));
    Gop3D->GpuCmdEnableVertexAttribArray(Gop3D, 0);
    Gop3D->GpuCmdVertexAttribPointer(Gop3D, 1, 3, Gop3dAttribFloat, FALSE, sizeof(SAMPLER_VERTEX_3D), (UINT32)OFFSET_OF(SAMPLER_VERTEX_3D, u));
    Gop3D->GpuCmdEnableVertexAttribArray(Gop3D, 1);
    Gop3D->GpuCmdDisableVertexAttribArray(Gop3D, 2);
    Gop3D->GpuCmdDisableVertexAttribArray(Gop3D, 3);

    Gop3D->GpuCmdDraw(Gop3D, Gop3dTopologyTriangles, 6);
    Gop3D->GpuCmdEnd(Gop3D);
    Gop3D->GpuPresent(Gop3D);
    Gop3D->GpuCmdSync(Gop3D);

    if (TempVbo != GPU_NULL_ADDR) {
        Gop3D->GpuFreeBuffer(Gop3D, &TempVbo);
    }
}

STATIC inline VOID SamplerFixtureDrawSlice3D(
    SAMPLER_FIXTURE *Fix,
    float MinU, float MaxU, float MinV, float MaxV, float ConstW
    )
{
    SAMPLER_VERTEX_3D Verts[4] = {
        { -1.0f,  1.0f, 0.5f, MinU, MinV, ConstW }, // Top-Left
        {  1.0f,  1.0f, 0.5f, MaxU, MinV, ConstW }, // Top-Right
        {  1.0f, -1.0f, 0.5f, MaxU, MaxV, ConstW }, // Bottom-Right
        { -1.0f, -1.0f, 0.5f, MinU, MaxV, ConstW }  // Bottom-Left
    };
    SamplerFixtureDrawQuad3D(Fix, Verts);
}

STATIC inline VOID SamplerFixtureDrawSlice3D_UW(
    SAMPLER_FIXTURE *Fix,
    float MinU, float MaxU, float ConstV, float MinW, float MaxW
    )
{
    SAMPLER_VERTEX_3D Verts[4] = {
        { -1.0f,  1.0f, 0.5f, MinU, ConstV, MinW }, // Top-Left
        {  1.0f,  1.0f, 0.5f, MaxU, ConstV, MinW }, // Top-Right
        {  1.0f, -1.0f, 0.5f, MaxU, ConstV, MaxW }, // Bottom-Right
        { -1.0f, -1.0f, 0.5f, MinU, ConstV, MaxW }  // Bottom-Left
    };
    SamplerFixtureDrawQuad3D(Fix, Verts);
}

STATIC inline UINT32 SamplerFixtureReadPixel(SAMPLER_FIXTURE *Fix, UINT32 X, UINT32 Y) {
    if (Fix == NULL) return 0;
    return HarnessReadFramebufferPixel(Fix->Gop3D, &Fix->OffscreenFb, X, Y);
}

STATIC inline BOOLEAN HarnessInitSamplerFixture(IN GOP_3D_PROTOCOL *Gop3D, OUT SAMPLER_FIXTURE *Fix) {
    if (Gop3D == NULL || Fix == NULL) return FALSE;

    ZeroMem(Fix, sizeof(SAMPLER_FIXTURE));
    Fix->Gop3D      = Gop3D;
    Fix->ClearColor = 0xFF101010;

    Fix->SetTexture2D       = SamplerFixtureSetTexture2D;
    Fix->SetTexture2DMipmap = SamplerFixtureSetTexture2DMipmap;
    Fix->SetTexture3D       = SamplerFixtureSetTexture3D;
    Fix->DrawQuad2DBounds   = SamplerFixtureDrawQuad2DBounds;
    Fix->DrawQuad2D         = SamplerFixtureDrawQuad2D;
    Fix->DrawQuad3D         = SamplerFixtureDrawQuad3D;
    Fix->DrawSlice3D        = SamplerFixtureDrawSlice3D;
    Fix->DrawSlice3D_UW     = SamplerFixtureDrawSlice3D_UW;
    Fix->ReadPixel          = SamplerFixtureReadPixel;

    Gop3D->GpuSetMode(Gop3D, 1);
    if (!HarnessBindOffscreenFramebuffer(Gop3D, &Fix->OffscreenFb)) {
        Gop3D->GpuSetMode(Gop3D, 0);
        return FALSE;
    }

    SAMPLER_SIMT_MAT4_UBO IdentityUbo;
    SamplerBuildIdentityUbo(&IdentityUbo);

    Gop3D->GpuCmdBegin(Gop3D);
    Gop3D->GpuCmdTransferBuffer(Gop3D, Gop3dBufferTypeShaderCode, (VOID*)gSampler2dVsCode, sizeof(gSampler2dVsCode), &Fix->hVs2D);
    Gop3D->GpuCmdTransferBuffer(Gop3D, Gop3dBufferTypeShaderCode, (VOID*)gSampler2dFsCode, sizeof(gSampler2dFsCode), &Fix->hFs2D);
    Gop3D->GpuCmdTransferBuffer(Gop3D, Gop3dBufferTypeShaderCode, (VOID*)gSampler3dVsCode, sizeof(gSampler3dVsCode), &Fix->hVs3D);
    Gop3D->GpuCmdTransferBuffer(Gop3D, Gop3dBufferTypeShaderCode, (VOID*)gSampler3dFsCode, sizeof(gSampler3dFsCode), &Fix->hFs3D);
    Gop3D->GpuCmdTransferBuffer(Gop3D, Gop3dBufferTypeIndex,      (VOID*)gSamplerQuadIndices, sizeof(gSamplerQuadIndices), &Fix->hIboQuad);
    Gop3D->GpuCmdTransferBuffer(Gop3D, Gop3dBufferTypeUniform,    &IdentityUbo, sizeof(IdentityUbo), &Fix->hUbo);
    Gop3D->GpuCmdEnd(Gop3D);
    Gop3D->GpuSubmitCmd(Gop3D);
    Gop3D->GpuCmdSync(Gop3D);

    return TRUE;
}

STATIC inline VOID HarnessDestroySamplerFixture(IN SAMPLER_FIXTURE *Fix) {
    if (Fix == NULL || Fix->Gop3D == NULL) return;

    GOP_3D_PROTOCOL *Gop3D = Fix->Gop3D;

    SamplerFixtureFreeTexture(Fix);
    HarnessReleaseOffscreenFramebuffer(Gop3D, &Fix->OffscreenFb);

    if (Fix->hVs2D    != GPU_NULL_ADDR) Gop3D->GpuFreeBuffer(Gop3D, &Fix->hVs2D);
    if (Fix->hFs2D    != GPU_NULL_ADDR) Gop3D->GpuFreeBuffer(Gop3D, &Fix->hFs2D);
    if (Fix->hVs3D    != GPU_NULL_ADDR) Gop3D->GpuFreeBuffer(Gop3D, &Fix->hVs3D);
    if (Fix->hFs3D    != GPU_NULL_ADDR) Gop3D->GpuFreeBuffer(Gop3D, &Fix->hFs3D);
    if (Fix->hIboQuad != GPU_NULL_ADDR) Gop3D->GpuFreeBuffer(Gop3D, &Fix->hIboQuad);
    if (Fix->hUbo     != GPU_NULL_ADDR) Gop3D->GpuFreeBuffer(Gop3D, &Fix->hUbo);

    Gop3D->GpuSetMode(Gop3D, 0);
}

#endif // __SAMPLER_FIXTURE_H__
