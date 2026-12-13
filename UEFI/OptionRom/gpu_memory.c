#include <Library/UefiLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/UefiBootServicesTableLib.h> // gBS
#include "gpu_memory.h"
#include "sync.h"

// Definition of the global allocator instance
struct GpuMemoryAllocator gpuMemAllocator;

/* -------------------------------------------------------------------------
 * Internal Helper Functions
 * ------------------------------------------------------------------------- */

STATIC UINT8 BuddyPagesToOrder(IN UINT32 Pages)
{
    UINT8  Order = 0;
    UINT32 BlockPages = 1;

    while (BlockPages < Pages && Order < GPU_BUDDY_MAX_ORDER) {
        BlockPages <<= 1;
        Order++;
    }

    return Order;
}

STATIC VOID BuddyFreeListPush(
    IN UINT32 Page,
    IN UINT8  Order)
{
    UINT32 OldHead = gpuMemAllocator.freeLists[Order];

    gpuMemAllocator.nodes[Page].State = GpuBuddyStateFree;
    gpuMemAllocator.nodes[Page].Order = Order;
    gpuMemAllocator.nodes[Page].Prev  = GPU_BUDDY_NONE;
    gpuMemAllocator.nodes[Page].Next  = OldHead;

    if (OldHead != GPU_BUDDY_NONE) {
        gpuMemAllocator.nodes[OldHead].Prev = Page;
    }

    gpuMemAllocator.freeLists[Order] = Page;
    gpuMemAllocator.freeBlockCounts[Order]++;
    gpuMemAllocator.freeOrderMask |= (1U << Order);
}

STATIC VOID BuddyFreeListRemove(
    IN UINT32 Page,
    IN UINT8  Order)
{
    UINT32 Prev = gpuMemAllocator.nodes[Page].Prev;
    UINT32 Next = gpuMemAllocator.nodes[Page].Next;

    if (Prev != GPU_BUDDY_NONE) {
        gpuMemAllocator.nodes[Prev].Next = Next;
    } else {
        gpuMemAllocator.freeLists[Order] = Next;
    }

    if (Next != GPU_BUDDY_NONE) {
        gpuMemAllocator.nodes[Next].Prev = Prev;
    }

    gpuMemAllocator.nodes[Page].Prev  = GPU_BUDDY_NONE;
    gpuMemAllocator.nodes[Page].Next  = GPU_BUDDY_NONE;
    gpuMemAllocator.nodes[Page].State = GpuBuddyStateTail;
    gpuMemAllocator.nodes[Page].Order = 0;

    gpuMemAllocator.freeBlockCounts[Order]--;
    if (gpuMemAllocator.freeLists[Order] == GPU_BUDDY_NONE) {
        gpuMemAllocator.freeOrderMask &= ~(1U << Order);
    }
}

STATIC UINT32 BuddyFreeListPop(IN UINT8 Order)
{
    UINT32 Page = gpuMemAllocator.freeLists[Order];
    if (Page == GPU_BUDDY_NONE) {
        return GPU_BUDDY_NONE;
    }

    BuddyFreeListRemove(Page, Order);
    return Page;
}

STATIC UINT8 BuddyFindFreeOrder(IN UINT8 MinOrder)
{
    if (MinOrder > gpuMemAllocator.maxOrder) {
        return 0xFF;
    }

    UINT32 Mask = gpuMemAllocator.freeOrderMask & (~0U << MinOrder);
    if (Mask == 0) {
        return 0xFF;
    }

    UINT8 Order = MinOrder;
    while ((Mask & (1U << Order)) == 0) {
        Order++;
    }

    return Order;
}

/* -------------------------------------------------------------------------
 * Memory Allocation Functions
 * ------------------------------------------------------------------------- */

