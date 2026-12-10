#ifndef __COMMON_FIXTURE_H__
#define __COMMON_FIXTURE_H__

#include <Uefi.h>
#include <Library/UefiLib.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Protocol/Gop3D.h>

// ============================================================================
// Base Fixture Definitions
// ============================================================================

typedef struct {
    GOP_3D_PROTOCOL *Gop3D;
    BOOLEAN         Initialized;
    UINT32          AllocatedPagesCheckpoint;
} GPU_FIXTURE_BASE;

// ============================================================================
// Sentinel / Checkpoint Stubs (for future expansion)
// ============================================================================

STATIC inline VOID HarnessFixtureCheckpoint(IN GPU_FIXTURE_BASE *Base) {
    if (Base != NULL) {
        Base->AllocatedPagesCheckpoint = 0; 
    }
}

STATIC inline BOOLEAN HarnessFixtureVerify(IN GPU_FIXTURE_BASE *Base) {
    if (Base == NULL) {
        return FALSE;
    }
    return TRUE;
}

STATIC inline VOID HarnessSetRenderFramebuffer(
    IN GOP_3D_PROTOCOL    *Gop3D,
    IN GOP_3D_FRAMEBUFFER *Framebuffer OPTIONAL
    )
{
    Gop3D->GpuCmdBegin(Gop3D);
    Gop3D->GpuCmdSetRenderFrameBuffer(Gop3D, Framebuffer);
    Gop3D->GpuCmdEnd(Gop3D);
    Gop3D->GpuSubmitCmd(Gop3D);
    Gop3D->GpuCmdSync(Gop3D);
}

STATIC inline BOOLEAN HarnessBindOffscreenFramebuffer(
    IN  GOP_3D_PROTOCOL    *Gop3D,
    OUT GOP_3D_FRAMEBUFFER *OffscreenFb
    )
{
    if (Gop3D == NULL || OffscreenFb == NULL) {
        return FALSE;
    }

    ZeroMem(OffscreenFb, sizeof(GOP_3D_FRAMEBUFFER));
    if (EFI_ERROR(Gop3D->GpuCreateFramebuffer(Gop3D, OffscreenFb))) {
        return FALSE;
    }

    HarnessSetRenderFramebuffer(Gop3D, OffscreenFb);
    return TRUE;
}

STATIC inline VOID HarnessReleaseOffscreenFramebuffer(
    IN     GOP_3D_PROTOCOL    *Gop3D,
    IN OUT GOP_3D_FRAMEBUFFER *OffscreenFb
    )
{
    if (Gop3D == NULL || OffscreenFb == NULL) {
        return;
    }

    Gop3D->GpuCmdSync(Gop3D);

    if (OffscreenFb->Image.Addr != GPU_NULL_ADDR) {
        HarnessSetRenderFramebuffer(Gop3D, NULL);
        Gop3D->GpuDestroyFramebuffer(Gop3D, OffscreenFb);
    }
}

STATIC inline UINT32 HarnessReadFramebufferPixel(
    IN       GOP_3D_PROTOCOL    *Gop3D,
    IN CONST GOP_3D_FRAMEBUFFER *OffscreenFb,
    IN       UINT32             X,
    IN       UINT32             Y
    )
{
    if (Gop3D == NULL) {
        return 0;
    }

    UINT32 Width  = (OffscreenFb != NULL && OffscreenFb->Image.Width > 0)  ? OffscreenFb->Image.Width  : 640;
    UINT32 Height = (OffscreenFb != NULL && OffscreenFb->Image.Height > 0) ? OffscreenFb->Image.Height : 480;

    if (X >= Width)  X = Width - 1;
    if (Y >= Height) Y = Height - 1;

    VRAMADDR FbAddr = GPU_NULL_ADDR;
    if (EFI_ERROR(Gop3D->GpuGetFrameBuffer(Gop3D, &FbAddr)) || FbAddr == GPU_NULL_ADDR) {
        return 0;
    }

    UINT32 Pixel = 0;
    VRAMADDR PixelOffset = (Y * Width + X) * sizeof(UINT32);
    Gop3D->GpuCmdReadBuffer(Gop3D, FbAddr + PixelOffset, &Pixel, sizeof(UINT32));
    return Pixel;
}

#endif // __COMMON_FIXTURE_H__
