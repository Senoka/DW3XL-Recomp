// Part of gpu.cpp: the upscaler (fsr.wgsl, after AMD's FSR 2). From the mark where a battle's view begins
// (dw3_effects.cpp) everything is drawn into the frame's corner with fewer samples and a part of one aside, another
// part each time (ViewMap, above). At the mark where the HUD begins the effects are put on that (fx.inl), and these
// passes make the whole picture of it and of what is left of those before. The HUD is then drawn over it as ever,
// with all its samples.

enum FsrPass { kFsrDilate, kFsrAround, kFsrJudge, kFsrAccumulate, kFsrSharpen, kFsrPasses };
constexpr const char *kFsrEntries[kFsrPasses] = {"dilate", "around", "judge", "accumulate", "sharpen"};
WGPUBindGroupLayout g_fsr2_layout = nullptr;
WGPUPipelineLayout g_fsr2_pipes = nullptr;
WGPUComputePipeline g_fsr2_pipelines[kFsrPasses] = {};
WGPUBuffer g_fsr2_bits[3] = {};            // the last picture's distances, the new locks, and one for a pass that needs none
std::uint64_t g_fsr2_bits_size[3] = {};
std::atomic<int> g_fsr2_state{0};         // 0 not tried, 1 ready, -1 not possible on this card
std::uint32_t g_fsr2_turn = 0;            // which of the two histories is written next
std::uint32_t g_fsr2_last[4] = {};        // the last picture's sizes: another one, and it starts anew

WGPUTextureView fsr_wide(int which, std::uint32_t w, std::uint32_t h) { return fx_texture(which, w, h, WGPUTextureFormat_RGBA32Float, WGPUTextureUsage_StorageBinding | WGPUTextureUsage_TextureBinding); }

bool fsr2_ready() {
    if (g_fsr2_state) return g_fsr2_state > 0;
    g_fsr2_state = -1;
    const std::uint32_t errors = g_errors;
    WGPUBindGroupLayoutEntry e[18] = {};
    for (std::uint32_t i = 0; i < 18; ++i) {
        e[i] = WGPU_BIND_GROUP_LAYOUT_ENTRY_INIT;
        e[i].binding = i == 17 ? 18 : i;
        e[i].visibility = WGPUShaderStage_Compute;
        if (i >= 2 && i <= 11) {
            e[i].texture.viewDimension = WGPUTextureViewDimension_2D;
            e[i].texture.sampleType = i == 3 ? WGPUTextureSampleType_Depth : i == 4 ? WGPUTextureSampleType_UnfilterableFloat : WGPUTextureSampleType_Float;
        }
        if (i >= 13 && i < 17) {
            e[i].storageTexture.access = WGPUStorageTextureAccess_WriteOnly;
            e[i].storageTexture.format = i == 15 ? WGPUTextureFormat_RGBA8Unorm : i == 16 ? WGPUTextureFormat_RGBA32Float : WGPUTextureFormat_RGBA16Float;
            e[i].storageTexture.viewDimension = WGPUTextureViewDimension_2D;
        }
    }
    e[0].buffer.type = WGPUBufferBindingType_Uniform;
    e[1].sampler.type = WGPUSamplerBindingType_Filtering;
    e[12].buffer.type = WGPUBufferBindingType_Storage;
    e[17].buffer.type = WGPUBufferBindingType_ReadOnlyStorage;
    WGPUBindGroupLayoutDescriptor ld = WGPU_BIND_GROUP_LAYOUT_DESCRIPTOR_INIT;
    ld.entryCount = 18;
    ld.entries = e;
    g_fsr2_layout = wgpuDeviceCreateBindGroupLayout(g_device, &ld);
    WGPUPipelineLayoutDescriptor pld = WGPU_PIPELINE_LAYOUT_DESCRIPTOR_INIT;
    pld.bindGroupLayoutCount = 1;
    pld.bindGroupLayouts = &g_fsr2_layout;
    g_fsr2_pipes = wgpuDeviceCreatePipelineLayout(g_device, &pld);
    WGPUShaderSourceWGSL source = WGPU_SHADER_SOURCE_WGSL_INIT;
    static const std::string code = nat_depth_source(kFsrShader);
    source.code = view(code.c_str());
    WGPUShaderModuleDescriptor md = WGPU_SHADER_MODULE_DESCRIPTOR_INIT;
    md.nextInChain = &source.chain;
    WGPUShaderModule module = new_module(md);
    if (!module) return false;
    for (int i = 0; i < kFsrPasses; ++i) compute_later(g_fsr2_pipelines[i], g_fsr2_pipes, module, kFsrEntries[i]);
    fsr_wide(kTexDummyOut32, 1, 1);
    fx_float(kTexFsrDummyB, 1, 1);
    shaders_after([errors, module] {
        wgpuShaderModuleRelease(module);
        bool good = g_errors == errors;
        for (const WGPUComputePipeline p : g_fsr2_pipelines) good = good && p;
        if (!good) std::fprintf(stderr, "[gpu] FSR 2: not possible on this graphics card\n");
        g_fsr2_state = good ? 1 : -1;
    });
    shaders_run();
    return g_fsr2_state > 0;
}

