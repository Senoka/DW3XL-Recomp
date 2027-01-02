// Part of gpu.cpp: the effects of the second GRAPHICS page (fx.wgsl), put on the picture where
// dw3_effects.cpp's marker is in the drawing: after the map, the people and the sparks, before the HUD.
// The thread that draws turns the marker into a command of the frame's work (effects(), below); the
// GPU thread carries it out (encode_fx): frame and z buffer out of the emulated memory into textures,
// as for a hardware batch, the effects from texture to texture, and the frame back.
//
// Nothing here runs, and no graphics memory is taken, while every effect is off.

std::vector<FxJob> g_fx_jobs;            // of the submit being built
std::uint32_t g_fx_hw_seen = 0;          // hardware batches of it that belong to a view already closed

// ---- What the GPU thread keeps

enum FxPass { kFxPrep, kFxShadePass, kFxBlurX, kFxBlurY, kFxLight, kFxWeatherPass, kFxMotionPass, kFxBlurDown, kFxBlurDisc, kFxBlurMix, kFxGlowFirst, kFxGlowDown, kFxGlowUp, kFxGrade, kFxFinish, kFxPasses };
constexpr const char *kFxEntries[kFxPasses] = {"prep", "shade", "blur_x", "blur_y", "light", "weather", "motion", "blur_down", "blur_disc", "blur_mix", "glow_first", "glow_down", "glow_up", "grade", "finish"};
constexpr std::uint32_t kGlowLevels = 6;
enum FxTexture { kTexDummy, kTexDummyDepth, kTexDummyOut16, kTexDummyOut8, kTexA, kTexB, kTexC, kTexD, kTexNormals, kTexShade, kTexShade2, kTexSoft, kTexSoft2, kTexPeople, kTexShadow, kTexGlow, kTexGlowUp = kTexGlow + kGlowLevels, kTexFsrNear = kTexGlowUp + kGlowLevels, kTexFsrReady, kTexFsrMask, kTexFsrShade, kTexFsrObject, kTexFsrResult, kTexFsrHistory, kTexFsrLock = kTexFsrHistory + 2, kTexFsrLumas = kTexFsrLock + 2, kTexDlssColor = kTexFsrLumas + 2, kTexDlssMotion, kTexDlssDepth, kTexDlssOut, kTexDummyOut32, kTexFsrDummyB, kFxTextures };
struct FxTex {
    WGPUTexture texture = nullptr;
    WGPUTextureView view = nullptr;
    std::uint32_t w = 0, h = 0;
};
FxTex g_fx_tex[kFxTextures];
WGPUShaderModule g_fx_module = nullptr;
WGPUBindGroupLayout g_fx_layout = nullptr, g_fx_mesh_layout = nullptr;
WGPUPipelineLayout g_fx_compute_layout = nullptr, g_fx_draw_layout = nullptr;
WGPUComputePipeline g_fx_pipelines[kFxPasses] = {};
WGPURenderPipeline g_fx_shadow = nullptr, g_fx_weapon = nullptr, g_fx_facing = nullptr, g_fx_moved = nullptr, g_fx_both[3] = {};  // (both: people; weapons; packets that only move)
WGPUBuffer g_skinned_before = nullptr;  // the last view's skinned vertices, for the upscaler
std::uint64_t g_skinned_before_size = 0;
WGPUBuffer g_fx_params = nullptr;
WGPUSampler g_fx_smooth = nullptr, g_fx_compare = nullptr;
std::uint32_t g_fx_idle = 0;             // presents since an effect was last used
std::atomic<int> g_fx_state{0};                      // 0 not tried, 1 ready, -1 not possible on this card

// A texture of a size; made anew when that changes. The one before is let go first (graphics memory).
WGPUTextureView fx_texture(int which, std::uint32_t w, std::uint32_t h, WGPUTextureFormat format, WGPUTextureUsage usage) {
    FxTex &t = g_fx_tex[which];
    if (t.view && t.w == w && t.h == h) return t.view;
    if (t.view) wgpuTextureViewRelease(t.view);
    if (t.texture) wgpuTextureRelease(t.texture);
    WGPUTextureDescriptor td = WGPU_TEXTURE_DESCRIPTOR_INIT;
    td.size = {w, h, 1};
    td.format = format;
    td.usage = usage;
    t.texture = wgpuDeviceCreateTexture(g_device, &td);
    t.view = wgpuTextureCreateView(t.texture, nullptr);
    t.w = w;
    t.h = h;
    return t.view;
}
WGPUTextureView fx_float(int which, std::uint32_t w, std::uint32_t h) { return fx_texture(which, w, h, WGPUTextureFormat_RGBA16Float, WGPUTextureUsage_StorageBinding | WGPUTextureUsage_TextureBinding); }
WGPUTextureView fx_bytes(int which, std::uint32_t w, std::uint32_t h) { return fx_texture(which, w, h, WGPUTextureFormat_RGBA8Unorm, WGPUTextureUsage_StorageBinding | WGPUTextureUsage_TextureBinding | WGPUTextureUsage_CopySrc); }

// The effects have been off for a while: their textures are given back.
void fx_rest() {
    if (g_fx_state != 1 || ++g_fx_idle != 300) return;
    for (int i = kTexA; i < kTexDummyOut32; ++i) {
        FxTex &t = g_fx_tex[i];
        if (t.view) wgpuTextureViewRelease(t.view);
        if (t.texture) wgpuTextureRelease(t.texture);
        t = {};
    }
}

// The effects' shaders for the native way (native.inl), whose depth is not cut off to whole steps.
std::string nat_depth_source(const char *shader) {
    std::string s = shader;
    if (!g_native) return s;
    static const bool steps = std::getenv("PS2_FX_STEPS") != nullptr;  // (test aid: whole steps all the same, to compare with the old way)
    const auto all = [&](const std::string &from, const std::string &to) {
        for (std::size_t at = 0; (at = s.find(from, at)) != std::string::npos; at += to.size()) s.replace(at, from.size(), to);
    };
    all("    return f(10u).y / (z + 0.5 - f(10u).x);\n", steps ? "    return f(10u).y / (floor(z) + 0.5 - f(10u).x);\n" : "    return f(10u).y / (max(z, 0.5) - f(10u).x);\n");
    all("textureLoad(depth_t, p, 0) * f(10u).w + 0.5 - f(10u).x", steps ? "floor(textureLoad(depth_t, p, 0) * f(10u).w) + 0.5 - f(10u).x" : "max(textureLoad(depth_t, p, 0) * f(10u).w, 0.5) - f(10u).x");
    all("f32(data[v + 2u])", "floor(f32(data[v + 2u]) / 16.0)");
    all("let seen = textureLoad(depth_t, vec2<i32>(in.at.xy), 0) * f(10u).w;", "let seen = floor(textureLoad(depth_t, vec2<i32>(in.at.xy), 0) * f(10u).w);");
    return s;
}