EFI_STATUS EFIAPI GpuMemoryAllocatorInit(
    IN EFI_PCI_IO_PROTOCOL *PciIo,
    IN UINT32 VRAMsize,
    IN VRAMADDR baseAddr,
    IN GPU_DMA_FENCE *Fence)
{
    GpuCmdSync();
    GpuDmaSync();

    // Release previous metadata if re-initializing
    if (gpuMemAllocator.nodes != NULL) {
        FreePool(gpuMemAllocator.nodes);
        gpuMemAllocator.nodes = NULL;
    }
#ifdef MEM_DEBUG
    if (gpuMemAllocator.allocationTags != NULL) {
        FreePool(gpuMemAllocator.allocationTags);
        gpuMemAllocator.allocationTags = NULL;
    }
    if (gpuMemAllocator.requestedSizes != NULL) {
        FreePool(gpuMemAllocator.requestedSizes);
        gpuMemAllocator.requestedSizes = NULL;
    }
#endif

    UINT32 PageCount = VRAMsize / PAGE_SIZE;
    if (PageCount == 0) {
        return EFI_INVALID_PARAMETER;
    }

    // Zero-init defaults every page to GpuBuddyStateTail
    gpuMemAllocator.nodes = AllocateZeroPool(PageCount * sizeof(GPU_BUDDY_NODE));
    if (gpuMemAllocator.nodes == NULL) {
        return EFI_OUT_OF_RESOURCES;
    }

#ifdef MEM_DEBUG
    gpuMemAllocator.allocationTags = AllocateZeroPool(PageCount * sizeof(CHAR8*));
    gpuMemAllocator.requestedSizes = AllocateZeroPool(PageCount * sizeof(UINT32));
    if (gpuMemAllocator.allocationTags == NULL || gpuMemAllocator.requestedSizes == NULL) {
        FreePool(gpuMemAllocator.nodes);
        gpuMemAllocator.nodes = NULL;
        if (gpuMemAllocator.allocationTags != NULL) {
            FreePool(gpuMemAllocator.allocationTags);
            gpuMemAllocator.allocationTags = NULL;
        }
        if (gpuMemAllocator.requestedSizes != NULL) {
            FreePool(gpuMemAllocator.requestedSizes);
            gpuMemAllocator.requestedSizes = NULL;
        }
        return EFI_OUT_OF_RESOURCES;
    }
#endif

    // Initialize free lists and counters
    for (UINT32 i = 0; i < GPU_BUDDY_NUM_ORDERS; i++) {
        gpuMemAllocator.freeLists[i]       = GPU_BUDDY_NONE;
        gpuMemAllocator.freeBlockCounts[i] = 0;
    }

    gpuMemAllocator.pageCount       = PageCount;
    gpuMemAllocator.totalMemSize    = PageCount * PAGE_SIZE;
    gpuMemAllocator.freeOrderMask   = 0;
    gpuMemAllocator.usedPages       = 0;
    gpuMemAllocator.allocationCount = 0;
#ifdef MEM_DEBUG
    gpuMemAllocator.totalRequestedBytes = 0;
#endif

    // Seed free lists with maximal aligned power-of-2 blocks covering [0, PageCount)
    UINT32 CurPage      = 0;
    UINT8  HighestOrder = 0;
    while (CurPage < PageCount) {
        UINT32 Remaining = PageCount - CurPage;
        UINT8  Order     = 0;

        while (Order < GPU_BUDDY_MAX_ORDER) {
            UINT32 NextSize = 1U << (Order + 1);
            if (NextSize > Remaining || (CurPage & (NextSize - 1)) != 0) {
                break;
            }
            Order++;
        }

        BuddyFreeListPush(CurPage, Order);
        if (Order > HighestOrder) {
            HighestOrder = Order;
        }
        CurPage += (1U << Order);
    }

    gpuMemAllocator.maxOrder = HighestOrder;
    gpuMemAllocator.baseAddr = baseAddr;

    // PCI IO init
    gpuMemAllocator.PciIo        = PciIo;
    gpuMemAllocator.Fence        = Fence;
    gpuMemAllocator.MmioBarIndex = GPU_MMIO_BAR;
    gpuMemAllocator.VramBarIndex = GPU_VRAM_BAR;

    return EFI_SUCCESS;
}

