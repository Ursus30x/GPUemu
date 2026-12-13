#include <Uefi.h>

#include <Library/UefiLib.h>
#include <Library/DebugLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/UefiBootServicesTableLib.h> // gBS

#include <Protocol/Gop3D.h>

#include "ringbuffer.h"
#include "gpu_memory.h"
#include "vram.h"
#include "gpu_hw.h"
#include "sync.h"


#define RING_BUFFER_SIZE (1 << 16) // 64KB

STATIC GOP_3D_BLEND_OP mCurrentBlendOp = Gop3dBlendOpAdd;

/* -------------------------------------------------------------------------
 * Initialization & Teardown
 * ------------------------------------------------------------------------- */

STATIC VOID GpuRestoreDefaultFramebuffer(
  IN GPU_CONTEXT *Private
  )
{
    Private->CurrentFrameBufferAddr = Private->MainFrameBufferAddr;
    GpuMmioWrite32(REG_FRAMEBUFFER_ADDR, Private->MainFrameBufferAddr);
    GpuMmioWrite32(REG_FB_WIDTH_ADDR, Private->MainFrameBufferWidth);
    GpuMmioWrite32(REG_FB_HEIGHT_ADDR, Private->MainFrameBufferHeight);
}

STATIC EFI_STATUS GpuResetState(
  IN GOP_3D_PROTOCOL *This,
  IN BOOLEAN         FlushPending
  )
{
    EFI_STATUS Status = GpuCmdSync();
    if (EFI_ERROR(Status)) {
        return Status;
    }

    GpuDmaSync();

    if (FlushPending) {
        Status = GpuRingBufferFlush();
        if (EFI_ERROR(Status)) {
            return Status;
        }
    } else {
        GpuRingBufferClearCmdBuffer();
    }

    while (!GpuRingBufferIsIdle()) {
        gBS->Stall(10);
    }

    GPU_CONTEXT *Private = MY_GPU_PRIVATE_DATA_FROM_GOP3D(This);
    mCurrentBlendOp = Gop3dBlendOpAdd;
    ZeroMem(&Private->VertexAttribs, sizeof(Private->VertexAttribs));
    GpuRestoreDefaultFramebuffer(Private);

    GpuMmioWrite32(REG_GPU_RESET_ADDR, 1);
    return EFI_SUCCESS;
}

EFI_STATUS EFIAPI GpuInit(
  IN GOP_3D_PROTOCOL *This
  )
{
    EFI_STATUS Status = GpuResetState(This, FALSE);
    if (EFI_ERROR(Status)) {
        return Status;
    }

    // Enable GPU interrupts
    GpuRingBufferEnableInterrupts(TRUE);

    DEBUG((EFI_D_INFO, "GOP3D: Initialized.\n"));
    return EFI_SUCCESS;
}

EFI_STATUS EFIAPI GpuDestroy(
  IN GOP_3D_PROTOCOL *This
  )
{
    EFI_STATUS Status = GpuResetState(This, TRUE);
    if (EFI_ERROR(Status)) {
        return Status;
    }

    GpuRingBufferClearCmdBuffer();

    DEBUG((EFI_D_INFO, "GOP3D: Destroyed.\n"));
    return EFI_SUCCESS;
}

EFI_STATUS EFIAPI GpuSetMode(
  IN GOP_3D_PROTOCOL *This,
  IN UINT32 Mode
  )
{
  EFI_STATUS Status = GpuCmdSync();
  if (EFI_ERROR(Status)) {
    return Status;
  }

  if (Mode == GPU_MODE_GOP) {
    Status = GpuRingBufferFlush();
    if (EFI_ERROR(Status)) {
      return Status;
    }

    while (!GpuRingBufferIsIdle()) {
      gBS->Stall(10);
    }
  }

    GpuMmioWrite32(REG_GPU_MODE_ADDR, Mode);
    DEBUG((EFI_D_INFO, "GOP3D: SetMode(%d)\n", Mode));
    return EFI_SUCCESS;
}

/* -------------------------------------------------------------------------
 * Command Recording (Batch Building)
 * ------------------------------------------------------------------------- */

EFI_STATUS EFIAPI GpuCmdBegin(
  IN GOP_3D_PROTOCOL *This
  )
{
    return GpuRingBufferClearCmdBuffer();
}

EFI_STATUS EFIAPI GpuCmdEnd(
  IN GOP_3D_PROTOCOL *This
  )
{
    return EFI_SUCCESS;
}

/* -------------------------------------------------------------------------
 * Resource Binding
 * ------------------------------------------------------------------------- */

// Internal helper function
EFI_STATUS EFIAPI GpuCmdBindResourceGeneric(
  IN StateID StateId,
  IN VRAMADDR Address,
  IN UINT32 Size,
  IN DataType ElementType
  )
{
    Command cmd;
    cmd.opcode = CMD_SET_STATE;
    cmd.payload.state.state_id = StateId;

    GenericBufferConfig conf;
    conf.addr = Address;
    conf.size = Size;
    conf.element_type = ElementType;

    cmd.payload.state.value.buffer_config = conf;

    return GpuRingBufferAddCmd(&cmd, sizeof(Command));
}