// Room for the distances and the locks, emptied. Outside of any pass.
void fsr_begin(WGPUCommandEncoder enc, const FxJob &f) {
    const std::uint64_t small = static_cast<std::uint64_t>(f.w) * f.h, large = static_cast<std::uint64_t>(f.large_w) * f.large_h, bytes[3] = {small * 4, (large / 32 + 1) * 4, 16};
    for (int i = 0; i < 3; ++i) {
        if (bytes[i] > g_fsr2_bits_size[i]) {
            if (g_fsr2_bits[i]) wgpuBufferRelease(g_fsr2_bits[i]);
            g_fsr2_bits_size[i] = bytes[i];
            g_fsr2_bits[i] = make_buffer(bytes[i], WGPUBufferUsage_Storage | WGPUBufferUsage_CopyDst);
        }
        if (i < 2) wgpuCommandEncoderClearBuffer(enc, g_fsr2_bits[i], 0, bytes[i]);
    }
}

struct FsrBind {
    WGPUTextureView color, near_, ready, mask, before, lock, lumas, shade, a, b, c, d;
};
void fsr_run(WGPUComputePassEncoder &pass, std::uint32_t slot, FsrPass p, const FsrBind &b, std::uint32_t w, std::uint32_t h, WGPUTextureView object, std::vector<WGPUBindGroup> &groups) {
    const WGPUTextureView none = g_fx_tex[kTexDummy].view;
    const auto or_other = [](WGPUTextureView v, WGPUTextureView other) { return v ? v : other; };
    WGPUBindGroupEntry e[18] = {};
    for (std::uint32_t i = 0; i < 18; ++i) e[i] = WGPU_BIND_GROUP_ENTRY_INIT, e[i].binding = i == 17 ? 18 : i;
    e[0].buffer = g_fx_params;
    e[0].offset = slot * kFxSlotBytes;
    e[0].size = kFxWords * 16;
    e[1].sampler = g_fx_smooth;
    e[2].textureView = or_other(b.color, none);
    e[3].textureView = g_hw_depth_view;
    const WGPUTextureView seen[] = {b.near_, b.ready, b.mask, b.before, b.lock, b.lumas, b.shade, object};
    for (int i = 0; i < 8; ++i) e[4 + i].textureView = or_other(seen[i], none);
    const int written = p == kFsrDilate ? 0 : p == kFsrJudge ? 1 : 2, read = p == kFsrJudge ? 0 : p == kFsrAccumulate ? 1 : 2;
    e[12].buffer = g_fsr2_bits[written];
    e[12].size = g_fsr2_bits_size[written];
    // (none of both: the two halves of one buffer may not be read and written in one pass)
    e[17].buffer = g_fsr2_bits[read == 2 && written == 2 ? 0 : read];
    e[17].size = g_fsr2_bits_size[read == 2 && written == 2 ? 0 : read];
    e[13].textureView = or_other(b.a, g_fx_tex[kTexDummyOut16].view);
    e[14].textureView = or_other(b.b, g_fx_tex[kTexFsrDummyB].view);
    e[15].textureView = or_other(b.c, g_fx_tex[kTexDummyOut8].view);
    e[16].textureView = or_other(b.d, g_fx_tex[kTexDummyOut32].view);
    WGPUBindGroupDescriptor d = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
    d.layout = g_fsr2_layout;
    d.entryCount = 18;
    d.entries = e;
    groups.push_back(wgpuDeviceCreateBindGroup(g_device, &d));
    step_pass(pass, kFsrEntries[p]);
    wgpuComputePassEncoderSetPipeline(pass, g_fsr2_pipelines[p]);
    wgpuComputePassEncoderSetBindGroup(pass, 0, groups.back(), 0, nullptr);
    wgpuComputePassEncoderDispatchWorkgroups(pass, (w + 7) / 8, (h + 7) / 8, 1);
}