// Implementation with conditional compilation for Tag argument
#ifdef MEM_DEBUG
VRAMADDR GpuAllocateMemImpl(IN UINT32 bytesToAlloc, IN CHAR8 *Tag)
#else
VRAMADDR GpuAllocateMemImpl(IN UINT32 bytesToAlloc)
#endif
{
    if (gpuMemAllocator.nodes == NULL || bytesToAlloc == 0) {
        return GPU_NO_MEM;
    }

    UINT64 PagesNeeded64 = ((UINT64)bytesToAlloc + PAGE_SIZE - 1) / PAGE_SIZE;
    if (PagesNeeded64 > gpuMemAllocator.pageCount) {
        return GPU_NO_MEM;
    }

    UINT32 PagesNeeded = (UINT32)PagesNeeded64;
    UINT8  TargetOrder = BuddyPagesToOrder(PagesNeeded);
    if (TargetOrder > gpuMemAllocator.maxOrder || (1U << TargetOrder) < PagesNeeded) {
        return GPU_NO_MEM;
    }

    UINT8 FoundOrder = BuddyFindFreeOrder(TargetOrder);
    if (FoundOrder == 0xFF) {
        return GPU_NO_MEM;
    }

    UINT32 Page = BuddyFreeListPop(FoundOrder);
    if (Page == GPU_BUDDY_NONE) {
        return GPU_NO_MEM;
    }

    // Split down to TargetOrder, pushing right-hand buddies onto free lists
    UINT8 CurOrder = FoundOrder;
    while (CurOrder > TargetOrder) {
        CurOrder--;
        UINT32 BuddyPage = Page + (1U << CurOrder);
        BuddyFreeListPush(BuddyPage, CurOrder);
    }

    gpuMemAllocator.nodes[Page].State = GpuBuddyStateAllocated;
    gpuMemAllocator.nodes[Page].Order = TargetOrder;
    gpuMemAllocator.nodes[Page].Prev  = GPU_BUDDY_NONE;
    gpuMemAllocator.nodes[Page].Next  = GPU_BUDDY_NONE;

    gpuMemAllocator.usedPages += (1U << TargetOrder);
    gpuMemAllocator.allocationCount++;

#ifdef MEM_DEBUG
    // Store the tag pointer (assumed to be a string literal or persistent)
    gpuMemAllocator.allocationTags[Page] = Tag;
    gpuMemAllocator.requestedSizes[Page] = bytesToAlloc;
    gpuMemAllocator.totalRequestedBytes += bytesToAlloc;
#endif

    return Page * PAGE_SIZE;
}

#ifdef MEM_DEBUG
BOOLEAN GpuAllocateMemAtImpl(IN UINT32 bytesToAlloc, IN VRAMADDR addr, IN CHAR8 *Tag)
#else
BOOLEAN GpuAllocateMemAtImpl(IN UINT32 bytesToAlloc, IN VRAMADDR addr)
#endif
{
    if (gpuMemAllocator.nodes == NULL || bytesToAlloc == 0 || (addr % PAGE_SIZE) != 0) {
        return FALSE;
    }

    UINT64 PagesNeeded64 = ((UINT64)bytesToAlloc + PAGE_SIZE - 1) / PAGE_SIZE;
    if (PagesNeeded64 > gpuMemAllocator.pageCount) {
        return FALSE;
    }

    UINT32 PagesNeeded = (UINT32)PagesNeeded64;
    UINT8  TargetOrder = BuddyPagesToOrder(PagesNeeded);
    if (TargetOrder > gpuMemAllocator.maxOrder || (1U << TargetOrder) < PagesNeeded) {
        return FALSE;
    }

    UINT32 BlockPages = 1U << TargetOrder;
    UINT32 Page       = addr / PAGE_SIZE;

    // Check bounds and buddy alignment
    if (Page >= gpuMemAllocator.pageCount ||
        BlockPages > gpuMemAllocator.pageCount - Page ||
        (Page & (BlockPages - 1)) != 0) {
        return FALSE;
    }

    // Find enclosing free block
    UINT8  FoundOrder   = 0xFF;
    UINT32 AncestorPage = 0;

    for (UINT8 j = TargetOrder; j <= gpuMemAllocator.maxOrder; j++) {
        UINT32 Cand = Page & ~((1U << j) - 1);
        UINT8  State = gpuMemAllocator.nodes[Cand].State;
        UINT8  Order = gpuMemAllocator.nodes[Cand].Order;

        if (State == GpuBuddyStateFree && Order == j) {
            FoundOrder   = j;
            AncestorPage = Cand;
            break;
        }
        if (State == GpuBuddyStateAllocated && Order == j) {
            return FALSE;
        }
    }

    if (FoundOrder == 0xFF) {
        return FALSE;
    }

    // Split enclosing block down to Page
    BuddyFreeListRemove(AncestorPage, FoundOrder);

    UINT32 CurPage  = AncestorPage;
    UINT8  CurOrder = FoundOrder;
    while (CurOrder > TargetOrder) {
        CurOrder--;
        UINT32 HalfPages = 1U << CurOrder;
        UINT32 LeftPage  = CurPage;
        UINT32 RightPage = CurPage + HalfPages;

        if (Page < RightPage) {
            BuddyFreeListPush(RightPage, CurOrder);
            CurPage = LeftPage;
        } else {
            BuddyFreeListPush(LeftPage, CurOrder);
            CurPage = RightPage;
        }
    }

    DEBUG_ASSERT_MSG(CurPage == Page, "Buddy split landed on page %u instead of %u", CurPage, Page);

    gpuMemAllocator.nodes[Page].State = GpuBuddyStateAllocated;
    gpuMemAllocator.nodes[Page].Order = TargetOrder;
    gpuMemAllocator.nodes[Page].Prev  = GPU_BUDDY_NONE;
    gpuMemAllocator.nodes[Page].Next  = GPU_BUDDY_NONE;

    gpuMemAllocator.usedPages += BlockPages;
    gpuMemAllocator.allocationCount++;

#ifdef MEM_DEBUG
    gpuMemAllocator.allocationTags[Page] = Tag;
    gpuMemAllocator.requestedSizes[Page] = bytesToAlloc;
    gpuMemAllocator.totalRequestedBytes += bytesToAlloc;
#endif

    return TRUE;
}