EFI_STATUS EFIAPI GpuCmdBindVBO(
  IN GOP_3D_PROTOCOL *This,
  IN VRAMADDR GpuAddress,
  IN UINT32 Size
  )
{
    return GpuCmdBindResourceGeneric(STATE_ID_VBO_CONFIG, GpuAddress, Size,D_TYPE_VEC3);
}

EFI_STATUS EFIAPI GpuCmdBindIBO(
  IN GOP_3D_PROTOCOL *This,
  IN VRAMADDR GpuAddress,
  IN UINT32 Size
  )
{
    return GpuCmdBindResourceGeneric(STATE_ID_EDGE_CONFIG, GpuAddress, Size, D_TYPE_VEC2);
}

EFI_STATUS EFIAPI GpuCmdBindUBO(
  IN GOP_3D_PROTOCOL *This,
  IN VRAMADDR GpuAddress,
  IN UINT32 Size
  )
{
    return GpuCmdBindResourceGeneric(STATE_ID_UNIFORM_CONFIG, GpuAddress, Size, D_TYPE_MAT4);
}

EFI_STATUS EFIAPI GpuCmdBindVertShader(
  IN GOP_3D_PROTOCOL *This,
  IN VRAMADDR GpuAddress,
  IN UINT32 Size
  )
{
    Command cmd;
    cmd.opcode = CMD_SET_STATE;
    cmd.payload.state.state_id = STATE_ID_VERTEX_SHADER_PTR;
    cmd.payload.state.value.shader_ptrs.vs_addr = GpuAddress;

    return GpuRingBufferAddCmd(&cmd, sizeof(Command));
}

EFI_STATUS EFIAPI GpuCmdBindFragShader(
  IN GOP_3D_PROTOCOL *This,
  IN VRAMADDR GpuAddress,
  IN UINT32 Size
  )
{
    Command cmd;
    cmd.opcode = CMD_SET_STATE;
    cmd.payload.state.state_id = STATE_ID_FRAGMENT_SHADER_PTR;
    cmd.payload.state.value.shader_ptrs.fs_addr = GpuAddress;

    return GpuRingBufferAddCmd(&cmd, sizeof(Command));
}

EFI_STATUS EFIAPI GpuCmdBindCompShader(
  IN GOP_3D_PROTOCOL *This,
  IN VRAMADDR GpuAddress,
  IN UINT32 Size
  )
{
    Command cmd;
    cmd.opcode = CMD_SET_STATE;
    cmd.payload.state.state_id = STATE_ID_COMPUTE_SHADER_PTR;
    cmd.payload.state.value.shader_ptrs.cs_addr = GpuAddress;

    return GpuRingBufferAddCmd(&cmd, sizeof(Command));
}

EFI_STATUS EFIAPI GpuCmdBindTaskShader(
  IN GOP_3D_PROTOCOL *This,
  IN VRAMADDR GpuAddress,
  IN UINT32 Size
  )
{
    Command cmd;
    ZeroMem(&cmd, sizeof(Command));
    cmd.opcode = CMD_SET_STATE;
    cmd.payload.state.state_id = STATE_ID_TASK_SHADER_PTR;
    cmd.payload.state.value.shader_ptrs.ts_addr = GpuAddress;

    return GpuRingBufferAddCmd(&cmd, sizeof(Command));
}

EFI_STATUS EFIAPI GpuCmdBindMeshShader(
  IN GOP_3D_PROTOCOL *This,
  IN VRAMADDR GpuAddress,
  IN UINT32 Size
  )
{
    Command cmd;
    ZeroMem(&cmd, sizeof(Command));
    cmd.opcode = CMD_SET_STATE;
    cmd.payload.state.state_id = STATE_ID_MESH_SHADER_PTR;
    cmd.payload.state.value.shader_ptrs.ms_addr = GpuAddress;

    return GpuRingBufferAddCmd(&cmd, sizeof(Command));
}

EFI_STATUS EFIAPI GpuCmdBindSSBO(
  IN GOP_3D_PROTOCOL *This,
  IN UINT32 BindingSlot,
  IN VRAMADDR GpuAddress,
  IN UINT32 Size
  )
{
    Command cmd;
    cmd.opcode = CMD_SET_STATE;
    cmd.payload.state.state_id = STATE_ID_SSBO_CONFIG;
    cmd.payload.state.value.ssbo_config.binding = BindingSlot;
    cmd.payload.state.value.ssbo_config.addr = GpuAddress;
    cmd.payload.state.value.ssbo_config.size = Size;

    return GpuRingBufferAddCmd(&cmd, sizeof(Command));
}

EFI_STATUS EFIAPI GpuCmdBindTexture(
  IN GOP_3D_PROTOCOL *This,
  IN UINT32 BindingSlot,
  IN VRAMADDR DescAddress
  )
{
    Command cmd;
    cmd.opcode = CMD_SET_STATE;
    cmd.payload.state.state_id = STATE_ID_TEXTURE_CONFIG;
    cmd.payload.state.value.texture_config.binding_slot = BindingSlot;
    cmd.payload.state.value.texture_config.desc_vram_addr = DescAddress;

    return GpuRingBufferAddCmd(&cmd, sizeof(Command));
}


