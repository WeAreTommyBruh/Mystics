// Runs the frame interpolation's shaders (runtime/src/gs/gpu/frame_interp_wgsl.hpp) on saved pictures, without a window:
//   interp_test a.ppm b.ppm c.ppm [out.ppm]
// makes the picture halfway between a and c and compares it with b, the real picture in between (a, b, c three pictures in a row of a
// --frames-dir run). Prints the PSNR of the made picture, of a plain blend of a and c, and of a repeated (a), against b. With out.ppm it
// writes the made picture. Exit 1 when the shaders cannot be made or run.

#include "../runtime/src/gs/gpu/frame_interp_wgsl.hpp"

#include <webgpu/webgpu.h>
#include <webgpu/wgpu.h>

#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

namespace {

using namespace frame_interp_wgsl;

struct Image {
    std::uint32_t w = 0, h = 0;
    std::vector<std::uint8_t> rgba;
};

bool read_ppm(const char *path, Image &img) {
    std::ifstream in(path, std::ios::binary);
    std::string magic;
    int maxval = 0;
    in >> magic >> img.w >> img.h >> maxval;
    in.get();
    if (magic != "P6" || maxval != 255) return false;
    std::vector<std::uint8_t> rgb(static_cast<std::size_t>(img.w) * img.h * 3);
    in.read(reinterpret_cast<char *>(rgb.data()), static_cast<std::streamsize>(rgb.size()));
    img.rgba.resize(static_cast<std::size_t>(img.w) * img.h * 4);
    for (std::size_t i = 0; i < static_cast<std::size_t>(img.w) * img.h; ++i) {
        img.rgba[i * 4] = rgb[i * 3], img.rgba[i * 4 + 1] = rgb[i * 3 + 1], img.rgba[i * 4 + 2] = rgb[i * 3 + 2], img.rgba[i * 4 + 3] = 255;
    }
    return static_cast<bool>(in);
}

double psnr(const Image &a, const std::vector<std::uint8_t> &b) {
    double sum = 0;
    for (std::size_t i = 0; i < a.rgba.size(); ++i)
        if (i % 4 != 3) {
            const double d = static_cast<double>(a.rgba[i]) - b[i];
            sum += d * d;
        }
    const double mse = sum / (static_cast<double>(a.w) * a.h * 3);
    return mse <= 0 ? 99.0 : 10.0 * std::log10(255.0 * 255.0 / mse);
}

WGPUStringView sv(const char *s) { return WGPUStringView{s, WGPU_STRLEN}; }

bool g_error = false;

}  // namespace

