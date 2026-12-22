// Temporal anti-aliasing (Settings > Graphics > Temporal AA, ps2::video_effects bit 3), part of gpu.cpp. The game hands over finished triangles, not
// how its things move, so the motion is measured from the pictures: the block search of the frame interpolation (frame_interp.inc) at 1/8 and 1/4
// size, then an exact step on the full picture (taa_wgsl.hpp refine). encode_present draws the picture (blit.wgsl, at the drawn size) into a texture
// here instead of the window, with alpha 0 where the game's 2D lies; the resolve pass blends it with what it made of the last picture, moved along
// the motion and kept within the colours around each place, and the result goes to the window.
//
// The past is dropped as a whole when the size changes or TAA was off, and place by place where the match is poor (a camera cut, a new scene, a
// thing coming out from behind another), so nothing has to tell it about cuts.

namespace taa {

struct Resources {
    bool made = false, failed = false;
    WGPUComputePipeline refine = nullptr;
    WGPURenderPipeline resolve = nullptr, copy = nullptr;
    WGPUBindGroupLayout refine_layout = nullptr, resolve_layout = nullptr, copy_layout = nullptr;
    WGPUBuffer params = nullptr;
    // sized to the drawn picture
    std::uint32_t w = 0, h = 0, w1 = 0, h1 = 0, w2 = 0, h2 = 0;
    WGPUTexture picture[2] = {}, result[2] = {};
    WGPUTextureView picture_view[2] = {}, result_view[2] = {};
    WGPUBuffer luma1[2] = {}, luma2[2] = {}, motion2 = nullptr, motion1 = nullptr, motion = nullptr, exact = nullptr;
    WGPUBindGroup search_group[2] = {}, refine_group[2] = {}, resolve_group[2] = {}, copy_group[2] = {};
    int now = 0;
    bool have_last = false;
    float at_x = 0.0f, at_y = 0.0f, last_x = 0.0f, last_y = 0.0f;  // drawn_at of this picture and the last
} g_res;

struct Params {
    interp::Params p;  // (the shared shaders read this part)
    float off_x, off_y, pad[2];
};

constexpr WGPUTextureFormat kResultFormat = WGPUTextureFormat_RGBA16Float;  // 8 bits would stop the slow blend short of its goal

bool wanted() { return (ps2::video_effects() & 8u) != 0 && !g_res.failed; }

template <class T, class F> void drop(T &it, F release) {
    if (it) release(it);
    it = nullptr;
}

void release_sized() {
    Resources &r = g_res;
    for (int i = 0; i < 2; ++i) {
        for (WGPUBindGroup *g : {&r.search_group[i], &r.refine_group[i], &r.resolve_group[i], &r.copy_group[i]}) drop(*g, wgpuBindGroupRelease);
        for (WGPUTextureView *v : {&r.picture_view[i], &r.result_view[i]}) drop(*v, wgpuTextureViewRelease);
        for (WGPUTexture *t : {&r.picture[i], &r.result[i]}) drop(*t, wgpuTextureRelease);
        for (WGPUBuffer *b : {&r.luma1[i], &r.luma2[i]}) drop(*b, wgpuBufferRelease);
    }
    for (WGPUBuffer *b : {&r.motion2, &r.motion1, &r.motion, &r.exact}) drop(*b, wgpuBufferRelease);
    r.w = r.h = 0;
    r.have_last = false;
}

enum class Bind { texture, sampler, read, write, uniform };

WGPUBindGroupLayout layout_of(std::initializer_list<Bind> kinds, WGPUShaderStage stage) {
    std::vector<WGPUBindGroupLayoutEntry> e;
    for (const Bind kind : kinds) {
        WGPUBindGroupLayoutEntry b = WGPU_BIND_GROUP_LAYOUT_ENTRY_INIT;
        b.binding = static_cast<std::uint32_t>(e.size());
        b.visibility = stage;
        if (kind == Bind::texture) b.texture.sampleType = WGPUTextureSampleType_Float, b.texture.viewDimension = WGPUTextureViewDimension_2D;
        else if (kind == Bind::sampler) b.sampler.type = WGPUSamplerBindingType_Filtering;
        else b.buffer.type = kind == Bind::read ? WGPUBufferBindingType_ReadOnlyStorage : kind == Bind::write ? WGPUBufferBindingType_Storage : WGPUBufferBindingType_Uniform;
        e.push_back(b);
    }
    WGPUBindGroupLayoutDescriptor d = WGPU_BIND_GROUP_LAYOUT_DESCRIPTOR_INIT;
    d.entryCount = e.size();
    d.entries = e.data();
    return wgpuDeviceCreateBindGroupLayout(g_device, &d);
}

struct Bound {
    WGPUTextureView view = nullptr;
    WGPUSampler sampler = nullptr;
    WGPUBuffer buffer = nullptr;
    Bound(WGPUTextureView v) : view(v) {}
    Bound(WGPUSampler s) : sampler(s) {}
    Bound(WGPUBuffer b) : buffer(b) {}
};

WGPUBindGroup group_of(WGPUBindGroupLayout layout, std::initializer_list<Bound> things) {
    std::vector<WGPUBindGroupEntry> e;
    for (const Bound &t : things) {
        WGPUBindGroupEntry b = WGPU_BIND_GROUP_ENTRY_INIT;
        b.binding = static_cast<std::uint32_t>(e.size());
        b.textureView = t.view;
        b.sampler = t.sampler;
        b.buffer = t.buffer;
        if (t.buffer) b.size = t.buffer == g_res.params ? sizeof(Params) : WGPU_WHOLE_SIZE;
        e.push_back(b);
    }
    WGPUBindGroupDescriptor d = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
    d.layout = layout;
    d.entryCount = e.size();
    d.entries = e.data();
    return wgpuDeviceCreateBindGroup(g_device, &d);
}

WGPUPipelineLayout pipeline_layout_of(WGPUBindGroupLayout layout) {
    WGPUPipelineLayoutDescriptor d = WGPU_PIPELINE_LAYOUT_DESCRIPTOR_INIT;
    d.bindGroupLayoutCount = 1;
    d.bindGroupLayouts = &layout;
    return wgpuDeviceCreatePipelineLayout(g_device, &d);
}

WGPURenderPipeline render_pipeline(const char *text, WGPUBindGroupLayout layout, WGPUTextureFormat format) {
    WGPUShaderModule module = interp::module_of(text);
    WGPUPipelineLayout pl = pipeline_layout_of(layout);
    WGPUColorTargetState color = WGPU_COLOR_TARGET_STATE_INIT;
    color.format = format;
    WGPUFragmentState fragment = WGPU_FRAGMENT_STATE_INIT;
    fragment.module = module;
    fragment.entryPoint = view("fs");
    fragment.targetCount = 1;
    fragment.targets = &color;
    WGPURenderPipelineDescriptor d = WGPU_RENDER_PIPELINE_DESCRIPTOR_INIT;
    d.layout = pl;
    d.vertex.module = module;
    d.vertex.entryPoint = view("vs");
    d.fragment = &fragment;
    WGPURenderPipeline made = module ? wgpuDeviceCreateRenderPipeline(g_device, &d) : nullptr;
    if (module) wgpuShaderModuleRelease(module);
    wgpuPipelineLayoutRelease(pl);
    return made;
}

bool make_pipelines() {
    Resources &r = g_res;
    if (interp::g_res.made || (!interp::g_res.failed && interp::make_pipelines())) {
        r.refine_layout = layout_of({Bind::texture, Bind::texture, Bind::sampler, Bind::read, Bind::write, Bind::uniform}, WGPUShaderStage_Compute);
        r.resolve_layout = layout_of({Bind::texture, Bind::texture, Bind::sampler, Bind::read, Bind::uniform}, WGPUShaderStage_Fragment);
        r.copy_layout = layout_of({Bind::texture, Bind::sampler}, WGPUShaderStage_Fragment);
        WGPUShaderModule module = interp::module_of(taa_wgsl::kRefineShader);
        WGPUPipelineLayout pl = pipeline_layout_of(r.refine_layout);
        WGPUComputePipelineDescriptor cd = WGPU_COMPUTE_PIPELINE_DESCRIPTOR_INIT;
        cd.layout = pl;
        cd.compute.module = module;
        cd.compute.entryPoint = view("refine");
        r.refine = module ? wgpuDeviceCreateComputePipeline(g_device, &cd) : nullptr;
        if (module) wgpuShaderModuleRelease(module);
        wgpuPipelineLayoutRelease(pl);
        r.resolve = render_pipeline(taa_wgsl::kResolveShader, r.resolve_layout, kResultFormat);
        r.copy = render_pipeline(taa_wgsl::kCopyShader, r.copy_layout, g_surface_format);
        r.params = make_buffer(sizeof(Params), WGPUBufferUsage_Uniform | WGPUBufferUsage_CopyDst);
    }
    r.made = r.refine && r.resolve && r.copy && r.params;
    if (!r.made) {
        r.failed = true;
        std::fprintf(stderr, "[gpu] temporal anti-aliasing: its shaders could not be made; it stays off\n");
    }
    return r.made;
}

bool fit(std::uint32_t w, std::uint32_t h) {
    Resources &r = g_res;
    if (w < 64 || h < 64) return false;
    if (!r.made && (r.failed || !make_pipelines())) return false;
    if (r.w == w && r.h == h) return true;
    release_sized();
    r.w = w, r.h = h;
    r.w1 = (w + 3) / 4, r.h1 = (h + 3) / 4;
    r.w2 = (r.w1 + 1) / 2, r.h2 = (r.h1 + 1) / 2;
    WGPUTextureDescriptor td = WGPU_TEXTURE_DESCRIPTOR_INIT;
    td.size = {w, h, 1};
    td.usage = WGPUTextureUsage_RenderAttachment | WGPUTextureUsage_TextureBinding;
    const std::uint64_t n1 = std::uint64_t{r.w1} * r.h1, n2 = std::uint64_t{r.w2} * r.h2;
    const auto storage = WGPUBufferUsage_Storage;
    for (int i = 0; i < 2; ++i) {
        td.format = g_surface_format;  // what the blit's pipeline draws to
        r.picture[i] = wgpuDeviceCreateTexture(g_device, &td);
        r.picture_view[i] = wgpuTextureCreateView(r.picture[i], nullptr);
        td.format = kResultFormat;
        r.result[i] = wgpuDeviceCreateTexture(g_device, &td);
        r.result_view[i] = wgpuTextureCreateView(r.result[i], nullptr);
        r.luma1[i] = make_buffer(n1 * 4, storage);
        r.luma2[i] = make_buffer(n2 * 4, storage);
    }
    r.motion2 = make_buffer(n2 * 16, storage);
    r.motion1 = make_buffer(n1 * 16, storage);
    r.motion = make_buffer(n1 * 16, storage);
    r.exact = make_buffer(n1 * 16, storage);
    const WGPUSampler smooth = interp::g_res.sampler;
    for (int i = 0; i < 2; ++i) {
        r.search_group[i] = group_of(interp::g_res.compute_layout, {r.picture_view[i], r.luma1[1 - i], r.luma1[i], r.luma2[1 - i], r.luma2[i], r.motion2, r.motion1, r.motion, r.params});
        r.refine_group[i] = group_of(r.refine_layout, {r.picture_view[i], r.picture_view[1 - i], smooth, r.motion, r.exact, r.params});
        r.resolve_group[i] = group_of(r.resolve_layout, {r.picture_view[i], r.result_view[1 - i], smooth, r.exact, r.params});
        r.copy_group[i] = group_of(r.copy_layout, {r.result_view[i], smooth});
    }
    std::fprintf(stderr, "[gpu] temporal anti-aliasing at %ux%u\n", w, h);
    return true;
}

// The picture just drawn into picture[now] becomes result[now]
void encode(WGPUCommandEncoder enc) {
    Resources &r = g_res;
    // (written before this submit's commands run, whichever thread submits: every picture has one encode, and only t changes)
    const Params p{{r.w, r.h, r.w1, r.h1, r.w2, r.h2, r.have_last ? 1.0f : 0.0f, 0}, r.last_x - r.at_x, r.last_y - r.at_y, {}};
    r.last_x = r.at_x, r.last_y = r.at_y;
    wgpuQueueWriteBuffer(g_queue, r.params, 0, &p, sizeof p);
    WGPUComputePassEncoder pass = wgpuCommandEncoderBeginComputePass(enc, nullptr);
    wgpuComputePassEncoderSetBindGroup(pass, 0, r.search_group[r.now], 0, nullptr);
    interp::dispatch(pass, interp::g_res.reduce1, r.w1, r.h1);
    interp::dispatch(pass, interp::g_res.reduce2, r.w2, r.h2);
    if (r.have_last) {
        interp::dispatch(pass, interp::g_res.search2, r.w2, r.h2);
        interp::dispatch(pass, interp::g_res.refine1, r.w1, r.h1);
        interp::dispatch(pass, interp::g_res.smooth1, r.w1, r.h1);
        wgpuComputePassEncoderSetBindGroup(pass, 0, r.refine_group[r.now], 0, nullptr);
        interp::dispatch(pass, r.refine, r.w1, r.h1);
    }
    wgpuComputePassEncoderEnd(pass);
    wgpuComputePassEncoderRelease(pass);
    WGPURenderPassColorAttachment color = WGPU_RENDER_PASS_COLOR_ATTACHMENT_INIT;
    color.view = r.result_view[r.now];
    color.loadOp = WGPULoadOp_Clear;
    color.storeOp = WGPUStoreOp_Store;
    WGPURenderPassDescriptor rd = WGPU_RENDER_PASS_DESCRIPTOR_INIT;
    rd.colorAttachmentCount = 1;
    rd.colorAttachments = &color;
    WGPURenderPassEncoder rp = wgpuCommandEncoderBeginRenderPass(enc, &rd);
    wgpuRenderPassEncoderSetPipeline(rp, r.resolve);
    wgpuRenderPassEncoderSetBindGroup(rp, 0, r.resolve_group[r.now], 0, nullptr);
    wgpuRenderPassEncoderDraw(rp, 3, 1, 0, 0);
    wgpuRenderPassEncoderEnd(rp);
    wgpuRenderPassEncoderRelease(rp);
    r.have_last = true;
}

WGPUTextureView begin() {
    g_res.now ^= 1;
    return g_res.picture_view[g_res.now];
}

void draw(WGPURenderPassEncoder rp) {
    wgpuRenderPassEncoderSetPipeline(rp, g_res.copy);
    wgpuRenderPassEncoderSetBindGroup(rp, 0, g_res.copy_group[g_res.now], 0, nullptr);
}

void forget() { g_res.have_last = false; }
void drawn_at(float x, float y) { g_res.at_x = x, g_res.at_y = y; }
bool active() { return g_res.have_last; }

}  // namespace taa