UINT32 GpuGetAllocatedSize(IN VRAMADDR addr)
{
    if (gpuMemAllocator.nodes == NULL || (addr % PAGE_SIZE) != 0) {
        return 0;
    }

    UINT32 Page = addr / PAGE_SIZE;
    if (Page >= gpuMemAllocator.pageCount) {
        return 0;
    }

    if (gpuMemAllocator.nodes[Page].State != GpuBuddyStateAllocated) {
        return 0;
    }

    return (1U << gpuMemAllocator.nodes[Page].Order) * PAGE_SIZE;
}

BOOLEAN GpuFreeMem(IN VRAMADDR addr)
{
    if (gpuMemAllocator.nodes == NULL || (addr % PAGE_SIZE) != 0) {
        return FALSE;
    }

    UINT32 Page = addr / PAGE_SIZE;
    if (Page >= gpuMemAllocator.pageCount) {
        return FALSE;
    }

    if (gpuMemAllocator.nodes[Page].State != GpuBuddyStateAllocated) {
        return FALSE;
    }

    UINT8  Order      = gpuMemAllocator.nodes[Page].Order;
    UINT32 BlockPages = 1U << Order;

    gpuMemAllocator.usedPages -= BlockPages;
    gpuMemAllocator.allocationCount--;

#ifdef MEM_DEBUG
    gpuMemAllocator.totalRequestedBytes -= gpuMemAllocator.requestedSizes[Page];
    gpuMemAllocator.allocationTags[Page] = NULL;
    gpuMemAllocator.requestedSizes[Page] = 0;
#endif

    gpuMemAllocator.nodes[Page].State = GpuBuddyStateTail;
    gpuMemAllocator.nodes[Page].Order = 0;

    // Coalesce with free buddies
    while (Order < gpuMemAllocator.maxOrder) {
        UINT32 BuddyOffset = 1U << Order;
        UINT32 BuddyPage   = Page ^ BuddyOffset;

        if (BuddyPage >= gpuMemAllocator.pageCount ||
            BuddyOffset > gpuMemAllocator.pageCount - BuddyPage) {
            break;
        }

        if (gpuMemAllocator.nodes[BuddyPage].State != GpuBuddyStateFree ||
            gpuMemAllocator.nodes[BuddyPage].Order != Order) {
            break;
        }

        BuddyFreeListRemove(BuddyPage, Order);

        if (BuddyPage < Page) {
            Page = BuddyPage;
        }
        Order++;
    }

    BuddyFreeListPush(Page, Order);
    return TRUE;
}