int main(int argc, char **argv) {
    if (argc < 4) {
        std::fprintf(stderr, "usage: interp_test a.ppm b.ppm c.ppm [out.ppm]\n");
        return 2;
    }
    Image a, b, c;
    if (!read_ppm(argv[1], a) || !read_ppm(argv[2], b) || !read_ppm(argv[3], c) || a.w != c.w || a.h != c.h || a.w != b.w || a.h != b.h) {
        std::fprintf(stderr, "cannot read three pictures of one size\n");
        return 2;
    }
    WGPUInstance instance = wgpuCreateInstance(nullptr);
    WGPUAdapter adapter = nullptr;
    WGPURequestAdapterOptions options = WGPU_REQUEST_ADAPTER_OPTIONS_INIT;
    options.powerPreference = WGPUPowerPreference_HighPerformance;
    WGPURequestAdapterCallbackInfo acb = WGPU_REQUEST_ADAPTER_CALLBACK_INFO_INIT;
    acb.mode = WGPUCallbackMode_AllowSpontaneous;
    acb.callback = [](WGPURequestAdapterStatus status, WGPUAdapter ad, WGPUStringView, void *out, void *) {
        if (status == WGPURequestAdapterStatus_Success) *static_cast<WGPUAdapter *>(out) = ad;
    };
    acb.userdata1 = &adapter;
    wgpuInstanceRequestAdapter(instance, &options, acb);
    if (!adapter) {
        std::fprintf(stderr, "no adapter\n");
        return 1;
    }
    WGPUAdapterInfo info = WGPU_ADAPTER_INFO_INIT;
    wgpuAdapterGetInfo(adapter, &info);
    std::fprintf(stderr, "adapter: %.*s\n", static_cast<int>(info.device.length), info.device.data);
    WGPUDevice device = nullptr;
    WGPUDeviceDescriptor dd = WGPU_DEVICE_DESCRIPTOR_INIT;
    dd.uncapturedErrorCallbackInfo.callback = [](const WGPUDevice *, WGPUErrorType, WGPUStringView message, void *, void *) {
        std::fprintf(stderr, "wgpu error: %.*s\n", static_cast<int>(message.length), message.data);
        g_error = true;
    };
    WGPURequestDeviceCallbackInfo dcb = WGPU_REQUEST_DEVICE_CALLBACK_INFO_INIT;
    dcb.mode = WGPUCallbackMode_AllowSpontaneous;
    dcb.callback = [](WGPURequestDeviceStatus status, WGPUDevice d, WGPUStringView, void *out, void *) {
        if (status == WGPURequestDeviceStatus_Success) *static_cast<WGPUDevice *>(out) = d;
    };
    dcb.userdata1 = &device;
    wgpuAdapterRequestDevice(adapter, &dd, dcb);
    if (!device) {
        std::fprintf(stderr, "no device\n");
        return 1;
    }
    WGPUQueue queue = wgpuDeviceGetQueue(device);
    const std::uint32_t w = a.w, h = a.h, w1 = (w + 3) / 4, h1 = (h + 3) / 4, w2 = (w1 + 1) / 2, h2 = (h1 + 1) / 2;
    const auto buffer = [&](std::uint64_t size, WGPUBufferUsage usage) {
        WGPUBufferDescriptor bd = WGPU_BUFFER_DESCRIPTOR_INIT;
        bd.size = (size + 3) & ~3ull;
        bd.usage = usage;
        return wgpuDeviceCreateBuffer(device, &bd);
    };
    const auto module = [&](const char *text) {
        WGPUShaderSourceWGSL source = WGPU_SHADER_SOURCE_WGSL_INIT;
        source.code = sv(text);
        WGPUShaderModuleDescriptor md = WGPU_SHADER_MODULE_DESCRIPTOR_INIT;
        md.nextInChain = &source.chain;
        return wgpuDeviceCreateShaderModule(device, &md);
    };
    WGPUTextureDescriptor td = WGPU_TEXTURE_DESCRIPTOR_INIT;
    td.size = {w, h, 1};
    td.format = WGPUTextureFormat_RGBA8Unorm;
    td.usage = WGPUTextureUsage_TextureBinding | WGPUTextureUsage_CopyDst | WGPUTextureUsage_RenderAttachment | WGPUTextureUsage_CopySrc;
    WGPUTexture tex[3] = {wgpuDeviceCreateTexture(device, &td), wgpuDeviceCreateTexture(device, &td), wgpuDeviceCreateTexture(device, &td)};
    WGPUTextureView view[3];
    for (int i = 0; i < 3; ++i) view[i] = wgpuTextureCreateView(tex[i], nullptr);
    const Image *src[2] = {&a, &c};
    for (int i = 0; i < 2; ++i) {
        WGPUTexelCopyTextureInfo dst = WGPU_TEXEL_COPY_TEXTURE_INFO_INIT;
        dst.texture = tex[i];
        WGPUTexelCopyBufferLayout layout = WGPU_TEXEL_COPY_BUFFER_LAYOUT_INIT;
        layout.bytesPerRow = w * 4;
        layout.rowsPerImage = h;
        const WGPUExtent3D size{w, h, 1};
        wgpuQueueWriteTexture(queue, &dst, src[i]->rgba.data(), src[i]->rgba.size(), &layout, &size);
    }
    const auto storage = WGPUBufferUsage_Storage;
    WGPUBuffer luma1[2] = {buffer(std::uint64_t{w1} * h1 * 4, storage), buffer(std::uint64_t{w1} * h1 * 4, storage)};
    WGPUBuffer luma2[2] = {buffer(std::uint64_t{w2} * h2 * 4, storage), buffer(std::uint64_t{w2} * h2 * 4, storage)};
    WGPUBuffer motion2 = buffer(std::uint64_t{w2} * h2 * 16, storage), motion1 = buffer(std::uint64_t{w1} * h1 * 16, storage),
               motion = buffer(std::uint64_t{w1} * h1 * 16, storage | WGPUBufferUsage_CopySrc);
    WGPUBuffer params = buffer(32, WGPUBufferUsage_Uniform | WGPUBufferUsage_CopyDst);

    WGPUShaderModule cm = module(kShader), sm = module(kShowShader);
    const auto compute = [&](const char *entry) {
        WGPUComputePipelineDescriptor cd = WGPU_COMPUTE_PIPELINE_DESCRIPTOR_INIT;
        cd.compute.module = cm;
        cd.compute.entryPoint = sv(entry);
        return wgpuDeviceCreateComputePipeline(device, &cd);  // its own layout from the shader: every binding is used by smooth1 at least
    };
    // one explicit layout, as frame_interp.inc has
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
    WGPUBindGroupLayout clayout = wgpuDeviceCreateBindGroupLayout(device, &ld);
    WGPUPipelineLayoutDescriptor pld = WGPU_PIPELINE_LAYOUT_DESCRIPTOR_INIT;
    pld.bindGroupLayoutCount = 1;
    pld.bindGroupLayouts = &clayout;
    WGPUPipelineLayout cpl = wgpuDeviceCreatePipelineLayout(device, &pld);
    const auto compute_in = [&](const char *entry) {
        WGPUComputePipelineDescriptor cd = WGPU_COMPUTE_PIPELINE_DESCRIPTOR_INIT;
        cd.layout = cpl;
        cd.compute.module = cm;
        cd.compute.entryPoint = sv(entry);
        return wgpuDeviceCreateComputePipeline(device, &cd);
    };
    (void)compute;
    WGPUComputePipeline reduce1 = compute_in("reduce1"), reduce2 = compute_in("reduce2"), search2 = compute_in("search2"), refine1 = compute_in("refine1"),
                        smooth1 = compute_in("smooth1");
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
    WGPUBindGroupLayout slayout = wgpuDeviceCreateBindGroupLayout(device, &ld);
    pld.bindGroupLayouts = &slayout;
    WGPUPipelineLayout spl = wgpuDeviceCreatePipelineLayout(device, &pld);
    WGPUColorTargetState color = WGPU_COLOR_TARGET_STATE_INIT;
    color.format = WGPUTextureFormat_RGBA8Unorm;
    WGPUFragmentState fragment = WGPU_FRAGMENT_STATE_INIT;
    fragment.module = sm;
    fragment.entryPoint = sv("fs");
    fragment.targetCount = 1;
    fragment.targets = &color;
    WGPURenderPipelineDescriptor rd = WGPU_RENDER_PIPELINE_DESCRIPTOR_INIT;
    rd.layout = spl;
    rd.vertex.module = sm;
    rd.vertex.entryPoint = sv("vs");
    rd.fragment = &fragment;
    WGPURenderPipeline show = wgpuDeviceCreateRenderPipeline(device, &rd);
    WGPUSamplerDescriptor sd = WGPU_SAMPLER_DESCRIPTOR_INIT;
    sd.magFilter = sd.minFilter = WGPUFilterMode_Linear;
    WGPUSampler sampler = wgpuDeviceCreateSampler(device, &sd);
    if (g_error || !reduce1 || !search2 || !refine1 || !smooth1 || !show) {
        std::fprintf(stderr, "the shaders could not be made\n");
        return 1;
    }

    // frame k's group: frame texture k, last picture's brightness from the other buffer (as frame_interp.inc's compute_group[k])
    const auto compute_group = [&](int k) {
        WGPUBindGroupEntry be[9];
        for (int i = 0; i < 9; ++i) {
            be[i] = WGPU_BIND_GROUP_ENTRY_INIT;
            be[i].binding = static_cast<std::uint32_t>(i);
            be[i].size = WGPU_WHOLE_SIZE;
        }
        be[0].textureView = view[k];
        be[1].buffer = luma1[1 - k];
        be[2].buffer = luma1[k];
        be[3].buffer = luma2[1 - k];
        be[4].buffer = luma2[k];
        be[5].buffer = motion2;
        be[6].buffer = motion1;
        be[7].buffer = motion;
        be[8].buffer = params;
        be[8].size = 32;
        WGPUBindGroupDescriptor bd = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
        bd.layout = clayout;
        bd.entryCount = 9;
        bd.entries = be;
        return wgpuDeviceCreateBindGroup(device, &bd);
    };
    WGPUBindGroup group0 = compute_group(0), group1 = compute_group(1);
    WGPUBindGroupEntry sbe[5];
    for (int i = 0; i < 5; ++i) {
        sbe[i] = WGPU_BIND_GROUP_ENTRY_INIT;
        sbe[i].binding = static_cast<std::uint32_t>(i);
        sbe[i].size = WGPU_WHOLE_SIZE;
    }
    sbe[0].textureView = view[0];
    sbe[1].textureView = view[1];
    sbe[2].sampler = sampler;
    sbe[3].buffer = motion;
    sbe[4].buffer = params;
    sbe[4].size = 32;
    WGPUBindGroupDescriptor sbd = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
    sbd.layout = slayout;
    sbd.entryCount = 5;
    sbd.entries = sbe;
    WGPUBindGroup sgroup = wgpuDeviceCreateBindGroup(device, &sbd);

    struct {
        std::uint32_t w, h, w1, h1, w2, h2;
        float t;
        std::uint32_t pad;
    } p{w, h, w1, h1, w2, h2, 0.5f, 0};
    wgpuQueueWriteBuffer(queue, params, 0, &p, sizeof p);
    const auto dispatch = [](WGPUComputePassEncoder pass, WGPUComputePipeline pl, std::uint32_t x, std::uint32_t y) {
        wgpuComputePassEncoderSetPipeline(pass, pl);
        wgpuComputePassEncoderDispatchWorkgroups(pass, (x + 7) / 8, (y + 7) / 8, 1);
    };
    WGPUCommandEncoder enc = wgpuDeviceCreateCommandEncoder(device, nullptr);
    // picture a (frame 0) as the last one, then picture c (frame 1) as this one, with the search
    WGPUComputePassEncoder pass = wgpuCommandEncoderBeginComputePass(enc, nullptr);
    wgpuComputePassEncoderSetBindGroup(pass, 0, group0, 0, nullptr);
    dispatch(pass, reduce1, w1, h1);
    dispatch(pass, reduce2, w2, h2);
    wgpuComputePassEncoderSetBindGroup(pass, 0, group1, 0, nullptr);
    dispatch(pass, reduce1, w1, h1);
    dispatch(pass, reduce2, w2, h2);
    dispatch(pass, search2, w2, h2);
    dispatch(pass, refine1, w1, h1);
    dispatch(pass, smooth1, w1, h1);
    wgpuComputePassEncoderEnd(pass);
    WGPURenderPassColorAttachment ca = WGPU_RENDER_PASS_COLOR_ATTACHMENT_INIT;
    ca.view = view[2];
    ca.loadOp = WGPULoadOp_Clear;
    ca.storeOp = WGPUStoreOp_Store;
    WGPURenderPassDescriptor rpd = WGPU_RENDER_PASS_DESCRIPTOR_INIT;
    rpd.colorAttachmentCount = 1;
    rpd.colorAttachments = &ca;
    WGPURenderPassEncoder rp = wgpuCommandEncoderBeginRenderPass(enc, &rpd);
    wgpuRenderPassEncoderSetPipeline(rp, show);
    wgpuRenderPassEncoderSetBindGroup(rp, 0, sgroup, 0, nullptr);
    wgpuRenderPassEncoderDraw(rp, 3, 1, 0, 0);
    wgpuRenderPassEncoderEnd(rp);
    const std::uint32_t row = (w * 4 + 255) / 256 * 256;
    WGPUBuffer read = buffer(std::uint64_t{row} * h, WGPUBufferUsage_MapRead | WGPUBufferUsage_CopyDst);
    WGPUBuffer read_motion = buffer(std::uint64_t{w1} * h1 * 16, WGPUBufferUsage_MapRead | WGPUBufferUsage_CopyDst);
    WGPUTexelCopyTextureInfo from = WGPU_TEXEL_COPY_TEXTURE_INFO_INIT;
    from.texture = tex[2];
    WGPUTexelCopyBufferInfo to = WGPU_TEXEL_COPY_BUFFER_INFO_INIT;
    to.buffer = read;
    to.layout.bytesPerRow = row;
    to.layout.rowsPerImage = h;
    const WGPUExtent3D size{w, h, 1};
    wgpuCommandEncoderCopyTextureToBuffer(enc, &from, &to, &size);
    wgpuCommandEncoderCopyBufferToBuffer(enc, motion, 0, read_motion, 0, std::uint64_t{w1} * h1 * 16);
    WGPUCommandBuffer cmd = wgpuCommandEncoderFinish(enc, nullptr);
    wgpuQueueSubmit(queue, 1, &cmd);
    bool mapped = false, mapped_motion = false;
    WGPUBufferMapCallbackInfo cb = WGPU_BUFFER_MAP_CALLBACK_INFO_INIT;
    cb.mode = WGPUCallbackMode_AllowSpontaneous;
    cb.callback = [](WGPUMapAsyncStatus, WGPUStringView, void *flag, void *) { *static_cast<bool *>(flag) = true; };
    cb.userdata1 = &mapped;
    wgpuBufferMapAsync(read, WGPUMapMode_Read, 0, std::uint64_t{row} * h, cb);
    cb.userdata1 = &mapped_motion;
    wgpuBufferMapAsync(read_motion, WGPUMapMode_Read, 0, std::uint64_t{w1} * h1 * 16, cb);
    while (!mapped || !mapped_motion) wgpuDevicePoll(device, true, nullptr);
    if (g_error) return 1;
    {  // the GPU's time for one game picture's work: 50 runs of the motion search and an in-between picture, waited for at the end
        const auto from = std::chrono::steady_clock::now();
        for (int run = 0; run < 50; ++run) {
            WGPUCommandEncoder e = wgpuDeviceCreateCommandEncoder(device, nullptr);
            WGPUComputePassEncoder cp = wgpuCommandEncoderBeginComputePass(e, nullptr);
            wgpuComputePassEncoderSetBindGroup(cp, 0, group1, 0, nullptr);
            dispatch(cp, reduce1, w1, h1);
            dispatch(cp, reduce2, w2, h2);
            dispatch(cp, search2, w2, h2);
            dispatch(cp, refine1, w1, h1);
            dispatch(cp, smooth1, w1, h1);
            wgpuComputePassEncoderEnd(cp);
            wgpuComputePassEncoderRelease(cp);
            WGPURenderPassEncoder r2 = wgpuCommandEncoderBeginRenderPass(e, &rpd);
            wgpuRenderPassEncoderSetPipeline(r2, show);
            wgpuRenderPassEncoderSetBindGroup(r2, 0, sgroup, 0, nullptr);
            wgpuRenderPassEncoderDraw(r2, 3, 1, 0, 0);
            wgpuRenderPassEncoderEnd(r2);
            wgpuRenderPassEncoderRelease(r2);
            WGPUCommandBuffer c2 = wgpuCommandEncoderFinish(e, nullptr);
            wgpuQueueSubmit(queue, 1, &c2);
            wgpuCommandBufferRelease(c2);
            wgpuCommandEncoderRelease(e);
        }
        wgpuDevicePoll(device, true, nullptr);
        std::printf("%ux%u: %.2f ms of GPU work per game picture\n", w, h,
                    std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - from).count() / 50.0);
    }
    const auto *bytes = static_cast<const std::uint8_t *>(wgpuBufferGetConstMappedRange(read, 0, std::uint64_t{row} * h));
    std::vector<std::uint8_t> made(static_cast<std::size_t>(w) * h * 4), blend(made.size());
    for (std::uint32_t y = 0; y < h; ++y) std::memcpy(&made[static_cast<std::size_t>(y) * w * 4], bytes + static_cast<std::size_t>(y) * row, w * 4);
    for (std::size_t i = 0; i < blend.size(); ++i) blend[i] = static_cast<std::uint8_t>((a.rgba[i] + c.rgba[i] + 1) / 2);
    const auto *m = static_cast<const float *>(wgpuBufferGetConstMappedRange(read_motion, 0, std::uint64_t{w1} * h1 * 16));
    double moving = 0, length = 0;
    for (std::size_t i = 0; i < static_cast<std::size_t>(w1) * h1; ++i) {
        const double l = std::hypot(m[i * 4], m[i * 4 + 1]) * 4.0;
        length += l;
        moving += l > 0.5;
    }
    std::printf("psnr made %.2f dB, blend %.2f dB, repeat %.2f dB; motion found at %.0f%% of places, mean %.2f px\n", psnr(b, made), psnr(b, blend),
                psnr(b, a.rgba), 100.0 * moving / (static_cast<double>(w1) * h1), length / (static_cast<double>(w1) * h1));
    if (argc > 4) {
        std::ofstream out(argv[4], std::ios::binary);
        out << "P6\n" << w << " " << h << "\n255\n";
        for (std::size_t i = 0; i < static_cast<std::size_t>(w) * h; ++i) out.write(reinterpret_cast<const char *>(&made[i * 4]), 3);
    }
    return 0;
}