bool fx_ready() {
    if (g_fx_state) return g_fx_state > 0;
    g_fx_state = -1;
    const std::uint32_t errors = g_errors;
    WGPUBindGroupLayoutEntry e[11] = {};
    for (std::uint32_t i = 0; i < 11; ++i) {
        e[i] = WGPU_BIND_GROUP_LAYOUT_ENTRY_INIT;
        e[i].binding = i;
        e[i].visibility = WGPUShaderStage_Compute;
        if (i >= 2 && i <= 6) e[i].texture.viewDimension = WGPUTextureViewDimension_2D;
    }
    e[0].visibility = WGPUShaderStage_Compute | WGPUShaderStage_Vertex | WGPUShaderStage_Fragment;
    e[0].buffer.type = WGPUBufferBindingType_Uniform;
    e[1].sampler.type = WGPUSamplerBindingType_Filtering;
    e[2].texture.sampleType = e[3].texture.sampleType = e[4].texture.sampleType = e[10].texture.sampleType = WGPUTextureSampleType_Float;
    e[5].texture.sampleType = e[6].texture.sampleType = WGPUTextureSampleType_Depth;
    e[5].visibility = WGPUShaderStage_Compute | WGPUShaderStage_Fragment;
    e[7].sampler.type = WGPUSamplerBindingType_Comparison;
    e[8].storageTexture.access = e[9].storageTexture.access = WGPUStorageTextureAccess_WriteOnly;
    e[8].storageTexture.format = WGPUTextureFormat_RGBA16Float;
    e[9].storageTexture.format = WGPUTextureFormat_RGBA8Unorm;
    e[8].storageTexture.viewDimension = e[9].storageTexture.viewDimension = WGPUTextureViewDimension_2D;
    e[10].texture.viewDimension = WGPUTextureViewDimension_2D;
    WGPUBindGroupLayoutDescriptor ld = WGPU_BIND_GROUP_LAYOUT_DESCRIPTOR_INIT;
    ld.entryCount = 11;
    ld.entries = e;
    g_fx_layout = wgpuDeviceCreateBindGroupLayout(g_device, &ld);
    WGPUBindGroupLayoutEntry m[5] = {};
    for (std::uint32_t i = 0; i < 5; ++i) {
        m[i] = WGPU_BIND_GROUP_LAYOUT_ENTRY_INIT;
        m[i].binding = i;
        m[i].visibility = WGPUShaderStage_Vertex;
        m[i].buffer.type = i ? WGPUBufferBindingType_ReadOnlyStorage : WGPUBufferBindingType_Uniform;
        m[i].buffer.hasDynamicOffset = i == 0;
        m[i].buffer.minBindingSize = i ? 0 : kParamStride;
    }
    ld.entryCount = 5;
    ld.entries = m;
    g_fx_mesh_layout = wgpuDeviceCreateBindGroupLayout(g_device, &ld);
    const WGPUBindGroupLayout both[2] = {g_fx_layout, g_fx_mesh_layout};
    WGPUPipelineLayoutDescriptor pld = WGPU_PIPELINE_LAYOUT_DESCRIPTOR_INIT;
    pld.bindGroupLayoutCount = 1;
    pld.bindGroupLayouts = both;
    g_fx_compute_layout = wgpuDeviceCreatePipelineLayout(g_device, &pld);
    pld.bindGroupLayoutCount = 2;
    g_fx_draw_layout = wgpuDeviceCreatePipelineLayout(g_device, &pld);

    WGPUShaderSourceWGSL source = WGPU_SHADER_SOURCE_WGSL_INIT;
    static const std::string code = nat_depth_source(kFxShader);
    source.code = view(code.c_str());
    WGPUShaderModuleDescriptor md = WGPU_SHADER_MODULE_DESCRIPTOR_INIT;
    md.nextInChain = &source.chain;
    g_fx_module = new_module(md);
    if (!g_fx_module) return false;
    for (int i = 0; i < kFxPasses; ++i) compute_later(g_fx_pipelines[i], g_fx_compute_layout, g_fx_module, kFxEntries[i]);
    shader_later(g_fx_shadow, [] {
        WGPUDepthStencilState depth = WGPU_DEPTH_STENCIL_STATE_INIT;
        depth.format = WGPUTextureFormat_Depth32Float;
        depth.depthWriteEnabled = WGPUOptionalBool_True;
        depth.depthCompare = WGPUCompareFunction_Less;
        WGPURenderPipelineDescriptor rd = WGPU_RENDER_PIPELINE_DESCRIPTOR_INIT;
        rd.layout = g_fx_draw_layout;
        rd.vertex.module = g_fx_module;
        rd.vertex.entryPoint = view("vs_shadow");
        rd.depthStencil = &depth;
        return new_render(rd);
    });
    const auto over_the_field = [](const char *vertex, const char *pixel, WGPUTextureFormat format) {
        WGPURenderPipelineDescriptor rd = WGPU_RENDER_PIPELINE_DESCRIPTOR_INIT;
        rd.layout = g_fx_draw_layout;
        rd.vertex.module = g_fx_module;
        WGPUColorTargetState color = WGPU_COLOR_TARGET_STATE_INIT;
        color.format = format;
        WGPUFragmentState fragment = WGPU_FRAGMENT_STATE_INIT;
        fragment.module = g_fx_module;
        fragment.entryPoint = view(pixel);
        fragment.targetCount = 1;
        fragment.targets = &color;
        rd.vertex.entryPoint = view(vertex);
        rd.fragment = &fragment;
        return new_render(rd);
    };
    shader_later(g_fx_facing, [=] { return over_the_field("vs_facing", "fs_facing", WGPUTextureFormat_RGB10A2Unorm); });
    shader_later(g_fx_weapon, [=] { return over_the_field("vs_weapon", "fs_weapon", WGPUTextureFormat_RGB10A2Unorm); });
    shader_later(g_fx_moved, [=] { return over_the_field("vs_moved", "fs_moved", WGPUTextureFormat_RGBA16Float); });
    for (int i = 0; i < 3; ++i) shader_later(g_fx_both[i], [i] {
        WGPURenderPipelineDescriptor rd = WGPU_RENDER_PIPELINE_DESCRIPTOR_INIT;
        rd.layout = g_fx_draw_layout;
        rd.vertex.module = g_fx_module;
        rd.vertex.entryPoint = view("vs_both");
        WGPUColorTargetState color[2] = {WGPU_COLOR_TARGET_STATE_INIT, WGPU_COLOR_TARGET_STATE_INIT};
        color[0].format = WGPUTextureFormat_RGB10A2Unorm;
        color[1].format = WGPUTextureFormat_RGBA16Float;
        if (i == 2) color[0].writeMask = WGPUColorWriteMask_None;
        WGPUFragmentState fragment = WGPU_FRAGMENT_STATE_INIT;
        fragment.module = g_fx_module;
        fragment.entryPoint = view(i ? "fs_weapon_both" : "fs_both");
        fragment.targetCount = 2;
        fragment.targets = color;
        rd.fragment = &fragment;
        return new_render(rd);
    });
    g_skinned_before = make_buffer(g_skinned_before_size = 64, WGPUBufferUsage_Storage | WGPUBufferUsage_CopyDst);

    WGPUSamplerDescriptor sd = WGPU_SAMPLER_DESCRIPTOR_INIT;
    sd.addressModeU = sd.addressModeV = sd.addressModeW = WGPUAddressMode_ClampToEdge;
    sd.magFilter = sd.minFilter = WGPUFilterMode_Linear;
    g_fx_smooth = wgpuDeviceCreateSampler(g_device, &sd);
    sd.compare = WGPUCompareFunction_LessEqual;
    g_fx_compare = wgpuDeviceCreateSampler(g_device, &sd);
    g_fx_params = make_buffer(kFxSlots * 2 * kFxSlotBytes, WGPUBufferUsage_Uniform | WGPUBufferUsage_CopyDst);
    fx_texture(kTexDummy, 1, 1, WGPUTextureFormat_RGBA8Unorm, WGPUTextureUsage_TextureBinding);
    fx_texture(kTexDummyDepth, 1, 1, WGPUTextureFormat_Depth32Float, WGPUTextureUsage_TextureBinding | WGPUTextureUsage_RenderAttachment);
    fx_float(kTexDummyOut16, 1, 1);
    fx_bytes(kTexDummyOut8, 1, 1);
    shaders_after([errors] {
        bool good = g_fx_shadow && g_fx_facing && g_fx_weapon && g_fx_moved && g_fx_both[0] && g_fx_both[1] && g_fx_both[2] && g_fx_params && g_errors == errors;
        for (const WGPUComputePipeline p : g_fx_pipelines) good = good && p;
        if (!good) std::fprintf(stderr, "[gpu] effects: not possible on this graphics card\n");
        g_fx_state = good ? 1 : -1;
    });
    shaders_run();
    return g_fx_state > 0;
}

