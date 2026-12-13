#include "oprom.h"
#include <Protocol/Gop3D.h>

#ifndef GPUMEMORY_H
#define GPUMEMORY_H

#define PAGE_SIZE 64
#define GPU_NO_MEM 0xFFFFFFFF

#define GPU_BUDDY_MAX_ORDER  25
#define GPU_BUDDY_NUM_ORDERS (GPU_BUDDY_MAX_ORDER + 1)
#define GPU_BUDDY_NONE       0xFFFFFFFF

typedef enum {
    GpuBuddyStateTail      = 0,
    GpuBuddyStateFree      = 1,
    GpuBuddyStateAllocated = 2
} GPU_BUDDY_BLOCK_STATE;

typedef struct {
    UINT32 Prev;
    UINT32 Next;
    UINT8  Order;
    UINT8  State;
} GPU_BUDDY_NODE;


struct GpuMemoryAllocator {
    // Buddy allocator state
    UINT32 pageCount;
    UINT32 totalMemSize;
    UINT8  maxOrder;

    UINT32 freeLists[GPU_BUDDY_NUM_ORDERS];
    UINT32 freeBlockCounts[GPU_BUDDY_NUM_ORDERS];
    UINT32 freeOrderMask;

    UINT32 usedPages;
    UINT32 allocationCount;

    GPU_BUDDY_NODE *nodes;

#ifdef MEM_DEBUG
    CHAR8  **allocationTags;
    UINT32  *requestedSizes;
    UINT32   totalRequestedBytes;
#endif

    VRAMADDR baseAddr;

    // PCI IO vars
    EFI_PCI_IO_PROTOCOL *PciIo;
    GPU_DMA_FENCE       *Fence;

    UINT8  MmioBarIndex;
    UINT8  VramBarIndex;
};

// Declare the global instance
extern struct GpuMemoryAllocator gpuMemAllocator;


/*---------------- Memory Management Macros & Declarations ----------------*/

// Initalizes gpuMemAllocator and maps out vram buffer
EFI_STATUS EFIAPI GpuMemoryAllocatorInit(IN EFI_PCI_IO_PROTOCOL *PciIo, IN UINT32 VRAMsize, IN VRAMADDR baseAddr, IN GPU_DMA_FENCE *Fence);

#ifdef MEM_DEBUG
    // DEBUG VERSION: Passes 'Tag' to implementation
    #define GpuAllocateMem(Size, Tag)         GpuAllocateMemImpl(Size, Tag)
    #define GpuAllocateMemAt(Size, Addr, Tag) GpuAllocateMemAtImpl(Size, Addr, Tag)

    VRAMADDR GpuAllocateMemImpl(IN UINT32 bytesToAlloc, IN CHAR8 *Tag);
    BOOLEAN  GpuAllocateMemAtImpl(IN UINT32 bytesToAlloc, IN VRAMADDR addr, IN CHAR8 *Tag);
#else
    // RELEASE VERSION: Removes 'Tag' argument
    #define GpuAllocateMem(Size, Tag)         GpuAllocateMemImpl(Size)
    #define GpuAllocateMemAt(Size, Addr, Tag) GpuAllocateMemAtImpl(Size, Addr)

    VRAMADDR GpuAllocateMemImpl(IN UINT32 bytesToAlloc);
    BOOLEAN  GpuAllocateMemAtImpl(IN UINT32 bytesToAlloc, IN VRAMADDR addr);
#endif

// Gives size of allocated buffer
UINT32 GpuGetAllocatedSize(IN VRAMADDR addr);

// Frees a block of memory at given address
BOOLEAN GpuFreeMem(IN VRAMADDR addr);


/*---------------- Read/Write Helper Functions ----------------*/

// Copies data from host to VRAM
EFI_STATUS EFIAPI GpuVramWrite(IN VRAMADDR destAddr, IN VOID* sourcePtr, IN UINT32 size);

// Copies data from host to VRAM using DMA
EFI_STATUS EFIAPI GpuDmaWrite(IN VRAMADDR destAddr, IN VOID* sourcePtr, IN UINT32 size);

// Copies data from VRAM to host
EFI_STATUS EFIAPI GpuVramRead(IN VOID* destAddr, IN VRAMADDR sourcePtr, IN UINT32 size);

// Clears/Sets given memory area with specified value
EFI_STATUS EFIAPI GpuVramSet(IN VRAMADDR DestAddr, IN UINT8 Value, IN UINT32 Size);


/*---------------- MMIO Register Access Functions ----------------*/
// These functions operate on the MMIO BAR (MmioBarIndex)
// They read/write single values, not buffers.

// --- 64-bit Registers ---
EFI_STATUS EFIAPI GpuMmioWrite64(IN UINT32 Offset, IN UINT64 Value);
UINT64     EFIAPI GpuMmioRead64(IN UINT32 Offset);

// --- 32-bit Registers (Most Common) ---
EFI_STATUS EFIAPI GpuMmioWrite32(IN UINT32 Offset, IN UINT32 Value);
UINT32     EFIAPI GpuMmioRead32(IN UINT32 Offset);

// --- 16-bit Registers ---
EFI_STATUS EFIAPI GpuMmioWrite16(IN UINT32 Offset, IN UINT16 Value);
UINT16     EFIAPI GpuMmioRead16(IN UINT32 Offset);

// --- 8-bit Registers ---
EFI_STATUS EFIAPI GpuMmioWrite8(IN UINT32 Offset, IN UINT8 Value);
UINT8      EFIAPI GpuMmioRead8(IN UINT32 Offset);


/*---------------- Debug Functions ----------------*/

// Prints total usage, free space, and fragmentation info
VOID EFIAPI GpuDebugPrintAllocatorStats(VOID);

// Prints a detailed map of continuous memory blocks (Used vs Free ranges)
VOID EFIAPI GpuDebugDumpMemoryMap(VOID);

// Prints a snapshot of GPU MMIO registers
VOID EFIAPI GpuDebugDumpMmio(VOID);

#endif