EFI_STATUS EFIAPI GpuCmdSetBlendState(
  IN GOP_3D_PROTOCOL      *This,
  IN BOOLEAN              EnableBlend,
  IN GOP_3D_BLEND_FACTOR  SrcFactor,
  IN GOP_3D_BLEND_FACTOR  DstFactor
)
{
  Command cmd;
  cmd.opcode = CMD_SET_STATE;
  cmd.payload.state.state_id = STATE_ID_BLEND_CONFIG;
  cmd.payload.state.value.blend_config.enable = EnableBlend;
  cmd.payload.state.value.blend_config.dst_factor = DstFactor;
  cmd.payload.state.value.blend_config.src_factor = SrcFactor;
  cmd.payload.state.value.blend_config.blend_op = (UINT8)mCurrentBlendOp;

  return GpuRingBufferAddCmd(&cmd, sizeof(Command));
}

EFI_STATUS EFIAPI GpuCmdSetBlendOp(
  IN GOP_3D_PROTOCOL  *This,
  IN GOP_3D_BLEND_OP  BlendOp
)
{
  Command cmd;
  mCurrentBlendOp = BlendOp;
  cmd.opcode = CMD_SET_STATE;
  cmd.payload.state.state_id = STATE_ID_BLEND_OP;
  cmd.payload.state.value.blend_op = (UINT8)BlendOp;

  return GpuRingBufferAddCmd(&cmd, sizeof(Command));
}

EFI_STATUS EFIAPI GpuCmdSetBlendEquation(
  IN GOP_3D_PROTOCOL        *This,
  IN GOP_3D_BLEND_EQUATION  BlendEquation
)
{
  return GpuCmdSetBlendOp(This, BlendEquation);
}

EFI_STATUS EFIAPI GpuCmdSetBlendStateEx(
  IN GOP_3D_PROTOCOL      *This,
  IN BOOLEAN              EnableBlend,
  IN GOP_3D_BLEND_FACTOR  SrcFactor,
  IN GOP_3D_BLEND_FACTOR  DstFactor,
  IN GOP_3D_BLEND_OP      BlendOp
)
{
  Command cmd;
  mCurrentBlendOp = BlendOp;
  cmd.opcode = CMD_SET_STATE;
  cmd.payload.state.state_id = STATE_ID_BLEND_CONFIG;
  cmd.payload.state.value.blend_config.enable = EnableBlend;
  cmd.payload.state.value.blend_config.dst_factor = DstFactor;
  cmd.payload.state.value.blend_config.src_factor = SrcFactor;
  cmd.payload.state.value.blend_config.blend_op = (UINT8)BlendOp;

  return GpuRingBufferAddCmd(&cmd, sizeof(Command));
}
EFI_STATUS EFIAPI GpuCmdSetDepthWrite(
  IN GOP_3D_PROTOCOL      *This,
  IN BOOLEAN              EnableDepthWrite
)
{
  Command cmd;
  cmd.opcode = CMD_SET_STATE;
  cmd.payload.state.state_id = STATE_ID_DEPTH_CONFIG;
  cmd.payload.state.value.depth_config.depth_write_enable = EnableDepthWrite;

  return GpuRingBufferAddCmd(&cmd, sizeof(Command));
}


/* -------------------------------------------------------------------------
 * Data Transfer
 * ------------------------------------------------------------------------- */



EFI_STATUS EFIAPI GpuFreeBuffer(
  IN  GOP_3D_PROTOCOL     *This,
  IN  VRAMADDR            *GpuAddress
)
{
    if (GpuAddress == NULL) {
      return EFI_INVALID_PARAMETER;
    }

    if (*GpuAddress != GPU_NULL_ADDR) {
        GpuFreeMem(*GpuAddress);
        *GpuAddress = GPU_NULL_ADDR;
    }

    return EFI_SUCCESS;
}

EFI_STATUS EFIAPI GpuCmdTransferBuffer(
  IN  GOP_3D_PROTOCOL     *This,
  IN  GOP_3D_BUFFER_TYPE  Type,
  IN  VOID                *HostData,
  IN  UINT32              Size,
  OUT VRAMADDR            *GpuAddress
  )
{
    if (HostData == NULL || Size == 0 || GpuAddress == NULL) {
        return EFI_INVALID_PARAMETER;
    }

    CHAR8 *Tag = "GENERIC";
    if (Type == Gop3dBufferTypeVertex) Tag = "VBO";
    else if (Type == Gop3dBufferTypeIndex) Tag = "IBO";
    else if (Type == Gop3dBufferTypeUniform) Tag = "UBO";
    else if (Type == Gop3dBufferTypeShaderCode) Tag = "SHADER";
    else if (Type == Gop3dBufferTypeTexture) Tag = "TEX";
    else if (Type == Gop3dBufferTypeTextureDesc) Tag = "TEXDESC";

    (VOID)Tag; // Suppress "unused variable" error if debug is disabled

    // Allocate VRAM
    VRAMADDR Addr = GpuAllocateMem(Size, Tag);
    if (Addr == GPU_NULL_ADDR) {
        return EFI_OUT_OF_RESOURCES;
    }

    Command cmd;
    ZeroMem(&cmd, sizeof(Command));
    cmd.opcode = CMD_DMA_TRANSFER;
    cmd.payload.dma.host_addr = (UINT64)(UINTN)HostData;
    cmd.payload.dma.vram_offset = Addr;
    cmd.payload.dma.size = Size;
    cmd.payload.dma.cmd = GPU_DMA_CMD_TO_VRAM;

    *GpuAddress = Addr;

    return GpuRingBufferAddCmd(&cmd, sizeof(Command));
}