// ---- Carrying it out

struct FxBind {
    WGPUTextureView t0 = nullptr, t1 = nullptr, t2 = nullptr, shadow = nullptr, people = nullptr, out16 = nullptr, out8 = nullptr;
};

WGPUBindGroup fx_group(std::uint32_t slot, const FxBind &b, bool depth = true) {
    const auto or_dummy = [](WGPUTextureView v, int which) { return v ? v : g_fx_tex[which].view; };
    WGPUBindGroupEntry e[11] = {};
    for (std::uint32_t i = 0; i < 11; ++i) {
        e[i] = WGPU_BIND_GROUP_ENTRY_INIT;
        e[i].binding = i;
    }
    e[0].buffer = g_fx_params;
    e[0].offset = slot * kFxSlotBytes;
    e[0].size = kFxWords * 16;
    e[1].sampler = g_fx_smooth;
    e[2].textureView = or_dummy(b.t0, kTexDummy);
    e[3].textureView = or_dummy(b.t1, kTexDummy);
    e[4].textureView = or_dummy(b.t2, kTexDummy);
    e[5].textureView = depth ? g_hw_depth_view : g_fx_tex[kTexDummyDepth].view;
    e[6].textureView = or_dummy(b.shadow, kTexDummyDepth);
    e[7].sampler = g_fx_compare;
    e[8].textureView = or_dummy(b.out16, kTexDummyOut16);
    e[9].textureView = or_dummy(b.out8, kTexDummyOut8);
    e[10].textureView = or_dummy(b.people, kTexDummy);
    WGPUBindGroupDescriptor d = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
    d.layout = g_fx_layout;
    d.entryCount = 11;
    d.entries = e;
    return wgpuDeviceCreateBindGroup(g_device, &d);
}

// The view's soldiers into a pass that is under way: `cascades` copies of each, or (0) one.
void fx_people(WGPURenderPassEncoder pass, const std::vector<HwJob> &jobs, const FxJob &f, WGPUBindGroup mesh, bool shadow, bool all = false, bool packets = false) {
    const std::uint32_t copies = shadow ? static_cast<std::uint32_t>(f.v[22][0]) : 1;
    wgpuRenderPassEncoderSetIndexBuffer(pass, g_corners, WGPUIndexFormat_Uint32, 0, WGPU_WHOLE_SIZE);
    for (std::uint32_t c = 0; c < copies; ++c) {
        if (shadow) wgpuRenderPassEncoderSetViewport(pass, static_cast<float>(c * f.shadow_size), 0.0f, static_cast<float>(f.shadow_size), static_cast<float>(f.shadow_size), 0.0f, 1.0f);
        for (std::uint32_t i = f.hw_from; i < f.hw_to && i < jobs.size(); ++i) {
            const HwJob &h = jobs[i];
            if (h.width != f.width) continue;  // (drawn to somewhere else)
            const std::uint32_t offset = h.param * kParamStride;
            wgpuRenderPassEncoderSetBindGroup(pass, 1, mesh, 1, &offset);
            static std::vector<HwSpan> spans;
            if (g_native) {  // (the ground and the rest are in the same batch)
                static std::vector<HwDraw> people;
                people.clear();
                for (const HwDraw &d : h.draws)
                    if (d.people) people.push_back(d);
                hw_spans(people, false, spans);
            } else {
                hw_spans(h.draws, false, spans);
            }
            for (const HwSpan &s : spans) {
                if (!(packets ? !s.skinned : s.skinned || shadow || all)) continue;
                if (s.skinned) wgpuRenderPassEncoderDrawIndexed(pass, (s.end - s.first) * 3, 1, s.first * 3, 0, c);
                else wgpuRenderPassEncoderDraw(pass, (s.end - s.first) * 3, 1, s.first * 3, c);
            }
        }
    }
}

void nat_view(const FxJob &f);
void nat_put_back(WGPUCommandEncoder enc, const FxJob &f, WGPUTexture done);

#include "fsr.inl"
#include "dlss.inl"

