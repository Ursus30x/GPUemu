#include "gpu.h"
#include "math3d.h"
#include "renderer.h"
#include "debug_gpu.h"
#include "jit.h"

DECLARE_INSTANCE_CHECKER(GpuState, GPU, TYPE_PCI_GPU_DEVICE);

static void pci_gpu_register_types(void);
static void gpu_instance_init(Object *obj);
static void gpu_class_init(ObjectClass *class, const void *data);
static void pci_gpu_realize(PCIDevice *pdev, Error **errp);
static void pci_gpu_uninit(PCIDevice *pdev);
static bool vga_update_display(void *opaque);
static void handle_dma(GpuState *s);
static void process_ring_buffer(GpuState *s);

static void configure_compute_dispatch(GpuState *gpu, uint32_t gx, uint32_t gy, uint32_t gz)
{
    gx = gx > 0 ? gx : 1;
    gy = gy > 0 ? gy : 1;
    gz = gz > 0 ? gz : 1;

    uint64_t total = (uint64_t)gx * gy * gz;
    DEBUG_ASSERT_MSG(total <= UINT32_MAX, "[CMD] Compute dispatch too large: groups (%u, %u, %u)", gx, gy, gz);

    gpu->dispatch_group_count_x = gx;
    gpu->dispatch_group_count_y = gy;
    gpu->dispatch_group_count_z = gz;
    gpu->dispatch_total_workgroups = (uint32_t)total;
}

/* Thread Worker Functions */
static void *gpu_refresh_thread_worker(void *opaque)
{
    GpuState *s = opaque;
    while (1) {
        
        // ~60 FPS refresh rate
        g_usleep(16666); 

        if (s->threads_exit) {
            break;
        }

        // Fetch data from GPU display framebuffer in VRAM to internal QEMU buffer
        qemu_mutex_lock(&s->render_mutex);
        uint32_t *fb_ptr = DISPLAY_FB(s);
        uint32_t disp_w = s->display_width;
        uint32_t disp_h = s->display_height;
        if (fb_ptr && disp_w > 0 && disp_h > 0) {
            memcpy(s->internal_fb, fb_ptr, disp_w * disp_h * 4);
        }
        qemu_mutex_unlock(&s->render_mutex);

        // Signal QEMU Main Loop to update the screen
        bql_lock();
        qemu_console_update(s->con, 0, 0, disp_w, disp_h);
        bql_unlock();
    }
    return NULL;
}

static void *gpu_dma_thread_worker(void *opaque)
{
    GpuState *s = opaque;
    while (1) {
        qemu_mutex_lock(&s->dma_mutex);
        while (!s->dma_pending && !s->threads_exit) {
            qemu_cond_wait(&s->dma_cond, &s->dma_mutex);
        }
        if (s->threads_exit) {
            qemu_mutex_unlock(&s->dma_mutex);
            break;
        }
        s->dma_pending = false;
        qemu_mutex_unlock(&s->dma_mutex);

        handle_dma(s);
        
        // Use atomic or lock if dma_cmd needs protection, but for now MMIO write is sync with main loop
        s->dma_cmd &= ~GPU_DMA_CMD_START;
    }
    return NULL;
}

static void *gpu_cmd_thread_worker(void *opaque)
{
    GpuState *s = opaque;
    while (1) {
        qemu_mutex_lock(&s->cmd_mutex);
        while (!s->cmd_pending && !s->threads_exit) {
            qemu_cond_wait(&s->cmd_cond, &s->cmd_mutex);
        }
        if (s->threads_exit) {
            qemu_mutex_unlock(&s->cmd_mutex);
            break;
        }
        s->cmd_pending = false;
        qemu_mutex_unlock(&s->cmd_mutex);

        process_ring_buffer(s);
    }
    return NULL;
}

type_init(pci_gpu_register_types)

static void wireframe_3d_mode(GpuState *gpu)
{

    if (gpu->gpu_mode == GPU_MODE_3D)
    {
        gpu_render_wireframe(gpu);
    }
}
static void triangles_3d_mode(GpuState *gpu)
{

    if (gpu->gpu_mode == GPU_MODE_3D)
    {
        if(gpu->use_legacy_asm)
            gpu_render_triangles(gpu);
        else {
            float psize = gpu->point_size > 0.0f ? gpu->point_size : 1.0f;
            float lwidth = gpu->line_width > 0.0f ? gpu->line_width : 1.0f;
            gpu_render_primitives_simt(gpu, (GpuPrimitiveType)gpu->primitive_type, psize, lwidth);
        }
    }
}
static void gpu_print_mmio(GpuState *s)
{
    DEBUG_PRINT("\n--- GPU MMIO Register Snapshot ---\n");
    DEBUG_PRINT("0x00 [GPU_MODE]:         0x%08x\n", s->gpu_mode);
    DEBUG_PRINT("0x04 [RING_HEAD]:        0x%08x\n", s->ring_buffer_head);
    DEBUG_PRINT("0x08 [RING_TAIL]:        0x%08x\n", s->ring_buffer_tail);
    DEBUG_PRINT("0x10 [VS_CODE_PTR]:      0x%08x\n", s->vs_code_addr);
    DEBUG_PRINT("0x14 [FS_CODE_PTR]:      0x%08x\n", s->fs_code_addr);
    DEBUG_PRINT("0x18 [WIDTH]:            %u\n", s->width);
    DEBUG_PRINT("0x1C [HEIGHT]:           %u\n", s->height);
    DEBUG_PRINT("0x20 [FB_ADDR]:          0x%08x\n", s->framebuffer_vram_offset);
    DEBUG_PRINT("0x24 [GPU_TIME]:         %u\n", s->gpu_time);
    DEBUG_PRINT("0x2C [ZBUFFER]:          0x%08x\n", s->zbuffer_addr);
    DEBUG_PRINT("----------------------------------\n");
}

static void update_32bit_register(uint32_t *target_ptr, hwaddr offset_in_word, uint64_t val, unsigned size)
{
    uint32_t clear_mask = 0xFFFFFFFF;
    uint32_t data_mask = (size == 4) ? 0xFFFFFFFF : ((1U << (size * 8)) - 1);

    clear_mask ^= (data_mask << (offset_in_word * 8));
    *target_ptr &= clear_mask;
    *target_ptr |= ((uint32_t)val & data_mask) << (offset_in_word * 8);
}

