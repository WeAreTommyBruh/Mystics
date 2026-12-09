// Frame interpolation (overlay.hpp set_interpolation), part of gpu.cpp: pictures in between the game's own for a screen that refreshes
// two or more times per game frame (120 Hz and up). A game draws 50 or 60 pictures a second and its movement steps once per picture,
// so nothing newer than the game's own picture exists: the in-between ones are made from the last two pictures and the motion between
// them, as a TV's motion smoothing does. The real picture is shown half a game frame later than without it (one in-between at 120 Hz).
//
// present() draws the game's picture (the blit, without the overlay panel) into one of two textures of the window's size instead of the
// window. Then, on the GPU:
//   reduce1 / reduce2  the picture's brightness at 1/4 and 1/8 of its size (kept for the next picture, which compares with it)
//   search2            at 1/8: for each place, the shift within +-6 (+-48 window pixels) that best matches the last picture (3x3 patch)
//   refine1            at 1/4: the shifts of the 3x3 coarse places around it, as a symmetric match (the last picture at +d/2, this one
//                      at -d/2: the in-between picture's own places), then the best one moved by 1 and by 1/2 a place
//   smooth1            each place takes the best of its 3x3 neighbours' shifts (one wrong match does not stand out)
//   show (fragment)    for time t between the pictures (0 the last, 1 this one): the last picture at x + t*d and this one at
//                      x - (1-t)*d, blended by t; where the match is poor or the two disagree, the nearer picture as it is (no smear)
// Each in-between picture and then the real one are presented with the overlay drawn over them. With vsync (Fifo) every present waits
// for a refresh, so a 120 Hz screen gets two presents per game frame and the game keeps its own pace.