// `color`: the small picture; returns the large one. In a compute pass that is under way.
WGPUTextureView encode_fsr(WGPUComputePassEncoder &pass, const FxJob &f, std::uint32_t slot, WGPUTextureView color, WGPUTextureView object, std::vector<WGPUBindGroup> &groups) {
    const std::uint32_t W = g_hw_width, H = g_hw_height;
    const std::uint32_t was = g_fsr2_turn, is = g_fsr2_turn ^= 1u;
    const WGPUTextureView nearest = fsr_wide(kTexFsrNear, f.w, f.h), ready = fx_float(kTexFsrReady, f.w, f.h), mask = fx_float(kTexFsrMask, f.w, f.h), shade = fx_float(kTexFsrShade, f.w / 16 + 1, f.h / 16 + 1);
    WGPUTextureView history[2], lock[2], lumas[2];
    for (int i = 0; i < 2; ++i) history[i] = fx_float(kTexFsrHistory + i, W, H), lock[i] = fx_float(kTexFsrLock + i, W, H), lumas[i] = fx_bytes(kTexFsrLumas + i, W, H);
    const WGPUTextureView result = fx_float(kTexFsrResult, W, H);
    const auto run = [&](FsrPass p, const FsrBind &b, std::uint32_t w, std::uint32_t h) { fsr_run(pass, slot, p, b, w, h, object, groups); };
    run(kFsrDilate, {.color = color, .d = nearest}, f.w, f.h);
    run(kFsrAround, {.color = color, .b = shade}, f.w / 16 + 1, f.h / 16 + 1);
    run(kFsrJudge, {.color = color, .near_ = nearest, .a = ready, .b = mask}, f.w, f.h);
    run(kFsrAccumulate, {.near_ = nearest, .ready = ready, .mask = mask, .before = history[was], .lock = lock[was], .lumas = lumas[was], .shade = shade, .a = history[is], .b = lock[is], .c = lumas[is]}, f.large_w, f.large_h);
    run(kFsrSharpen, {.color = history[is], .before = color, .a = result}, f.large_w, f.large_h);
    return result;
}

// How far aside, in samples: a place that no part of the square has more of than another.
float halton(std::uint32_t i, std::uint32_t base) {
    float at = 0, part = 1;
    for (; i; i /= base) part /= static_cast<float>(base), at += part * static_cast<float>(i % base);
    return at - 0.5f;
}

// The last step alone, for a large picture made by somebody else.
WGPUTextureView fsr_sharpened(WGPUComputePassEncoder &pass, const FxJob &f, std::uint32_t slot, WGPUTextureView whole, WGPUTextureView small, std::vector<WGPUBindGroup> &groups) {
    const WGPUTextureView result = fx_float(kTexFsrResult, g_hw_width, g_hw_height);
    fsr_run(pass, slot, kFsrSharpen, {.color = whole, .before = small, .a = result}, f.large_w, f.large_h, nullptr, groups);
    return result;
}
