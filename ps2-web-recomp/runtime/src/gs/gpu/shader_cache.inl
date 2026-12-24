// Part of gpu.cpp: every shader is made here, all of them before the first picture and on several cores at once, so
// that nothing has to be made in the middle of a battle.
//
// What a graphics card's driver makes of a shader it keeps itself, on disk, from one start to the next. On Direct3D 12
// each shader goes through Microsoft's compiler first (dxcompiler.dll), again at every start: what comes out of that is
// kept here, in shader_cache.bin beside the settings. The graphics library loads the compiler by its path; it is given
// this program's own, whose DxcCreateInstance (at the end) hands on to the real one what the file does not have.
//
// PS2_SHADER_LOG=1 says what each one took. PS2_SHADER_NEW=<n> (test aid) changes them a little, so that nobody has
// seen them. PS2_SHADER_CACHE=0: without the file. PS2_SHADER_THREADS=<n>.

std::atomic<int> g_shader_hits{0}, g_shader_misses{0};   // (Direct3D 12: found in the file, or compiled)
std::vector<std::function<void()>> g_shader_work, g_shader_after;
bool g_shader_batch = false;       // collecting: shaders_run() comes later

double shader_clock() { return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
std::string shader_text(WGPUStringView v) { return v.data ? std::string(v.data, v.length == WGPU_STRLEN ? std::strlen(v.data) : v.length) : std::string("-"); }
void shader_made(const char *what, const std::string &name, double from) {
    static const bool log = std::getenv("PS2_SHADER_LOG") != nullptr;
    if (log) std::fprintf(stderr, "[shader] %s %s %.1f ms\n", what, name.c_str(), shader_clock() - from);
}

WGPUShaderModule new_module(const WGPUShaderModuleDescriptor &md) {
    const double from = shader_clock();
    static const char *changed = std::getenv("PS2_SHADER_NEW");
    WGPUShaderModule module;
    if (changed) {
        const auto *was = reinterpret_cast<const WGPUShaderSourceWGSL *>(md.nextInChain);
        std::string code = shader_text(was->code);
        const std::string number = std::string("0.500") + changed;
        const auto digit = [&](std::size_t at) { return at < code.size() && code[at] >= '0' && code[at] <= '9'; };
        for (std::size_t at = 0; (at = code.find("0.5", at)) != std::string::npos; at += 3)
            if (!digit(at + 3) && !(at && digit(at - 1))) code.replace(at, 3, number);
        WGPUShaderSourceWGSL source = *was;
        source.code = WGPUStringView{code.c_str(), WGPU_STRLEN};
        WGPUShaderModuleDescriptor other = md;
        other.nextInChain = &source.chain;
        module = wgpuDeviceCreateShaderModule(g_device, &other);
    } else {
        module = wgpuDeviceCreateShaderModule(g_device, &md);
    }
    shader_made("module", "", from);
    return module;
}
WGPUComputePipeline new_compute(const WGPUComputePipelineDescriptor &cd) {
    const double from = shader_clock();
    WGPUComputePipeline p = wgpuDeviceCreateComputePipeline(g_device, &cd);
    shader_made("compute", shader_text(cd.compute.entryPoint), from);
    return p;
}
WGPURenderPipeline new_render(const WGPURenderPipelineDescriptor &rd) {
    const double from = shader_clock();
    WGPURenderPipeline p = wgpuDeviceCreateRenderPipeline(g_device, &rd);
    shader_made("render", shader_text(rd.vertex.entryPoint) + (rd.fragment ? "+" + shader_text(rd.fragment->entryPoint) : ""), from);
    return p;
}

// `slot` gets what `make` gives, when the list is worked through; `after` is called once all of it is there.
template <typename Slot, typename Make>
void shader_later(Slot &slot, Make make) {
    g_shader_work.push_back([&slot, make] { slot = make(); });
}
// A compute shader of a module, with no constants or those given (their names must stay).
void compute_later(WGPUComputePipeline &slot, WGPUPipelineLayout layout, WGPUShaderModule module, const char *entry, std::vector<WGPUConstantEntry> constants = {}) {
    shader_later(slot, [=] {
        WGPUComputePipelineDescriptor cd = WGPU_COMPUTE_PIPELINE_DESCRIPTOR_INIT;
        cd.layout = layout;
        cd.compute.module = module;
        cd.compute.entryPoint = WGPUStringView{entry, WGPU_STRLEN};
        cd.compute.constantCount = constants.size();
        cd.compute.constants = constants.data();
        return new_compute(cd);
    });
}
void shaders_after(std::function<void()> after) { g_shader_after.push_back(std::move(after)); }

void shader_file_save();

void shaders_run() {
    if (g_shader_batch) return;
    std::vector<std::function<void()>> work, after;
    work.swap(g_shader_work);
    after.swap(g_shader_after);
    const double from = shader_clock();
#ifdef __EMSCRIPTEN__
    for (const auto &make : work) make();
#else
    const char *asked = std::getenv("PS2_SHADER_THREADS");
    const std::size_t threads = std::min<std::size_t>(work.size(), asked ? std::max(1, std::atoi(asked)) : std::clamp(std::thread::hardware_concurrency(), 2u, 16u));
    std::atomic<std::size_t> next{0}, done{0};
    std::vector<std::thread> pool;
    for (std::size_t t = 0; t < threads; ++t)
        pool.emplace_back([&] {
            for (std::size_t i; (i = next.fetch_add(1)) < work.size(); done.fetch_add(1)) work[i]();
        });
    // The first start on a PC can take some seconds: the window says so.
    while (done.load() < work.size()) {
        std::this_thread::sleep_for(std::chrono::milliseconds(shader_clock() - from > 300 ? 30 : 1));
        if (g_options.on_shaders && shader_clock() - from > 300) g_options.on_shaders(static_cast<int>(done.load()), static_cast<int>(work.size()));
    }
    for (std::thread &t : pool) t.join();
    if (g_options.on_shaders) g_options.on_shaders(-1, 0);
#endif
    for (const auto &then : after) then();
    if (work.size() > 3 || std::getenv("PS2_SHADER_LOG"))
        std::fprintf(stderr, "[gpu] %zu shaders ready in %.0f ms%s\n", work.size(), shader_clock() - from,
                     g_shader_hits + g_shader_misses ? (" (" + std::to_string(g_shader_hits.load()) + " from the cache file, " + std::to_string(g_shader_misses.load()) + " compiled)").c_str() : "");
    shader_file_save();
}

#if defined(_WIN32) && !defined(__EMSCRIPTEN__)

// ---- Direct3D 12: the compiler's work, kept. As in dxcapi.h, whose names and orders these are.
struct DxcText {
    const void *data;
    SIZE_T size;
    UINT encoding;
};
struct DxcBytes : IUnknown {
    virtual LPVOID STDMETHODCALLTYPE GetBufferPointer() = 0;
    virtual SIZE_T STDMETHODCALLTYPE GetBufferSize() = 0;
};
struct DxcLetters : DxcBytes {
    virtual HRESULT STDMETHODCALLTYPE GetEncoding(BOOL *known, UINT32 *page) = 0;
    virtual LPCSTR STDMETHODCALLTYPE GetStringPointer() = 0;
    virtual SIZE_T STDMETHODCALLTYPE GetStringLength() = 0;
};
struct DxcOutcome : IUnknown {
    virtual HRESULT STDMETHODCALLTYPE GetStatus(HRESULT *status) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetResult(DxcBytes **result) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetErrorBuffer(DxcBytes **errors) = 0;
    virtual BOOL STDMETHODCALLTYPE HasOutput(int kind) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetOutput(int kind, REFIID iid, void **object, IUnknown **name) = 0;
    virtual UINT32 STDMETHODCALLTYPE GetNumOutputs() = 0;
    virtual int STDMETHODCALLTYPE GetOutputByIndex(UINT32 index) = 0;
    virtual int STDMETHODCALLTYPE PrimaryOutput() = 0;
};
struct DxcCompiler : IUnknown {
    virtual HRESULT STDMETHODCALLTYPE Compile(const DxcText *source, LPCWSTR *arguments, UINT32 count, IUnknown *includes, REFIID iid, LPVOID *result) = 0;
    virtual HRESULT STDMETHODCALLTYPE Disassemble(const DxcText *object, REFIID iid, LPVOID *result) = 0;
};
constexpr GUID kDxcCompilerClass{0x73E22D93, 0xE6CE, 0x47F3, {0xB5, 0xBF, 0xF0, 0x66, 0x4F, 0x39, 0xC1, 0xB0}};
constexpr GUID kDxcCompiler3{0x228B4687, 0x5A6A, 0x4730, {0x90, 0x0C, 0x97, 0x02, 0xB2, 0x20, 0x3F, 0x54}};
constexpr GUID kDxcResult{0x58346CDA, 0xDDE7, 0x4497, {0x94, 0x61, 0x6F, 0x87, 0xAF, 0x5E, 0x06, 0x59}};
constexpr GUID kDxcOperationResult{0xCEDB484A, 0xD4E9, 0x445A, {0xB9, 0x91, 0xCA, 0x21, 0xCA, 0x15, 0x7D, 0xC2}};
constexpr GUID kDxcBlob{0x8BA5FB08, 0x5195, 0x40E2, {0xAC, 0x58, 0x0D, 0x98, 0x9C, 0x3A, 0x01, 0x02}};
constexpr GUID kDxcBlobEncoding{0x7241D424, 0x2646, 0x4191, {0x97, 0xC0, 0x98, 0xE9, 0x6E, 0x42, 0xFC, 0x68}};
constexpr GUID kDxcBlobUtf8{0x3DA636C9, 0xBA71, 0x4024, {0xA3, 0x01, 0x30, 0xCB, 0xF1, 0x25, 0x30, 0x5B}};
constexpr GUID kAnyObject{0, 0, 0, {0xC0, 0, 0, 0, 0, 0, 0, 0x46}};
constexpr int kDxcObject = 1, kDxcErrors = 2;
bool same(REFIID a, const GUID &b) { return std::memcmp(&a, &b, sizeof b) == 0; }

template <typename Base>
struct Counted : Base {
    std::atomic<ULONG> count{1};
    virtual ~Counted() = default;
    virtual bool is(REFIID iid) const = 0;
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void **out) override {
        if (!out) return E_POINTER;
        *out = nullptr;
        if (!same(iid, kAnyObject) && !is(iid)) return E_NOINTERFACE;
        *out = static_cast<Base *>(this);
        this->AddRef();
        return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++count; }
    ULONG STDMETHODCALLTYPE Release() override {
        const ULONG left = --count;
        if (!left) delete this;
        return left;
    }
};