static void handle_dma_internal(GpuState *s, bool signal_interrupt)
{
    PCIDevice *pdev = PCI_DEVICE(s);

    // Check if bus mastering is enabled
    DEBUG_ASSERT_MSG(pdev->config[PCI_COMMAND] & PCI_COMMAND_MASTER,
                     "GPU DMA: Driver attempted DMA while Bus Mastering is disabled!");

    // Read MMIO registers
    const uint8_t direction = (s->dma_cmd >> 1) & 1;
    const uint64_t host_addr = s->dma_addr;
    const uint32_t vram_offset = s->dma_vram;
    const uint32_t size = s->dma_size;

    DEBUG_ASSERT_MSG((uint64_t)vram_offset + size <= GPU_VRAM_SIZE,
                     "GPU DMA: Transfer exceeds VRAM size (offset=0x%x, size=0x%x)!",
                     vram_offset, size);

    // Determine transfer direction
    if (direction == GPU_DMA_CMD_FROM_VRAM)
    {
        DEBUG_PRINT("GPU DMA: VRAM(0x%x) -> Host(0x%" PRIx64 "), size 0x%x\n", vram_offset, host_addr, size);
        pci_dma_write(pdev, host_addr, s->vram_ptr + vram_offset, size);
    }
    else if(direction == GPU_DMA_CMD_TO_VRAM){
        DEBUG_PRINT("GPU DMA: Host(0x%" PRIx64 ") -> VRAM(0x%x), size 0x%x\n", host_addr, vram_offset, size);
        pci_dma_read(pdev, host_addr, s->vram_ptr + vram_offset, size);
    }

    // Only signal the interrupt for MMIO-driven DMA (where the guest polls
    // GpuDmaSync).  In-band CMD_DMA_TRANSFER runs synchronously inside the
    // command processor; raising GPU_INT_DMA_DONE here would race with a
    // subsequent GpuDmaSync for an unrelated MMIO DMA transfer, causing the
    // guest to think the MMIO DMA completed before data actually landed.
    if (signal_interrupt) {
        s->int_status |= GPU_INT_DMA_DONE;

        if (s->int_mask & GPU_INT_DMA_DONE) {
            if (msi_enabled(pdev)) {
                bql_lock();
                msi_notify(pdev, 0);
                bql_unlock();
            }
        }
    }
}

/* MMIO-driven DMA: always signals GPU_INT_DMA_DONE for GpuDmaSync() polling */
static void handle_dma(GpuState *s)
{
    handle_dma_internal(s, true);
}

static uint32_t compute_shader_hash(const uint32_t *code, uint32_t words)
{
    uint32_t hash = 2166136261u;
    for (uint32_t i = 0; i < words; i++) {
        hash ^= code[i];
        hash *= 16777619u;
    }
    return hash;
}

static void set_gpu_fb_target(GpuState *gpu, const SetFramebufferPayload *cfg,
                              uint32_t *out_addr, uint32_t *out_w, uint32_t *out_h)
{
    uint32_t fb_addr = cfg->fb_addr;
    uint32_t width   = cfg->width;
    uint32_t height  = cfg->height;
    DEBUG_ASSERT_MSG(fb_addr != 0 && width > 0 && height > 0,
                     "[CMD] Invalid framebuffer config: addr=0x%x, %ux%u", fb_addr, width, height);
    DEBUG_VAR uint64_t fb_bytes = (uint64_t)width * (uint64_t)height * sizeof(uint32_t);
    DEBUG_ASSERT_MSG((uint64_t)fb_addr + fb_bytes <= GPU_VRAM_SIZE,
                     "[CMD] Framebuffer config out of VRAM bounds: addr=0x%x, size=%" PRIu64,
                     fb_addr, fb_bytes);
    qemu_mutex_lock(&gpu->render_mutex);
    *out_addr = fb_addr;
    *out_w    = width;
    *out_h    = height;
    qemu_mutex_unlock(&gpu->render_mutex);
}