// Returns the compute pass the last of it is in, as encode_hw() does.
// (With DLSS the work so far is handed in on the way, and `enc` is another one afterwards.)
WGPUComputePassEncoder encode_fx(WGPUCommandEncoder &enc, const Job &job, FxJob &f, std::uint32_t index, int stamp = -1) {
    g_fx_idle = 0;
    if (g_native) nat_view(f);
    else hw_targets(f.width, f.height);
    hw_group();
    const auto &on = f.on;
    const std::uint32_t W = g_hw_width, H = g_hw_height;
    std::uint32_t slot = index % kFxSlots * 2;  // (the second: for what comes after the upscaler)
    f.v[8][0] = static_cast<float>(W), f.v[8][1] = static_cast<float>(H), f.v[8][2] = 1.0f / static_cast<float>(W), f.v[8][3] = 1.0f / static_cast<float>(H);
    if (f.large_w) {
        const std::uint32_t sizes[4] = {f.w, f.h, f.large_w, f.large_h};
        static const bool alone = std::getenv("PS2_FSR2_ALONE") != nullptr;  // (test aid: every picture for itself)
        if (alone || !f.moved_on || std::memcmp(sizes, g_fsr2_last, sizeof sizes)) f.v[35][3] = 1;
        static const bool log = std::getenv("PS2_FX_LOG") != nullptr;
        if (log) std::fprintf(stderr, "[fsr] %u x %u to %u x %u, aside %.3f %.3f, moved on %d, new %.0f\n", f.w, f.h, f.large_w, f.large_h, f.v[35][0], f.v[35][1], f.moved_on, f.v[35][3]);
        std::memcpy(g_fsr2_last, sizes, sizeof sizes);
        fsr_begin(enc, f);
        float after[kFxWords][4];
        std::memcpy(after, f.v, sizeof after);
        after[9][0] = f.v[35][2], after[9][1] -= f.v[35][0], after[9][2] -= f.v[35][1];
        after[29][2] = static_cast<float>(f.large_w - 1), after[29][3] = static_cast<float>(f.large_h - 1);
        after[28][2] = 0;  // (no other smoothing of edges)
        wgpuQueueWriteBuffer(g_queue, g_fx_params, (slot + 1) * kFxSlotBytes, after, sizeof after);
    } else {
        g_fsr2_last[0] = 0;
    }
    wgpuQueueWriteBuffer(g_queue, g_fx_params, slot * kFxSlotBytes, f.v, sizeof f.v);

    WGPUPassTimestampWrites begin = WGPU_PASS_TIMESTAMP_WRITES_INIT, end = WGPU_PASS_TIMESTAMP_WRITES_INIT;
    begin.querySet = end.querySet = g_profile_queries;
    if (stamp >= 0) begin.beginningOfPassWriteIndex = static_cast<std::uint32_t>(stamp), end.endOfPassWriteIndex = static_cast<std::uint32_t>(stamp) + 1;
    const std::uint32_t offset = f.param * kParamStride;
    if (!g_native) {
        WGPURenderPassColorAttachment color = WGPU_RENDER_PASS_COLOR_ATTACHMENT_INIT;
        color.view = g_hw_color_view;
        color.loadOp = WGPULoadOp_Clear;
        color.storeOp = WGPUStoreOp_Store;
        WGPURenderPassDepthStencilAttachment depth = WGPU_RENDER_PASS_DEPTH_STENCIL_ATTACHMENT_INIT;
        depth.view = g_hw_depth_view;
        depth.depthLoadOp = WGPULoadOp_Clear;
        depth.depthStoreOp = WGPUStoreOp_Store;
        depth.depthClearValue = 0.0f;
        WGPURenderPassDescriptor rd = WGPU_RENDER_PASS_DESCRIPTOR_INIT;
        rd.colorAttachmentCount = 1;
        rd.colorAttachments = &color;
        rd.depthStencilAttachment = &depth;
        if (stamp >= 0) rd.timestampWrites = &begin;
        WGPURenderPassEncoder pass = wgpuCommandEncoderBeginRenderPass(enc, &rd);
        wgpuRenderPassEncoderSetViewport(pass, 0.0f, 0.0f, static_cast<float>(f.width), static_cast<float>(f.height), 0.0f, 1.0f);
        wgpuRenderPassEncoderSetScissorRect(pass, f.x, f.y, f.w, f.h);
        wgpuRenderPassEncoderSetBindGroup(pass, 0, g_hw_group, 1, &offset);
        wgpuRenderPassEncoderSetPipeline(pass, g_hw_load);
        wgpuRenderPassEncoderDraw(pass, 3, 1, 0, 0);
        wgpuRenderPassEncoderEnd(pass);
        wgpuRenderPassEncoderRelease(pass);
    }

    std::vector<WGPUBindGroup> groups;
    const auto group = [&](const FxBind &b, bool depth = true) {
        groups.push_back(fx_group(slot, b, depth));
        return groups.back();
    };
    const bool shadows = on[ps2::settings::kFxShadows] != 0 && f.shadow_size, lighting = ps2::settings::lights_people(on), falls = f.v[38][3] > 0.0f;
    WGPUTextureView shadow_view = nullptr, people_view = nullptr, moved_view = nullptr;
    if (shadows || lighting || falls || f.large_w) {
        WGPUBuffer buffers[5] = {g_params, g_data, g_places, g_normals, g_skinned_before};
        WGPUBindGroupEntry e[5] = {};
        for (std::uint32_t i = 0; i < 5; ++i) {
            e[i] = WGPU_BIND_GROUP_ENTRY_INIT;
            e[i].binding = i;
            e[i].buffer = buffers[i];
            e[i].size = i ? WGPU_WHOLE_SIZE : kParamStride;
        }
        WGPUBindGroupDescriptor d = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
        d.layout = g_fx_mesh_layout;
        d.entryCount = 5;
        d.entries = e;
        WGPUBindGroup mesh = wgpuDeviceCreateBindGroup(g_device, &d);
        groups.push_back(mesh);
        if (shadows) {
            shadow_view = fx_texture(kTexShadow, f.shadow_size * static_cast<std::uint32_t>(f.v[22][0]), f.shadow_size, WGPUTextureFormat_Depth32Float, WGPUTextureUsage_RenderAttachment | WGPUTextureUsage_TextureBinding);
            WGPURenderPassDepthStencilAttachment depth = WGPU_RENDER_PASS_DEPTH_STENCIL_ATTACHMENT_INIT;
            depth.view = shadow_view;
            depth.depthLoadOp = WGPULoadOp_Clear;
            depth.depthStoreOp = WGPUStoreOp_Store;
            depth.depthClearValue = 1.0f;
            WGPURenderPassDescriptor rd = WGPU_RENDER_PASS_DESCRIPTOR_INIT;
            rd.depthStencilAttachment = &depth;
            rd.timestampWrites = step_times("shadow_maps");
            WGPURenderPassEncoder pass = wgpuCommandEncoderBeginRenderPass(enc, &rd);
            wgpuRenderPassEncoderSetPipeline(pass, g_fx_shadow);
            wgpuRenderPassEncoderSetBindGroup(pass, 0, group({}, false), 0, nullptr);
            fx_people(pass, job.hw, f, mesh, true);
            wgpuRenderPassEncoderEnd(pass);
            wgpuRenderPassEncoderRelease(pass);
        }
        const auto again = [&](WGPUTextureView to, WGPURenderPipeline how) {
        WGPURenderPassColorAttachment color = WGPU_RENDER_PASS_COLOR_ATTACHMENT_INIT;
        color.view = to;
        color.loadOp = WGPULoadOp_Clear;
        color.storeOp = WGPUStoreOp_Store;
        WGPURenderPassDescriptor rd = WGPU_RENDER_PASS_DESCRIPTOR_INIT;
        rd.colorAttachmentCount = 1;
        rd.colorAttachments = &color;
        rd.timestampWrites = step_times(how == g_fx_facing ? "facing" : "moved");
        WGPURenderPassEncoder pass = wgpuCommandEncoderBeginRenderPass(enc, &rd);
        wgpuRenderPassEncoderSetPipeline(pass, how);
        wgpuRenderPassEncoderSetScissorRect(pass, f.x, f.y, f.w, f.h);
        wgpuRenderPassEncoderSetBindGroup(pass, 0, group({}), 0, nullptr);
        for (std::uint32_t i = f.hw_from; i < f.hw_to && i < job.hw.size(); ++i) {
            if (job.hw[i].width != f.width) continue;
            // (each batch has a height of its own, which its places are worked out for)
            FxJob one = f;
            one.hw_from = i, one.hw_to = i + 1;
            wgpuRenderPassEncoderSetViewport(pass, 0.0f, 0.0f, static_cast<float>(job.hw[i].width), static_cast<float>(job.hw[i].height), 0.0f, 1.0f);
            fx_people(pass, job.hw, one, mesh, false, how == g_fx_moved);
            // (Where the card shapes the bodies, all that comes as packets is weapons. Otherwise bodies do too, and nothing tells them apart.)
            if (how == g_fx_facing && on[ps2::settings::kFxMetal] && job.hw[i].items) {
                wgpuRenderPassEncoderSetPipeline(pass, g_fx_weapon);
                fx_people(pass, job.hw, one, mesh, false, false, true);
                wgpuRenderPassEncoderSetPipeline(pass, how);
            }
        }
        wgpuRenderPassEncoderEnd(pass);
        wgpuRenderPassEncoderRelease(pass);
        };
        const bool facing = shadows || lighting || falls, moved = f.large_w && f.hw_to > f.hw_from;
        static const bool apart = std::getenv("PS2_FX_APART") != nullptr;  // (one after the other, as it was: to compare)
        if (facing && moved && !apart) {
            people_view = fx_texture(kTexPeople, W, H, WGPUTextureFormat_RGB10A2Unorm, WGPUTextureUsage_RenderAttachment | WGPUTextureUsage_TextureBinding);
            moved_view = fx_texture(kTexFsrObject, W, H, WGPUTextureFormat_RGBA16Float, WGPUTextureUsage_RenderAttachment | WGPUTextureUsage_TextureBinding);
            WGPURenderPassColorAttachment color[2] = {WGPU_RENDER_PASS_COLOR_ATTACHMENT_INIT, WGPU_RENDER_PASS_COLOR_ATTACHMENT_INIT};
            for (int i = 0; i < 2; ++i) color[i].view = i ? moved_view : people_view, color[i].loadOp = WGPULoadOp_Clear, color[i].storeOp = WGPUStoreOp_Store;
            WGPURenderPassDescriptor rd = WGPU_RENDER_PASS_DESCRIPTOR_INIT;
            rd.colorAttachmentCount = 2;
            rd.colorAttachments = color;
            rd.timestampWrites = step_times("facing_moved");
            WGPURenderPassEncoder pass = wgpuCommandEncoderBeginRenderPass(enc, &rd);
            wgpuRenderPassEncoderSetScissorRect(pass, f.x, f.y, f.w, f.h);
            wgpuRenderPassEncoderSetBindGroup(pass, 0, group({}), 0, nullptr);
            for (std::uint32_t i = f.hw_from; i < f.hw_to && i < job.hw.size(); ++i) {
                if (job.hw[i].width != f.width) continue;
                FxJob one = f;
                one.hw_from = i, one.hw_to = i + 1;
                wgpuRenderPassEncoderSetViewport(pass, 0.0f, 0.0f, static_cast<float>(job.hw[i].width), static_cast<float>(job.hw[i].height), 0.0f, 1.0f);
                wgpuRenderPassEncoderSetPipeline(pass, g_fx_both[0]);
                fx_people(pass, job.hw, one, mesh, false);
                wgpuRenderPassEncoderSetPipeline(pass, g_fx_both[on[ps2::settings::kFxMetal] && job.hw[i].items ? 1 : 2]);
                fx_people(pass, job.hw, one, mesh, false, false, true);
            }
            wgpuRenderPassEncoderEnd(pass);
            wgpuRenderPassEncoderRelease(pass);
        } else {
        if (facing) again(people_view = fx_texture(kTexPeople, W, H, WGPUTextureFormat_RGB10A2Unorm, WGPUTextureUsage_RenderAttachment | WGPUTextureUsage_TextureBinding), g_fx_facing);
        if (moved) again(moved_view = fx_texture(kTexFsrObject, W, H, WGPUTextureFormat_RGBA16Float, WGPUTextureUsage_RenderAttachment | WGPUTextureUsage_TextureBinding), g_fx_moved);
        }
        if (f.large_w && f.skinned) {  // for the next frame
            const std::uint64_t bytes = static_cast<std::uint64_t>(f.skinned) * 12;
            if (g_normals_size * 3 > g_skinned_before_size) {
                wgpuBufferRelease(g_skinned_before);
                g_skinned_before = make_buffer(g_skinned_before_size = g_normals_size * 3, WGPUBufferUsage_Storage | WGPUBufferUsage_CopyDst | WGPUBufferUsage_CopySrc);
            }
            if (job.fx.size() == 1 && g_skinned_before_size == g_normals_size * 3) {
                std::swap(g_places, g_skinned_before);  // (the two take turns)
                g_hw_group_old = true;
            } else {  // another view of this job still looks at it
                wgpuCommandEncoderCopyBufferToBuffer(enc, g_places, 0, g_skinned_before, 0, bytes);
            }
        }
    }

    WGPUComputePassDescriptor cd = WGPU_COMPUTE_PASS_DESCRIPTOR_INIT;
    if (stamp >= 0) cd.timestampWrites = &end;
    WGPUComputePassEncoder pass = wgpuCommandEncoderBeginComputePass(enc, &cd);
    g_step_enc = f.dlss ? nullptr : enc;
    std::uint32_t right = f.x + f.w, bottom = f.y + f.h;
    // Only the part of a texture the view is in; `dx`, `dy`: how many times smaller than the picture it is.
    const auto run = [&](FxPass p, const FxBind &b, std::uint32_t dx = 1, std::uint32_t dy = 1) {
        step_pass(pass, kFxEntries[p]);
        wgpuComputePassEncoderSetPipeline(pass, g_fx_pipelines[p]);
        wgpuComputePassEncoderSetBindGroup(pass, 0, group(b), 0, nullptr);
        wgpuComputePassEncoderDispatchWorkgroups(pass, (right / dx + 8) / 8, (bottom / dy + 8) / 8, 1);
    };
    WGPUTextureView now = g_hw_color_view;
    int spare = kTexA;
    const auto next = [&] {
        const WGPUTextureView v = fx_float(spare, W, H);
        spare = spare == kTexA ? kTexB : kTexA;
        return v;
    };
    const bool shade = on[ps2::settings::kFxShade] != 0;
    WGPUTextureView shade_view = nullptr, normals_view = nullptr;
    if (shade || shadows || lighting || falls) run(kFxPrep, {.out16 = normals_view = fx_float(kTexNormals, W / 2, H / 2)}, 2, 2);
    if (shade) {
        const WGPUTextureView a = fx_float(kTexShade, W / 2, H / 2), b = fx_float(kTexShade2, W / 2, H / 2);
        run(kFxShadePass, {.t1 = normals_view, .out16 = a}, 2, 2);
        run(kFxBlurX, {.t0 = a, .t1 = normals_view, .out16 = b}, 2, 2);
        run(kFxBlurY, {.t0 = b, .t1 = normals_view, .out16 = a}, 2, 2);
        shade_view = a;
    }
    if (shade || shadows || lighting || on[ps2::settings::kFxHaze] || f.v[42][3] > 0.0f) {
        const WGPUTextureView to = next();
        run(kFxLight, {.t0 = now, .t1 = shade_view, .t2 = normals_view, .shadow = shadow_view, .people = people_view, .out16 = to});
        now = to;
    }
    if (falls) {
        const WGPUTextureView to = next();
        run(kFxWeatherPass, {.t0 = now, .t2 = normals_view, .people = people_view, .out16 = to});
        now = to;
    }
    if (f.v[26][0] > 0.0f) {
        const WGPUTextureView to = next();
        run(kFxMotionPass, {.t0 = now, .out16 = to});
        now = to;
    }
    if (on[ps2::settings::kFxDepthBlur]) {
        const WGPUTextureView a = fx_float(kTexSoft, W / 2, H / 2), b = fx_float(kTexSoft2, W / 2, H / 2), to = next();
        run(kFxBlurDown, {.t0 = now, .out16 = a}, 2, 2);
        run(kFxBlurDisc, {.t0 = a, .out16 = b}, 2, 2);
        run(kFxBlurMix, {.t0 = now, .t1 = b, .out16 = to});
        now = to;
    }
    if (f.large_w) {
        WGPUTextureView whole = f.dlss ? encode_dlss(enc, pass, f, slot, now, moved_view, groups) : nullptr;
        now = whole ? whole : encode_fsr(pass, f, slot, now, moved_view, groups);
        ++slot, right = f.large_w, bottom = f.large_h;
    }
    WGPUTextureView glow = nullptr;
    if (on[ps2::settings::kFxBloom]) {
        // A quarter of the width and half the height to begin with: a sample is twice as high as wide.
        WGPUTextureView level[kGlowLevels];
        std::uint32_t w = W / 4, h = H / 2, n = 0, dx = 4, dy = 2;
        for (; n < kGlowLevels && w >= 8 && h >= 8; ++n, w /= 2, h /= 2, dx *= 2, dy *= 2) {
            level[n] = fx_float(kTexGlow + static_cast<int>(n), w, h);
            run(n ? kFxGlowDown : kFxGlowFirst, {.t0 = n ? level[n - 1] : now, .out16 = level[n]}, dx, dy);
        }
        glow = n ? level[n - 1] : nullptr;
        for (std::uint32_t i = n; i-- > 1;) {
            dx = 4u << (i - 1), dy = 2u << (i - 1);
            const WGPUTextureView to = fx_float(kTexGlowUp + static_cast<int>(i) - 1, g_fx_tex[kTexGlow + i - 1].w, g_fx_tex[kTexGlow + i - 1].h);
            run(kFxGlowUp, {.t0 = glow, .t1 = level[i - 1], .out16 = to}, dx, dy);
            glow = to;
        }
    }
    WGPUTextureView done = fx_bytes(kTexC, W, H);
    run(kFxGrade, {.t0 = now, .t1 = glow, .out8 = done});
    if ((on[ps2::settings::kFxEdges] && !f.large_w) || on[ps2::settings::kFxSharpen] || on[ps2::settings::kFxGrain]) {
        const WGPUTextureView to = fx_bytes(kTexD, W, H);
        run(kFxFinish, {.t0 = done, .out8 = to});
        done = to;
    }

    if (g_native) {
        wgpuComputePassEncoderEnd(pass);
        wgpuComputePassEncoderRelease(pass);
        nat_put_back(enc, f, done == g_fx_tex[kTexC].view ? g_fx_tex[kTexC].texture : g_fx_tex[kTexD].texture);
        for (WGPUBindGroup g : groups) wgpuBindGroupRelease(g);
        WGPUComputePassDescriptor plain = WGPU_COMPUTE_PASS_DESCRIPTOR_INIT;
        return wgpuCommandEncoderBeginComputePass(enc, &plain);
    }
    WGPUBindGroupEntry e[2] = {WGPU_BIND_GROUP_ENTRY_INIT, WGPU_BIND_GROUP_ENTRY_INIT};
    e[0].binding = 0;
    e[0].textureView = done;
    e[1].binding = 1;
    e[1].textureView = g_hw_depth_view;
    WGPUBindGroupDescriptor d = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
    d.layout = g_hw_store_layout;
    d.entryCount = 2;
    d.entries = e;
    groups.push_back(wgpuDeviceCreateBindGroup(g_device, &d));
    wgpuComputePassEncoderSetPipeline(pass, g_hw_store);
    wgpuComputePassEncoderSetBindGroup(pass, 0, g_group, 1, &offset);
    wgpuComputePassEncoderSetBindGroup(pass, 1, groups.back(), 0, nullptr);
    wgpuComputePassEncoderDispatchWorkgroups(pass, ((f.large_w ? f.large_w : f.w) + 7) / 8, ((f.large_w ? f.large_h : f.h) + 7) / 8, 1);
    for (WGPUBindGroup g : groups) wgpuBindGroupRelease(g);
    return pass;
}