/* -------------------------------------------------------------------------
 * Read/Write Helper Functions
 * ------------------------------------------------------------------------- */

EFI_STATUS EFIAPI GpuVramWrite(
    IN VRAMADDR DestAddr,
    IN VOID* SourcePtr,
    IN UINT32 Size)
{
    EFI_STATUS Status;
    UINT32 i = 0;
    UINT8* SourceBytes = (UINT8*)SourcePtr;

    if (gpuMemAllocator.PciIo == NULL) {
        return EFI_NOT_READY;
    }

    // Write in 32-bit chunks
    while (i + sizeof(UINT32) <= Size) {
        Status = gpuMemAllocator.PciIo->Mem.Write(
            gpuMemAllocator.PciIo,
            EfiPciIoWidthUint32,
            gpuMemAllocator.VramBarIndex,
            DestAddr + i,
            1,
            SourceBytes + i
        );

        if (EFI_ERROR(Status)) return Status;
        i += sizeof(UINT32);
    }

    // Handle remaining bytes
    while (i < Size) {
        Status = gpuMemAllocator.PciIo->Mem.Write(
            gpuMemAllocator.PciIo,
            EfiPciIoWidthUint8,
            gpuMemAllocator.VramBarIndex,
            DestAddr + i,
            1,
            SourceBytes + i
        );

        if (EFI_ERROR(Status)) return Status;
        i += sizeof(UINT8);
    }

    return EFI_SUCCESS;
}

EFI_STATUS EFIAPI GpuDmaWrite(
    IN VRAMADDR DestAddr,
    IN VOID*    SourcePtr,
    IN UINT32   Size)
{
    EFI_STATUS Status;
    EFI_PCI_IO_PROTOCOL_OPERATION Operation = EfiPciIoOperationBusMasterRead;
    UINTN NumberOfBytes = Size;

    if (gpuMemAllocator.PciIo == NULL || gpuMemAllocator.Fence == NULL) return EFI_NOT_READY;

    // Ensure prevoius DMA completion
    GpuDmaSync();

    // Map requested buffer
    Status = gpuMemAllocator.PciIo->Map(
        gpuMemAllocator.PciIo,
        Operation,
        SourcePtr,
        &NumberOfBytes,
        &gpuMemAllocator.Fence->DeviceAdress,
        &gpuMemAllocator.Fence->MapPtr
    );
    if (EFI_ERROR(Status)) return Status;

    gpuMemAllocator.Fence->DmaBusy = TRUE;

    // Set DMA MMIO registers
    GpuMmioWrite32(REG_DMA_HOST_ADDR, (UINT32)gpuMemAllocator.Fence->DeviceAdress);
    GpuMmioWrite32(REG_DMA_VRAM_ADDR, DestAddr);
    GpuMmioWrite32(REG_DMA_SIZE_ADDR, Size);

    // Kick the DMA transfer
    GpuMmioWrite32(REG_DMA_CMD_ADDR, GPU_DMA_CMD_START | GPU_DMA_CMD_TO_VRAM);

    return EFI_SUCCESS;
}

EFI_STATUS EFIAPI GpuVramRead(
    IN VOID* DestPtr,
    IN VRAMADDR SourceAddr,
    IN UINT32 Size)
{
    EFI_STATUS Status;
    UINT32 i = 0;
    UINT8* DestBytes = (UINT8*)DestPtr;

    if (gpuMemAllocator.PciIo == NULL) {
        return EFI_NOT_READY;
    }

    // Read in 32-bit chunks
    while (i + sizeof(UINT32) <= Size) {
        Status = gpuMemAllocator.PciIo->Mem.Read(
            gpuMemAllocator.PciIo,
            EfiPciIoWidthUint32,
            gpuMemAllocator.VramBarIndex,
            SourceAddr + i,
            1,
            DestBytes + i
        );

        if (EFI_ERROR(Status)) return Status;
        i += sizeof(UINT32);
    }

    // Handle remaining bytes
    while (i < Size) {
        Status = gpuMemAllocator.PciIo->Mem.Read(
            gpuMemAllocator.PciIo,
            EfiPciIoWidthUint8,
            gpuMemAllocator.VramBarIndex,
            SourceAddr + i,
            1,
            DestBytes + i
        );

        if (EFI_ERROR(Status)) return Status;
        i += sizeof(UINT8);
    }

    return EFI_SUCCESS;
}