EFI_STATUS EFIAPI GpuCmdUpdateBuffer(
  IN     GOP_3D_PROTOCOL     *This,
  IN     GOP_3D_BUFFER_TYPE  Type,
  IN     VOID                *HostData,
  IN     UINT32              Size,
  IN OUT VRAMADDR            *GpuAddress
)
{
    if (HostData == NULL || Size == 0 || GpuAddress == NULL) {
        return EFI_INVALID_PARAMETER;
    }

    VRAMADDR OldAddr = *GpuAddress;
    UINT32 OldSize = GpuGetAllocatedSize(OldAddr);

    // If existing buffer is large enough, just overwrite it
    if (OldSize >= Size) {
        Command cmd;
        ZeroMem(&cmd, sizeof(Command));
        cmd.opcode = CMD_DMA_TRANSFER;
        cmd.payload.dma.host_addr = (UINT64)(UINTN)HostData;
        cmd.payload.dma.vram_offset = OldAddr;
        cmd.payload.dma.size = Size;
        cmd.payload.dma.cmd = GPU_DMA_CMD_TO_VRAM;

        return GpuRingBufferAddCmd(&cmd, sizeof(Command));
    }

    // If updated size is bigger, try to allocate new buffer first
    VRAMADDR NewAddr = GPU_NULL_ADDR;
    EFI_STATUS Status = GpuCmdTransferBuffer(This, Type, HostData, Size, &NewAddr);

    if (EFI_ERROR(Status) || NewAddr == GPU_NULL_ADDR) {
        return EFI_OUT_OF_RESOURCES;
    }

    // TODO: Implement proper realloc mechanizm in memory allocator
    if (OldAddr != GPU_NULL_ADDR) {
        GpuFreeMem(OldAddr);
    }

    *GpuAddress = NewAddr;

    return EFI_SUCCESS;
}


EFI_STATUS EFIAPI GpuCmdReadBuffer(
  IN  GOP_3D_PROTOCOL     *This,
  IN  VRAMADDR            GpuAddress,
  OUT VOID                *HostData,
  IN  UINT32              Size
)
{
    if (HostData == NULL || Size == 0 || GpuAddress == 0) {
      return EFI_INVALID_PARAMETER;
    }

    GpuCmdSync();

    return GpuVramRead(HostData, GpuAddress, Size);
}

/* -------------------------------------------------------------------------
 * Drawing & Execution
 * ------------------------------------------------------------------------- */

EFI_STATUS EFIAPI GpuCmdClearFrame(
  IN GOP_3D_PROTOCOL *This,
  IN UINT32 Color
  )
{
    Command cmd;
    cmd.opcode = CMD_CLEAR_FRAMEBUFFER;
    cmd.payload.clear.options = 0b11; // Clear Color + Depth
    cmd.payload.clear.reserved[0] = 0;
    cmd.payload.clear.reserved[1] = 0;
    cmd.payload.clear.reserved[2] = 0;
    cmd.payload.clear.color = Color;

    return GpuRingBufferAddCmd(&cmd, sizeof(Command));
}

EFI_STATUS EFIAPI GpuCmdDraw(
  IN GOP_3D_PROTOCOL      *This,
  IN GOP_3D_TOPOLOGY      Topology,
  IN UINT32               VertexCount
  )
{
    PrimitiveType primType = PRIMITIVE_TYPE_TRIANGLES;

    if (Topology == Gop3dTopologyLines) {
        primType = PRIMITIVE_TYPE_LINES;
    } else if (Topology == Gop3dTopologyPoints) {
        primType = PRIMITIVE_TYPE_POINTS;
    } else if (Topology == Gop3dTopologyLineStrip) {
        primType = PRIMITIVE_TYPE_LINE_STRIP;
    } else if (Topology == Gop3dTopologyTriangleStrip) {
        primType = PRIMITIVE_TYPE_TRIANGLE_STRIP;
    } else if (Topology == Gop3dTopologyTriangleFan) {
        primType = PRIMITIVE_TYPE_TRIANGLE_FAN;
    } else if (Topology == Gop3dTopologyQuads) {
        primType = PRIMITIVE_TYPE_QUADS;
    }
    Command cmd;
    cmd.opcode = CMD_DRAW_PRIMITIVE;
    cmd.payload.draw.type = primType;

    return GpuRingBufferAddCmd(&cmd, sizeof(Command));
}