static void execute_command(GpuState *gpu, Command *cmd)
{
    DEBUG_ASSERT(gpu->gpu_mode != GPU_MODE_GOP);
    switch (cmd->opcode)
    {
    case CMD_CLEAR_FRAMEBUFFER:
        DEBUG_PRINT("[CMD] Clear FB %x \n", (gpu->width * gpu->height));
        uint32_t clear_color = cmd->payload.clear.color;
        uint8_t clear_opts = cmd->payload.clear.options;
        for (uint32_t i = 0; i < (gpu->width * gpu->height); i++)
        {
            if (clear_opts == 0 || (clear_opts & 0x01))
            {
                FB(gpu)[i] = clear_color;
            }
            if (clear_opts == 0 || (clear_opts & 0x02))
            {
                Z_BUFFER(gpu)[i] = FLT_MAX;
            }
        }
        break;
    case CMD_SET_STATE:
        DEBUG_PRINT("[CMD] Set state\n");
        switch (cmd->payload.state.state_id)
        {
        case STATE_ID_EDGE_CONFIG:
            DEBUG_PRINT("[CMD] Edge config\n");
            gpu->edge_config = cmd->payload.state.value.buffer_config;
            break;
        case STATE_ID_VBO_CONFIG:
            DEBUG_PRINT("[CMD] VBO config\n");
            gpu->vbo_config = cmd->payload.state.value.buffer_config;
            break;
        case STATE_ID_UNIFORM_CONFIG:
            DEBUG_PRINT("[CMD] UBO config\n");
            gpu->uinform_config = cmd->payload.state.value.buffer_config;
            break;
        case STATE_ID_VERTEX_SHADER_PTR:
        {   DEBUG_PRINT("[CMD] Vertex shader config\n");
            gpu->vs_code_addr = cmd->payload.state.value.shader_ptrs.vs_addr;
            if (!gpu->use_legacy_asm)
            {
                DEBUG_ASSERT(gpu->vs_code_addr + sizeof(uint32_t) <= GPU_VRAM_SIZE);
                void* shader = gpu->vram_ptr + gpu->vs_code_addr;
                uint32_t size = *((uint32_t *)shader);
                DEBUG_ASSERT(size > 0 && gpu->vs_code_addr + sizeof(uint32_t) + size <= GPU_VRAM_SIZE);
                uint32_t* shader_code = ((uint32_t *)(shader + sizeof(uint32_t)));
                uint32_t hash = compute_shader_hash(shader_code, size / 4);
                if (gpu->vs_shader_func == NULL || gpu->vs_hash != hash)
                {
                    free_jit(&gpu->jit_ctx_vs);
                    init_jit(&gpu->jit_ctx_vs, VERTEX_SHADER);
                    gpu->vs_shader_func = jit_compile_spirv(&gpu->jit_ctx_vs, shader_code, size / 4);
                    gpu->vs_output_location_mask = gpu->jit_ctx_vs.output_location_mask;
                    gpu->vs_hash = hash;
                }
            }
            break;
        }
        case STATE_ID_FRAGMENT_SHADER_PTR:
        {
            DEBUG_PRINT("[CMD] Fragment shader config\n");
            gpu->fs_code_addr = cmd->payload.state.value.shader_ptrs.fs_addr;
            if (!gpu->use_legacy_asm)
            {
                DEBUG_ASSERT(gpu->fs_code_addr + sizeof(uint32_t) <= GPU_VRAM_SIZE);
                void* shader = gpu->vram_ptr + gpu->fs_code_addr;
                uint32_t size = *((uint32_t *)shader);
                DEBUG_ASSERT(size > 0 && gpu->fs_code_addr + sizeof(uint32_t) + size <= GPU_VRAM_SIZE);
                uint32_t* shader_code = ((uint32_t *)(shader + sizeof(uint32_t)));
                uint32_t hash = compute_shader_hash(shader_code, size / 4);
                if (gpu->fs_shader_func == NULL || gpu->fs_hash != hash)
                {
                    free_jit(&gpu->jit_ctx_fs);
                    init_jit(&gpu->jit_ctx_fs, FRAGMENT_SHADER);
                    gpu->fs_shader_func = jit_compile_spirv(&gpu->jit_ctx_fs, shader_code, size / 4);
                    gpu->fs_hash = hash;
                }
            }
            break;
        }
        case STATE_ID_TEXTURE_CONFIG:
        {
            uint32_t slot = cmd->payload.state.value.texture_config.binding_slot;
            uint32_t desc_addr = cmd->payload.state.value.texture_config.desc_vram_addr;
            DEBUG_PRINT("[CMD] Texture config: slot %u, desc_addr 0x%x\n", slot, desc_addr);
            DEBUG_ASSERT(slot < MAX_BINDINGS);
            gpu->texture_desc_addr[slot] = desc_addr;
            if (desc_addr != 0)
            {
                DEBUG_ASSERT(desc_addr + sizeof(GpuTextureDescriptorVram) <= GPU_VRAM_SIZE);
                GpuTextureDescriptorVram *vram_desc = (GpuTextureDescriptorVram *)(gpu->vram_ptr + desc_addr);
                DEBUG_ASSERT(vram_desc->data_vram_addr != 0 && vram_desc->data_vram_addr < GPU_VRAM_SIZE);
                gpu->textures[slot].data = (void *)(gpu->vram_ptr + vram_desc->data_vram_addr);
                gpu->textures[slot].width = vram_desc->width;
                gpu->textures[slot].height = vram_desc->height;
                gpu->textures[slot].channels = vram_desc->channels;
                gpu->textures[slot].depth = vram_desc->depth;
                gpu->textures[slot].dimension = (GpuTextureDimension)vram_desc->dimension;
                gpu->textures[slot].filter = (FilterMode)vram_desc->filter;
                gpu->textures[slot].wrap = (WrapMode)vram_desc->wrap;
                gpu->textures[slot].wrap_u = (WrapMode)vram_desc->wrap_u;
                gpu->textures[slot].wrap_v = (WrapMode)vram_desc->wrap_v;
                gpu->textures[slot].wrap_w = (WrapMode)vram_desc->wrap_w;
                gpu->textures[slot].num_mip_levels = vram_desc->num_mip_levels;
                gpu->textures[slot].max_anisotropy = vram_desc->max_anisotropy;
                gpu->textures[slot].min_lod = vram_desc->min_lod;
                gpu->textures[slot].max_lod = vram_desc->max_lod;
                gpu->textures[slot].lod_bias = vram_desc->lod_bias;
                for (int lvl = 0; lvl < vram_desc->num_mip_levels && lvl < MAX_MIP_LEVELS; lvl++)
                {
                    uint32_t mip_vram = vram_desc->data_vram_addr + vram_desc->mip_vram_addr[lvl];
                    DEBUG_ASSERT(mip_vram < GPU_VRAM_SIZE);
                    gpu->textures[slot].mip_addr[lvl] = (void *)(gpu->vram_ptr + mip_vram);
                }
            } else {
                memset(&gpu->textures[slot], 0, sizeof(TextureSamplerDescriptor));
            }
            break;
        }
        case STATE_ID_BLEND_CONFIG:
        {
            SetBlendPayload blend_config = cmd->payload.state.value.blend_config;

            uint8_t enable = blend_config.enable;
            GpuBlendFactor src = blend_config.src_factor;
            GpuBlendFactor dst = blend_config.dst_factor;
            GpuBlendOp op = (GpuBlendOp)blend_config.blend_op;
            DEBUG_PRINT("[CMD] Blend config: enable %u, src %u, dst %u, op %u\n", enable, src, dst, op);
            
            gpu->blend_enable = enable;
            gpu->blend_src_factor = src;
            gpu->blend_dst_factor = dst;
            gpu->blend_op = op;
            break;
        }
        case STATE_ID_BLEND_OP:
        {
            gpu->blend_op = (GpuBlendOp)cmd->payload.state.value.blend_op;
            DEBUG_PRINT("[CMD] Blend op: %u\n", gpu->blend_op);
            break;
        }
        case STATE_ID_DEPTH_CONFIG:
        {
            SetDepthPayload depth_config = cmd->payload.state.value.depth_config;

            DEBUG_PRINT("[CMD] depth config: enable write %u,\n", depth_config.depth_write_enable);

            gpu->depth_write_enable = depth_config.depth_write_enable;
            break;
        }
        case STATE_ID_COMPUTE_SHADER_PTR:
        {
            DEBUG_PRINT("[CMD] Compute shader config\n");
            gpu->cs_code_addr = cmd->payload.state.value.shader_ptrs.cs_addr;
            DEBUG_ASSERT(gpu->cs_code_addr + sizeof(uint32_t) <= GPU_VRAM_SIZE);
            void* shader = gpu->vram_ptr + gpu->cs_code_addr;
            uint32_t size = *((uint32_t *)shader);
            DEBUG_ASSERT(size > 0 && (size % sizeof(uint32_t)) == 0 &&
                         size <= GPU_VRAM_SIZE - gpu->cs_code_addr - sizeof(uint32_t));
            uint32_t* shader_code = ((uint32_t *)(shader + sizeof(uint32_t)));
            uint32_t hash = compute_shader_hash(shader_code, size / 4);
            if (gpu->cs_shader_func == NULL || gpu->cs_hash != hash)
            {
                free_jit(&gpu->jit_ctx_cs);
                init_jit(&gpu->jit_ctx_cs, COMPUTE_SHADER);
                gpu->cs_shader_func = jit_compile_spirv(&gpu->jit_ctx_cs, shader_code, size / 4);
                gpu->cs_hash = hash;
                gpu->cs_local_size_x = gpu->jit_ctx_cs.shader_info.local_size_x;
                gpu->cs_local_size_y = gpu->jit_ctx_cs.shader_info.local_size_y;
                gpu->cs_local_size_z = gpu->jit_ctx_cs.shader_info.local_size_z;
                gpu->cs_barrier_count = gpu->jit_ctx_cs.shader_info.barrier_count;
            }
            break;
        }
        case STATE_ID_SSBO_CONFIG:
        {
            SsboConfigPayload ssbo = cmd->payload.state.value.ssbo_config;
            DEBUG_PRINT("[CMD] SSBO config: binding %u, addr 0x%x, size %u\n", ssbo.binding, ssbo.addr, ssbo.size);
            DEBUG_ASSERT(ssbo.binding < MAX_BINDINGS);
            gpu->ssbo_config[ssbo.binding].addr = ssbo.addr;
            gpu->ssbo_config[ssbo.binding].size = ssbo.size;
            gpu->ssbo_config[ssbo.binding].element_type = D_TYPE_UINT32;
            break;
        }
        case STATE_ID_VERTEX_ATTRIB_CONFIG:
        {
            DEBUG_PRINT("[CMD] Vertex attrib config (mask: 0x%x)\n", cmd->payload.state.value.attrib_config.enabled_mask);
            gpu->vertex_attribs = cmd->payload.state.value.attrib_config;
            gpu->has_custom_vertex_layout = (gpu->vertex_attribs.enabled_mask != 0);
            break;
        }
        case STATE_ID_TASK_SHADER_PTR:
        {
            DEBUG_PRINT("[CMD] Task shader config\n");
            gpu->ts_code_addr = cmd->payload.state.value.shader_ptrs.ts_addr;
            if (gpu->ts_code_addr == 0)
            {
                gpu->ts_shader_func = NULL;
                gpu->ts_hash = 0;
            }
            else
            {
                DEBUG_ASSERT(gpu->ts_code_addr + sizeof(uint32_t) <= GPU_VRAM_SIZE);
                void* shader = gpu->vram_ptr + gpu->ts_code_addr;
                uint32_t size = *((uint32_t *)shader);
                DEBUG_ASSERT(size > 0 && (size % sizeof(uint32_t)) == 0 &&
                             size <= GPU_VRAM_SIZE - gpu->ts_code_addr - sizeof(uint32_t));
                uint32_t* shader_code = ((uint32_t *)(shader + sizeof(uint32_t)));
                uint32_t hash = compute_shader_hash(shader_code, size / 4);
                if (gpu->ts_shader_func == NULL || gpu->ts_hash != hash)
                {
                    free_jit(&gpu->jit_ctx_ts);
                    init_jit(&gpu->jit_ctx_ts, TASK_SHADER);
                    gpu->ts_shader_func = jit_compile_spirv(&gpu->jit_ctx_ts, shader_code, size / 4);
                    gpu->ts_hash = hash;
                    gpu->ts_local_size_x = gpu->jit_ctx_ts.shader_info.local_size_x;
                    gpu->ts_local_size_y = gpu->jit_ctx_ts.shader_info.local_size_y;
                    gpu->ts_local_size_z = gpu->jit_ctx_ts.shader_info.local_size_z;
                    gpu->ts_barrier_count = gpu->jit_ctx_ts.shader_info.barrier_count;
                }
            }
            break;
        }
        case STATE_ID_MESH_SHADER_PTR:
        {
            DEBUG_PRINT("[CMD] Mesh shader config\n");
            gpu->ms_code_addr = cmd->payload.state.value.shader_ptrs.ms_addr;
            if (gpu->ms_code_addr == 0)
            {
                gpu->ms_shader_func = NULL;
                gpu->ms_hash = 0;
            }
            else
            {
                DEBUG_ASSERT(gpu->ms_code_addr + sizeof(uint32_t) <= GPU_VRAM_SIZE);
                void* shader = gpu->vram_ptr + gpu->ms_code_addr;
                uint32_t size = *((uint32_t *)shader);
                DEBUG_ASSERT(size > 0 && (size % sizeof(uint32_t)) == 0 &&
                             size <= GPU_VRAM_SIZE - gpu->ms_code_addr - sizeof(uint32_t));
                uint32_t* shader_code = ((uint32_t *)(shader + sizeof(uint32_t)));
                uint32_t hash = compute_shader_hash(shader_code, size / 4);
                if (gpu->ms_shader_func == NULL || gpu->ms_hash != hash)
                {
                    free_jit(&gpu->jit_ctx_ms);
                    init_jit(&gpu->jit_ctx_ms, MESH_SHADER);
                    gpu->ms_shader_func = jit_compile_spirv(&gpu->jit_ctx_ms, shader_code, size / 4);
                    gpu->ms_hash = hash;
                    gpu->ms_local_size_x = gpu->jit_ctx_ms.shader_info.local_size_x;
                    gpu->ms_local_size_y = gpu->jit_ctx_ms.shader_info.local_size_y;
                    gpu->ms_local_size_z = gpu->jit_ctx_ms.shader_info.local_size_z;
                    gpu->ms_barrier_count = gpu->jit_ctx_ms.shader_info.barrier_count;
                    gpu->ms_max_vertices = gpu->jit_ctx_ms.shader_info.max_output_vertices;
                    gpu->ms_max_primitives = gpu->jit_ctx_ms.shader_info.max_output_primitives;
                    gpu->ms_output_topology = gpu->jit_ctx_ms.shader_info.output_topology;
                }
            }
            break;
        }
        case STATE_ID_RENDER_FRAMEBUFFER_CONFIG:
            set_gpu_fb_target(gpu, &cmd->payload.state.value.framebuffer_config,
                              &gpu->framebuffer_vram_offset, &gpu->width, &gpu->height);
            break;
        case STATE_ID_DISPLAY_FRAMEBUFFER_CONFIG:
            set_gpu_fb_target(gpu, &cmd->payload.state.value.framebuffer_config,
                              &gpu->display_fb_offset, &gpu->display_width, &gpu->display_height);
            break;
        default:
            break;
        }
        break;

    case CMD_DISPATCH:
    {
        uint32_t gx = cmd->payload.dispatch.group_count_x;
        uint32_t gy = cmd->payload.dispatch.group_count_y;
        uint32_t gz = cmd->payload.dispatch.group_count_z;
        DEBUG_PRINT("[CMD] Dispatch Compute: groups (%u, %u, %u)\n", gx, gy, gz);

        configure_compute_dispatch(gpu, gx, gy, gz);
        compute_mode(gpu);
        break;
    }

    case CMD_DISPATCH_INDIRECT:
    {
        uint32_t offset = cmd->payload.dispatch_indirect.indirect_offset;
        DEBUG_ASSERT(offset <= GPU_VRAM_SIZE - sizeof(DispatchPayload));
        DispatchPayload *indirect_params = (DispatchPayload *)(gpu->vram_ptr + offset);
        uint32_t gx = indirect_params->group_count_x;
        uint32_t gy = indirect_params->group_count_y;
        uint32_t gz = indirect_params->group_count_z;
        DEBUG_PRINT("[CMD] Dispatch Indirect Compute: offset 0x%x, groups (%u, %u, %u)\n", offset, gx, gy, gz);

        configure_compute_dispatch(gpu, gx, gy, gz);
        compute_mode(gpu);
        break;
    }

    case CMD_DRAW_MESH_TASKS:
    {
        uint32_t gx = cmd->payload.draw_mesh_tasks.group_count_x;
        uint32_t gy = cmd->payload.draw_mesh_tasks.group_count_y;
        uint32_t gz = cmd->payload.draw_mesh_tasks.group_count_z;
        DEBUG_PRINT("[CMD] Draw Mesh Tasks: groups (%u, %u, %u)\n", gx, gy, gz);

        if (gx > 0 && gy > 0 && gz > 0) {
            configure_compute_dispatch(gpu, gx, gy, gz);
            gpu_render_mesh_tasks_simt(gpu);
        }
        break;
    }

    case CMD_DRAW_MESH_TASKS_INDIRECT:
    {
        uint32_t offset = cmd->payload.draw_mesh_tasks_indirect.indirect_offset;
        DEBUG_ASSERT(offset <= GPU_VRAM_SIZE - sizeof(DrawMeshTasksPayload));
        DrawMeshTasksPayload *indirect_params = (DrawMeshTasksPayload *)(gpu->vram_ptr + offset);
        uint32_t gx = indirect_params->group_count_x;
        uint32_t gy = indirect_params->group_count_y;
        uint32_t gz = indirect_params->group_count_z;
        DEBUG_PRINT("[CMD] Draw Mesh Tasks Indirect: offset 0x%x, groups (%u, %u, %u)\n", offset, gx, gy, gz);

        if (gx > 0 && gy > 0 && gz > 0) {
            configure_compute_dispatch(gpu, gx, gy, gz);
            gpu_render_mesh_tasks_simt(gpu);
        }
        break;
    }

    case CMD_BLIT_IMAGE:
    {
        BlitImagePayload *b = &cmd->payload.blit_image;
        DEBUG_ASSERT_MSG(b->src_addr != 0 && b->dst_addr != 0 &&
                         b->src_width > 0 && b->src_height > 0 &&
                         b->dst_width > 0 && b->dst_height > 0,
                         "[CMD] Invalid blit params: src=0x%x (%ux%u), dst=0x%x (%ux%u)",
                         b->src_addr, b->src_width, b->src_height,
                         b->dst_addr, b->dst_width, b->dst_height);
        uint64_t src_bytes = (uint64_t)b->src_width * (uint64_t)b->src_height * sizeof(uint32_t);
        DEBUG_VAR uint64_t dst_bytes = (uint64_t)b->dst_width * (uint64_t)b->dst_height * sizeof(uint32_t);
        DEBUG_ASSERT_MSG((uint64_t)b->src_addr + src_bytes <= GPU_VRAM_SIZE &&
                         (uint64_t)b->dst_addr + dst_bytes <= GPU_VRAM_SIZE,
                         "[CMD] Blit out of VRAM bounds: src=0x%x (%" PRIu64 "), dst=0x%x (%" PRIu64 ")",
                         b->src_addr, src_bytes, b->dst_addr, dst_bytes);
        uint32_t *src = (uint32_t *)(gpu->vram_ptr + b->src_addr);
        uint32_t *dst = (uint32_t *)(gpu->vram_ptr + b->dst_addr);
        qemu_mutex_lock(&gpu->render_mutex);
        if (b->src_width == b->dst_width && b->src_height == b->dst_height) {
            memcpy(dst, src, src_bytes);
        } else {
            for (uint32_t dy = 0; dy < b->dst_height; dy++) {
                uint32_t sy = (uint32_t)(((uint64_t)dy * b->src_height) / b->dst_height);
                for (uint32_t dx = 0; dx < b->dst_width; dx++) {
                    uint32_t sx = (uint32_t)(((uint64_t)dx * b->src_width) / b->dst_width);
                    dst[dy * b->dst_width + dx] = src[sy * b->src_width + sx];
                }
            }
        }
        qemu_mutex_unlock(&gpu->render_mutex);
        break;
    }

    case CMD_DMA_TRANSFER:
        DEBUG_PRINT("[CMD] Queued DMA Transfer\n");
        gpu->dma_addr = cmd->payload.dma.host_addr;
        gpu->dma_vram = cmd->payload.dma.vram_offset;
        gpu->dma_size = cmd->payload.dma.size;
        gpu->dma_cmd  = cmd->payload.dma.cmd;
        handle_dma_internal(gpu, false);
        break;

    case CMD_DRAW_PRIMITIVE:
        switch (cmd->payload.draw.type) {
            case PRIMITIVE_TYPE_POINTS:
                gpu->primitive_type = GPU_PRIM_POINTS;
                triangles_3d_mode(gpu);
                break;
            case PRIMITIVE_TYPE_LINES:
                if (gpu->use_legacy_asm)
                    wireframe_3d_mode(gpu);
                else {
                    gpu->primitive_type = GPU_PRIM_LINES;
                    triangles_3d_mode(gpu);
                }
                break;
            case PRIMITIVE_TYPE_LINE_STRIP:
                gpu->primitive_type = GPU_PRIM_LINE_STRIP;
                triangles_3d_mode(gpu);
                break;
            case PRIMITIVE_TYPE_TRIANGLE_STRIP:
                gpu->primitive_type = GPU_PRIM_TRIANGLE_STRIP;
                triangles_3d_mode(gpu);
                break;
            case PRIMITIVE_TYPE_TRIANGLE_FAN:
                gpu->primitive_type = GPU_PRIM_TRIANGLE_FAN;
                triangles_3d_mode(gpu);
                break;
            case PRIMITIVE_TYPE_QUADS:
                gpu->primitive_type = GPU_PRIM_QUADS;
                triangles_3d_mode(gpu);
                break;
            case PRIMITIVE_TYPE_TRIANGLES:
            default:
                gpu->primitive_type = GPU_PRIM_TRIANGLES;
                triangles_3d_mode(gpu);
                break;
        }
        break;
    case CMD_NOOP:
        DEBUG_PRINT("[CMD] NOP\n");
    default:
        break;
    }
}

