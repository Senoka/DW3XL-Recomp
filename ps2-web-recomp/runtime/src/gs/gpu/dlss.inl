// Part of gpu.cpp: NVIDIA DLSS in the place of FSR 2 (fsr.inl), for GeForce RTX cards on Direct3D 12. dw3_dlss.dll (the
// folder dlss/) has NVIDIA's part in it and is loaded by hand; wgpu-native gives the Direct3D 12 objects behind its own
// through three functions added to it (dlss/native-access.rs). When any of that is missing there is FSR 2 as ever.
#include "../../../../../dlss/dlss.h"

std::atomic<int> g_dlss_state{0};  // 0 not asked yet, 1 ready, -1 not possible here
DlssBridgeRun g_dlss_run = nullptr;
DlssBridgeText g_dlss_text = nullptr;
void *(*g_d3d_texture)(WGPUTexture) = nullptr;
WGPUBindGroupLayout g_dlss_layout = nullptr;
WGPUComputePipeline g_dlss_hand = nullptr;

bool dlss_ready() { return g_dlss_state.load(std::memory_order_acquire) == 1; }

// Once the graphics card is ours, on a thread of its own: NVIDIA's start takes a while.
void dlss_ask() {
#ifdef _WIN32
    if (!ps2::settings::dlss()) return;
    const std::wstring file = upscaler_file(L"dw3_dlss.dll");
    const HMODULE library = GetModuleHandleW(L"wgpu_native.dll");
    const auto given = [&](const char *name) { return library ? reinterpret_cast<void *>(GetProcAddress(library, name)) : nullptr; };
    const auto device_of = reinterpret_cast<void *(*)(WGPUDevice)>(given("wgpuDeviceGetD3D12Device")), queue_of = reinterpret_cast<void *(*)(WGPUDevice)>(given("wgpuDeviceGetD3D12Queue"));
    g_d3d_texture = reinterpret_cast<void *(*)(WGPUTexture)>(given("wgpuTextureGetD3D12Resource"));
    if (file.empty() || !g_on_direct3d || !device_of || !queue_of || !g_d3d_texture) {
        std::fprintf(stderr, "[dlss] %s: FSR 2 instead\n", file.empty() ? "dw3_dlss.dll is not there" : !g_on_direct3d ? "it needs Direct3D 12" : "the graphics library is one without the functions for it");
        g_dlss_state = -1;
        return;
    }
    std::thread([file, device = device_of(g_device), queue = queue_of(g_device)] {
        const HMODULE m = LoadLibraryW(file.c_str());
        const auto find = [m](const char *name) { return m ? reinterpret_cast<void *>(GetProcAddress(m, name)) : nullptr; };
        const auto start = reinterpret_cast<DlssBridgeInit>(find("dw3_dlss_init"));
        g_dlss_run = reinterpret_cast<DlssBridgeRun>(find("dw3_dlss_run"));
        g_dlss_text = reinterpret_cast<DlssBridgeText>(find("dw3_dlss_text"));
        wchar_t notes[MAX_PATH + 1] = {};
        GetTempPathW(MAX_PATH, notes);
        const bool can = start && g_dlss_run && g_dlss_text && device && queue &&
                         (start(DLSS_BRIDGE_VERSION, device, queue, file.substr(0, file.find_last_of(L"\\/")).c_str(), notes) & 1u << DLSS_SR);
        std::fprintf(stderr, "[dlss] %s%s\n", g_dlss_text ? g_dlss_text(DLSS_SR) : "dw3_dlss.dll does not fit", can ? "" : ": FSR 2 instead");
        g_dlss_state.store(can ? 1 : -1, std::memory_order_release);
    }).detach();
#endif
}

bool dlss_pipeline() {
    if (g_dlss_hand) return true;
    WGPUBindGroupLayoutEntry e[8] = {};
    constexpr std::uint32_t kPlaces[8] = {0, 2, 3, 7, 11, 13, 14, 17};  // fsr.wgsl's
    for (std::uint32_t i = 0; i < 8; ++i) {
        e[i] = WGPU_BIND_GROUP_LAYOUT_ENTRY_INIT;
        e[i].binding = kPlaces[i];
        e[i].visibility = WGPUShaderStage_Compute;
        if (i >= 1 && i <= 4) e[i].texture.viewDimension = WGPUTextureViewDimension_2D, e[i].texture.sampleType = i == 2 ? WGPUTextureSampleType_Depth : WGPUTextureSampleType_Float;
        if (i >= 5) {
            e[i].storageTexture.access = WGPUStorageTextureAccess_WriteOnly;
            e[i].storageTexture.format = i == 7 ? WGPUTextureFormat_R32Float : WGPUTextureFormat_RGBA16Float;
            e[i].storageTexture.viewDimension = WGPUTextureViewDimension_2D;
        }
    }
    e[0].buffer.type = WGPUBufferBindingType_Uniform;
    WGPUBindGroupLayoutDescriptor ld = WGPU_BIND_GROUP_LAYOUT_DESCRIPTOR_INIT;
    ld.entryCount = 8;
    ld.entries = e;
    g_dlss_layout = wgpuDeviceCreateBindGroupLayout(g_device, &ld);
    WGPUPipelineLayoutDescriptor pld = WGPU_PIPELINE_LAYOUT_DESCRIPTOR_INIT;
    pld.bindGroupLayoutCount = 1;
    pld.bindGroupLayouts = &g_dlss_layout;
    WGPUPipelineLayout pipes = wgpuDeviceCreatePipelineLayout(g_device, &pld);
    WGPUShaderSourceWGSL source = WGPU_SHADER_SOURCE_WGSL_INIT;
    source.code = view(kFsrShader);
    WGPUShaderModuleDescriptor md = WGPU_SHADER_MODULE_DESCRIPTOR_INIT;
    md.nextInChain = &source.chain;
    WGPUShaderModule module = wgpuDeviceCreateShaderModule(g_device, &md);
    WGPUComputePipelineDescriptor cd = WGPU_COMPUTE_PIPELINE_DESCRIPTOR_INIT;
    cd.layout = pipes;
    cd.compute.module = module;
    cd.compute.entryPoint = view("hand");
    g_dlss_hand = wgpuDeviceCreateComputePipeline(g_device, &cd);
    wgpuShaderModuleRelease(module);
    wgpuPipelineLayoutRelease(pipes);
    return g_dlss_hand != nullptr;
}