struct KeptBytes final : Counted<DxcBytes> {
    std::string bytes;
    explicit KeptBytes(std::string b) : bytes(std::move(b)) {}
    bool is(REFIID iid) const override { return same(iid, kDxcBlob); }
    LPVOID STDMETHODCALLTYPE GetBufferPointer() override { return bytes.data(); }
    SIZE_T STDMETHODCALLTYPE GetBufferSize() override { return bytes.size(); }
};
// The compiler's complaints: none.
struct NoErrors final : Counted<DxcLetters> {
    bool is(REFIID iid) const override { return same(iid, kDxcBlobUtf8) || same(iid, kDxcBlobEncoding) || same(iid, kDxcBlob); }
    LPVOID STDMETHODCALLTYPE GetBufferPointer() override { return const_cast<char *>(""); }
    SIZE_T STDMETHODCALLTYPE GetBufferSize() override { return 1; }
    HRESULT STDMETHODCALLTYPE GetEncoding(BOOL *known, UINT32 *page) override { return *known = TRUE, *page = CP_UTF8, S_OK; }
    LPCSTR STDMETHODCALLTYPE GetStringPointer() override { return ""; }
    SIZE_T STDMETHODCALLTYPE GetStringLength() override { return 0; }
};
// What the compiler would answer when all went well: the shader, and no complaints.
struct KeptOutcome final : Counted<DxcOutcome> {
    std::string bytes;
    explicit KeptOutcome(std::string b) : bytes(std::move(b)) {}
    bool is(REFIID iid) const override { return same(iid, kDxcResult) || same(iid, kDxcOperationResult); }
    HRESULT STDMETHODCALLTYPE GetStatus(HRESULT *status) override { return *status = S_OK, S_OK; }
    HRESULT STDMETHODCALLTYPE GetResult(DxcBytes **result) override { return *result = new KeptBytes(bytes), S_OK; }
    HRESULT STDMETHODCALLTYPE GetErrorBuffer(DxcBytes **errors) override { return *errors = new NoErrors, S_OK; }
    BOOL STDMETHODCALLTYPE HasOutput(int kind) override { return kind == kDxcObject || kind == kDxcErrors; }
    HRESULT STDMETHODCALLTYPE GetOutput(int kind, REFIID iid, void **object, IUnknown **name) override {
        if (name) *name = nullptr;
        if (object) *object = nullptr;
        if ((kind != kDxcObject && kind != kDxcErrors) || !object) return E_INVALIDARG;
        DxcBytes *b = kind == kDxcObject ? static_cast<DxcBytes *>(new KeptBytes(bytes)) : new NoErrors;
        const HRESULT r = b->QueryInterface(iid, object);
        b->Release();
        return r;
    }
    UINT32 STDMETHODCALLTYPE GetNumOutputs() override { return 2; }
    int STDMETHODCALLTYPE GetOutputByIndex(UINT32 i) override { return i ? kDxcErrors : kDxcObject; }
    int STDMETHODCALLTYPE PrimaryOutput() override { return kDxcObject; }
};