EFI_STATUS EFIAPI GpuCmdDispatchCompute(
  IN GOP_3D_PROTOCOL      *This,
  IN UINT32               GroupCountX,
  IN UINT32               GroupCountY,
  IN UINT32               GroupCountZ
  )
{
    Command cmd;
    cmd.opcode = CMD_DISPATCH;
    cmd.payload.dispatch.group_count_x = GroupCountX;
    cmd.payload.dispatch.group_count_y = GroupCountY;
    cmd.payload.dispatch.group_count_z = GroupCountZ;

    return GpuRingBufferAddCmd(&cmd, sizeof(Command));
}

EFI_STATUS EFIAPI GpuCmdDispatchComputeIndirect(
  IN GOP_3D_PROTOCOL      *This,
  IN VRAMADDR             IndirectOffset
  )
{
    Command cmd;
    cmd.opcode = CMD_DISPATCH_INDIRECT;
    cmd.payload.dispatch_indirect.indirect_offset = IndirectOffset;

    return GpuRingBufferAddCmd(&cmd, sizeof(Command));
}

EFI_STATUS EFIAPI GpuCmdDrawMeshTasks(
  IN GOP_3D_PROTOCOL      *This,
  IN UINT32               GroupCountX,
  IN UINT32               GroupCountY,
  IN UINT32               GroupCountZ
  )
{
    Command cmd;
    ZeroMem(&cmd, sizeof(Command));
    cmd.opcode = CMD_DRAW_MESH_TASKS;
    cmd.payload.draw_mesh_tasks.group_count_x = GroupCountX;
    cmd.payload.draw_mesh_tasks.group_count_y = GroupCountY;
    cmd.payload.draw_mesh_tasks.group_count_z = GroupCountZ;

    return GpuRingBufferAddCmd(&cmd, sizeof(Command));
}

EFI_STATUS EFIAPI GpuCmdDrawMeshTasksIndirect(
  IN GOP_3D_PROTOCOL      *This,
  IN VRAMADDR             IndirectOffset
  )
{
    Command cmd;
    ZeroMem(&cmd, sizeof(Command));
    cmd.opcode = CMD_DRAW_MESH_TASKS_INDIRECT;
    cmd.payload.draw_mesh_tasks_indirect.indirect_offset = IndirectOffset;

    return GpuRingBufferAddCmd(&cmd, sizeof(Command));
}

EFI_STATUS EFIAPI GpuSubmitCmd(
  IN GOP_3D_PROTOCOL *This
  )
{
    // Ensure previous batch is done before kicking new one
    GpuCmdSync();

    EFI_STATUS Status = GpuRingBufferFlush();
    if (!EFI_ERROR(Status)) {
        GPU_CONTEXT *Private = MY_GPU_PRIVATE_DATA_FROM_GOP3D(This);
        Private->DmaFence.CmdBusy = TRUE;
    }

#ifdef MEM_DEBUG
    DEBUG((DEBUG_INFO, "Mem Dump after command submition\n"));
    GpuDebugDumpMemoryMap();
    GpuDebugDumpMmio();
#endif


    return Status;
}

EFI_STATUS EFIAPI GpuPresent(
  IN GOP_3D_PROTOCOL *This
  )
{
    // If there's recorded commands, submit them
    GpuSubmitCmd(This);

    // Later there will be handling of multi-buffering, right now its a frontend for command submition

    return EFI_SUCCESS;
}

EFI_STATUS EFIAPI GpuProtocolCmdSync(
  IN GOP_3D_PROTOCOL *This
  )
{
    (VOID)This;
    return GpuCmdSync();
}

EFI_STATUS EFIAPI GpuGetFrameBuffer(
  IN  GOP_3D_PROTOCOL *This,
  OUT VRAMADDR        *GpuAddress
  )
{
    if (This == NULL || GpuAddress == NULL) {
        return EFI_INVALID_PARAMETER;
    }

    GPU_CONTEXT *Private = MY_GPU_PRIVATE_DATA_FROM_GOP3D(This);
    *GpuAddress = Private->CurrentFrameBufferAddr;
    return EFI_SUCCESS;
}

// TODO: Rendering directly to an arbitrary GOP_3D_IMAGE and format conversion are not supported yet.
EFI_STATUS EFIAPI GpuCreateImage(
  IN  GOP_3D_PROTOCOL     *This,
  IN  UINT32              Width,
  IN  UINT32              Height,
  IN  GOP_3D_PIXEL_FORMAT Format,
  OUT GOP_3D_IMAGE        *Image
  )
{
    if (This == NULL || Image == NULL || Width == 0 || Height == 0) {
        return EFI_INVALID_PARAMETER;
    }
    if (Format != Gop3dPixelFormatBgra8 && Format != Gop3dPixelFormatRgba8) {
        return EFI_INVALID_PARAMETER;
    }

    UINT64 TotalBytes = (UINT64)Width * (UINT64)Height * 4ULL;
    if (TotalBytes == 0 || TotalBytes > MAX_UINT32) {
        return EFI_INVALID_PARAMETER;
    }

    UINT32 Size = (UINT32)TotalBytes;
    VRAMADDR Addr = GpuAllocateMem(Size, "IMAGE");
    if (Addr == GPU_NULL_ADDR || Addr == GPU_NO_MEM) {
        return EFI_OUT_OF_RESOURCES;
    }

    Image->Addr   = Addr;
    Image->Width  = Width;
    Image->Height = Height;
    Image->Pitch  = Width * 4;
    Image->Size   = Size;
    Image->Format = Format;
    return EFI_SUCCESS;
}