// As encode_fsr(). What has been recorded goes to the card first, then DLSS's own work, and `enc` and `pass` go on as new
// ones. Null: it did not work, and FSR 2 is to do it (from then on).
WGPUTextureView encode_dlss(WGPUCommandEncoder &enc, WGPUComputePassEncoder &pass, const FxJob &f, std::uint32_t slot, WGPUTextureView color, WGPUTextureView object, std::vector<WGPUBindGroup> &groups) {
    if (!dlss_ready() || !dlss_pipeline()) return nullptr;
    const auto both = WGPUTextureUsage_StorageBinding | WGPUTextureUsage_TextureBinding;
    const WGPUTextureView small = fx_float(kTexDlssColor, f.w, f.h), motion = fx_float(kTexDlssMotion, f.w, f.h), depth = fx_texture(kTexDlssDepth, f.w, f.h, WGPUTextureFormat_R32Float, both);
    const WGPUTextureView whole = fx_float(kTexDlssOut, g_hw_width, g_hw_height);
    WGPUBindGroupEntry e[8] = {};
    constexpr std::uint32_t kPlaces[8] = {0, 2, 3, 7, 11, 13, 14, 17};
    const WGPUTextureView views[8] = {nullptr, color, g_hw_depth_view, whole, object ? object : g_fx_tex[kTexDummy].view, small, motion, depth};
    for (std::uint32_t i = 0; i < 8; ++i) e[i] = WGPU_BIND_GROUP_ENTRY_INIT, e[i].binding = kPlaces[i], e[i].textureView = views[i];
    e[0].buffer = g_fx_params;
    e[0].offset = slot * kFxSlotBytes;
    e[0].size = kFxWords * 16;
    WGPUBindGroupDescriptor d = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
    d.layout = g_dlss_layout;
    d.entryCount = 8;
    d.entries = e;
    groups.push_back(wgpuDeviceCreateBindGroup(g_device, &d));
    wgpuComputePassEncoderSetPipeline(pass, g_dlss_hand);
    wgpuComputePassEncoderSetBindGroup(pass, 0, groups.back(), 0, nullptr);
    wgpuComputePassEncoderDispatchWorkgroups(pass, (f.w + 7) / 8, (f.h + 7) / 8, 1);

    wgpuComputePassEncoderEnd(pass);
    wgpuComputePassEncoderRelease(pass);
    const WGPUCommandBuffer so_far = wgpuCommandEncoderFinish(enc, nullptr);
    wgpuCommandEncoderRelease(enc);
    wgpuQueueSubmit(g_queue, 1, &so_far);
    wgpuCommandBufferRelease(so_far);

    DlssPicture p{};
    p.color = g_d3d_texture(g_fx_tex[kTexDlssColor].texture), p.depth = g_d3d_texture(g_fx_tex[kTexDlssDepth].texture);
    p.motion = g_d3d_texture(g_fx_tex[kTexDlssMotion].texture), p.out = g_d3d_texture(g_fx_tex[kTexDlssOut].texture);
    p.width = f.w, p.height = f.h, p.out_width = f.large_w, p.out_height = f.large_h;
    static const float way = std::getenv("PS2_DLSS_FLIP") ? -1.0f : 1.0f;  // (test aid: a picture gone soft would be the wrong way round)
    p.jitter_x = way * f.ngx[0], p.jitter_y = way * f.ngx[1];
    p.frame_ms = 1000.0f / 59.94f;
    p.reset = f.v[35][3] > 0;
    const bool good = p.color && p.depth && p.motion && p.out && g_dlss_run(DLSS_SR, &p);

    enc = wgpuDeviceCreateCommandEncoder(g_device, nullptr);
    pass = wgpuCommandEncoderBeginComputePass(enc, nullptr);
    if (!good) {
        std::fprintf(stderr, "[dlss] %s: FSR 2 instead\n", g_dlss_text(DLSS_SR));
        g_dlss_state = -1;
        return nullptr;
    }
    // The frame's alpha goes back in, and a little sharpening (fsr.wgsl).
    return fsr_sharpened(pass, f, slot, whole, color, groups);
}