static void process_ring_buffer(GpuState *s)
{
    // Read state of the ring buffer regs
    uint32_t rb_start = s->ring_buffer_start;
    uint32_t rb_end   = s->ring_buffer_end;
    uint32_t head     = s->ring_buffer_head;
    uint32_t tail     = s->ring_buffer_tail;

    // Check if ring buffer is initialized
    DEBUG_ASSERT(rb_start != 0 && rb_end > rb_start);

    // Check if rb is within bounds
    DEBUG_ASSERT_MSG(tail >= rb_start && tail < rb_end,
                     "[GPU ERROR] Tail (0x%x) out of bounds [0x%x - 0x%x]",
                     tail, rb_start, rb_end);

    // If both head and tail are at the same address then rb is idle
    if (head == tail) {
        return;
    }

    // Process commands
    qemu_mutex_lock(&s->render_mutex);
    while (tail != head)
    {
        uint8_t *cmd_ptr = s->vram_ptr + tail;
        Command *cmd = (Command *)cmd_ptr;

        execute_command(s, cmd);

        tail += sizeof(Command);

        // --- DYNAMIC WRAP LOGIC ---
        if (tail >= rb_end) {
            DEBUG_PRINT("[GPU CMD] Buffer End Reached. Wrapping to 0x%x\n", rb_start);
            tail = rb_start;
        }
    }
    qemu_mutex_unlock(&s->render_mutex);

    // Update the shared register ONLY once we are finished
    s->ring_buffer_tail = tail;
    s->int_status |= GPU_INT_CMD_DONE;

    // Notify via MSI
    if (s->int_mask & GPU_INT_CMD_DONE) {
        if (msi_enabled(PCI_DEVICE(s))) {
            bql_lock();
            msi_notify(PCI_DEVICE(s), 0);
            bql_unlock();
        }
    }
}