// TODO: Arbitrary GOP_3D_IMAGE pipeline support is incomplete (see GpuCreateImage).
EFI_STATUS EFIAPI GpuDestroyImage(
  IN     GOP_3D_PROTOCOL *This,
  IN OUT GOP_3D_IMAGE    *Image
  )
{
    (VOID)This;
    if (Image == NULL) {
        return EFI_INVALID_PARAMETER;
    }

    if (Image->Addr != GPU_NULL_ADDR) {
        GpuFreeMem(Image->Addr);
    }
    ZeroMem(Image, sizeof(GOP_3D_IMAGE));
    return EFI_SUCCESS;
}

EFI_STATUS EFIAPI GpuCreateFramebuffer(
  IN  GOP_3D_PROTOCOL    *This,
  OUT GOP_3D_FRAMEBUFFER *Framebuffer
  )
{
    if (This == NULL || Framebuffer == NULL) {
        return EFI_INVALID_PARAMETER;
    }

    GPU_CONTEXT *Private = MY_GPU_PRIVATE_DATA_FROM_GOP3D(This);
    ZeroMem(Framebuffer, sizeof(GOP_3D_FRAMEBUFFER));

    EFI_STATUS Status = GpuCreateImage(
        This,
        Private->MainFrameBufferWidth,
        Private->MainFrameBufferHeight,
        Private->MainFrameBufferFormat,
        &Framebuffer->Image
    );
    if (EFI_ERROR(Status)) {
        return Status;
    }

    Framebuffer->IsMain = FALSE;
    return EFI_SUCCESS;
}

EFI_STATUS EFIAPI GpuDestroyFramebuffer(
  IN     GOP_3D_PROTOCOL    *This,
  IN OUT GOP_3D_FRAMEBUFFER *Framebuffer
  )
{
    if (Framebuffer == NULL) {
        return EFI_INVALID_PARAMETER;
    }

    if (!Framebuffer->IsMain) {
        GpuDestroyImage(This, &Framebuffer->Image);
    }
    ZeroMem(Framebuffer, sizeof(GOP_3D_FRAMEBUFFER));
    return EFI_SUCCESS;
}

STATIC EFI_STATUS GpuEnqueueFramebufferState(
  IN  GOP_3D_PROTOCOL    *This,
  IN  GOP_3D_FRAMEBUFFER *Framebuffer OPTIONAL,
  IN  StateID            StateId,
  OUT VRAMADDR           *SelectedAddr OPTIONAL
  )
{
    if (This == NULL) {
        return EFI_INVALID_PARAMETER;
    }

    GPU_CONTEXT *Private = MY_GPU_PRIVATE_DATA_FROM_GOP3D(This);
    VRAMADDR TargetAddr  = Private->MainFrameBufferAddr;
    UINT32   TargetW     = Private->MainFrameBufferWidth;
    UINT32   TargetH     = Private->MainFrameBufferHeight;

    if (Framebuffer != NULL && !Framebuffer->IsMain) {
        if (Framebuffer->Image.Addr == GPU_NULL_ADDR ||
            Framebuffer->Image.Width == 0 ||
            Framebuffer->Image.Height == 0) {
            return EFI_INVALID_PARAMETER;
        }
        TargetAddr = Framebuffer->Image.Addr;
        TargetW    = Framebuffer->Image.Width;
        TargetH    = Framebuffer->Image.Height;
    }

    Command cmd;
    ZeroMem(&cmd, sizeof(Command));
    cmd.opcode = CMD_SET_STATE;
    cmd.payload.state.state_id = StateId;
    cmd.payload.state.value.framebuffer_config.fb_addr = TargetAddr;
    cmd.payload.state.value.framebuffer_config.width   = TargetW;
    cmd.payload.state.value.framebuffer_config.height  = TargetH;

    EFI_STATUS Status = GpuRingBufferAddCmd(&cmd, sizeof(Command));
    if (!EFI_ERROR(Status) && SelectedAddr != NULL) {
        *SelectedAddr = TargetAddr;
    }
    return Status;
}

EFI_STATUS EFIAPI GpuCmdSetRenderFrameBuffer(
  IN GOP_3D_PROTOCOL    *This,
  IN GOP_3D_FRAMEBUFFER *Framebuffer OPTIONAL
  )
{
    if (This == NULL) {
        return EFI_INVALID_PARAMETER;
    }

    GPU_CONTEXT *Private = MY_GPU_PRIVATE_DATA_FROM_GOP3D(This);
    return GpuEnqueueFramebufferState(
        This,
        Framebuffer,
        STATE_ID_RENDER_FRAMEBUFFER_CONFIG,
        &Private->CurrentFrameBufferAddr
    );
}