EFI_STATUS EFIAPI GpuVramSet(
    IN VRAMADDR DestAddr,
    IN UINT8 Value,
    IN UINT32 Size)
{
    EFI_STATUS Status;
    UINT32 i = 0;

    // Create a 32-bit pattern
    UINT32 Pattern = (Value << 24) | (Value << 16) | (Value << 8) | Value;

    if (gpuMemAllocator.PciIo == NULL) {
        return EFI_NOT_READY;
    }

    // Fill using 32-bit writes
    while (i + sizeof(UINT32) <= Size) {
        Status = gpuMemAllocator.PciIo->Mem.Write(
            gpuMemAllocator.PciIo,
            EfiPciIoWidthUint32,
            gpuMemAllocator.VramBarIndex,
            DestAddr + i,
            1,
            &Pattern
        );

        if (EFI_ERROR(Status)) return Status;
        i += sizeof(UINT32);
    }

    // Fill remaining bytes
    while (i < Size) {
        Status = gpuMemAllocator.PciIo->Mem.Write(
            gpuMemAllocator.PciIo,
            EfiPciIoWidthUint8,
            gpuMemAllocator.VramBarIndex,
            DestAddr + i,
            1,
            &Value
        );

        if (EFI_ERROR(Status)) return Status;
        i += sizeof(UINT8);
    }

    return EFI_SUCCESS;
}

/* -------------------------------------------------------------------------
 * MMIO Register Access Functions
 * ------------------------------------------------------------------------- */

// --- 64-bit Registers ---

EFI_STATUS EFIAPI GpuMmioWrite64(IN UINT32 Offset, IN UINT64 Value)
{
    if (gpuMemAllocator.PciIo == NULL) {
        return EFI_NOT_READY;
    }

    return gpuMemAllocator.PciIo->Mem.Write(
        gpuMemAllocator.PciIo,
        EfiPciIoWidthUint64,
        gpuMemAllocator.MmioBarIndex,
        Offset,
        1,
        &Value
    );
}

UINT64 EFIAPI GpuMmioRead64(IN UINT32 Offset)
{
    UINT64 Value = 0;

    if (gpuMemAllocator.PciIo != NULL) {
        gpuMemAllocator.PciIo->Mem.Read(
            gpuMemAllocator.PciIo,
            EfiPciIoWidthUint64,
            gpuMemAllocator.MmioBarIndex,
            Offset,
            1,
            &Value
        );
    }

    return Value;
}

// --- 32-bit Registers ---

EFI_STATUS EFIAPI GpuMmioWrite32(IN UINT32 Offset, IN UINT32 Value)
{
    if (gpuMemAllocator.PciIo == NULL) {
        return EFI_NOT_READY;
    }

    return gpuMemAllocator.PciIo->Mem.Write(
        gpuMemAllocator.PciIo,
        EfiPciIoWidthUint32,
        gpuMemAllocator.MmioBarIndex,
        Offset,
        1,
        &Value
    );
}

UINT32 EFIAPI GpuMmioRead32(IN UINT32 Offset)
{
    UINT32 Value = 0;

    if (gpuMemAllocator.PciIo != NULL) {
        gpuMemAllocator.PciIo->Mem.Read(
            gpuMemAllocator.PciIo,
            EfiPciIoWidthUint32,
            gpuMemAllocator.MmioBarIndex,
            Offset,
            1,
            &Value
        );
    }

    return Value;
}

// --- 16-bit Registers ---

EFI_STATUS EFIAPI GpuMmioWrite16(IN UINT32 Offset, IN UINT16 Value)
{
    if (gpuMemAllocator.PciIo == NULL) {
        return EFI_NOT_READY;
    }

    return gpuMemAllocator.PciIo->Mem.Write(
        gpuMemAllocator.PciIo,
        EfiPciIoWidthUint16,
        gpuMemAllocator.MmioBarIndex,
        Offset,
        1,
        &Value
    );
}