static void gpu_reset_state(GpuState *s)
{
    qemu_mutex_lock(&s->render_mutex);
    s->gpu_mode = GPU_MODE_GOP;

    memset(s->texture_desc_addr, 0, sizeof(s->texture_desc_addr));
    memset(s->textures, 0, sizeof(s->textures));
    memset(&s->vbo_config, 0, sizeof(s->vbo_config));
    memset(&s->edge_config, 0, sizeof(s->edge_config));
    memset(&s->uinform_config, 0, sizeof(s->uinform_config));
    memset(s->ssbo_config, 0, sizeof(s->ssbo_config));
    memset(&s->vertex_attribs, 0, sizeof(s->vertex_attribs));
    s->has_custom_vertex_layout = false;
    s->vs_output_location_mask = 0;

    s->vs_code_addr = 0;
    s->fs_code_addr = 0;
    s->cs_code_addr = 0;
    s->ts_code_addr = 0;
    s->ms_code_addr = 0;
    s->vs_shader_func = NULL;
    s->fs_shader_func = NULL;
    s->cs_shader_func = NULL;
    s->ts_shader_func = NULL;
    s->ms_shader_func = NULL;
    s->vs_hash = 0;
    s->fs_hash = 0;
    s->cs_hash = 0;
    s->ts_hash = 0;
    s->ms_hash = 0;

    s->blend_enable = 0;
    s->blend_src_factor = 0;
    s->blend_dst_factor = 0;
    s->blend_op = GPU_BLEND_OP_ADD;
    s->depth_write_enable = 1;
    s->primitive_type = GPU_PRIM_TRIANGLES;
    s->point_size = 1.0f;
    s->line_width = 1.0f;

    s->dispatch_group_count_x = 0;
    s->dispatch_group_count_y = 0;
    s->dispatch_group_count_z = 0;
    s->dispatch_total_workgroups = 0;
    s->cs_local_size_x = 0;
    s->cs_local_size_y = 0;
    s->cs_local_size_z = 0;
    s->cs_barrier_count = 0;
    s->ts_local_size_x = 0;
    s->ts_local_size_y = 0;
    s->ts_local_size_z = 0;
    s->ts_barrier_count = 0;
    s->ms_local_size_x = 0;
    s->ms_local_size_y = 0;
    s->ms_local_size_z = 0;
    s->ms_barrier_count = 0;
    s->ms_max_vertices = 0;
    s->ms_max_primitives = 0;
    s->ms_output_topology = 0;

    if (s->zbuffer_addr != 0 && s->width > 0 && s->height > 0 &&
        (uint64_t)s->zbuffer_addr + (uint64_t)s->width * s->height * sizeof(float) <= GPU_VRAM_SIZE) {
        float *zb = Z_BUFFER(s);
        for (uint32_t i = 0; i < s->width * s->height; i++) {
            zb[i] = FLT_MAX;
        }
    }
    qemu_mutex_unlock(&s->render_mutex);
}