EFI_STATUS EFIAPI GpuCmdSetDisplayFrameBuffer(
  IN GOP_3D_PROTOCOL    *This,
  IN GOP_3D_FRAMEBUFFER *Framebuffer OPTIONAL
  )
{
    return GpuEnqueueFramebufferState(
        This,
        Framebuffer,
        STATE_ID_DISPLAY_FRAMEBUFFER_CONFIG,
        NULL
    );
}

// TODO: Untested / no pixel format conversion when blitting between differing formats.
EFI_STATUS EFIAPI GpuCmdBlitImage(
  IN GOP_3D_PROTOCOL *This,
  IN GOP_3D_IMAGE    *SrcImage,
  IN GOP_3D_IMAGE    *DstImage OPTIONAL
  )
{
    if (This == NULL || SrcImage == NULL ||
        SrcImage->Addr == GPU_NULL_ADDR ||
        SrcImage->Width == 0 || SrcImage->Height == 0) {
        return EFI_INVALID_PARAMETER;
    }

    GPU_CONTEXT *Private = MY_GPU_PRIVATE_DATA_FROM_GOP3D(This);
    VRAMADDR DstAddr = Private->MainFrameBufferAddr;
    UINT32   DstW    = Private->MainFrameBufferWidth;
    UINT32   DstH    = Private->MainFrameBufferHeight;

    if (DstImage != NULL) {
        if (DstImage->Addr == GPU_NULL_ADDR ||
            DstImage->Width == 0 || DstImage->Height == 0) {
            return EFI_INVALID_PARAMETER;
        }
        DstAddr = DstImage->Addr;
        DstW    = DstImage->Width;
        DstH    = DstImage->Height;
    }

    Command cmd;
    ZeroMem(&cmd, sizeof(Command));
    cmd.opcode = CMD_BLIT_IMAGE;
    cmd.payload.blit_image.src_addr   = SrcImage->Addr;
    cmd.payload.blit_image.dst_addr   = DstAddr;
    cmd.payload.blit_image.src_width  = SrcImage->Width;
    cmd.payload.blit_image.src_height = SrcImage->Height;
    cmd.payload.blit_image.dst_width  = DstW;
    cmd.payload.blit_image.dst_height = DstH;

    return GpuRingBufferAddCmd(&cmd, sizeof(Command));
}
EFI_STATUS EFIAPI GpuCmdVertexAttribPointer(
  IN GOP_3D_PROTOCOL *This,
  IN UINT32          Location,
  IN UINT32          NumComponents,
  IN UINT32          Type,
  IN BOOLEAN         Normalized,
  IN UINT32          Stride,
  IN UINT32          Offset
  )
{
  if (Location >= MAX_ATTRIBUTES_PER_SHADER) {
    return EFI_INVALID_PARAMETER;
  }

  GPU_CONTEXT *Private = MY_GPU_PRIVATE_DATA_FROM_GOP3D(This);
  GpuVertexAttribDesc *desc = &Private->VertexAttribs.attribs[Location];

  desc->location   = Location;
  desc->size       = NumComponents;
  desc->type       = Type;
  desc->normalized = Normalized ? 1 : 0;
  desc->stride     = Stride;
  desc->offset     = Offset;

  Command cmd;
  cmd.opcode = CMD_SET_STATE;
  cmd.payload.state.state_id = STATE_ID_VERTEX_ATTRIB_CONFIG;
  cmd.payload.state.value.attrib_config = Private->VertexAttribs;

  return GpuRingBufferAddCmd(&cmd, sizeof(Command));
}

EFI_STATUS EFIAPI GpuCmdEnableVertexAttribArray(
  IN GOP_3D_PROTOCOL *This,
  IN UINT32          Location
  )
{
  if (Location >= MAX_ATTRIBUTES_PER_SHADER) {
    return EFI_INVALID_PARAMETER;
  }

  GPU_CONTEXT *Private = MY_GPU_PRIVATE_DATA_FROM_GOP3D(This);
  Private->VertexAttribs.enabled_mask |= (1u << Location);
  Private->VertexAttribs.attribs[Location].enabled = 1;

  Command cmd;
  cmd.opcode = CMD_SET_STATE;
  cmd.payload.state.state_id = STATE_ID_VERTEX_ATTRIB_CONFIG;
  cmd.payload.state.value.attrib_config = Private->VertexAttribs;

  return GpuRingBufferAddCmd(&cmd, sizeof(Command));
}

EFI_STATUS EFIAPI GpuCmdDisableVertexAttribArray(
  IN GOP_3D_PROTOCOL *This,
  IN UINT32          Location
  )
{
  if (Location >= MAX_ATTRIBUTES_PER_SHADER) {
    return EFI_INVALID_PARAMETER;
  }

  GPU_CONTEXT *Private = MY_GPU_PRIVATE_DATA_FROM_GOP3D(This);
  Private->VertexAttribs.enabled_mask &= ~(1u << Location);
  Private->VertexAttribs.attribs[Location].enabled = 0;

  Command cmd;
  cmd.opcode = CMD_SET_STATE;
  cmd.payload.state.state_id = STATE_ID_VERTEX_ATTRIB_CONFIG;
  cmd.payload.state.value.attrib_config = Private->VertexAttribs;

  return GpuRingBufferAddCmd(&cmd, sizeof(Command));
}