UINT16 EFIAPI GpuMmioRead16(IN UINT32 Offset)
{
    UINT16 Value = 0;

    if (gpuMemAllocator.PciIo != NULL) {
        gpuMemAllocator.PciIo->Mem.Read(
            gpuMemAllocator.PciIo,
            EfiPciIoWidthUint16,
            gpuMemAllocator.MmioBarIndex,
            Offset,
            1,
            &Value
        );
    }

    return Value;
}

// --- 8-bit Registers ---

EFI_STATUS EFIAPI GpuMmioWrite8(IN UINT32 Offset, IN UINT8 Value)
{
    if (gpuMemAllocator.PciIo == NULL) {
        return EFI_NOT_READY;
    }

    return gpuMemAllocator.PciIo->Mem.Write(
        gpuMemAllocator.PciIo,
        EfiPciIoWidthUint8,
        gpuMemAllocator.MmioBarIndex,
        Offset,
        1,
        &Value
    );
}

UINT8 EFIAPI GpuMmioRead8(IN UINT32 Offset)
{
    UINT8 Value = 0;

    if (gpuMemAllocator.PciIo != NULL) {
        gpuMemAllocator.PciIo->Mem.Read(
            gpuMemAllocator.PciIo,
            EfiPciIoWidthUint8,
            gpuMemAllocator.MmioBarIndex,
            Offset,
            1,
            &Value
        );
    }

    return Value;
}

/* -------------------------------------------------------------------------
 * Debug Functions
 * ------------------------------------------------------------------------- */

VOID EFIAPI GpuDebugPrintAllocatorStats(VOID)
{
    if (gpuMemAllocator.nodes == NULL) return;

    UINT32 usedPages = gpuMemAllocator.usedPages;
    UINT32 freePages = gpuMemAllocator.pageCount - usedPages;

    UINT32 usedBytes = usedPages * PAGE_SIZE;
    UINT32 freeBytes = freePages * PAGE_SIZE;
    UINT32 totalBytes = gpuMemAllocator.totalMemSize;

    DEBUG ((EFI_D_INFO, "\n================ VRAM ALLOCATOR STATS ================\n"));
    DEBUG ((EFI_D_INFO, "Total Memory:  %d Bytes (%d Pages, Max Order %d)\n",
            totalBytes, gpuMemAllocator.pageCount, gpuMemAllocator.maxOrder));
    DEBUG ((EFI_D_INFO, "Used Memory:   %d Bytes (%d Pages, %d Allocations)\n",
            usedBytes, usedPages, gpuMemAllocator.allocationCount));
#ifdef MEM_DEBUG
    DEBUG ((EFI_D_INFO, "Requested:     %d Bytes (Internal Fragmentation: %d Bytes)\n",
            gpuMemAllocator.totalRequestedBytes,
            usedBytes - gpuMemAllocator.totalRequestedBytes));
#endif
    DEBUG ((EFI_D_INFO, "Free Memory:   %d Bytes (%d Pages)\n", freeBytes, freePages));

    if (totalBytes > 0) {
        UINT32 percent = (UINT32)(((UINT64)usedBytes * 100ULL) / totalBytes);
        DEBUG ((EFI_D_INFO, "Utilization:   %d%%\n", percent));
    }

    DEBUG ((EFI_D_INFO, "Free Blocks by Order:\n"));
    for (UINT8 order = 0; order <= gpuMemAllocator.maxOrder; order++) {
        UINT32 count = gpuMemAllocator.freeBlockCounts[order];
        if (count > 0) {
            UINT32 blockBytes = (1U << order) * PAGE_SIZE;
            DEBUG ((EFI_D_INFO, "  Order %2d (%10d Bytes): %d block(s)\n", order, blockBytes, count));
        }
    }
    DEBUG ((EFI_D_INFO, "======================================================\n\n"));
}