static void gpu_mmio_write(void *opaque, hwaddr addr, uint64_t val, unsigned size)
{
    GpuState *s = (GpuState *)opaque;

    hwaddr offset_in_word = addr % 4;
    hwaddr base_addr = addr - offset_in_word;

    uint32_t *target_reg = NULL;
    uint8_t trigger_command_processor = 0;
    uint8_t trigger_dma = 0;

    switch (base_addr)
    {
    case REG_GPU_MODE_ADDR:
        target_reg = &s->gpu_mode;
        break;
    case REG_GPU_RESET_ADDR:
        gpu_reset_state(s);
        return;
    case REG_RING_BUFFER_HEAD_ADDR:
        target_reg = &s->ring_buffer_head;
        trigger_command_processor = 1;
        break;
    case REG_RING_BUFFER_TAIL_ADDR:
        target_reg = &s->ring_buffer_tail;
        break;
    case REG_RING_BUFFER_START_ADDR:
        target_reg = &s->ring_buffer_start;
        break;
    case REG_RING_BUFFER_END_ADDR:
        target_reg = &s->ring_buffer_end;
        break;
    case REG_VERTEX_SHADER_ADDR:
        target_reg = &s->vs_code_addr;
        break;
    case REG_FRAGMENT_SHADER_ADDR:
        target_reg = &s->fs_code_addr;
        break;
    case REG_COMPUTE_SHADER_ADDR:
        target_reg = &s->cs_code_addr;
        break;
    case REG_TASK_SHADER_ADDR:
        target_reg = &s->ts_code_addr;
        break;
    case REG_MESH_SHADER_ADDR:
        target_reg = &s->ms_code_addr;
        break;
    case REG_FB_WIDTH_ADDR:
        target_reg = &s->width;
        s->display_width = val;
        break;
    case REG_FB_HEIGHT_ADDR:
        target_reg = &s->height;
        s->display_height = val;
        break;
    case REG_FRAMEBUFFER_ADDR:
        target_reg = &s->framebuffer_vram_offset;
        s->display_fb_offset = val;
        break;
    case REG_ZBUFFER_ADDR:
        target_reg = &s->zbuffer_addr;
        break;
    case REG_INT_ACK_ADDR:
        s->int_status &= ~val;
        return;
    case REG_INT_MASK_ADDR:
        target_reg = &s->int_mask;
        break;
    case REG_DMA_HOST_ADDR:
        target_reg = (uint32_t *)&s->dma_addr;
        break;
    case REG_DMA_VRAM_ADDR:
        target_reg = &s->dma_vram;
        break;
    case REG_DMA_SIZE_ADDR:
        target_reg = &s->dma_size;
        break;
    case REG_DMA_CMD_ADDR:
        target_reg = &s->dma_cmd;
        trigger_dma = 1;
        break;
    case REG_GPU_TIME_ADDR:
        DEBUG_ASSERT_MSG(0, "GPU MMIO WRITE: Attempted write to read-only GPU_TIME at 0x%" PRIx64, addr);
        return;

    default:
        DEBUG_ASSERT_MSG(0, "GPU MMIO WRITE: Unhandled base offset 0x%" PRIx64 " (val: 0x%lx, size: %u)", base_addr, val, size);
        return;
    }

    if (target_reg)
    {
        DEBUG_ASSERT_MSG(offset_in_word + size <= 4,
                         "GPU MMIO WRITE: Misaligned write crossing 32-bit boundary at 0x%" PRIx64, addr);

        update_32bit_register(target_reg, offset_in_word, val, size);
        gpu_print_mmio(s);
        DEBUG_PRINT("GPU MMIO WRITE: 0x%lx written to 0x%" PRIx64 " (size %u). New reg value: 0x%x\n", val, addr, size, *target_reg);
        if (trigger_command_processor)
        {
            DEBUG_PRINT("\n[GPU TRIGGER] Detected write to RING_HEAD (0x04). Signaling command processor thread...\n");
            qemu_mutex_lock(&s->cmd_mutex);
            s->cmd_pending = true;
            qemu_cond_signal(&s->cmd_cond);
            qemu_mutex_unlock(&s->cmd_mutex);
        }
        if (trigger_dma && (*target_reg & GPU_DMA_CMD_START))
        {
            DEBUG_PRINT("\n[GPU TRIGGER] DMA_CMD START detected. Signaling DMA transfer thread...\n");
            qemu_mutex_lock(&s->dma_mutex);
            s->dma_pending = true;
            qemu_cond_signal(&s->dma_cond);
            qemu_mutex_unlock(&s->dma_mutex);
        }
    }
}