/* -------------------------------------------------------------------------
 * Protocol Setup
 * ------------------------------------------------------------------------- */

EFI_STATUS EFIAPI Gop3DSetup(IN OUT GPU_CONTEXT *Private)
{
  DEBUG((DEBUG_INFO, "GOP3D: Setting up GOP3D protocol\n"));

  GpuRingBufferInit(RING_BUFFER_SIZE);

  // Link Implementation to Protocol Pointers
  Private->Gop3dProtocol.GpuInit                       = GpuInit;
  Private->Gop3dProtocol.GpuDestroy                    = GpuDestroy;
  Private->Gop3dProtocol.GpuSetMode                    = GpuSetMode;

  Private->Gop3dProtocol.GpuCmdBegin                   = GpuCmdBegin;
  Private->Gop3dProtocol.GpuCmdEnd                     = GpuCmdEnd;

  Private->Gop3dProtocol.GpuCmdBindUBO                 = GpuCmdBindUBO;
  Private->Gop3dProtocol.GpuCmdBindVBO                 = GpuCmdBindVBO;
  Private->Gop3dProtocol.GpuCmdBindIBO                 = GpuCmdBindIBO;
  Private->Gop3dProtocol.GpuCmdBindFragShader          = GpuCmdBindFragShader;
  Private->Gop3dProtocol.GpuCmdBindVertShader          = GpuCmdBindVertShader;
  Private->Gop3dProtocol.GpuCmdBindTexture             = GpuCmdBindTexture;

  Private->Gop3dProtocol.GpuCmdSetBlendState           = GpuCmdSetBlendState;
  Private->Gop3dProtocol.GpuCmdSetDepthWrite           = GpuCmdSetDepthWrite;

  Private->Gop3dProtocol.GpuFreeBuffer                 = GpuFreeBuffer;

  Private->Gop3dProtocol.GpuCmdTransferBuffer          = GpuCmdTransferBuffer;
  Private->Gop3dProtocol.GpuCmdUpdateBuffer            = GpuCmdUpdateBuffer;

  Private->Gop3dProtocol.GpuCmdBindCompShader          = GpuCmdBindCompShader;
  Private->Gop3dProtocol.GpuCmdBindSSBO                = GpuCmdBindSSBO;

  Private->Gop3dProtocol.GpuCmdReadBuffer              = GpuCmdReadBuffer;

  Private->Gop3dProtocol.GpuCmdDispatchCompute         = GpuCmdDispatchCompute;
  Private->Gop3dProtocol.GpuCmdDispatchComputeIndirect = GpuCmdDispatchComputeIndirect;

  Private->Gop3dProtocol.GpuCmdDraw                    = GpuCmdDraw;
  Private->Gop3dProtocol.GpuCmdClearFrame              = GpuCmdClearFrame;

  Private->Gop3dProtocol.GpuSubmitCmd                  = GpuSubmitCmd;
  Private->Gop3dProtocol.GpuPresent                    = GpuPresent;
  Private->Gop3dProtocol.GpuCmdSync                    = GpuProtocolCmdSync;
  Private->Gop3dProtocol.GpuGetFrameBuffer             = GpuGetFrameBuffer;
  Private->Gop3dProtocol.GpuCreateImage                = GpuCreateImage;
  Private->Gop3dProtocol.GpuDestroyImage               = GpuDestroyImage;
  Private->Gop3dProtocol.GpuCreateFramebuffer          = GpuCreateFramebuffer;
  Private->Gop3dProtocol.GpuDestroyFramebuffer         = GpuDestroyFramebuffer;
  Private->Gop3dProtocol.GpuCmdSetRenderFrameBuffer    = GpuCmdSetRenderFrameBuffer;
  Private->Gop3dProtocol.GpuCmdSetDisplayFrameBuffer   = GpuCmdSetDisplayFrameBuffer;
  Private->Gop3dProtocol.GpuCmdBlitImage               = GpuCmdBlitImage;

  Private->Gop3dProtocol.GpuCmdVertexAttribPointer       = GpuCmdVertexAttribPointer;
  Private->Gop3dProtocol.GpuCmdEnableVertexAttribArray  = GpuCmdEnableVertexAttribArray;
  Private->Gop3dProtocol.GpuCmdDisableVertexAttribArray = GpuCmdDisableVertexAttribArray;

  Private->Gop3dProtocol.GpuCmdSetBlendOp                = GpuCmdSetBlendOp;
  Private->Gop3dProtocol.GpuCmdSetBlendEquation          = GpuCmdSetBlendEquation;
  Private->Gop3dProtocol.GpuCmdSetBlendStateEx          = GpuCmdSetBlendStateEx;

  Private->Gop3dProtocol.GpuCmdBindTaskShader            = GpuCmdBindTaskShader;
  Private->Gop3dProtocol.GpuCmdBindMeshShader            = GpuCmdBindMeshShader;
  Private->Gop3dProtocol.GpuCmdDrawMeshTasks             = GpuCmdDrawMeshTasks;
  Private->Gop3dProtocol.GpuCmdDrawMeshTasksIndirect     = GpuCmdDrawMeshTasksIndirect;

  return EFI_SUCCESS;
}