VOID EFIAPI GpuDebugDumpMemoryMap(VOID)
{
    if (gpuMemAllocator.nodes == NULL || gpuMemAllocator.pageCount == 0) return;

    DEBUG ((EFI_D_INFO, "---------------------------- VRAM MEMORY MAP ----------------------------\n"));
    DEBUG ((EFI_D_INFO, "| [START ADDR] - [ END ADDR ] : STAT (      SIZE      ) | TAG           |\n"));
    DEBUG ((EFI_D_INFO, "=========================================================================\n"));

    UINT32 page = 0;
    while (page < gpuMemAllocator.pageCount) {
        GPU_BUDDY_NODE *node = &gpuMemAllocator.nodes[page];

        DEBUG_ASSERT_MSG(
            node->State == GpuBuddyStateFree || node->State == GpuBuddyStateAllocated,
            "Expected block head at page %d, found state %d!", page, node->State);

        if (node->State != GpuBuddyStateFree && node->State != GpuBuddyStateAllocated) {
            page++;
            continue;
        }

        UINT32 blockPages = 1U << node->Order;
        UINT32 bytes = blockPages * PAGE_SIZE;
        BOOLEAN isUsed = (node->State == GpuBuddyStateAllocated);

        VRAMADDR startAddr = page * PAGE_SIZE;
        VRAMADDR endAddr   = ((page + blockPages) * PAGE_SIZE) - 1;

        CHAR8 *tagName = "";

#ifdef MEM_DEBUG
        if (isUsed) {
            if (gpuMemAllocator.allocationTags[page] != NULL) {
                tagName = gpuMemAllocator.allocationTags[page];
            } else {
                tagName = "<UNTAGGED>";
            }
        }
#endif

        DEBUG ((EFI_D_INFO, "  [0x%08X] - [0x%08X] : %a (%10d Bytes) | %a\n",
            startAddr,
            endAddr,
            isUsed ? "USED" : "FREE",
            bytes,
            tagName
        ));

        page += blockPages;
    }

    DEBUG ((EFI_D_INFO, "-------------------------------------------------------------------------\n\n"));
}

typedef struct {
    UINT32 Offset;
    CHAR8  *Name;
    } MMIO_REG_DEF;

    VOID EFIAPI GpuDebugDumpMmio(VOID)
    {
    static const MMIO_REG_DEF Regs[] = {
        { REG_GPU_MODE_ADDR,          "GPU_MODE" },
        { REG_RING_BUFFER_HEAD_ADDR,  "RING_HEAD" },
        { REG_RING_BUFFER_TAIL_ADDR,  "RING_TAIL" },
        { REG_RING_BUFFER_START_ADDR, "RING_START" },
        { REG_RING_BUFFER_END_ADDR,   "RING_END" },
        { REG_VERTEX_SHADER_ADDR,     "VS_PTR" },
        { REG_FRAGMENT_SHADER_ADDR,   "FS_PTR" },
        { REG_FB_WIDTH_ADDR,          "FB_WIDTH" },
        { REG_FB_HEIGHT_ADDR,         "FB_HEIGHT" },
        { REG_FRAMEBUFFER_ADDR,       "FB_ADDR" },
        { REG_GPU_TIME_ADDR,          "GPU_TIME" },
        { REG_ZBUFFER_ADDR,           "ZBUFFER" },
        { REG_INT_STATUS_ADDR,        "INT_STATUS" },
        { REG_INT_MASK_ADDR,          "INT_MASK" },
        { REG_DMA_HOST_ADDR,          "DMA_HOST" },
        { REG_DMA_VRAM_ADDR,          "DMA_VRAM" },
        { REG_DMA_SIZE_ADDR,          "DMA_SIZE" },
        { REG_DMA_CMD_ADDR,           "DMA_CMD" },
    };
    UINT32 NumRegs = sizeof(Regs) / sizeof(Regs[0]);

    DEBUG ((EFI_D_INFO, "\n=== GPU MMIO DUMP ===\n"));
    for (UINT32 i = 0; i < NumRegs; i++) {
        UINT32 Val = GpuMmioRead32(Regs[i].Offset);
        DEBUG ((EFI_D_INFO, "  [0x%02X] %-15a : 0x%08X\n", Regs[i].Offset, Regs[i].Name, Val));
    }
    DEBUG ((EFI_D_INFO, "=====================\n\n"));
    }