static uint64_t gpu_mmio_read(void *opaque, hwaddr addr, unsigned size)
{
    GpuState *s = (GpuState *)opaque;
    uint32_t reg_val = 0;

    hwaddr offset_in_word = addr % 4;
    hwaddr base_addr = addr - offset_in_word;

    switch (base_addr)
    {
    case REG_GPU_MODE_ADDR:
        reg_val = s->gpu_mode;
        break;
    case REG_RING_BUFFER_HEAD_ADDR:
        reg_val = s->ring_buffer_head;
        break;
    case REG_RING_BUFFER_TAIL_ADDR:
        reg_val = s->ring_buffer_tail;
        break;
    case REG_RING_BUFFER_START_ADDR:
        reg_val = s->ring_buffer_start;
        break;
    case REG_RING_BUFFER_END_ADDR:
        reg_val = s->ring_buffer_end;
        break;
    case REG_VERTEX_SHADER_ADDR:
        reg_val = s->vs_code_addr;
        break;
    case REG_FRAGMENT_SHADER_ADDR:
        reg_val = s->fs_code_addr;
        break;
    case REG_COMPUTE_SHADER_ADDR:
        reg_val = s->cs_code_addr;
        break;
    case REG_TASK_SHADER_ADDR:
        reg_val = s->ts_code_addr;
        break;
    case REG_MESH_SHADER_ADDR:
        reg_val = s->ms_code_addr;
        break;
    case REG_FB_WIDTH_ADDR:
        reg_val = s->width;
        break;
    case REG_FB_HEIGHT_ADDR:
        reg_val = s->height;
        break;
    case REG_FRAMEBUFFER_ADDR:
        reg_val = s->framebuffer_vram_offset;
        break;
    case REG_GPU_TIME_ADDR:
        reg_val = s->gpu_time;
        break;
    case REG_ZBUFFER_ADDR:
        reg_val = s->zbuffer_addr;
        break;
    case REG_INT_STATUS_ADDR:
        reg_val = s->int_status;
        break;
    case REG_INT_MASK_ADDR:
        reg_val = s->int_mask;
        break;
    case REG_DMA_HOST_ADDR:
        reg_val = (uint32_t)s->dma_addr;
        break;
    case REG_DMA_VRAM_ADDR:
        reg_val = s->dma_vram;
        break;
    case REG_DMA_SIZE_ADDR:
        reg_val = s->dma_size;
        break;
    case REG_DMA_CMD_ADDR:
        reg_val = s->dma_cmd;
        break;
    case REG_GPU_RESET_ADDR:
        reg_val = 0;
        break;
    default:
        DEBUG_ASSERT_MSG(0, "GPU MMIO READ: Unhandled base offset 0x%" PRIx64, base_addr);
        reg_val = 0;
        break;
    }

    uint64_t result = (reg_val >> (offset_in_word * 8)) & ((1ULL << (size * 8)) - 1);

    DEBUG_PRINT("GPU MMIO READ: 0x%" PRIx64 " returned from offset 0x%" PRIx64 " (size %u)\n", result, addr, size);
    return result;
}

static const MemoryRegionOps gpu_mmio_ops = {
    .read = gpu_mmio_read,
    .write = gpu_mmio_write,
    .endianness = DEVICE_NATIVE_ENDIAN,
};

static void pci_gpu_register_types(void)
{
    static InterfaceInfo interfaces[] = {
        {INTERFACE_CONVENTIONAL_PCI_DEVICE},
        {},
    };

    static const TypeInfo gpu_info = {
        .name = TYPE_PCI_GPU_DEVICE,
        .parent = TYPE_PCI_DEVICE,
        .instance_size = sizeof(GpuState),
        .instance_init = gpu_instance_init,
        .class_init = gpu_class_init,
        .interfaces = interfaces,
    };

    type_register_static(&gpu_info);
}

static void gpu_instance_init(Object *obj)
{
}
static void vga_invalidate_display(void *opaque)
{
    DEBUG_PRINT("invalidated display\n");
}