// ---- Making the command (the thread that draws)

bool fx_invert(const double m[16], double out[16]) {
    double a[4][8];
    for (int i = 0; i < 4; ++i)
        for (int k = 0; k < 8; ++k) a[i][k] = k < 4 ? m[i * 4 + k] : k - 4 == i;
    for (int c = 0; c < 4; ++c) {
        int best = c;
        for (int i = c + 1; i < 4; ++i)
            if (std::fabs(a[i][c]) > std::fabs(a[best][c])) best = i;
        if (!(std::fabs(a[best][c]) > 1e-12)) return false;
        std::swap(a[c], a[best]);
        const double by = 1.0 / a[c][c];
        for (double &x : a[c]) x *= by;
        for (int i = 0; i < 4; ++i) {
            if (i == c) continue;
            const double k = a[i][c];
            for (int j = 0; j < 8; ++j) a[i][j] -= k * a[c][j];
        }
    }
    for (int i = 0; i < 4; ++i)
        for (int k = 0; k < 4; ++k) out[i * 4 + k] = a[i][k + 4];
    return true;
}

struct FxVec {
    double x, y, z;
};
double dot(const FxVec &a, const FxVec &b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
FxVec cross(const FxVec &a, const FxVec &b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
FxVec unit(const FxVec &a) {
    const double n = std::sqrt(dot(a, a));
    return n > 1e-9 ? FxVec{a.x / n, a.y / n, a.z / n} : FxVec{0, 1, 0};
}

// Whether people are to cast shadows of their own: then the round ones of the game are left out.
bool fx_shadows_on() {
    static const bool off = [] { const char *e = std::getenv("PS2_FX"); return e && e[0] == '0'; }();
    return !off && g_hw_on && ps2::settings::get().effects[ps2::settings::kFxShadows] != 0;
}

// What the effects keep of the picture before, for each view.
struct FxMemory {
    double before[4][16] = {};
    FxVec eye[4] = {}, forward[4] = {};
    std::uint32_t frame[4] = {};
    double falls[4][2] = {};
};
FxMemory g_fx_memory;

// `words`: the marker's (dw3_effects.cpp). `t`: how far it is on its way there from the picture before (tween.inl). False: the picture stays as it is.
bool fx_fill(FxJob &f, const std::uint32_t *words, const ps2::settings::Values &set, FxMemory &memory, float t = 1.0f) {
    namespace S = ps2::settings;
    const S::Effects &on = f.on = set.effects;
    const auto real = [&](int i) { float x; std::memcpy(&x, words + i, 4); return static_cast<double>(x); };
    const auto put = [&](int at, double a, double b, double c, double d) { f.v[at][0] = static_cast<float>(a), f.v[at][1] = static_cast<float>(b), f.v[at][2] = static_cast<float>(c), f.v[at][3] = static_cast<float>(d); };
    double m[16], inverse[16];
    for (int i = 0; i < 16; ++i) {
        m[i] = real(i);
        if (!std::isfinite(m[i])) return false;
    }
    const FxVec toward{m[3], m[7], m[11]};
    const double length = std::sqrt(dot(toward, toward));
    if (length < 1e-6 || !fx_invert(m, inverse)) return false;
    const FxVec forward = unit(toward);
    // z = A + B / w on the screen; the camera is where x, y and w are all nothing.
    const double A = (m[2] * m[3] + m[6] * m[7] + m[10] * m[11]) / (length * length), B = m[14] - A * m[15];
    if (!(B > 1.0) || A > 2.0) return false;
    const FxVec eye{inverse[8] * B, inverse[9] * B, inverse[10] * B};
    for (int i = 0; i < 4; ++i) put(i, inverse[i * 4], inverse[i * 4 + 1], inverse[i * 4 + 2], inverse[i * 4 + 3]);

    auto &before = memory.before;
    auto &eye_before = memory.eye, &forward_before = memory.forward;
    auto &frame_before = memory.frame;
    const std::uint32_t view_index = words[19] & 3u, frame = words[24];
    const FxVec step{eye.x - eye_before[view_index].x, eye.y - eye_before[view_index].y, eye.z - eye_before[view_index].z};
    // (a cut to another place is no movement)
    const bool moved_on = frame_before[view_index] && frame - frame_before[view_index] <= 4 && dot(step, step) < 300.0 * 300.0 && dot(forward, forward_before[view_index]) > 0.9;
    f.moved_on = moved_on;
    for (int i = 0; i < 4; ++i) {
        const double *from = moved_on ? before[view_index] : m;
        put(4 + i, from[i * 4], from[i * 4 + 1], from[i * 4 + 2], from[i * 4 + 3]);
    }
    std::memcpy(before[view_index], m, sizeof m);
    eye_before[view_index] = eye, forward_before[view_index] = forward, frame_before[view_index] = frame;

    f.v[10][0] = static_cast<float>(A), f.v[10][1] = static_cast<float>(B), f.v[10][2] = static_cast<float>(length);
    put(11, eye.x, eye.y, eye.z, 0);
    const bool known = words[23] != 0;
    const FxVec man = known ? FxVec{real(20), real(21), real(22)} : FxVec{eye.x + forward.x * 600, eye.y + forward.y * 600 + 120, eye.z + forward.z * 600};
    const FxVec to_man{man.x - eye.x, man.y - eye.y, man.z - eye.z};
    const double man_w = std::clamp(dot(to_man, forward), 200.0, 2500.0) * length;
    put(30, forward.x, forward.y, forward.z, set.widescreen ? 640.0 / 224.0 / (16.0 / 9.0) : 640.0 / 224.0 / (4.0 / 3.0));
    put(31, man.x, man.y, man.z, known);
    // Pixels a unit across and down at w = 1.
    const auto across = [&](int column) {
        FxVec c{m[column], m[4 + column], m[8 + column]};
        const double k = dot(c, forward);
        c = {c.x - k * forward.x, c.y - k * forward.y, c.z - k * forward.z};
        return std::sqrt(dot(c, c));
    };
    const double px = across(0), py = across(1);
    put(33, px, py, 0, 0);

    // The light: the game's own main light, and how much of what falls on a person is its.
    FxVec way = unit({-real(16), -real(17), -real(18)});
    const double main[3] = {real(25), real(26), real(27)}, ambient[3] = {real(28), real(29), real(30)};
    if (!(way.y > 0.2) || !std::isfinite(way.x + way.z)) way = unit({0.35, 1.0, 0.25});
    const FxVec flat = std::hypot(way.x, way.z) > 0.05 ? unit({way.x, 0, way.z}) : unit({0.7, 0, 0.5});
    if (const int low = on[S::kFxSun]) {
        const double y = low == 1 ? 0.72 : 0.50, side = std::sqrt(1 - y * y);
        if (way.y > y) way = {flat.x * side, y, flat.z * side};
    }
    const double lit = std::max({main[0], main[1], main[2], 1.0}), sum = main[0] + main[1] + main[2], rest = ambient[0] + ambient[1] + ambient[2];
    const double strength = std::isfinite(sum + rest) && sum + rest > 1 ? std::clamp(sum / (sum + rest), 0.30, 0.62) : 0.5;
    const int shadows = g_hw_on ? on[S::kFxShadows] : 0;
    put(12, way.x, way.y, way.z, shadows ? strength : 0.0);
    put(34, on[S::kFxLighting], std::isfinite(lit) ? main[0] / lit : 1, std::isfinite(lit) ? main[1] / lit : 1, std::isfinite(lit) ? main[2] / lit : 1);

    // Skin and metal, and the colour of all the light there is, by which a thing's own colour is told.
    double tone[3], top = 1e-6;
    for (int i = 0; i < 3; ++i) tone[i] = std::isfinite(main[i] + ambient[i]) ? std::max(main[i] * 0.6 + ambient[i], 1.0) : 100.0, top = std::max(top, tone[i]);
    static constexpr double kMuch[3] = {0, 0.65, 1.0};
    put(40, tone[0] / top, tone[1] / top, tone[2] / top, kMuch[std::min<int>(on[S::kFxSkin], 2)]);
    // WEATHER (dw3_effects.cpp has packed it): showers of rain up to 10, of snow up to 25. More and less come in steps
    // of a shower: here they pass slowly into each other.
    const int rain = words[19] >> 2 & 31, snow = words[19] >> 7 & 31, kind = words[19] >> 12 & 31, also = words[19] >> 17 & 0xFFF, better = on[S::kFxWeather];
    double *falls = memory.falls[view_index];
    const double want[2] = {std::min(rain / 10.0, 1.0), std::min(snow / 20.0, 1.0)};
    for (int i = 0; i < 2; ++i) falls[i] = moved_on ? falls[i] + std::clamp(want[i] - falls[i], -0.004, 0.004) : want[i];
    const bool fire = (kind >= 10 && kind <= 13) || (kind >= 19 && kind <= 23), night = (also & 0x20) != 0, fog = kind == 14 || kind == 15, wet = rain || snow || falls[0] > 0 || falls[1] > 0;
    const double seconds = ((frame % 216000) + t - 1.0f) / 60.0, gust = 1 + 0.5 * std::sin(seconds * 0.31) + 0.3 * std::sin(seconds * 0.83 + 1);
    put(38, better ? falls[0] : 0, better ? falls[1] : 0, seconds, better);
    put(39, fire ? 1 : 0, fog ? 1 : 0, fire || night || fog || wet ? 0 : 1, on[S::kFxWeatherKind] == 7 || on[S::kFxWeatherKind] == 8 ? 2 : night);
    put(41, kMuch[std::min<int>(on[S::kFxMetal], 2)], 0.8 * gust, 0.35 * gust, std::clamp(top / 128.0, 0.15, 1.0));

    // Sunbeams, only on a clear day.
    if (const int beams = on[S::kFxBeams]; beams && !(fire || night || fog || wet) && on[S::kFxWeatherKind] != 7 && on[S::kFxWeatherKind] != 8) put(42, seconds, 0, 0, beams == 2 ? 0.62 : 0.34);

    static const bool log = std::getenv("PS2_FX_LIGHT_LOG") != nullptr;
    if (log) std::fprintf(stderr, "[light] %u way %.3f %.3f %.3f main %.0f %.0f %.0f ambient %.0f %.0f %.0f strength %.3f tone %.3f %.3f %.3f fog %.0f %.0f %.0f\n", frame, way.x, way.y, way.z, main[0], main[1], main[2], ambient[0], ambient[1], ambient[2], strength, tone[0] / top, tone[1] / top, tone[2] / top, static_cast<double>(f.v[27][0] * 255), static_cast<double>(f.v[27][1] * 255), static_cast<double>(f.v[27][2] * 255));

    // Shadow maps: each covers the view up to its reach, the first the finest.
    static constexpr struct { std::uint32_t size, count; double reach[3]; double soft; int taps; } kSteps[5] = {
        {0, 0, {}, 0, 0}, {1024, 2, {650, 2600, 0}, 3.0, 4}, {2048, 2, {800, 3600, 0}, 5.0, 8}, {2048, 3, {550, 1700, 5200}, 6.0, 12}, {2720, 3, {550, 1800, 6500}, 6.0, 20}};
    const auto &shape = kSteps[std::min(shadows, 4)];
    f.shadow_size = shape.size;
    const double tan_x = 320.0 * length / px, tan_y = 112.0 * length / py, t2 = tan_x * tan_x + tan_y * tan_y;
    const FxVec right = unit(cross({0, 0, 1}, way)), up = cross(way, right);
    for (std::uint32_t c = 0; c < shape.count; ++c) {
        const double times = on[S::kFxShadowReach] == 2 ? 2.4 : on[S::kFxShadowReach] ? 1.6 : 1.0;   // (the first map stays as fine as it is)
        const double reach = shape.reach[c] * (c == 0 ? 1.0 : c + 1 == shape.count ? times : std::sqrt(times)), ahead = t2 < 1 ? reach * (1 + t2) / 2 : reach, r = t2 < 1 ? ahead : reach * std::sqrt(t2), texel = 2 * r / shape.size, deep = r + 1200;
        const FxVec at{eye.x + forward.x * ahead, eye.y + forward.y * ahead, eye.z + forward.z * ahead};
        // Whole steps of the map only, or the shadows' edges would swim as the camera moves.
        const double cx = std::floor(dot(right, at) / texel) * texel, cy = std::floor(dot(up, at) / texel) * texel, cz = dot(way, at);
        put(13 + c * 3, right.x / r, right.y / r, right.z / r, -cx / r);
        put(14 + c * 3, up.x / r, up.y / r, up.z / r, -cy / r);
        put(15 + c * 3, way.x / (2 * deep), way.y / (2 * deep), way.z / (2 * deep), 0.5 - cz / (2 * deep));
        f.v[32][c] = static_cast<float>(2 * r);
    }
    put(22, shape.count, shape.size ? 1.0 / shape.size : 0, shape.soft, shape.taps);
    static constexpr double kShade[4][3] = {{0, 0, 0}, {0.6, 45, 8}, {0.85, 60, 12}, {1.0, 80, 20}};
    const auto &shade = kShade[on[S::kFxShade]];
    put(23, shade[0], shade[1], shade[2], shape.count ? shape.reach[shape.count - 1] * (on[S::kFxShadowReach] == 2 ? 2.4 : on[S::kFxShadowReach] ? 1.6 : 1.0) : 0);
    static constexpr double kGlow[4][2] = {{0, 1}, {0.35, 0.72}, {0.60, 0.64}, {0.95, 0.55}};
    put(24, kGlow[on[S::kFxBloom]][0], kGlow[on[S::kFxBloom]][1], 0, 0);
    const int far = on[S::kFxDepthBlur];
    put(25, man_w + (far == 2 ? 1000 : 2000) * length, (far == 2 ? 2800 : 5000) * length, far == 2 ? 0.0080 : 0.0038, man_w);
    put(26, moved_on ? on[S::kFxMotion] * 0.45 : 0.0, on[S::kFxHaze] == 2 ? 0.00032 : on[S::kFxHaze] * 0.00012, 420, on[S::kFxSharpen] * 0.055);
    static const bool show = std::getenv("PS2_FX_SHOW") != nullptr;  // (test aid: shadows, shade and lighting alone, grey where they do nothing)
    put(28, on[S::kFxGrain] * 0.045, on[S::kFxColors], on[S::kFxEdges] != 0, show);
    f.v[24][2] = static_cast<float>(1.0 / (1.0 + 0.16 * on[S::kFxBright]));
    f.v[27][3] = static_cast<float>(on[S::kFxVignette] * 0.32);
    f.v[9][3] = static_cast<float>(frame & 1023u);
    return true;
}