// The file: a line that says what it is and for which compiler, then for each shader its key (two hashes of what was
// asked), its length, a hash of it, and the bytes. Anything that does not fit is left out, and compiled again.
struct ShaderKey {
    std::uint64_t a, b;
    bool operator==(const ShaderKey &o) const { return a == o.a && b == o.b; }
};
struct ShaderKeyHash {
    std::size_t operator()(const ShaderKey &k) const { return static_cast<std::size_t>(k.a); }
};
std::mutex g_shader_mutex;
std::unordered_map<ShaderKey, std::string, ShaderKeyHash> g_shader_kept;
std::unordered_set<ShaderKey, ShaderKeyHash> g_shader_used;
std::string g_shader_head;           // empty: no file
std::wstring g_shader_path;
bool g_shader_fresh = false;         // something the file does not have yet

std::uint64_t shader_hash(std::uint64_t h, const void *data, std::size_t size) {
    const auto *p = static_cast<const std::uint8_t *>(data);
    for (std::size_t i = 0; i < size; ++i) h = (h ^ p[i]) * 0x100000001B3ull;
    return h ^ (h >> 29);
}

// `compiler`: the real dxcompiler.dll. Another version of it, or of this program's way of keeping things, starts anew.
void shader_file_open(const std::wstring &compiler) {
    const char *wanted = std::getenv("PS2_SHADER_CACHE");
    const std::string settings = ps2::settings::file_path();
    if ((wanted && std::atoi(wanted) == 0) || settings.empty()) return;
    WIN32_FILE_ATTRIBUTE_DATA about{};
    GetFileAttributesExW(compiler.c_str(), GetFileExInfoStandard, &about);
    g_shader_head = "DW3XL shaders 1 " + std::to_string(about.nFileSizeLow) + " " + std::to_string(about.ftLastWriteTime.dwLowDateTime) + "\n";
    g_shader_path = (std::filesystem::path(settings).parent_path() / L"shader_cache.bin").wstring();
    std::ifstream in(std::filesystem::path(g_shader_path), std::ios::binary);
    const std::string all((std::istreambuf_iterator<char>(in)), {});
    if (all.compare(0, g_shader_head.size(), g_shader_head) != 0) return;
    for (std::size_t at = g_shader_head.size(); at + 32 <= all.size();) {
        std::uint64_t h[4];
        std::memcpy(h, all.data() + at, 32);
        at += 32;
        if (h[2] > all.size() - at || shader_hash(1, all.data() + at, h[2]) != h[3]) break;
        g_shader_kept[{h[0], h[1]}] = all.substr(at, h[2]);
        at += h[2];
    }
}