static bool vga_update_display(void *opaque)
{
    GpuState *gpu = opaque;

    uint32_t width = gpu->display_width;
    uint32_t height = gpu->display_height;
    DisplaySurface *surface = qemu_console_surface(gpu->con);

    // No lock needed here as we read from the internal shadow buffer
    // which was populated by the refresh thread.
    if (surface) {
        for (uint32_t i = 0; i < width * height; i++)
            ((uint32_t *)surface_data(surface))[i] = gpu->internal_fb[i];
    }
    return true;
}

static const GraphicHwOps ghwops = {
    .invalidate = vga_invalidate_display,
    .gfx_update = vga_update_display,
};

#include "hw/core/qdev-properties.h"
#include "hw/core/qdev-properties-system.h"
static const Property my_pci_properties[] = {

    DEFINE_PROP_BOOL("legacy_asm", GpuState, use_legacy_asm, false),
};
static void gpu_class_init(ObjectClass *class, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(class);
    PCIDeviceClass *k = PCI_DEVICE_CLASS(class);

    k->realize = pci_gpu_realize;
    k->exit = pci_gpu_uninit;
    k->vendor_id = PCI_VENDOR_ID_CUSTOM;
    k->device_id = GPU_DEVICE_ID;
    k->revision = 0x01;
    k->class_id = PCI_CLASS_DISPLAY_OTHER;
    device_class_set_props(dc, my_pci_properties);
}

#define SPLAT(value) (SimtFloat){value, value, value, value, value, value, value, value, value, value, value, value, value, value, value, value}
#define CREATE_SIMT_F32(name, values) SimtFloat name = values;
#define CREATE_SIMT_VEC3(name, a, b, c) SimtVec3 name = { a,  b,  c};
#define CREATE_SIMT_VEC4(name, a, b, c, d) SimtVec4 name = { a,  b,  c, d};

/* Realize GPU device */
static void pci_gpu_realize(PCIDevice *pdev, Error **errp)
{
    DEBUG_PRINT("pci_gpu_realize\n");
    DEBUG_PRINT("[GPU] Debug messages active (GPU_DEBUG)\n");
#ifdef ASSERTS_ENABLED
    printf("[GPU] Assertions active (ASSERTS_ENABLED)\n");
#endif


    GpuState *gpu = GPU(pdev);
    /* BAR0: cmd registers */
    memory_region_init_io(&gpu->mmiomem, OBJECT(gpu), &gpu_mmio_ops, gpu, "gpu-mmio", GPU_CMD_SIZE);
    pci_register_bar(pdev, 0, PCI_BASE_ADDRESS_SPACE_MEMORY, &gpu->mmiomem);

    /* BAR1:  VRAM */
    memory_region_init_ram(&gpu->vrammem, OBJECT(gpu), "gpu-vram", GPU_VRAM_SIZE, errp);
    pci_register_bar(pdev, 1, PCI_BASE_ADDRESS_SPACE_MEMORY, &gpu->vrammem);

    gpu->vram_ptr = memory_region_get_ram_ptr(&gpu->vrammem);

    gpu->con = qemu_graphic_console_create(DEVICE(pdev), 0, &ghwops, gpu);
    gpu->vs_hash = 0;
    gpu->fs_hash = 0;
    gpu->cs_hash = 0;
    gpu->ts_hash = 0;
    gpu->ms_hash = 0;
    // init state
    gpu->height = 480;
    gpu->width = 640;
    gpu->gpu_mode = GPU_MODE_GOP;
    gpu->framebuffer_vram_offset = 0x0000000;
    gpu->display_height = 480;
    gpu->display_width = 640;
    gpu->display_fb_offset = 0x0000000;
    gpu->depth_write_enable = 1;
    gpu->primitive_type = GPU_PRIM_TRIANGLES;
    gpu->point_size = 1.0f;
    gpu->line_width = 1.0f;

    /* Initialize MSI */
    msi_init(pdev, 0, 1, true, false, errp);
    init_jit(&gpu->jit_ctx_fs, FRAGMENT_SHADER);
    init_jit(&gpu->jit_ctx_vs, VERTEX_SHADER);
    init_jit(&gpu->jit_ctx_cs, COMPUTE_SHADER);
    init_jit(&gpu->jit_ctx_ts, TASK_SHADER);
    init_jit(&gpu->jit_ctx_ms, MESH_SHADER);

    qemu_mutex_init(&gpu->cmd_mutex);
    qemu_cond_init(&gpu->cmd_cond);
    gpu->cmd_pending = false;
    qemu_thread_create(&gpu->cmd_thread, "gpu-cmd-thread", gpu_cmd_thread_worker, gpu, QEMU_THREAD_JOINABLE);

    qemu_mutex_init(&gpu->dma_mutex);
    qemu_cond_init(&gpu->dma_cond);
    gpu->dma_pending = false;
    qemu_thread_create(&gpu->dma_thread, "gpu-dma-thread", gpu_dma_thread_worker, gpu, QEMU_THREAD_JOINABLE);

    qemu_mutex_init(&gpu->render_mutex);
    

    // Allocate internal shadow buffer (fixed size for simplicity)
    gpu->internal_fb = g_malloc0(1024 * 1024 * 4); 
    qemu_thread_create(&gpu->refresh_thread, "gpu-refresh-thread", gpu_refresh_thread_worker, gpu, QEMU_THREAD_JOINABLE);

    init_thread_pool();

    gpu_render_triangles_simt(gpu);
}

/* Uninitialize GPU device */
static void pci_gpu_uninit(PCIDevice *pdev)
{
    GpuState *gpu = GPU(pdev);
    
    gpu->threads_exit = true;

    qemu_mutex_lock(&gpu->cmd_mutex);
    qemu_cond_signal(&gpu->cmd_cond);
    qemu_mutex_unlock(&gpu->cmd_mutex);

    qemu_mutex_lock(&gpu->dma_mutex);
    qemu_cond_signal(&gpu->dma_cond);
    qemu_mutex_unlock(&gpu->dma_mutex);

    qemu_thread_join(&gpu->cmd_thread);
    qemu_thread_join(&gpu->dma_thread);
    qemu_thread_join(&gpu->refresh_thread);

    qemu_mutex_destroy(&gpu->cmd_mutex);
    qemu_cond_destroy(&gpu->cmd_cond);
    qemu_mutex_destroy(&gpu->dma_mutex);
    qemu_cond_destroy(&gpu->dma_cond);
    qemu_mutex_destroy(&gpu->render_mutex);

    g_free(gpu->internal_fb);

    msi_uninit(pdev);
}