namespace interp {

// the shaders: frame_interp_wgsl.hpp (tests/interp_test.cpp runs them on two saved pictures)
using namespace frame_interp_wgsl;

std::atomic<std::uint32_t> g_extra{0};  // in-between pictures per game picture (set_interpolation)

struct Params {
    std::uint32_t w, h, w1, h1, w2, h2;
    float t;
    std::uint32_t pad;
};

struct Resources {
    bool made = false, failed = false;
    WGPUComputePipeline reduce1 = nullptr, reduce2 = nullptr, search2 = nullptr, refine1 = nullptr, smooth1 = nullptr;
    WGPURenderPipeline show = nullptr;
    WGPUBindGroupLayout compute_layout = nullptr, show_layout = nullptr;
    WGPUSampler sampler = nullptr;
    WGPUBuffer params = nullptr;
    // sized to the window
    std::uint32_t w = 0, h = 0, w1 = 0, h1 = 0, w2 = 0, h2 = 0;
    WGPUTexture frame[2] = {};
    WGPUTextureView view[2] = {};
    WGPUBuffer luma1[2] = {}, luma2[2] = {}, motion2 = nullptr, motion1 = nullptr, motion = nullptr;
    WGPUBindGroup compute_group[2] = {}, show_group[2] = {};
    int now = 0;               // the frame texture the next picture goes into
    bool have_last = false;    // the other one holds the last picture, of the same size
    std::uint32_t epoch = 0;   // g_picture_epoch when it was drawn (a loaded state or a new swap chain: no in-betweens across it)
} g_res;

void release_sized() {
    Resources &r = g_res;
    for (int i = 0; i < 2; ++i) {
        if (r.compute_group[i]) wgpuBindGroupRelease(r.compute_group[i]);
        if (r.show_group[i]) wgpuBindGroupRelease(r.show_group[i]);
        if (r.view[i]) wgpuTextureViewRelease(r.view[i]);
        if (r.frame[i]) wgpuTextureRelease(r.frame[i]);
        if (r.luma1[i]) wgpuBufferRelease(r.luma1[i]);
        if (r.luma2[i]) wgpuBufferRelease(r.luma2[i]);
        r.compute_group[i] = r.show_group[i] = nullptr;
        r.view[i] = nullptr;
        r.frame[i] = nullptr;
        r.luma1[i] = r.luma2[i] = nullptr;
    }
    for (WGPUBuffer *b : {&r.motion2, &r.motion1, &r.motion}) {
        if (*b) wgpuBufferRelease(*b);
        *b = nullptr;
    }
    r.w = r.h = 0;
    r.have_last = false;
}

WGPUShaderModule module_of(const char *text) {
    WGPUShaderSourceWGSL source = WGPU_SHADER_SOURCE_WGSL_INIT;
    source.code = view(text);
    WGPUShaderModuleDescriptor md = WGPU_SHADER_MODULE_DESCRIPTOR_INIT;
    md.nextInChain = &source.chain;
    return wgpuDeviceCreateShaderModule(g_device, &md);
}

bool make_pipelines() {
    Resources &r = g_res;
    WGPUBindGroupLayoutEntry ce[9];
    for (int i = 0; i < 9; ++i) {
        ce[i] = WGPU_BIND_GROUP_LAYOUT_ENTRY_INIT;
        ce[i].binding = static_cast<std::uint32_t>(i);
        ce[i].visibility = WGPUShaderStage_Compute;
    }
    ce[0].texture.sampleType = WGPUTextureSampleType_Float;
    ce[0].texture.viewDimension = WGPUTextureViewDimension_2D;
    ce[1].buffer.type = ce[3].buffer.type = WGPUBufferBindingType_ReadOnlyStorage;
    ce[2].buffer.type = ce[4].buffer.type = ce[5].buffer.type = ce[6].buffer.type = ce[7].buffer.type = WGPUBufferBindingType_Storage;
    ce[8].buffer.type = WGPUBufferBindingType_Uniform;
    WGPUBindGroupLayoutDescriptor ld = WGPU_BIND_GROUP_LAYOUT_DESCRIPTOR_INIT;
    ld.entryCount = 9;
    ld.entries = ce;
    r.compute_layout = wgpuDeviceCreateBindGroupLayout(g_device, &ld);
    WGPUPipelineLayoutDescriptor pld = WGPU_PIPELINE_LAYOUT_DESCRIPTOR_INIT;
    pld.bindGroupLayoutCount = 1;
    pld.bindGroupLayouts = &r.compute_layout;
    WGPUPipelineLayout compute_pl = wgpuDeviceCreatePipelineLayout(g_device, &pld);
    WGPUShaderModule cm = module_of(kShader);
    const auto compute = [&](const char *entry) {
        WGPUComputePipelineDescriptor cd = WGPU_COMPUTE_PIPELINE_DESCRIPTOR_INIT;
        cd.layout = compute_pl;
        cd.compute.module = cm;
        cd.compute.entryPoint = view(entry);
        return wgpuDeviceCreateComputePipeline(g_device, &cd);
    };
    r.reduce1 = compute("reduce1");
    r.reduce2 = compute("reduce2");
    r.search2 = compute("search2");
    r.refine1 = compute("refine1");
    r.smooth1 = compute("smooth1");
    wgpuShaderModuleRelease(cm);
    wgpuPipelineLayoutRelease(compute_pl);

    WGPUBindGroupLayoutEntry se[5];
    for (int i = 0; i < 5; ++i) {
        se[i] = WGPU_BIND_GROUP_LAYOUT_ENTRY_INIT;
        se[i].binding = static_cast<std::uint32_t>(i);
        se[i].visibility = WGPUShaderStage_Fragment;
    }
    se[0].texture.sampleType = se[1].texture.sampleType = WGPUTextureSampleType_Float;
    se[0].texture.viewDimension = se[1].texture.viewDimension = WGPUTextureViewDimension_2D;
    se[2].sampler.type = WGPUSamplerBindingType_Filtering;
    se[3].buffer.type = WGPUBufferBindingType_ReadOnlyStorage;
    se[4].buffer.type = WGPUBufferBindingType_Uniform;
    ld.entryCount = 5;
    ld.entries = se;
    r.show_layout = wgpuDeviceCreateBindGroupLayout(g_device, &ld);
    pld.bindGroupLayouts = &r.show_layout;
    WGPUPipelineLayout show_pl = wgpuDeviceCreatePipelineLayout(g_device, &pld);
    WGPUShaderModule sm = module_of(kShowShader);
    WGPUColorTargetState color = WGPU_COLOR_TARGET_STATE_INIT;
    color.format = g_surface_format;
    WGPUFragmentState fragment = WGPU_FRAGMENT_STATE_INIT;
    fragment.module = sm;
    fragment.entryPoint = view("fs");
    fragment.targetCount = 1;
    fragment.targets = &color;
    WGPURenderPipelineDescriptor rd = WGPU_RENDER_PIPELINE_DESCRIPTOR_INIT;
    rd.layout = show_pl;
    rd.vertex.module = sm;
    rd.vertex.entryPoint = view("vs");
    rd.fragment = &fragment;
    r.show = wgpuDeviceCreateRenderPipeline(g_device, &rd);
    wgpuShaderModuleRelease(sm);
    wgpuPipelineLayoutRelease(show_pl);

    WGPUSamplerDescriptor sd = WGPU_SAMPLER_DESCRIPTOR_INIT;
    sd.magFilter = sd.minFilter = WGPUFilterMode_Linear;
    sd.addressModeU = sd.addressModeV = WGPUAddressMode_ClampToEdge;
    r.sampler = wgpuDeviceCreateSampler(g_device, &sd);
    r.params = make_buffer(sizeof(Params), WGPUBufferUsage_Uniform | WGPUBufferUsage_CopyDst);
    r.made = r.reduce1 && r.reduce2 && r.search2 && r.refine1 && r.smooth1 && r.show && r.sampler;
    if (!r.made) {
        r.failed = true;
        std::fprintf(stderr, "[gpu] frame interpolation: its shaders could not be made; it stays off\n");
    }
    return r.made;
}

bool fit(std::uint32_t w, std::uint32_t h) {
    Resources &r = g_res;
    if (!r.made && (r.failed || !make_pipelines())) return false;
    if (r.w == w && r.h == h) return true;
    release_sized();
    r.w = w;
    r.h = h;
    r.w1 = (w + 3) / 4;
    r.h1 = (h + 3) / 4;
    r.w2 = (r.w1 + 1) / 2;
    r.h2 = (r.h1 + 1) / 2;
    WGPUTextureDescriptor td = WGPU_TEXTURE_DESCRIPTOR_INIT;
    td.size = {w, h, 1};
    td.format = g_surface_format;
    td.usage = WGPUTextureUsage_RenderAttachment | WGPUTextureUsage_TextureBinding;
    const std::uint64_t n1 = std::uint64_t{r.w1} * r.h1, n2 = std::uint64_t{r.w2} * r.h2;
    const auto storage = WGPUBufferUsage_Storage;
    for (int i = 0; i < 2; ++i) {
        r.frame[i] = wgpuDeviceCreateTexture(g_device, &td);
        r.view[i] = wgpuTextureCreateView(r.frame[i], nullptr);
        r.luma1[i] = make_buffer(n1 * 4, storage);
        r.luma2[i] = make_buffer(n2 * 4, storage);
    }
    r.motion2 = make_buffer(n2 * 16, storage);
    r.motion1 = make_buffer(n1 * 16, storage);
    r.motion = make_buffer(n1 * 16, storage);
    for (int i = 0; i < 2; ++i) {
        WGPUBindGroupEntry be[9];
        for (int k = 0; k < 9; ++k) {
            be[k] = WGPU_BIND_GROUP_ENTRY_INIT;
            be[k].binding = static_cast<std::uint32_t>(k);
            be[k].size = WGPU_WHOLE_SIZE;
        }
        be[0].textureView = r.view[i];
        be[1].buffer = r.luma1[1 - i];
        be[2].buffer = r.luma1[i];
        be[3].buffer = r.luma2[1 - i];
        be[4].buffer = r.luma2[i];
        be[5].buffer = r.motion2;
        be[6].buffer = r.motion1;
        be[7].buffer = r.motion;
        be[8].buffer = r.params;
        be[8].size = sizeof(Params);
        WGPUBindGroupDescriptor bd = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
        bd.layout = r.compute_layout;
        bd.entryCount = 9;
        bd.entries = be;
        r.compute_group[i] = wgpuDeviceCreateBindGroup(g_device, &bd);
        WGPUBindGroupEntry se[5];
        for (int k = 0; k < 5; ++k) {
            se[k] = WGPU_BIND_GROUP_ENTRY_INIT;
            se[k].binding = static_cast<std::uint32_t>(k);
            se[k].size = WGPU_WHOLE_SIZE;
        }
        se[0].textureView = r.view[1 - i];
        se[1].textureView = r.view[i];
        se[2].sampler = r.sampler;
        se[3].buffer = r.motion;
        se[4].buffer = r.params;
        se[4].size = sizeof(Params);
        bd.layout = r.show_layout;
        bd.entryCount = 5;
        bd.entries = se;
        r.show_group[i] = wgpuDeviceCreateBindGroup(g_device, &bd);
    }
    std::fprintf(stderr, "[gpu] frame interpolation at %ux%u (motion at %ux%u and %ux%u)\n", w, h, r.w1, r.h1, r.w2, r.h2);
    return true;
}

void dispatch(WGPUComputePassEncoder pass, WGPUComputePipeline pipeline, std::uint32_t w, std::uint32_t h) {
    wgpuComputePassEncoderSetPipeline(pass, pipeline);
    wgpuComputePassEncoderDispatchWorkgroups(pass, (w + 7) / 8, (h + 7) / 8, 1);
}

// The motion work for the picture just drawn: its brightness always, the search only when an in-between picture is wanted
void encode_motion(WGPUCommandEncoder enc, bool search) {
    Resources &r = g_res;
    WGPUComputePassEncoder pass = wgpuCommandEncoderBeginComputePass(enc, nullptr);
    wgpuComputePassEncoderSetBindGroup(pass, 0, r.compute_group[r.now], 0, nullptr);
    dispatch(pass, r.reduce1, r.w1, r.h1);
    dispatch(pass, r.reduce2, r.w2, r.h2);
    if (search) {
        dispatch(pass, r.search2, r.w2, r.h2);
        dispatch(pass, r.refine1, r.w1, r.h1);
        dispatch(pass, r.smooth1, r.w1, r.h1);
    }
    wgpuComputePassEncoderEnd(pass);
    wgpuComputePassEncoderRelease(pass);
}

void write_params(float t) {
    const Resources &r = g_res;
    const Params p{r.w, r.h, r.w1, r.h1, r.w2, r.h2, t, 0};
    wgpuQueueWriteBuffer(g_queue, r.params, 0, &p, sizeof p);
}

}  // namespace interp