// Only what this start asked for is kept: other resolutions and older versions do not pile up without end, but a few
// of them may stay, for going back and forth.
void shader_file_save() {
    std::lock_guard<std::mutex> lock(g_shader_mutex);
    if (!g_shader_fresh || g_shader_head.empty()) return;
    g_shader_fresh = false;
    std::string all = g_shader_head;
    const auto add = [&](const ShaderKey &key, const std::string &bytes) {
        const std::uint64_t h[4] = {key.a, key.b, bytes.size(), shader_hash(1, bytes.data(), bytes.size())};
        all.append(reinterpret_cast<const char *>(h), 32).append(bytes);
    };
    for (const auto &[key, bytes] : g_shader_kept)
        if (g_shader_used.count(key)) add(key, bytes);
    for (const auto &[key, bytes] : g_shader_kept)
        if (!g_shader_used.count(key) && all.size() < (16u << 20)) add(key, bytes);
    // (whole, or not there)
    const std::filesystem::path path(g_shader_path), part(g_shader_path + L".new");
    std::error_code error;
    {
        std::ofstream out(part, std::ios::binary | std::ios::trunc);
        out.write(all.data(), static_cast<std::streamsize>(all.size()));
        if (!out) return;
    }
    std::filesystem::rename(part, path, error);
    if (error) std::filesystem::remove(part, error);
}