namespace interp {

// One picture onto the window: the picture at time t between the last game picture and this one (1: this one), with the overlay. The
// motion work goes first in the same submit when `motion` (the first present after a new game picture). False when the window gave no
// texture (the next picture tries again).
bool show(float t, int motion) {
    Resources &r = g_res;
    WGPUSurfaceTexture st = WGPU_SURFACE_TEXTURE_INIT;
    {
        wt::Scope s(wt::kAcquire);
        wgpuSurfaceGetCurrentTexture(g_surface, &st);
    }
    const bool got = st.status == WGPUSurfaceGetCurrentTextureStatus_SuccessOptimal || st.status == WGPUSurfaceGetCurrentTextureStatus_SuccessSuboptimal;
    WGPUCommandEncoder enc = wgpuDeviceCreateCommandEncoder(g_device, nullptr);
    if (motion) encode_motion(enc, motion > 1);  // 1: brightness only, 2: and the search
    WGPUTextureView target = nullptr;
    if (got) {
        write_params(t);
        target = wgpuTextureCreateView(st.texture, nullptr);
        WGPURenderPassColorAttachment color = WGPU_RENDER_PASS_COLOR_ATTACHMENT_INIT;
        color.view = target;
        color.loadOp = WGPULoadOp_Clear;
        color.storeOp = WGPUStoreOp_Store;
        color.clearValue = WGPUColor{0.0, 0.0, 0.0, 1.0};
        WGPURenderPassDescriptor rd = WGPU_RENDER_PASS_DESCRIPTOR_INIT;
        rd.colorAttachmentCount = 1;
        rd.colorAttachments = &color;
        WGPURenderPassEncoder rp = wgpuCommandEncoderBeginRenderPass(enc, &rd);
        wgpuRenderPassEncoderSetPipeline(rp, r.show);
        wgpuRenderPassEncoderSetBindGroup(rp, 0, r.show_group[r.now], 0, nullptr);
        wgpuRenderPassEncoderDraw(rp, 3, 1, 0, 0);
        draw_overlay(rp);
        wgpuRenderPassEncoderEnd(rp);
        wgpuRenderPassEncoderRelease(rp);
    }
    WGPUCommandBuffer cmd = wgpuCommandEncoderFinish(enc, nullptr);
    wgpuQueueSubmit(g_queue, 1, &cmd);
    wgpuCommandBufferRelease(cmd);
    wgpuCommandEncoderRelease(enc);
    if (!got) {
        if (st.texture) wgpuTextureRelease(st.texture);
        if (note_acquire(st.status, 0.0)) configure_surface();
        return false;
    }
#ifndef __EMSCRIPTEN__
    {
        wt::Scope s(wt::kPresent);
        wgpuSurfacePresent(g_surface);
    }
#endif
    wgpuTextureViewRelease(target);
    wgpuTextureRelease(st.texture);
    return true;
}

// present() with in-between pictures: the game's picture (present()'s blit parameters are set) into a frame texture, then `extra`
// pictures in between and the picture itself. False when it cannot (present() then goes on as without it).
bool present_frames(std::uint32_t extra) {
    Resources &r = g_res;
    if (!fit(g_surface_width, g_surface_height)) return false;
    g_interp_drawing_frame = true;
    submit(r.view[r.now]);  // the blit into the frame texture (no surface texture: always on this thread)
    g_interp_drawing_frame = false;
    const bool between = r.have_last && r.epoch == g_picture_epoch;
    int motion = between ? 2 : 1;
    if (between)
        for (std::uint32_t k = 1; k <= extra; ++k)
            if (show(static_cast<float>(k) / static_cast<float>(extra + 1), motion)) motion = 0;
    show(1.0f, motion);
    r.epoch = g_picture_epoch;
    r.have_last = true;
    r.now ^= 1;
    return true;
}

}  // namespace interp

namespace interp {

std::uint32_t wanted() {
    const std::uint32_t extra = g_extra.load(std::memory_order_relaxed);
    if (!extra || g_present_mode != WGPUPresentMode_Fifo || g_profile_out || g_blit_ref || g_surface_width < 64 || g_surface_height < 64) return 0;
    return extra;
}

}  // namespace interp