struct KeepingCompiler final : Counted<DxcCompiler> {
    DxcCompiler *real;
    explicit KeepingCompiler(DxcCompiler *r) : real(r) {}
    ~KeepingCompiler() override { real->Release(); }
    bool is(REFIID iid) const override { return same(iid, kDxcCompiler3); }
    HRESULT STDMETHODCALLTYPE Compile(const DxcText *source, LPCWSTR *arguments, UINT32 count, IUnknown *includes, REFIID iid, LPVOID *result) override {
        ShaderKey key{0xCBF29CE484222325ull, 0x9E3779B97F4A7C15ull};
        const auto mix = [&key](const void *data, std::size_t size) {
            key.a = shader_hash(key.a, data, size);
            key.b = shader_hash(key.b + size, data, size) * 0xFF51AFD7ED558CCDull;
        };
        mix(source->data, source->size);
        for (UINT32 i = 0; i < count; ++i) mix(arguments[i], (std::wcslen(arguments[i]) + 1) * sizeof(wchar_t));
        {
            std::lock_guard<std::mutex> lock(g_shader_mutex);
            if (const auto it = g_shader_kept.find(key); it != g_shader_kept.end() && result) {
                g_shader_used.insert(key);
                KeptOutcome *kept = new KeptOutcome(it->second);
                const HRESULT r = kept->QueryInterface(iid, result);
                kept->Release();
                if (SUCCEEDED(r)) {
                    ++g_shader_hits;
                    return r;
                }
            }
        }
        const HRESULT r = real->Compile(source, arguments, count, includes, iid, result);
        ++g_shader_misses;
        if (FAILED(r) || !result || !*result || !same(iid, kDxcResult)) return r;
        auto *outcome = static_cast<DxcOutcome *>(*result);
        HRESULT status = E_FAIL;
        DxcBytes *made = nullptr;
        if (SUCCEEDED(outcome->GetStatus(&status)) && SUCCEEDED(status) && SUCCEEDED(outcome->GetResult(&made)) && made) {
            std::lock_guard<std::mutex> lock(g_shader_mutex);
            g_shader_kept[key].assign(static_cast<const char *>(made->GetBufferPointer()), made->GetBufferSize());
            g_shader_used.insert(key);
            g_shader_fresh = true;
        }
        if (made) made->Release();
        return r;
    }
    HRESULT STDMETHODCALLTYPE Disassemble(const DxcText *object, REFIID iid, LPVOID *result) override { return real->Disassemble(object, iid, result); }
};

std::wstring g_real_compiler;

// The path to give the graphics library for the compiler at `real`: this program's, or `real` itself without the file.
std::string shader_compiler_path(const std::wstring &real) {
    wchar_t own[1024] = {};
    const DWORD n = GetModuleFileNameW(nullptr, own, 1024);
    if (g_shader_head.empty()) shader_file_open(real);
    if (g_shader_head.empty() || !n || n >= 1024 || !GetProcAddress(GetModuleHandleW(nullptr), "DxcCreateInstance")) return utf8(real);
    g_real_compiler = real;
    return utf8(own);
}

HRESULT create_compiler(REFCLSID what, REFIID iid, LPVOID *out) {
    static const auto real = [] {
        const HMODULE m = LoadLibraryW(g_real_compiler.c_str());
        return m ? reinterpret_cast<HRESULT(STDAPICALLTYPE *)(REFCLSID, REFIID, LPVOID *)>(reinterpret_cast<void *>(GetProcAddress(m, "DxcCreateInstance"))) : nullptr;
    }();
    if (!real) return E_FAIL;
    const HRESULT r = real(what, iid, out);
    if (SUCCEEDED(r) && same(what, kDxcCompilerClass) && same(iid, kDxcCompiler3)) *out = static_cast<DxcCompiler *>(new KeepingCompiler(static_cast<DxcCompiler *>(*out)));
    return r;
}

#else
void shader_file_save() {}
#endif
