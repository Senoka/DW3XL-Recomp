#include "window.hpp"
#include "install.hpp"
#include "options.hpp"
#include "resource.h"

#include <windows.h>
#include <windowsx.h>
#include <d2d1.h>
#include <dwmapi.h>
#include <dwrite_1.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <wincodec.h>
#include <wrl/client.h>
#include <xinput.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cwctype>
#include <map>
#include <memory>
#include <mutex>
#include <random>
#include <thread>

namespace window {

namespace {

namespace fs = std::filesystem;
using Microsoft::WRL::ComPtr;
using D2D1::ColorF;
using D2D1::Point2F;
using D2D1::RectF;
using Rect = D2D1_RECT_F;
using Color = D2D1_COLOR_F;

constexpr float kW = 1120, kH = 680;     // the page, in its own units; everything is scaled from here
constexpr float kLeft = 64;
constexpr UINT kChecked = WM_APP + 1, kEnded = WM_APP + 2, kStarted = WM_APP + 3, kSearched = WM_APP + 4, kInstalled = WM_APP + 5, kBuilt = WM_APP + 6;
const wchar_t *const kClass = L"DW3XLSetupWindow", *const kTitle = L"Dynasty Warriors 3 Xtreme Legends";

Color hue(unsigned rgb, float a = 1.0f) { return ColorF(rgb, a); }
constexpr unsigned kInk = 0x07131C, kCream = 0xFCF1D6, kPale = 0xBFD0D0, kDim = 0x8BA3A8, kGold = 0xE3B565, kGood = 0x7FDDB8, kBad = 0xFF9A83;

enum class Page { Home, Discs, Options, Controls, Stopped };
enum Id { kNothing, kPlay, kDiscs, kOptions, kControls, kSaves, kShortcut, kBack, kChooseXl, kChooseDw3, kRemoveDw3, kOpenLog, kCopy, kMinimize, kClose, kInstall, kFolder, kBuild, kRow = 100, kLess = 200, kMore = 300 };

struct Item {
    int id;
    Rect box;
};

enum class State { Empty, Checking, Good, Bad };
struct Slot {
    State state = State::Empty;
    fs::path path;
    std::string note;
    bool by_itself = false;  // found by the search, not chosen
};

struct Ember {
    float x, y, vx, vy, age, life, size;
};

bool inside(const Rect &r, float x, float y) { return x >= r.left && x < r.right && y >= r.top && y < r.bottom; }
float ease(float t) { return t * t * (3 - 2 * t); }

class Window;
Window *g_window = nullptr;

class Window {
public:
    Window(const setup::Places &places, const Start &start) : places_(places), start_(start) {
        CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic_));
        D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, factory_.GetAddressOf());
        DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), reinterpret_cast<IUnknown **>(write_.GetAddressOf()));
        BOOL moves = TRUE;
        SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &moves, 0);
        moving_ = moves;
        choices_ = setup::load_choices(places_);
        options_ = options::rows(setup::load_values(places_.game / L"settings.default.ini"));
        broken_ = setup::package_problem(places_);
        wanted_ = setup::wanted_program(places_);
        made_ = broken_.empty() && setup::ready(places_);
        read_torches();
        std::error_code error;
        install_ = !fs::exists(places_.game, error) && install::has_package();
        if (install_) folder_ = install::usual_folder();
    }
    // The game was installed from the one-file download: what to open now.
    fs::path installed;

    ~Window() {
        stop_ = true;
        if (search_.joinable()) search_.join();
        if (check_.joinable()) check_.join();
        if (game_.joinable()) game_.detach();
        if (unpack_.joinable()) unpack_.join();
        if (build_.joinable()) build_.join();
    }

    int run() {
        WNDCLASSEXW c{sizeof c};
        c.style = CS_DBLCLKS;
        c.lpfnWndProc = [](HWND h, UINT m, WPARAM w, LPARAM l) -> LRESULT { return g_window ? g_window->message(h, m, w, l) : DefWindowProcW(h, m, w, l); };
        c.hInstance = GetModuleHandleW(nullptr);
        c.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        c.hIcon = LoadIconW(c.hInstance, MAKEINTRESOURCEW(IDI_SEAL));
        c.lpszClassName = kClass;
        c.hbrBackground = CreateSolidBrush(RGB(7, 19, 28));
        RegisterClassExW(&c);
        g_window = this;

        // On the screen the mouse is on; whole screen when a launcher is in its couch mode.
        POINT mouse;
        GetCursorPos(&mouse);
        const HMONITOR screen = MonitorFromPoint(mouse, MONITOR_DEFAULTTOPRIMARY);
        MONITORINFO info{sizeof info};
        GetMonitorInfoW(screen, &info);
        wchar_t mode[32] = {};
        GetEnvironmentVariableW(L"RECOMPLAUNCHER_MODE", mode, 32);
        couch_ = std::wstring(mode) == L"bigpicture";
        hwnd_ = CreateWindowExW(WS_EX_APPWINDOW, kClass, kTitle, WS_POPUP | WS_SYSMENU | WS_MINIMIZEBOX, info.rcWork.left, info.rcWork.top, 100, 100, nullptr, nullptr, c.hInstance, nullptr);
        if (!hwnd_) return 1;
        fit(info, GetDpiForWindow(hwnd_));
        const DWORD round = 2;
        DwmSetWindowAttribute(hwnd_, 33 /* DWMWA_WINDOW_CORNER_PREFERENCE */, &round, sizeof round);
        const MARGINS edge{0, 0, 1, 0};
        DwmExtendFrameIntoClientArea(hwnd_, &edge);
        RegisterDragDrop(hwnd_, &drop_);

        begin();
        const bool behind = GetEnvironmentVariableW(L"DW3XL_WINDOW_BACK", nullptr, 0) != 0;  // (tests: not in the way)
        if (behind) SetWindowPos(hwnd_, HWND_BOTTOM, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
        else {
            ShowWindow(hwnd_, SW_SHOW);
            SetForegroundWindow(hwnd_);
        }
        MSG m;
        for (;;) {
            while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) {
                if (m.message == WM_QUIT) {
                    RevokeDragDrop(hwnd_);
                    g_window = nullptr;
                    return static_cast<int>(m.wParam);
                }
                TranslateMessage(&m);
                DispatchMessageW(&m);
            }
            const bool seen = IsWindowVisible(hwnd_) && !IsIconic(hwnd_);
            if (seen) pad();
            // Everything moves while the window is in front; behind others it only draws what changed.
            if (seen && (dirty_ || busy() || (moving_ && (GetForegroundWindow() == hwnd_ || behind)))) paint();
            else MsgWaitForMultipleObjects(0, nullptr, FALSE, seen ? 60 : 250, QS_ALLINPUT);
        }
    }

    int picture(const std::wstring &name, const fs::path &file, float scale) {
        const UINT w = static_cast<UINT>(kW * scale), h = static_cast<UINT>(kH * scale);
        ComPtr<IWICBitmap> bitmap;
        if (!wic_ || FAILED(wic_->CreateBitmap(w, h, GUID_WICPixelFormat32bppPBGRA, WICBitmapCacheOnLoad, &bitmap))) return 1;
        ComPtr<ID2D1RenderTarget> target;
        if (FAILED(factory_->CreateWicBitmapRenderTarget(bitmap.Get(), D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_DEFAULT, D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 96, 96), &target))) return 1;
        width_ = static_cast<float>(w);
        height_ = static_cast<float>(h);
        values_ = setup::load_values(places_.settings);
        if (values_.empty()) values_ = setup::load_values(places_.game / L"settings.default.ini");
        Slot good{State::Good, L"D:\\PS2 Games\\Dynasty Warriors 3 - Xtreme Legends (USA).iso", "", true}, second{State::Good, L"D:\\PS2 Games\\Dynasty Warriors 3 (USA) (En,Ja).chd", "", true};
        if (name == L"home") slots_[0] = good, slots_[1] = second;
        if (name == L"discs") page_ = Page::Discs, slots_[0] = good, slots_[1] = second, searched_ = true;
        if (name == L"empty") page_ = Page::Discs, searching_ = true;
        if (name == L"checking") page_ = Page::Discs, slots_[0] = good, slots_[0].state = State::Checking;
        if (name == L"wrong") page_ = Page::Discs, slots_[0] = {State::Bad, L"D:\\PS2 Games\\Dynasty Warriors 4 (USA).iso", "This is a different disc (SLUS-20653). The game needs Dynasty Warriors 3: Xtreme Legends (USA, SLUS-20617).", false}, searched_ = true;
        if (name == L"drop") page_ = Page::Discs, dragging_ = true;
        if (name == L"options") page_ = Page::Options, focus_ = kRow, slots_[0] = good;
        if (name == L"controls") page_ = Page::Controls;
        if (name == L"stopped") page_ = Page::Stopped, stopped_ = "The game stopped with an error (3221225477).", log_ = {"[gpu] adapter: Example Graphics (D3D12)", "[window] presenting through WebGPU", "[speed] frame 5400 60.0 fps", "exception 0xC0000005 at ps2run+0x1234"};
        made_ = true;
        if (name == L"building") page_ = Page::Discs, slots_[0] = good, slots_[1] = second, building_ = true, build_part_ = 0.42f, build_text_ = "Building the game, about 3 minutes left";
        if (name == L"install" || name == L"installing") install_ = true, folder_ = L"C:\\Users\\You\\AppData\\Local\\Programs\\Dynasty Warriors 3 Xtreme Legends", installing_ = name == L"installing", part_ = 0.6f;
        old_page_ = page_;
        for (int i = 0; i < 240; ++i) step(1.0f / 60);  // (the sparks are under way)
        if (!make(target.Get())) return 1;
        target->BeginDraw();
        draw(target.Get());
        if (FAILED(target->EndDraw())) return 1;
        ComPtr<IWICStream> stream;
        ComPtr<IWICBitmapEncoder> encoder;
        ComPtr<IWICBitmapFrameEncode> frame;
        WICPixelFormatGUID format = GUID_WICPixelFormat24bppBGR;
        ComPtr<IWICFormatConverter> plain;
        wic_->CreateFormatConverter(&plain);
        plain->Initialize(bitmap.Get(), format, WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom);
        wic_->CreateStream(&stream);
        const bool good_file = SUCCEEDED(stream->InitializeFromFilename(file.c_str(), GENERIC_WRITE)) && SUCCEEDED(wic_->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder))
            && SUCCEEDED(encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache)) && SUCCEEDED(encoder->CreateNewFrame(&frame, nullptr)) && SUCCEEDED(frame->Initialize(nullptr)) && SUCCEEDED(frame->SetSize(w, h))
            && SUCCEEDED(frame->SetPixelFormat(&format)) && SUCCEEDED(frame->WriteSource(plain.Get(), nullptr)) && SUCCEEDED(frame->Commit()) && SUCCEEDED(encoder->Commit());
        return good_file ? 0 : 1;
    }

private:
    // --- what is going on -------------------------------------------------------------------------
    setup::Places places_;
    Start start_;
    setup::Choices choices_;
    setup::Values values_;
    std::vector<options::Row> options_;
    std::string broken_, wanted_, stopped_, notice_, install_problem_;
    std::vector<std::string> log_;
    Slot slots_[2];                 // Xtreme Legends, Dynasty Warriors 3
    bool both_ = false;             // the first image holds both games
    std::vector<std::uint8_t> program_;
    bool install_ = false, installing_ = false;
    // Making the game: from the first good disc on, by itself.
    bool made_ = false, building_ = false;
    std::atomic<float> build_part_{0};
    std::string build_text_, build_problem_;  // (mutex_)
    discs::Disc source_;
    std::thread build_;
    fs::path folder_;
    std::atomic<float> part_{0};
    std::thread unpack_;
    bool searching_ = false, searched_ = false, playing_ = false, shortcut_ = false;
    std::atomic<bool> stop_{false};
    std::thread search_, check_, game_;

    struct Job {
        fs::path path;
        int slot;         // where the player put it; -1: wherever it belongs
        bool by_itself;
    };
    struct Result {
        Job job;
        discs::Disc disc;
    };
    std::mutex mutex_;
    std::vector<Job> jobs_;
    std::vector<Result> results_;
    bool checking_ = false;

    // --- the window -------------------------------------------------------------------------------
    HWND hwnd_ = nullptr;
    float width_ = kW, height_ = kH;    // in pixels
    bool couch_ = false, moving_ = true, dirty_ = true, dragging_ = false, keys_ = false;
    Page page_ = Page::Home, old_page_ = Page::Home;
    float turn_ = 1;                    // 0 to 1: from the old page to this one
    std::vector<Item> items_;
    std::map<int, float> glow_;         // how lit each item is
    int hot_ = 0, down_ = 0, focus_ = 0;
    float mouse_x_ = kW / 2, mouse_y_ = kH / 2, look_x_ = 0, look_y_ = 0;
    double time_ = 0;
    ULONGLONG last_ = 0, drawn_ = 0;
    std::vector<Ember> embers_;
    struct Torch {
        float x, y, size;
    };
    std::vector<Torch> torches_;
    std::mt19937 random_{7};

    // --- drawing ----------------------------------------------------------------------------------
    ComPtr<ID2D1Factory> factory_;
    ComPtr<IDWriteFactory> write_;
    ComPtr<IWICImagingFactory> wic_;
    ComPtr<ID2D1HwndRenderTarget> screen_;
    ID2D1RenderTarget *t_ = nullptr;
    ComPtr<ID2D1SolidColorBrush> brush_;
    ComPtr<ID2D1Bitmap> sky_, hills_, army_, mist_, seal_, flare_;
    std::map<std::pair<int, int>, ComPtr<IDWriteTextFormat>> formats_;
    ComPtr<ID2D1StrokeStyle> dashes_, round_;
    ComPtr<IDWriteRenderingParams> smooth_;
    float alpha_ = 1;                   // of what is drawn now (pages fade into each other)

    enum Font { kTitleFont, kText, kStrong, kSmall, kMono };

    // --- files dragged over the window --------------------------------------------------------------
    struct FileDrop : IDropTarget {
        HRESULT __stdcall QueryInterface(REFIID id, void **out) override {
            if (id == IID_IUnknown || id == IID_IDropTarget) {
                *out = static_cast<IDropTarget *>(this);
                return S_OK;
            }
            *out = nullptr;
            return E_NOINTERFACE;
        }
        ULONG __stdcall AddRef() override { return 1; }
        ULONG __stdcall Release() override { return 1; }
        static bool files(IDataObject *data) {
            FORMATETC f{CF_HDROP, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
            return data->QueryGetData(&f) == S_OK;
        }
        HRESULT __stdcall DragEnter(IDataObject *data, DWORD, POINTL, DWORD *effect) override {
            good = files(data) && g_window && !g_window->playing_ && g_window->broken_.empty();
            *effect = good ? DROPEFFECT_COPY : DROPEFFECT_NONE;
            if (good) {
                g_window->dragging_ = true;
                g_window->go(Page::Discs);
            }
            return S_OK;
        }
        HRESULT __stdcall DragOver(DWORD, POINTL at, DWORD *effect) override {
            *effect = good ? DROPEFFECT_COPY : DROPEFFECT_NONE;
            if (g_window) g_window->drag_at(at);
            return S_OK;
        }
        HRESULT __stdcall DragLeave() override {
            if (g_window) g_window->dragging_ = false, g_window->dirty_ = true;
            return S_OK;
        }
        HRESULT take(IDataObject *data, POINTL at) {
            FORMATETC f{CF_HDROP, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
            STGMEDIUM medium{};
            if (!good || !g_window || FAILED(data->GetData(&f, &medium))) return S_OK;
            std::vector<fs::path> paths;
            const auto drop = static_cast<HDROP>(medium.hGlobal);
            for (UINT i = 0, n = DragQueryFileW(drop, 0xFFFFFFFF, nullptr, 0); i < n; ++i) {
                wchar_t text[32768];
                if (DragQueryFileW(drop, i, text, 32768)) paths.emplace_back(text);
            }
            ReleaseStgMedium(&medium);
            g_window->drag_at(at);
            g_window->dropped(paths);
            return S_OK;
        }
        HRESULT __stdcall Drop(IDataObject *data, DWORD, POINTL at, DWORD *effect) override {
            *effect = good ? DROPEFFECT_COPY : DROPEFFECT_NONE;
            const HRESULT result = take(data, at);
            if (g_window) g_window->dragging_ = false, g_window->dirty_ = true;
            return result;
        }
        bool good = false;
    } drop_;
    friend struct FileDrop;
    int drag_slot_ = -1;

    void drag_at(POINTL at) {
        POINT p{at.x, at.y};
        ScreenToClient(hwnd_, &p);
        const auto [x, y] = page_point(static_cast<float>(p.x), static_cast<float>(p.y));
        drag_slot_ = -1;
        for (int i = 0; i < 2; ++i)
            if (inside(card(i), x, y)) drag_slot_ = i;
        dirty_ = true;
    }

    void dropped(const std::vector<fs::path> &paths) {
        std::error_code error;
        std::vector<fs::path> files;
        for (const fs::path &path : paths) {
            if (!fs::is_directory(path, error)) {
                files.push_back(path);
                continue;
            }
            for (auto it = fs::recursive_directory_iterator(path, fs::directory_options::skip_permission_denied, error); it != fs::recursive_directory_iterator(); it.increment(error)) {
                if (error) break;
                if (it.depth() > 2) it.disable_recursion_pending();
                std::wstring e = it->path().extension().wstring();
                for (wchar_t &c : e) c = static_cast<wchar_t>(std::towlower(c));
                if (e == L".iso" || e == L".chd") files.push_back(it->path());
            }
        }
        const bool one = files.size() == 1;
        for (const fs::path &file : files) offer(file, one ? drag_slot_ : -1, !one);
        if (files.empty() && !paths.empty()) slots_[0].state == State::Good ? (void)0 : (void)(slots_[0] = {State::Bad, paths[0], "There is no .iso or .chd in that folder.", false});
    }

    // --- the discs --------------------------------------------------------------------------------
    void begin() {
        if (install_) return;
        values_ = setup::load_values(places_.settings);
        if (values_.empty()) values_ = setup::load_values(places_.game / L"settings.default.ini");
        if (!start_.problem.empty()) stop(start_.problem);
        std::error_code error;
        bool known = false;
        for (const auto &[path, slot] : {std::pair{choices_.game, 0}, std::pair{choices_.original, 1}}) {
            if (path.empty()) continue;
            if (fs::exists(path, error)) {
                offer(path, slot, false);
                known = known || slot == 0;
            } else {
                slots_[slot] = {State::Bad, path, "This file is not there any more. Choose it again.", false};
            }
        }
        for (const fs::path &path : start_.dropped) offer(path, -1, false);
        if (page_ == Page::Home && (!known || slots_[1].state == State::Bad || !start_.dropped.empty())) page_ = old_page_ = Page::Discs;
        if (!known && start_.dropped.empty() && broken_.empty()) {
            searching_ = true;
            search_ = std::thread([this] {
                discs::search(places_.root, stop_, [this](const fs::path &path) { offer(path, -1, true); });
                PostMessageW(hwnd_, kSearched, 0, 0);
            });
        }
    }

    // Reads the image on another thread and puts it where it belongs.
    void offer(const fs::path &path, int slot, bool by_itself) {
        if (!broken_.empty()) return;
        if (!by_itself) {
            // In the box it was put in; else in the first one that has nothing good.
            notice_.clear();
            for (int i = std::max(slot, 0); i < (slot < 0 ? 2 : slot + 1); ++i)
                if (slot >= 0 || slots_[i].state == State::Empty || slots_[i].state == State::Bad) {
                    slots_[i] = {State::Checking, path, "", false};
                    break;
                }
        }
        std::lock_guard<std::mutex> lock(mutex_);
        jobs_.push_back({path, slot, by_itself});
        dirty_ = true;
        if (checking_) return;
        checking_ = true;
        if (check_.joinable()) check_.join();
        check_ = std::thread([this] {
            for (;;) {
                Job job;
                {
                    std::lock_guard<std::mutex> guard(mutex_);
                    if (jobs_.empty() || stop_) {
                        checking_ = false;
                        return;
                    }
                    job = jobs_.front();
                    jobs_.erase(jobs_.begin());
                }
                const ULONGLONG from = GetTickCount64();
                Result r{job, discs::read(job.path, wanted_)};
                // (long enough to be seen when the player chose it)
                if (const ULONGLONG took = GetTickCount64() - from; !job.by_itself && took < 350) Sleep(static_cast<DWORD>(350 - took));
                {
                    std::lock_guard<std::mutex> guard(mutex_);
                    results_.push_back(std::move(r));
                }
                PostMessageW(hwnd_, kChecked, 0, 0);
            }
        });
    }

    void take_results() {
        std::vector<Result> all;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            all.swap(results_);
        }
        for (Result &r : all) {
            const Job &job = r.job;
            const auto put = [&](int slot, State state, const std::string &note) { slots_[slot] = {state, job.path, note, job.by_itself}; };
            // The box that showed the wheel for this file goes back to empty when the file belongs elsewhere.
            const auto clear = [&](int keep) {
                for (int i = 0; i < 2; ++i)
                    if (i != keep && slots_[i].state == State::Checking && slots_[i].path == job.path) slots_[i] = {};
            };
            using discs::Kind;
            if (!r.disc.program.empty() && source_.program.empty()) source_ = r.disc;  // (the same bytes on every good disc)
            if (r.disc.kind == Kind::Xl || r.disc.kind == Kind::Both) {
                const bool have = slots_[0].state == State::Good;
                const bool better = r.disc.kind == Kind::Both && !both_ && slots_[1].state != State::Good;
                if (job.slot == 1 && r.disc.kind == Kind::Xl) {
                    clear(-1);
                    if (!have) put(0, State::Good, ""), both_ = false;
                    else put(1, State::Bad, "That is the Xtreme Legends disc again. Choose the one of Dynasty Warriors 3 (USA, SLUS-20277).");
                } else if (!job.by_itself || !have || better) {
                    clear(0);
                    put(0, State::Good, "");
                    both_ = r.disc.kind == Kind::Both;
                }
            } else if (r.disc.kind == Kind::Dw3) {
                if (!job.by_itself || slots_[1].state != State::Good) {
                    clear(1);
                    put(1, State::Good, "");
                }
            } else if (!job.by_itself) {
                if (job.slot < 0 && slots_[0].state == State::Good && slots_[0].path != job.path) {
                    clear(-1);  // the game is there already: a word beside Play is enough
                    notice_ = setup::narrow(job.path.filename().wstring()) + ": " + r.disc.problem;
                } else {
                    const int slot = std::max(job.slot, 0);
                    clear(slot);
                    put(slot, State::Bad, r.disc.problem);
                }
            }
        }
        remember();
        if (page_ == Page::Home && slots_[0].state == State::Bad) go(Page::Discs);
        if (slots_[0].state == State::Good && !made_ && build_problem_.empty()) build();
        dirty_ = true;
    }

    void remember() {
        setup::Choices c = choices_;
        if (slots_[0].state == State::Good) c.game = slots_[0].path;
        if (slots_[1].state == State::Good) c.original = slots_[1].path;
        else if (slots_[1].state == State::Empty) c.original.clear();
        if (both_) c.original.clear();
        std::error_code error;
        if (c.game == choices_.game && c.original == choices_.original && (c.game.empty() || fs::exists(places_.choices, error))) return;
        choices_ = c;
        setup::save_choices(places_, choices_);
    }

    void build() {
        if (building_ || made_ || source_.program.empty()) return;
        building_ = true;
        build_problem_.clear();
        build_part_ = 0;
        dirty_ = true;
        if (build_.joinable()) build_.join();
        build_ = std::thread([this] {
            const std::string problem = setup::prepare(places_, source_, [this](double part, const std::string &text) {
                std::lock_guard<std::mutex> lock(mutex_);
                build_part_ = std::max(build_part_.load(), static_cast<float>(part));
                build_text_ = text;
            });
            {
                std::lock_guard<std::mutex> lock(mutex_);
                build_problem_ = problem;
            }
            PostMessageW(hwnd_, kBuilt, problem.empty(), 0);
        });
    }

    bool can_play() const { return broken_.empty() && made_ && !building_ && slots_[0].state == State::Good && !playing_; }

    void choose(int slot) {
        ComPtr<IFileOpenDialog> dialog;
        if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog)))) return;
        dialog->SetTitle(slot ? L"Choose your Dynasty Warriors 3 disc image" : L"Choose your Xtreme Legends disc image");
        const COMDLG_FILTERSPEC kinds[] = {{L"Disc images (.iso, .chd)", L"*.iso;*.chd"}, {L"All files", L"*.*"}};
        dialog->SetFileTypes(2, kinds);
        const fs::path &near_ = slots_[slot].path.empty() ? slots_[1 - slot].path : slots_[slot].path;
        ComPtr<IShellItem> folder, item;
        if (!near_.empty() && SUCCEEDED(SHCreateItemFromParsingName(near_.parent_path().c_str(), nullptr, IID_PPV_ARGS(&folder)))) dialog->SetFolder(folder.Get());
        if (dialog->Show(hwnd_) != S_OK || FAILED(dialog->GetResult(&item))) return;
        PWSTR text = nullptr;
        if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &text)) && text) offer(text, slot, false);
        CoTaskMemFree(text);
    }

    // --- playing ---------------------------------------------------------------------------------
    void play() {
        if (!can_play()) return;
        playing_ = true;
        dirty_ = true;
        remember();
        if (game_.joinable()) game_.join();
        game_ = std::thread([this, choices = choices_] {
            std::string problem;
            const unsigned long code = setup::play(places_, choices, {start_.more, [this] { PostMessageW(hwnd_, kStarted, 0, 0); }}, problem);
            if (code) {
                std::lock_guard<std::mutex> lock(mutex_);
                stopped_ = problem.empty() ? setup::stopped(code) : problem;
            }
            PostMessageW(hwnd_, kEnded, code, 0);
        });
    }

    void stop(const std::string &why) {
        stopped_ = why;
        log_.clear();
        if (std::FILE *f = _wfopen((places_.logs / L"play.log").c_str(), L"rb")) {
            std::string text(6000, '\0');
            _fseeki64(f, 0, SEEK_END);
            _fseeki64(f, std::max<long long>(0, _ftelli64(f) - 6000), SEEK_SET);
            text.resize(std::fread(text.data(), 1, text.size(), f));
            std::fclose(f);
            std::vector<std::string> all{""};
            for (const char c : text)
                if (c == '\n') all.emplace_back();
                else if (c != '\r') all.back() += c;
            if (!all.empty() && all.back().empty()) all.pop_back();
            log_.assign(all.size() > 9 ? all.end() - 9 : all.begin(), all.end());
        }
        go(Page::Stopped);
    }

    // --- what the buttons do ------------------------------------------------------------------------
    void go(Page page) {
        if (page == page_) return;
        old_page_ = page_;
        page_ = page;
        turn_ = moving_ ? 0.0f : 1.0f;
        focus_ = keys_ ? (page == Page::Options ? kRow : page == Page::Home ? kPlay : kBack) : 0;
        dirty_ = true;
    }

    void act(int id) {
        dirty_ = true;
        if (id >= kMore && id < kMore + 100) return change(id - kMore, 1);
        if (id >= kLess && id < kLess + 100) return change(id - kLess, -1);
        if (id >= kRow && id < kRow + 100) return change(id - kRow, 1);
        switch (id) {
        case kPlay: play(); break;
        case kInstall: start_install(); break;
        case kBuild: build(); break;
        case kFolder: choose_folder(); break;
        case kDiscs: go(Page::Discs); break;
        case kOptions: go(Page::Options); break;
        case kControls: go(Page::Controls); break;
        case kBack: go(slots_[0].state == State::Good || !broken_.empty() ? Page::Home : Page::Discs); break;
        case kChooseXl: choose(0); break;
        case kChooseDw3: choose(1); break;
        case kRemoveDw3:
            slots_[1] = {};
            remember();
            break;
        case kSaves: open(places_.saves); break;
        case kOpenLog: open(places_.logs / L"play.log"); break;
        case kCopy: copy(); break;
        case kShortcut: shortcut(); break;
        case kMinimize: ShowWindow(hwnd_, SW_MINIMIZE); break;
        case kClose: PostMessageW(hwnd_, WM_CLOSE, 0, 0); break;
        default: break;
        }
    }

    void change(int row, int by) {
        if (row < 0 || row >= static_cast<int>(options_.size())) return;
        const options::Row &r = options_[row];
        setup::Values now = values_;
        if (!now.contains("full_screen")) now["full_screen"] = choices_.fullscreen ? "1" : "0";   // (settings from 1.12 or older)
        const int n = static_cast<int>(r.choices.size()), at = options::current(r, now);
        const int next = at < 0 ? (by > 0 ? 0 : n - 1) : (at + by + n) % n;
        setup::Values changed = r.choices[next].values;
        if (changed.contains("full_screen") && choices_.fullscreen) {
            choices_.fullscreen = false;   // (from now on the settings say it)
            setup::save_choices(places_, choices_);
        }
        setup::prepare_folders(places_);
        for (const auto &[key, value] : changed) values_[key] = value;
        setup::save_values(places_.settings, changed);
    }

    void open(const fs::path &path) {
        std::error_code error;
        if (path == places_.saves) fs::create_directories(path, error);
        ShellExecuteW(hwnd_, L"open", path.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    }

    void copy() {
        std::string text = "Dynasty Warriors 3 Xtreme Legends\r\n" + stopped_ + "\r\n";
        for (const std::string &line : log_) text += line + "\r\n";
        const std::wstring w = setup::wide(text);
        if (!OpenClipboard(hwnd_)) return;
        EmptyClipboard();
        if (const HGLOBAL block = GlobalAlloc(GMEM_MOVEABLE, (w.size() + 1) * 2)) {
            std::memcpy(GlobalLock(block), w.c_str(), (w.size() + 1) * 2);
            GlobalUnlock(block);
            SetClipboardData(CF_UNICODETEXT, block);
        }
        CloseClipboard();
    }

    bool link_to(const KNOWNFOLDERID &where, const fs::path &program) {
        ComPtr<IShellLinkW> link;
        ComPtr<IPersistFile> file;
        PWSTR folder = nullptr;
        bool made = false;
        if (SUCCEEDED(SHGetKnownFolderPath(where, 0, nullptr, &folder)) && SUCCEEDED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&link)))) {
            link->SetPath(program.c_str());
            link->SetWorkingDirectory(program.parent_path().c_str());
            link->SetDescription(kTitle);
            if (SUCCEEDED(link.As(&file))) made = SUCCEEDED(file->Save((fs::path(folder) / (std::wstring(kTitle) + L".lnk")).c_str(), TRUE));
        }
        CoTaskMemFree(folder);
        return made;
    }
    void shortcut() {
        wchar_t self[32768];
        GetModuleFileNameW(nullptr, self, 32768);
        shortcut_ = link_to(FOLDERID_Desktop, self);
    }

    // --- the one-file download ----------------------------------------------------------------------
    void start_install() {
        if (installing_) return;
        installing_ = true;
        notice_.clear();
        part_ = 0;
        if (unpack_.joinable()) unpack_.join();
        unpack_ = std::thread([this] {
            const std::string problem = install::unpack(folder_, [this](double p) { part_ = static_cast<float>(p); });
            {
                std::lock_guard<std::mutex> lock(mutex_);
                install_problem_ = problem;
            }
            PostMessageW(hwnd_, kInstalled, problem.empty(), 0);
        });
    }
    void choose_folder() {
        ComPtr<IFileOpenDialog> dialog;
        ComPtr<IShellItem> item;
        DWORD flags = 0;
        if (installing_ || FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog)))) return;
        dialog->GetOptions(&flags);
        dialog->SetOptions(flags | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM);
        dialog->SetTitle(L"Where should the game go?");
        if (dialog->Show(hwnd_) != S_OK || FAILED(dialog->GetResult(&item))) return;
        PWSTR text = nullptr;
        if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &text)) && text) {
            std::error_code error;
            folder_ = text;  // a folder of its own, unless the game is in this one already
            if (!fs::exists(folder_ / L"game" / L"program_id.txt", error)) folder_ /= kTitle;
        }
        CoTaskMemFree(text);
    }
    void page_install() {
        heading(56, L"Everything it needs is in this one file. Nothing else to download.");
        std::error_code error;
        const bool update = fs::exists(folder_ / L"game" / L"program_id.txt", error);
        const float x = kLeft + 262;
        if (installing_) {
            const Rect bar = RectF(kLeft, 322, kLeft + 460, 336);
            text(L"Installing", RectF(kLeft, 286, kLeft + 300, 314), kText, 16, hue(kCream));
            plate(bar, 7, hue(0x061019, 0.85f), hue(kGold, 0.4f));
            plate(RectF(bar.left + 3, bar.top + 3, bar.left + 11 + (bar.right - bar.left - 14) * part_, bar.bottom - 3), 4, hue(kGold), hue(0, 0));
        } else {
            main_button(kInstall, RectF(kLeft, 298, kLeft + 236, 364), update ? L"Update" : L"Install", true);
            if (!notice_.empty()) {
                plate(RectF(x - 12, 294, x + 440, 370), 10, hue(0x061019, 0.80f), hue(0xDF6048, 0.55f));
                text(notice_, RectF(x, 302, x + 428, 368), kText, 14.5f, hue(kBad), kLeftSide, 3);
            } else {
                text(update ? L"Your saves and settings stay." : L"Needs about 1 GB, and no administrator rights.", RectF(x, 303, x + 440, 329), kText, 15.5f, hue(kCream));
                text(L"You play from your own discs: it looks for them next.", RectF(x, 331, x + 440, 357), kText, 15, hue(kPale));
            }
            const float w = text(L"Goes into " + folder_.wstring(), RectF(kLeft + 1, 384, kLeft + 640, 408), kSmall, 13.5f, hue(kPale));
            link(kFolder, kLeft + w + 16, 382, L"Change", 14);
        }
        footer(false);
    }

    // --- mouse, keys, controller --------------------------------------------------------------------
    float scale() const { return std::min(width_ / kW, height_ / kH); }
    std::pair<float, float> page_point(float x, float y) const {
        const float s = scale();
        return {(x - (width_ - kW * s) / 2) / s, (y - (height_ - kH * s) / 2) / s};
    }
    int item_at(float x, float y) const {
        for (auto it = items_.rbegin(); it != items_.rend(); ++it)
            if (inside(it->box, x, y)) return it->id;
        return 0;
    }

    void fit(const MONITORINFO &info, UINT dpi) {
        RECT box = info.rcMonitor;
        if (!couch_) {
            const RECT &work = info.rcWork;
            const float s = std::min({dpi / 96.0f, (work.right - work.left) * 0.94f / kW, (work.bottom - work.top) * 0.94f / kH});
            const int w = static_cast<int>(kW * s), h = static_cast<int>(kH * s);
            box.left = work.left + (work.right - work.left - w) / 2;
            box.top = work.top + (work.bottom - work.top - h) / 2;
            box.right = box.left + w;
            box.bottom = box.top + h;
        }
        SetWindowPos(hwnd_, nullptr, box.left, box.top, box.right - box.left, box.bottom - box.top, SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
    }

    void focus_by(int dx, int dy) {
        keys_ = true;
        dirty_ = true;
        const Item *from = nullptr;
        for (const Item &i : items_)
            if (i.id == focus_) from = &i;
        if (page_ == Page::Options && dx && focus_ >= kRow && focus_ < kRow + 100) return change(focus_ - kRow, dx);
        if (!from) {
            for (const Item &i : items_)
                if (i.id != kMinimize && i.id != kClose && !(i.id >= kLess)) {
                    focus_ = page_ == Page::Home || page_ == Page::Discs ? (can_play() ? kPlay : i.id) : i.id;
                    break;
                }
            return;
        }
        const float x = (from->box.left + from->box.right) / 2, y = (from->box.top + from->box.bottom) / 2;
        float best = 1e9f;
        int to = focus_;
        for (const Item &i : items_) {
            if (i.id == focus_ || i.id >= kLess || i.id == kMinimize || i.id == kClose) continue;
            const float ix = (i.box.left + i.box.right) / 2 - x, iy = (i.box.top + i.box.bottom) / 2 - y;
            const float along = dx ? ix * dx : iy * dy, across = std::abs(dx ? iy : ix);
            if (along < 4 || (dx && across > 40)) continue;
            if (const float d = along + across * 0.6f; d < best) best = d, to = i.id;
        }
        focus_ = to;
    }

    void press() {
        keys_ = true;
        if (!focus_) focus_by(0, 1);
        else act(focus_);
    }
    void leave() {
        keys_ = true;
        if (page_ == Page::Home || (page_ == Page::Discs && slots_[0].state != State::Good)) return;
        act(kBack);
    }

    // A controller works too: the way buttons and the left stick move, A presses, B goes back.
    void pad() {
        if (GetForegroundWindow() != hwnd_) return;
        using Get = DWORD(WINAPI *)(DWORD, XINPUT_STATE *);
        static const Get get = [] {
            HMODULE m = LoadLibraryExW(L"xinput1_4.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
            if (!m) m = LoadLibraryExW(L"xinput9_1_0.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
            return m ? reinterpret_cast<Get>(reinterpret_cast<void *>(GetProcAddress(m, "XInputGetState"))) : nullptr;
        }();
        static ULONGLONG look = 0, repeat = 0;
        static bool there[4] = {true, true, true, true};
        static WORD before = 0;
        const ULONGLONG now = GetTickCount64();
        if (!get) return;
        const bool all = now > look;  // asking for a controller that is not there takes long: once in two seconds
        if (all) look = now + 2000;
        WORD held = 0;
        for (DWORD i = 0; i < 4; ++i) {
            if (!there[i] && !all) continue;
            XINPUT_STATE s{};
            there[i] = get(i, &s) == ERROR_SUCCESS;
            if (!there[i]) continue;
            held |= s.Gamepad.wButtons;
            if (s.Gamepad.sThumbLX < -20000) held |= XINPUT_GAMEPAD_DPAD_LEFT;
            if (s.Gamepad.sThumbLX > 20000) held |= XINPUT_GAMEPAD_DPAD_RIGHT;
            if (s.Gamepad.sThumbLY > 20000) held |= XINPUT_GAMEPAD_DPAD_UP;
            if (s.Gamepad.sThumbLY < -20000) held |= XINPUT_GAMEPAD_DPAD_DOWN;
        }
        WORD fresh = held & ~before;
        const WORD ways = XINPUT_GAMEPAD_DPAD_LEFT | XINPUT_GAMEPAD_DPAD_RIGHT | XINPUT_GAMEPAD_DPAD_UP | XINPUT_GAMEPAD_DPAD_DOWN;
        if (fresh & ways) repeat = now + 380;
        else if ((held & ways) && now > repeat) fresh |= held & ways, repeat = now + 110;
        before = held;
        if (fresh & XINPUT_GAMEPAD_DPAD_LEFT) focus_by(-1, 0);
        if (fresh & XINPUT_GAMEPAD_DPAD_RIGHT) focus_by(1, 0);
        if (fresh & XINPUT_GAMEPAD_DPAD_UP) focus_by(0, -1);
        if (fresh & XINPUT_GAMEPAD_DPAD_DOWN) focus_by(0, 1);
        if (fresh & (XINPUT_GAMEPAD_A | XINPUT_GAMEPAD_START)) press();
        if (fresh & XINPUT_GAMEPAD_B) leave();
    }

    LRESULT message(HWND h, UINT m, WPARAM w, LPARAM l) {
        switch (m) {
        case WM_NCHITTEST: {
            POINT p{GET_X_LPARAM(l), GET_Y_LPARAM(l)};
            ScreenToClient(h, &p);
            const auto [x, y] = page_point(static_cast<float>(p.x), static_cast<float>(p.y));
            return !couch_ && !item_at(x, y) ? HTCAPTION : HTCLIENT;
        }
        case WM_NCMOUSEMOVE:
        case WM_MOUSEMOVE: {
            POINT p{GET_X_LPARAM(l), GET_Y_LPARAM(l)};
            if (m == WM_NCMOUSEMOVE) ScreenToClient(h, &p);
            std::tie(mouse_x_, mouse_y_) = page_point(static_cast<float>(p.x), static_cast<float>(p.y));
            const int over = item_at(mouse_x_, mouse_y_);
            if (over != hot_) hot_ = over, dirty_ = true;
            if (m == WM_MOUSEMOVE) keys_ = false;
            TRACKMOUSEEVENT t{sizeof t, static_cast<DWORD>(TME_LEAVE | (m == WM_NCMOUSEMOVE ? TME_NONCLIENT : 0)), h, 0};
            TrackMouseEvent(&t);
            break;
        }
        case WM_NCMOUSELEAVE:
        case WM_MOUSELEAVE:
            hot_ = 0;
            dirty_ = true;
            return 0;
        case WM_SETCURSOR:
            if (LOWORD(l) == HTCLIENT) {
                SetCursor(LoadCursorW(nullptr, hot_ && !(hot_ == kPlay && !can_play()) ? IDC_HAND : IDC_ARROW));
                return TRUE;
            }
            break;
        case WM_LBUTTONDOWN:
        case WM_LBUTTONDBLCLK: {
            const auto [x, y] = page_point(static_cast<float>(GET_X_LPARAM(l)), static_cast<float>(GET_Y_LPARAM(l)));
            down_ = hot_ = item_at(x, y);
            keys_ = false;
            SetCapture(h);
            dirty_ = true;
            return 0;
        }
        case WM_LBUTTONUP: {
            const auto [x, y] = page_point(static_cast<float>(GET_X_LPARAM(l)), static_cast<float>(GET_Y_LPARAM(l)));
            const int was = down_;
            down_ = 0;
            ReleaseCapture();
            dirty_ = true;
            if (was && item_at(x, y) == was) act(was);
            return 0;
        }
        case WM_NCLBUTTONDBLCLK: return 0;
        case WM_KEYDOWN:
            if (w == VK_LEFT) focus_by(-1, 0);
            else if (w == VK_RIGHT) focus_by(1, 0);
            else if (w == VK_UP || (w == VK_TAB && GetKeyState(VK_SHIFT) < 0)) focus_by(0, -1);
            else if (w == VK_DOWN || w == VK_TAB) focus_by(0, 1);
            else if (w == VK_RETURN || w == VK_SPACE) press();
            else if (w == VK_ESCAPE) leave();
            return 0;
        case WM_SIZE:
            width_ = static_cast<float>(std::max<int>(1, LOWORD(l)));
            height_ = static_cast<float>(std::max<int>(1, HIWORD(l)));
            screen_.Reset();
            dirty_ = true;
            return 0;
        case WM_DPICHANGED: {
            MONITORINFO info{sizeof info};
            GetMonitorInfoW(MonitorFromRect(reinterpret_cast<RECT *>(l), MONITOR_DEFAULTTONEAREST), &info);
            fit(info, HIWORD(w));
            return 0;
        }
        case WM_ACTIVATE:
            dirty_ = true;
            break;
        case WM_PAINT:
            ValidateRect(h, nullptr);
            dirty_ = true;
            return 0;
        case WM_ERASEBKGND: return 1;
        case kChecked: take_results(); return 0;
        case kSearched:
            searching_ = false;
            searched_ = true;
            dirty_ = true;
            return 0;
        case kBuilt: {
            building_ = false;
            made_ = w != 0;
            dirty_ = true;
            FLASHWINFO flash{sizeof flash, h, FLASHW_TRAY | FLASHW_TIMERNOFG, 0, 0};  // (it took a while: the taskbar tells)
            FlashWindowEx(&flash);
            return 0;
        }
        case kInstalled:
            installing_ = false;
            dirty_ = true;
            if (w) {
                installed = folder_ / (std::wstring(kTitle) + L".exe");
                if (!GetEnvironmentVariableW(L"DW3XL_NO_SHORTCUT", nullptr, 0)) {  // (set in tests)
                    link_to(FOLDERID_Desktop, installed);
                    link_to(FOLDERID_Programs, installed);
                }
                DestroyWindow(h);
            } else {
                std::lock_guard<std::mutex> lock(mutex_);
                notice_ = install_problem_;
            }
            return 0;
        case kStarted:
            // The game's own window is on its way: this one leaves.
            SetTimer(h, 1, 900, nullptr);
            return 0;
        case WM_TIMER:
            KillTimer(h, 1);
            if (playing_) ShowWindow(h, SW_HIDE);
            return 0;
        case kEnded: {
            playing_ = false;
            if (!w) {
                DestroyWindow(h);
                return 0;
            }
            std::string why;
            {
                std::lock_guard<std::mutex> lock(mutex_);
                why = stopped_;
            }
            stop(why);
            ShowWindow(h, SW_SHOW);
            SetForegroundWindow(h);
            return 0;
        }
        case WM_CLOSE:
            if (installing_) return 0;
            // The compilers end with this program; the next start goes on with the parts that are done.
            if (building_) TerminateProcess(GetCurrentProcess(), 0);
            if (playing_) {
                ShowWindow(h, SW_HIDE);
                return 0;
            }
            DestroyWindow(h);
            return 0;
        case WM_DESTROY: PostQuitMessage(0); return 0;
        default: break;
        }
        return DefWindowProcW(h, m, w, l);
    }

    // --- movement --------------------------------------------------------------------------------
    static std::pair<const void *, DWORD> resource(int id) {
        const HRSRC r = FindResourceW(nullptr, MAKEINTRESOURCEW(id), RT_RCDATA);
        return r ? std::pair{LockResource(LoadResource(nullptr, r)), SizeofResource(nullptr, r)} : std::pair<const void *, DWORD>{nullptr, 0};
    }
    void read_torches() {
        const auto [data, size] = resource(IDR_TORCHES);
        std::string text(static_cast<const char *>(data), size);
        float v[3];
        int n = 0;
        for (const char *p = text.c_str(); *p;) {
            char *end = nullptr;
            v[n] = std::strtof(p, &end);
            if (end == p) break;
            p = end;
            if (++n == 3) torches_.push_back({v[0], v[1], v[2]}), n = 0;
        }
    }

    bool busy() const {
        if (turn_ < 1 || slots_[0].state == State::Checking || slots_[1].state == State::Checking || searching_ || playing_ || installing_ || building_) return true;
        for (const auto &[id, g] : glow_)
            if ((g > 0.001f && g < 0.999f) || (id == lit() ? g < 0.999f : g > 0.001f)) return true;
        return false;
    }
    int lit() const { return keys_ ? focus_ : hot_; }

    void step(float dt) {
        time_ += dt;
        turn_ = std::min(1.0f, turn_ + dt / 0.22f);
        glow_[lit()];
        for (auto &[id, g] : glow_) g += ((id && id == lit() ? 1.0f : 0.0f) - g) * std::min(1.0f, dt * 14);
        if (!moving_) return;
        look_x_ += ((mouse_x_ / kW - 0.5f) - look_x_) * std::min(1.0f, dt * 3);
        look_y_ += ((mouse_y_ / kH - 0.5f) - look_y_) * std::min(1.0f, dt * 3);
        std::uniform_real_distribution<float> u(0, 1);
        if (embers_.size() < 90 && u(random_) < dt * 34 && !torches_.empty()) {
            const Torch &t = torches_[static_cast<std::size_t>(u(random_) * static_cast<float>(torches_.size())) % torches_.size()];
            embers_.push_back({t.x, t.y, (u(random_) - 0.35f) * 14, -(16 + u(random_) * 30) * (0.5f + t.size), 0, 1.6f + u(random_) * 3.2f, 0.55f + u(random_) * 0.9f * t.size});
        }
        for (Ember &e : embers_) {
            e.age += dt;
            e.vx += std::sin(static_cast<float>(time_) * 1.7f + e.y * 0.05f) * 16 * dt;
            e.x += e.vx * dt;
            e.y += e.vy * dt;
        }
        std::erase_if(embers_, [](const Ember &e) { return e.age > e.life; });
    }

    // --- drawing: the tools ------------------------------------------------------------------------
    ComPtr<ID2D1Bitmap> load(ID2D1RenderTarget *target, int id, float w, float h) {
        const auto [data, size] = resource(id);
        ComPtr<IWICStream> stream;
        ComPtr<IWICBitmapDecoder> decoder;
        ComPtr<IWICBitmapFrameDecode> frame;
        ComPtr<IWICFormatConverter> converter;
        ComPtr<IWICBitmapScaler> scaler;
        ComPtr<ID2D1Bitmap> bitmap;
        if (!data || !wic_ || FAILED(wic_->CreateStream(&stream)) || FAILED(stream->InitializeFromMemory(static_cast<BYTE *>(const_cast<void *>(data)), size))
            || FAILED(wic_->CreateDecoderFromStream(stream.Get(), nullptr, WICDecodeMetadataCacheOnLoad, &decoder)) || FAILED(decoder->GetFrame(0, &frame)) || FAILED(wic_->CreateFormatConverter(&converter))
            || FAILED(converter->Initialize(frame.Get(), GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom)))
            return nullptr;
        UINT fw = 0, fh = 0;
        frame->GetSize(&fw, &fh);
        // Brought to its size on the screen once, with a good filter.
        const UINT tw = std::min(fw, static_cast<UINT>(std::ceil(w))), th = std::min(fh, static_cast<UINT>(std::ceil(h)));
        if ((tw < fw || th < fh) && SUCCEEDED(wic_->CreateBitmapScaler(&scaler)) && SUCCEEDED(scaler->Initialize(converter.Get(), tw, th, WICBitmapInterpolationModeFant))) target->CreateBitmapFromWicBitmap(scaler.Get(), nullptr, &bitmap);
        else target->CreateBitmapFromWicBitmap(converter.Get(), nullptr, &bitmap);
        return bitmap;
    }

    // Everything that belongs to one render target.
    bool make(ID2D1RenderTarget *target) {
        target->CreateSolidColorBrush(ColorF(0), &brush_);
        const float s = std::max(width_ / kW, height_ / kH) * 1.02f;
        sky_ = load(target, IDR_SKY, kW * s, kH * s);
        hills_ = load(target, IDR_HILLS, kW * s, kH * s);
        army_ = load(target, IDR_ARMY, kW * s, kH * s);
        mist_ = load(target, IDR_MIST, kW * s, 190 * s);
        seal_ = load(target, IDR_SEAL, 60 * scale(), 60 * scale());
        // Light that only adds (its alpha is 0): torches and sparks.
        constexpr int n = 64;
        std::vector<std::uint32_t> px(n * n);
        for (int y = 0; y < n; ++y)
            for (int x = 0; x < n; ++x) {
                const float d = std::hypot(static_cast<float>(x) - 31.5f, static_cast<float>(y) - 31.5f) / 31.5f;
                const float v = d >= 1 ? 0 : std::pow(1 - d, 2.4f);
                const auto c = [&](float k) { return static_cast<std::uint32_t>(std::clamp(v * k, 0.0f, 1.0f) * 255); };
                px[y * n + x] = c(1.0f) << 16 | c(0.60f) << 8 | c(0.22f);
            }
        target->CreateBitmap(D2D1::SizeU(n, n), px.data(), n * 4, D2D1::BitmapProperties(D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED)), &flare_);
        if (!round_) {
            factory_->CreateStrokeStyle(D2D1::StrokeStyleProperties(D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND, D2D1_LINE_JOIN_ROUND), nullptr, 0, &round_);
            const float dash[] = {2.4f, 2.6f};
            factory_->CreateStrokeStyle(D2D1::StrokeStyleProperties(D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND, D2D1_LINE_JOIN_ROUND, 10, D2D1_DASH_STYLE_CUSTOM), dash, 2, &dashes_);
        }
        return brush_ && sky_ && hills_ && army_;
    }

    void paint() {
        if (!screen_) {
            brush_.Reset();
            if (FAILED(factory_->CreateHwndRenderTarget(D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_DEFAULT, D2D1::PixelFormat(DXGI_FORMAT_UNKNOWN, D2D1_ALPHA_MODE_IGNORE), 96, 96),
                                                       D2D1::HwndRenderTargetProperties(hwnd_, D2D1::SizeU(static_cast<UINT>(width_), static_cast<UINT>(height_))), &screen_))
                || !make(screen_.Get())) {
                screen_.Reset();
                Sleep(100);
                return;
            }
        }
        const ULONGLONG now = GetTickCount64();
        step(last_ ? std::min(0.05f, static_cast<float>(now - last_) / 1000.0f) : 0.016f);
        last_ = now;
        dirty_ = false;
        screen_->BeginDraw();
        draw(screen_.Get());
        if (screen_->EndDraw() != S_OK) screen_.Reset(), dirty_ = true;
        // (some systems do not wait for the screen here)
        if (GetTickCount64() - now < 4) Sleep(8);
    }

    ID2D1SolidColorBrush *ink(Color c) {
        c.a *= alpha_;
        brush_->SetColor(c);
        return brush_.Get();
    }
    IDWriteTextFormat *format(Font font, float size) {
        auto &f = formats_[{font, static_cast<int>(size * 10)}];
        if (!f) {
            const wchar_t *names[] = {L"Palatino Linotype", L"Segoe UI", L"Segoe UI Semibold", L"Segoe UI", L"Consolas"};
            write_->CreateTextFormat(names[font], nullptr, font == kStrong ? DWRITE_FONT_WEIGHT_SEMI_BOLD : DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, size, L"en-us", &f);
            f->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
        }
        return f.Get();
    }
    enum Align { kLeftSide, kMiddle, kRightSide };
    // Text in a box; returns its width. One line is cut with "…" when it is too long; `lines` more than 1 wraps.
    float text(const std::wstring &s, Rect box, Font font, float size, Color c, Align align = kLeftSide, int lines = 1, float spacing = 0) {
        ComPtr<IDWriteTextLayout> layout;
        if (FAILED(write_->CreateTextLayout(s.c_str(), static_cast<UINT32>(s.size()), format(font, size), box.right - box.left, box.bottom - box.top, &layout))) return 0;
        layout->SetTextAlignment(align == kMiddle ? DWRITE_TEXT_ALIGNMENT_CENTER : align == kRightSide ? DWRITE_TEXT_ALIGNMENT_TRAILING : DWRITE_TEXT_ALIGNMENT_LEADING);
        layout->SetParagraphAlignment(lines > 1 ? DWRITE_PARAGRAPH_ALIGNMENT_NEAR : DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        if (lines > 1) layout->SetWordWrapping(DWRITE_WORD_WRAPPING_WRAP);
        DWRITE_TRIMMING trim{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
        ComPtr<IDWriteInlineObject> dots;
        write_->CreateEllipsisTrimmingSign(format(font, size), &dots);
        layout->SetTrimming(&trim, dots.Get());
        ComPtr<IDWriteTextLayout1> wide;
        if (spacing > 0 && SUCCEEDED(layout.As(&wide))) wide->SetCharacterSpacing(0, spacing, 0, DWRITE_TEXT_RANGE{0, static_cast<UINT32>(s.size())});
        t_->DrawTextLayout(Point2F(box.left, box.top), layout.Get(), ink(c), D2D1_DRAW_TEXT_OPTIONS_CLIP);
        DWRITE_TEXT_METRICS m{};
        layout->GetMetrics(&m);
        return m.width;
    }
    float text(const std::string &s, Rect box, Font font, float size, Color c, Align align = kLeftSide, int lines = 1) { return text(setup::wide(s), box, font, size, c, align, lines); }

    void plate(Rect r, float corner, Color fill, Color edge, float line = 1) {
        if (fill.a > 0) t_->FillRoundedRectangle(D2D1::RoundedRect(r, corner, corner), ink(fill));
        if (edge.a > 0) t_->DrawRoundedRectangle(D2D1::RoundedRect(RectF(r.left + line / 2, r.top + line / 2, r.right - line / 2, r.bottom - line / 2), corner, corner), ink(edge), line);
    }
    ComPtr<ID2D1LinearGradientBrush> fade(D2D1_POINT_2F a, D2D1_POINT_2F b, std::initializer_list<D2D1_GRADIENT_STOP> stops) {
        std::vector<D2D1_GRADIENT_STOP> all(stops);
        for (auto &s : all) s.color.a *= alpha_;
        ComPtr<ID2D1GradientStopCollection> c;
        ComPtr<ID2D1LinearGradientBrush> g;
        t_->CreateGradientStopCollection(all.data(), static_cast<UINT32>(all.size()), &c);
        t_->CreateLinearGradientBrush(D2D1::LinearGradientBrushProperties(a, b), c.Get(), &g);
        return g;
    }
    void item(int id, Rect box) { items_.push_back({id, box}); }
    float lit_of(int id) const {
        const auto it = glow_.find(id);
        return it == glow_.end() ? 0 : it->second;
    }
    void ring(int id, Rect box, float corner) {
        if (keys_ && focus_ == id) t_->DrawRoundedRectangle(D2D1::RoundedRect(RectF(box.left - 4, box.top - 4, box.right + 4, box.bottom + 4), corner + 4, corner + 4), ink(hue(kCream, 0.95f)), 2);
    }

    void main_button(int id, Rect r, const std::wstring &label, bool on) {
        const float g = on ? lit_of(id) : 0, push = down_ == id && on ? 1.5f : 0;
        r.top += push, r.bottom += push;
        if (on) {
            for (int i = 3; i > 0; --i) plate(RectF(r.left - i * 2.0f, r.top - i * 1.0f + 3, r.right + i * 2.0f, r.bottom + i * 2.0f + 3), 9.0f + i * 2, hue(0x000000, 0.13f), hue(0, 0));
            const auto gold = fade(Point2F(0, r.top), Point2F(0, r.bottom), {{0, hue(g > 0.5f ? 0xFFE3AC : 0xF7D596)}, {0.52f, hue(0xE6B866)}, {1, hue(0xBF8638)}});
            t_->FillRoundedRectangle(D2D1::RoundedRect(r, 9, 9), gold.Get());
            t_->DrawRoundedRectangle(D2D1::RoundedRect(RectF(r.left + 3.5f, r.top + 3.5f, r.right - 3.5f, r.bottom - 3.5f), 6, 6), ink(hue(0x6B4513, 0.45f)), 1);
            if (g > 0.01f) plate(r, 9, hue(0xFFFFFF, 0.14f * g), hue(0xFFF3D6, 0.9f * g), 1.5f);
            text(label, RectF(r.left, r.top - 2, r.right, r.bottom - 2), kTitleFont, 27, hue(0x24160A), kMiddle);
        } else {
            plate(r, 9, hue(kInk, 0.72f), hue(kGold, 0.30f));
            text(label, RectF(r.left, r.top - 2, r.right, r.bottom - 2), kTitleFont, 27, hue(kPale, 0.45f), kMiddle);
        }
        ring(id, r, 9);
        item(id, r);
    }
    void button(int id, Rect r, const std::wstring &label) {
        const float g = lit_of(id);
        if (down_ == id) r.top += 1, r.bottom += 1;
        plate(r, 7, hue(g > 0.01f ? 0x2A4A52 : 0x10242E, 0.66f + 0.2f * g), hue(kGold, 0.42f + 0.5f * g));
        text(label, RectF(r.left, r.top - 1, r.right, r.bottom - 1), kText, 15, hue(kCream), kMiddle);
        ring(id, r, 7);
        item(id, r);
    }
    // A word to press; returns where the next one starts.
    float link(int id, float x, float y, const std::wstring &label, float size = 15.5f) {
        const float g = lit_of(id);
        const float w = text(label, RectF(x, y, x + 400, y + 26), kText, size, hue(g > 0.4f ? 0xFFFFFF : kCream, 0.86f + 0.14f * g));
        if (g > 0.01f) t_->DrawLine(Point2F(x, y + 24.5f), Point2F(x + w * ease(g), y + 24.5f), ink(hue(kGold, 0.95f)), 1.4f);
        const Rect r = RectF(x - 8, y - 5, x + w + 8, y + 31);
        ring(id, RectF(x - 4, y, x + w + 4, y + 27), 5);
        item(id, r);
        return x + w + 30;
    }

    ComPtr<ID2D1PathGeometry> arc(D2D1_POINT_2F c, float r, float from, float sweep, bool pie) {
        ComPtr<ID2D1PathGeometry> path;
        ComPtr<ID2D1GeometrySink> sink;
        factory_->CreatePathGeometry(&path);
        path->Open(&sink);
        const auto at = [&](float a) { return Point2F(c.x + r * std::cos(a), c.y + r * std::sin(a)); };
        sink->BeginFigure(pie ? c : at(from), pie ? D2D1_FIGURE_BEGIN_FILLED : D2D1_FIGURE_BEGIN_HOLLOW);
        if (pie) sink->AddLine(at(from));
        sink->AddArc(D2D1::ArcSegment(at(from + sweep), D2D1::SizeF(r, r), 0, D2D1_SWEEP_DIRECTION_CLOCKWISE, std::abs(sweep) > 3.14159f ? D2D1_ARC_SIZE_LARGE : D2D1_ARC_SIZE_SMALL));
        sink->EndFigure(pie ? D2D1_FIGURE_END_CLOSED : D2D1_FIGURE_END_OPEN);
        sink->Close();
        return path;
    }
    void tick(float x, float y, float k, Color c) {
        t_->DrawLine(Point2F(x - 4.6f * k, y + 0.2f * k), Point2F(x - 1.2f * k, y + 3.6f * k), ink(c), 2.1f * k, round_.Get());
        t_->DrawLine(Point2F(x - 1.2f * k, y + 3.6f * k), Point2F(x + 5.0f * k, y - 3.8f * k), ink(c), 2.1f * k, round_.Get());
    }

    // The picture of a disc: an empty place, one that is being read, a good one, a wrong one.
    void disc(float x, float y, float r, State state, float turn) {
        const auto c = Point2F(x, y);
        const auto circle = [&](float q) { return D2D1::Ellipse(c, q, q); };
        if (state == State::Empty) {
            t_->FillEllipse(circle(r), ink(hue(kInk, 0.45f)));
            t_->DrawEllipse(circle(r - 1), ink(hue(kGold, 0.65f)), 1.7f, dashes_.Get());
            t_->DrawLine(Point2F(x - 8, y), Point2F(x + 8, y), ink(hue(kGold)), 2, round_.Get());
            t_->DrawLine(Point2F(x, y - 8), Point2F(x, y + 8), ink(hue(kGold)), 2, round_.Get());
            return;
        }
        t_->FillEllipse(D2D1::Ellipse(Point2F(x, y + 3), r, r), ink(hue(0, 0.35f)));
        const float dx = std::cos(0.8f) * r, dy = std::sin(0.8f) * r;
        t_->FillEllipse(circle(r), fade(Point2F(x - dx, y - dy), Point2F(x + dx, y + dy), {{0, hue(0xF1F5F6)}, {0.45f, hue(0xA9BCC4)}, {0.6f, hue(0xDCE5E8)}, {1, hue(0x7E98A3)}}).Get());
        const unsigned shine[] = {0xFFFFFF, 0xE3B565, 0x5FC6B0, 0x8FA8FF};
        for (int i = 0; i < 4; ++i)
            for (const float half : {0.0f, 3.14159f}) t_->FillGeometry(arc(c, r - 0.5f, turn + half + i * 0.23f, 0.30f, true).Get(), ink(hue(shine[i], i ? 0.30f : 0.55f)));
        t_->FillEllipse(circle(r * 0.37f), ink(hue(0xC9D6DA)));
        t_->DrawEllipse(circle(r * 0.37f), ink(hue(0x4E6872, 0.7f)), 1);
        t_->FillEllipse(circle(r * 0.15f), ink(hue(0x0B1B24)));
        t_->DrawEllipse(circle(r - 0.5f), ink(hue(0x20343C, 0.8f)), 1);
        const float bx = x + r * 0.72f, by = y + r * 0.72f;
        if (state == State::Checking) {
            t_->DrawGeometry(arc(c, r + 5, static_cast<float>(time_) * 5.2f, 1.9f, false).Get(), ink(hue(kGold)), 2.6f, round_.Get());
        } else if (state == State::Good) {
            t_->FillEllipse(D2D1::Ellipse(Point2F(bx, by), 10.5f, 10.5f), ink(hue(0x0E2B2A)));
            t_->FillEllipse(D2D1::Ellipse(Point2F(bx, by), 9, 9), ink(hue(0x36B28F)));
            tick(bx, by, 0.95f, hue(0xFFFFFF));
        } else {
            t_->FillEllipse(D2D1::Ellipse(Point2F(bx, by), 10.5f, 10.5f), ink(hue(0x2B1512)));
            t_->FillEllipse(D2D1::Ellipse(Point2F(bx, by), 9, 9), ink(hue(0xDF6048)));
            t_->DrawLine(Point2F(bx, by - 4.2f), Point2F(bx, by + 1), ink(hue(0xFFFFFF)), 2.2f, round_.Get());
            t_->FillEllipse(D2D1::Ellipse(Point2F(bx, by + 4.6f), 1.4f, 1.4f), ink(hue(0xFFFFFF)));
        }
    }

    // --- drawing: the scene and the pages ------------------------------------------------------------
    void scene() {
        // The painting covers the whole window, whatever its shape; nearer layers move a little more.
        const float s = std::max(width_ / kW, height_ / kH) * 1.02f, ox = (width_ - kW * s) / 2, oy = (height_ - kH * s) / 2;
        const auto place = [&](float move) {
            const float x = ox - look_x_ * move * s, y = oy - look_y_ * move * 0.4f * s;
            return RectF(x, y, x + kW * s, y + kH * s);
        };
        t_->SetTransform(D2D1::Matrix3x2F::Identity());
        const auto mode = D2D1_BITMAP_INTERPOLATION_MODE_LINEAR;
        t_->DrawBitmap(sky_.Get(), place(0), 1, mode);
        const auto mist = [&](float y, float h, float speed, float strength) {
            if (!mist_) return;
            float x = -std::fmod(static_cast<float>(time_) * speed, kW);
            for (int i = 0; i < 2; ++i, x += kW) t_->DrawBitmap(mist_.Get(), RectF(ox + x * s, oy + y * s, ox + (x + kW) * s + 1, oy + (y + h) * s), strength, mode);
        };
        mist(330, 190, 5, 0.50f);
        t_->DrawBitmap(hills_.Get(), place(5), 1, mode);
        mist(430, 150, -8, 0.32f);
        const Rect a = place(12);
        t_->DrawBitmap(army_.Get(), a, 1, mode);
        for (std::size_t i = 0; i < torches_.size(); ++i) {
            const Torch &t = torches_[i];
            const float time = static_cast<float>(time_) + static_cast<float>(i) * 7.3f;
            const float f = moving_ ? 0.86f + 0.10f * std::sin(time * 9.1f) + 0.07f * std::sin(time * 14.7f + 1.3f) + 0.05f * std::sin(time * 23.0f) : 0.95f;
            const float x = a.left + t.x * s + std::sin(time * 6.0f) * 0.6f * t.size * s, y = a.top + t.y * s;
            const auto glow = [&](float w, float up, float below, float strength) { t_->DrawBitmap(flare_.Get(), RectF(x - w * t.size * s, y - up * t.size * s, x + w * t.size * s, y + below * t.size * s), std::clamp(strength, 0.0f, 1.0f), mode); };
            glow(250, 250, 250, 0.24f * f);
            glow(76, 82, 70, 0.80f * f);
            glow(15, 30 * (0.8f + 0.3f * f), 15, 1.0f);
            glow(10, 22 * (0.7f + 0.4f * f), 10, 1.0f);
            glow(8, 14, 8, 0.9f * f);
            t_->FillEllipse(D2D1::Ellipse(Point2F(x, y - 2 * t.size * s), 2.6f * t.size * s, (5.0f + 1.6f * f) * t.size * s), ink(hue(0xFFF0C8, 0.80f)));
        }
        for (const Ember &e : embers_) {
            const float k = std::sin(std::min(1.0f, e.age / e.life) * 3.14159f), x = a.left + e.x * s, y = a.top + e.y * s, r = e.size * 3.4f * s;
            t_->DrawBitmap(flare_.Get(), RectF(x - r, y - r, x + r, y + r), k, mode);
        }
        // Darker where the words are.
        alpha_ = 1;
        const float left = (width_ - kW * scale()) / 2;
        const Rect all = RectF(0, 0, width_, height_);
        t_->FillRectangle(all, fade(Point2F(left, 0), Point2F(left + 700 * scale(), 0), {{0, hue(0x040B12, 0.74f)}, {0.25f, hue(0x040B12, 0.62f)}, {0.5f, hue(0x040B12, 0.37f)}, {0.75f, hue(0x040B12, 0.12f)}, {0.9f, hue(0x040B12, 0.02f)}, {1, hue(0x040B12, 0)}}).Get());
        t_->FillRectangle(all, fade(Point2F(0, height_ * 0.76f), Point2F(0, height_), {{0, hue(0x040B12, 0)}, {0.4f, hue(0x040B12, 0.16f)}, {1, hue(0x040B12, 0.55f)}}).Get());
    }

    void heading(float y, const std::wstring &under_line) {
        if (seal_) t_->DrawBitmap(seal_.Get(), RectF(kLeft, y, kLeft + 60, y + 60), alpha_, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
        text(L"Dynasty Warriors 3", RectF(kLeft - 1, y + 70, kLeft + 640, y + 138), kTitleFont, 54, hue(kCream));
        const float w = text(L"XTREME LEGENDS", RectF(kLeft + 2, y + 138, kLeft + 500, y + 164), kStrong, 16.5f, hue(kGold), kLeftSide, 1, 5.2f);
        const float x = kLeft + w + 20;
        t_->DrawLine(Point2F(x, y + 152), Point2F(x + 190, y + 152), fade(Point2F(x, 0), Point2F(x + 190, 0), {{0, hue(kGold, 0.8f)}, {1, hue(kGold, 0)}}).Get(), 1.2f);
        if (!under_line.empty()) text(under_line, RectF(kLeft + 1, y + 170, kLeft + 620, y + 196), kText, 16, hue(kPale));
    }

    void footer(bool pages) {
        float x = kLeft;
        // A soft shade under the words.
        D2D1_GRADIENT_STOP stops[] = {{0, hue(0x040B12, 0.72f * alpha_)}, {0.45f, hue(0x040B12, 0.50f * alpha_)}, {1, hue(0x040B12, 0)}};
        ComPtr<ID2D1GradientStopCollection> all;
        ComPtr<ID2D1RadialGradientBrush> shade;
        t_->CreateGradientStopCollection(stops, 3, &all);
        t_->CreateRadialGradientBrush(D2D1::RadialGradientBrushProperties(Point2F(240, 632), Point2F(0, 0), 470, 92), all.Get(), &shade);
        t_->FillRectangle(RectF(-260, 530, 740, 730), shade.Get());
        if (pages) {
            if (page_ != Page::Options) x = link(kOptions, x, 592, L"Options");
            x = link(kControls, x, 592, L"Controls");
            if (page_ == Page::Home) x = link(kDiscs, x, 592, L"Discs");
            x = link(kSaves, x, 592, L"Saves");
            if (!places_.launcher) x = link(kShortcut, x, 592, shortcut_ ? L"Shortcut is on your desktop" : L"Desktop shortcut");
        }
        text(L"A fan project, not connected with KOEI TECMO. It plays from your own discs.", RectF(kLeft, 630, 800, 650), kSmall, 12.5f, hue(kDim));
    }

    Rect card(int i) const { return RectF(kLeft, 262.0f + i * 100, kLeft + 580, 352.0f + i * 100); }

    void disc_card(int i) {
        const Slot &s = slots_[i];
        const bool included = i == 1 && both_ && (s.state == State::Empty || (s.state == State::Good && s.by_itself));
        const Rect r = card(i);
        const bool over = dragging_ && (drag_slot_ == i || drag_slot_ < 0);
        plate(r, 12, hue(0x061019, over ? 0.88f : 0.74f), hue(over ? kCream : s.state == State::Bad ? 0xDF6048 : kGold, over ? 0.95f : s.state == State::Bad ? 0.75f : 0.30f), over ? 2.0f : 1.0f);
        const State shown = included ? State::Good : s.state;
        disc(r.left + 48, r.top + 45, 28, shown, shown == State::Checking ? static_cast<float>(time_) * 3 : 0.6f + i * 0.9f);
        const float x = r.left + 96;
        const std::wstring name = i ? L"Dynasty Warriors 3" : L"Xtreme Legends";
        const bool choose_ = !included;
        const float right = r.right - 128;
        const bool two = s.state == State::Bad;
        const float w = text(name, RectF(x, r.top + (two ? 9 : 17), right, r.top + (two ? 33 : 43)), kTitleFont, 20, hue(kCream));
        if (i && !two) text(included || s.state == State::Good ? L"" : L"not needed, but adds a lot", RectF(x + w + 12, r.top + 19, right, r.top + 44), kSmall, 13, hue(kGold));
        std::string line;
        Color c = hue(kPale);
        if (included) line = "It is in the same image as Xtreme Legends.", c = hue(kGood);
        else if (s.state == State::Empty) line = dragging_ ? "Drop it here." : i ? "Its stages and officers, for ORIGINAL." : "The game itself. Drop your .iso or .chd here.";
        else if (s.state == State::Checking) line = "Checking " + setup::narrow(s.path.filename().wstring());
        else if (s.state == State::Good) line = setup::narrow(s.path.filename().wstring()), c = hue(kGood);
        else line = s.note, c = hue(kBad);
        if (two) text(line, RectF(x, r.top + 33, right, r.bottom - 5), kText, 13, c, kLeftSide, 3);
        else text(line, RectF(x, r.top + 44, right, r.top + 68), kText, 14.5f, c);
        if (choose_ && s.state != State::Checking) {
            const bool take_out = i == 1 && s.state != State::Empty;
            button(i ? kChooseDw3 : kChooseXl, RectF(r.right - 114, r.top + (take_out ? 13.0f : 27.0f), r.right - 18, r.top + (take_out ? 47.0f : 63.0f)), s.state == State::Empty ? L"Choose…" : L"Change");
            if (take_out) {
                const float g = lit_of(kRemoveDw3);
                const Rect q = RectF(r.right - 114, r.top + 52, r.right - 18, r.top + 78);
                text(L"Remove", q, kSmall, 13, hue(g > 0.4f ? kCream : kPale), kMiddle);
                ring(kRemoveDw3, q, 5);
                item(kRemoveDw3, q);
            }
        }
    }

    void dots(float x, float y) {
        for (int i = 0; i < 3; ++i) {
            const float p = 0.5f + 0.5f * std::sin(static_cast<float>(time_) * 5 - i * 0.9f);
            t_->FillEllipse(D2D1::Ellipse(Point2F(x + i * 9.0f, y), 2.2f, 2.2f), ink(hue(kGold, 0.35f + 0.65f * p)));
        }
    }

    // The bar while the game is made, or why that stopped. False: there is nothing of it to show.
    bool making(float y) {
        std::string line, problem;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            line = build_text_;
            problem = build_problem_;
        }
        if (building_) {
            const Rect bar = RectF(kLeft, y + 28, kLeft + 580, y + 42);
            text(line, RectF(kLeft, y - 6, kLeft + 580, y + 20), kText, 16, hue(kCream));
            plate(bar, 7, hue(0x061019, 0.85f), hue(kGold, 0.4f));
            plate(RectF(bar.left + 3, bar.top + 3, bar.left + 11 + (bar.right - bar.left - 14) * build_part_, bar.bottom - 3), 4, hue(kGold), hue(0, 0));
            text(L"Only once. You can use the PC meanwhile.", RectF(kLeft, y + 47, kLeft + 580, y + 70), kSmall, 13.5f, hue(kPale));
            return true;
        }
        if (problem.empty()) return false;
        main_button(kBuild, RectF(kLeft, y, kLeft + 200, y + 58), L"Try again", true);
        plate(RectF(kLeft + 214, y - 8, kLeft + 700, y + 66), 10, hue(0x061019, 0.80f), hue(0xDF6048, 0.55f));
        text(problem, RectF(kLeft + 226, y, kLeft + 690, y + 62), kText, 13.5f, hue(kBad), kLeftSide, 3);
        return true;
    }

    void page_home() {
        heading(56, L"Up to 1,000 soldiers in one battle, from your own discs.");
        if (making(298)) return footer(true);
        main_button(kPlay, RectF(kLeft, 298, kLeft + 236, 364), playing_ ? L"Starting…" : L"Play", can_play());
        const float x = kLeft + 262;
        if (!broken_.empty()) {
            plate(RectF(x - 12, 294, x + 440, 370), 10, hue(0x061019, 0.80f), hue(0xDF6048, 0.55f));
            text(broken_, RectF(x, 302, x + 428, 368), kText, 14.5f, hue(kBad), kLeftSide, 3);
        }
        else if (slots_[0].state == State::Checking) {
            dots(x + 4, 332);
            text(L"Checking your discs", RectF(x + 34, 318, x + 400, 344), kText, 15.5f, hue(kPale));
        } else if (slots_[0].state == State::Bad) text(slots_[0].note, RectF(x, 306, x + 400, 366), kText, 15, hue(kBad), kLeftSide, 3);
        else if (slots_[0].state == State::Good) {
            const bool two = both_ || slots_[1].state == State::Good;
            tick(x + 7, 320, 1.15f, hue(kGood));
            text(L"Xtreme Legends", RectF(x + 24, 307, x + 400, 333), kText, 15.5f, hue(kCream));
            if (two) tick(x + 7, 346, 1.15f, hue(kGood));
            else t_->DrawLine(Point2F(x + 3, 346), Point2F(x + 11, 346), ink(hue(kDim)), 2, round_.Get());
            const float w = text(two ? L"Dynasty Warriors 3 (ORIGINAL)" : L"Without Dynasty Warriors 3", RectF(x + 24, 333, x + 400, 359), kText, 15.5f, hue(two ? kCream : kPale));
            if (!two) link(kDiscs, x + 36 + w, 333, L"Add it");
        }
        footer(true);
    }

    void page_discs() {
        heading(30, L"Add your own disc images once. The game reads them where they are.");
        disc_card(0);
        disc_card(1);
        if (making(484)) return footer(true);
        main_button(kPlay, RectF(kLeft, 484, kLeft + 200, 542), playing_ ? L"Starting…" : L"Play", can_play());
        const float x = kLeft + 226;
        const bool found = (slots_[0].state == State::Good && slots_[0].by_itself) || (slots_[1].state == State::Good && slots_[1].by_itself);
        std::wstring line;
        if (!broken_.empty() || !notice_.empty()) plate(RectF(x - 12, 476, x + 452, 550), 10, hue(0x061019, 0.80f), hue(0xDF6048, 0.55f));
        if (!broken_.empty()) text(broken_, RectF(x, 484, x + 440, 546), kText, 14, hue(kBad), kLeftSide, 3);
        else if (!notice_.empty()) text(notice_, RectF(x, 484, x + 440, 546), kText, 14, hue(kBad), kLeftSide, 3);
        else if (searching_ && !(slots_[0].state == State::Good && (both_ || slots_[1].state == State::Good))) {
            dots(x + 4, 513.5f);
            line = L"Looking for your discs on this PC";
            text(line, RectF(x + 34, 500, x + 420, 526), kText, 15, hue(kPale));
        } else {
            if (found) line = L"Found on this PC. Not the right one? Press Change.";
            else if (slots_[0].state == State::Good) line = both_ || slots_[1].state == State::Good ? L"All set." : L"Ready. Dynasty Warriors 3 can also be added later.";
            else if (searched_) line = L"Not found by themselves: choose them above (USA releases).";
            text(line, RectF(x, 500, x + 440, 526), kText, 15, hue(kPale));
        }
        footer(true);
    }

    void back_heading(const std::wstring &name, const std::wstring &more) {
        const float g = lit_of(kBack), x = kLeft + 4 - g * 3;
        const Rect r = RectF(kLeft - 12, 38, kLeft + 26, 76);
        t_->DrawLine(Point2F(x + 8, 48), Point2F(x, 57), ink(hue(kGold)), 2.4f, round_.Get());
        t_->DrawLine(Point2F(x, 57), Point2F(x + 8, 66), ink(hue(kGold)), 2.4f, round_.Get());
        ring(kBack, r, 6);
        item(kBack, r);
        const float w = text(name, RectF(kLeft + 34, 32, kLeft + 500, 80), kTitleFont, 34, hue(kCream));
        text(more, RectF(kLeft + 52 + w, 44, kLeft + 900, 74), kText, 14, hue(kDim));
    }

    void page_options() {
        back_heading(L"Options", L"The rest is in the game: F10, or Options and then GRAPHICS.");
        setup::Values now = values_;
        if (!now.contains("full_screen")) now["full_screen"] = choices_.fullscreen ? "1" : "0";   // (settings from 1.12 or older)
        const float top = 98, high = 43, right = kLeft + 640;
        plate(RectF(kLeft - 14, top - 8, right + 14, top + high * options_.size() + 10), 12, hue(0x061019, 0.72f), hue(kGold, 0.26f));
        int shown = 0;
        for (int i = 0; i < static_cast<int>(options_.size()); ++i) {
            const options::Row &row = options_[i];
            const float y = top + high * i;
            const Rect r = RectF(kLeft - 6, y, right + 6, y + high);
            item(kRow + i, r);
            const float g = std::max({lit_of(kRow + i), lit_of(kLess + i), lit_of(kMore + i)});
            const int l = lit();
            if (l == kRow + i || l == kLess + i || l == kMore + i) shown = i;
            if (g > 0.01f) plate(RectF(r.left, r.top + 2, r.right, r.bottom - 2), 7, hue(kGold, 0.15f * g), hue(kGold, keys_ ? 0.8f * g : 0));
            if (i == 1) t_->DrawLine(Point2F(kLeft, y), Point2F(right, y), ink(hue(kGold, 0.35f)), 1);
            text(row.label, RectF(kLeft + 8, y, kLeft + 260, y + high - 1), i ? kText : kStrong, 16, hue(kCream));
            const int at = options::current(row, now);
            const float cx = right - 158;
            for (const int way : {-1, 1}) {
                const int id = (way < 0 ? kLess : kMore) + i;
                const float ax = cx + way * 138.0f, k = 0.55f + 0.45f * lit_of(id);
                t_->DrawLine(Point2F(ax - way * 3.5f, y + high / 2 - 6.5f), Point2F(ax + way * 3.0f, y + high / 2 - 0.5f), ink(hue(kGold, k)), 2, round_.Get());
                t_->DrawLine(Point2F(ax + way * 3.0f, y + high / 2 - 0.5f), Point2F(ax - way * 3.5f, y + high / 2 + 5.5f), ink(hue(kGold, k)), 2, round_.Get());
                item(id, RectF(ax - 18, y + 2, ax + 18, y + high - 2));
            }
            text(at < 0 ? "Your own choice" : row.choices[at].label, RectF(cx - 122, y, cx + 122, y + high - 1), at == 0 || i ? kText : kStrong, 15.5f, hue(at < 0 ? kPale : kGold), kMiddle);
        }
        text(options_[shown].help, RectF(kLeft - 2, top + high * options_.size() + 20, 900, top + high * options_.size() + 46), kText, 15, hue(kPale));
        footer(false);
    }

    // A key's cap; returns where the next thing starts.
    float cap(float x, float y, const std::wstring &name) {
        const float w = std::max(30.0f, 16.0f + 8.6f * static_cast<float>(name.size()));
        plate(RectF(x, y + 3, x + w, y + 31), 6, hue(0x000000, 0.55f), hue(0, 0));
        t_->FillRoundedRectangle(D2D1::RoundedRect(RectF(x, y, x + w, y + 28), 6, 6), fade(Point2F(0, y), Point2F(0, y + 28), {{0, hue(0x2C4650)}, {1, hue(0x162A34)}}).Get());
        plate(RectF(x, y, x + w, y + 28), 6, hue(0, 0), hue(kPale, 0.45f));
        text(name, RectF(x, y - 1, x + w, y + 27), kStrong, 13.5f, hue(kCream), kMiddle);
        return x + w + 7;
    }

    void page_controls() {
        back_heading(L"Controls", L"A controller works as soon as it is plugged in.");
        plate(RectF(kLeft - 14, 98, kLeft + 700, 566), 12, hue(0x061019, 0.74f), hue(kGold, 0.26f));
        struct Line {
            std::vector<const wchar_t *> keys;
            const wchar_t *pad, *what;
        };
        const Line lines[] = {
            {{L"←", L"↑", L"↓", L"→"}, L"Left stick", L"Move"},
            {{L"A"}, L"Square  /  X", L"Attack"},
            {{L"S"}, L"Triangle  /  Y", L"Charge attack"},
            {{L"X"}, L"Circle  /  B", L"Musou attack"},
            {{L"Z"}, L"Cross  /  A", L"Jump, get on a horse, confirm"},
            {{L"Q"}, L"L1  /  LB", L"Guard, camera behind you"},
            {{L"W"}, L"R1  /  RB", L"Bow"},
            {{L"1"}, L"L2  /  LT", L"Officers' names and health on and off"},
            {{L"2"}, L"R2  /  RT", L"Whole map or local map"},
            {{L"3"}, L"L3  /  left stick pressed", L"Your horse, if Summon horse is on"},
            {{L"Enter"}, L"Start", L"Pause"},
            {{L"Backspace"}, L"Select  /  Back", L"Select"},
            {{L"F10"}, L"", L"All settings, in the game"},
            {{L"F11"}, L"", L"Full screen on and off"},
        };
        text(L"KEYBOARD", RectF(kLeft + 8, 106, kLeft + 200, 130), kStrong, 12, hue(kGold), kLeftSide, 1, 1.6f);
        text(L"CONTROLLER", RectF(kLeft + 196, 106, kLeft + 400, 130), kStrong, 12, hue(kGold), kLeftSide, 1, 1.6f);
        float y = 134;
        for (const Line &l : lines) {
            float x = kLeft + 8;
            for (const wchar_t *k : l.keys) x = cap(x, y, k);
            text(l.pad, RectF(kLeft + 196, y, kLeft + 370, y + 28), kText, 15, hue(kPale));
            text(l.what, RectF(kLeft + 384, y, kLeft + 690, y + 28), kText, 15.5f, hue(kCream));
            y += 30.4f;
        }
        footer(false);
    }

    void page_stopped() {
        back_heading(L"The game stopped", L"");
        text(stopped_, RectF(kLeft, 92, kLeft + 700, 134), kText, 16, hue(kCream), kLeftSide, 2);
        text(L"Often a newer driver for the graphics card fixes this. Check too that your discs are still in their place.", RectF(kLeft, 136, kLeft + 700, 182), kText, 15, hue(kPale), kLeftSide, 2);
        if (!log_.empty()) {
            plate(RectF(kLeft - 2, 196, kLeft + 740, 418), 10, hue(0x03090E, 0.84f), hue(kGold, 0.26f));
            float y = 208;
            for (const std::string &line : log_) {
                text(line, RectF(kLeft + 14, y, kLeft + 726, y + 20), kMono, 12.5f, hue(kPale));
                y += 22;
            }
        }
        const float y = log_.empty() ? 214.0f : 444.0f;
        main_button(kPlay, RectF(kLeft, y, kLeft + 210, y + 58), L"Play again", can_play());
        button(kOpenLog, RectF(kLeft + 234, y + 11, kLeft + 350, y + 47), L"Open the log");
        button(kCopy, RectF(kLeft + 364, y + 11, kLeft + 520, y + 47), L"Copy for a report");
        footer(false);
    }

    void show(Page page) {
        switch (page) {
        case Page::Home: install_ ? page_install() : page_home(); break;
        case Page::Discs: page_discs(); break;
        case Page::Options: page_options(); break;
        case Page::Controls: page_controls(); break;
        case Page::Stopped: page_stopped(); break;
        }
    }

    void draw(ID2D1RenderTarget *target) {
        t_ = target;
        t_->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
        if (!smooth_) write_->CreateCustomRenderingParams(1.8f, 0.4f, 0, DWRITE_PIXEL_GEOMETRY_FLAT, DWRITE_RENDERING_MODE_NATURAL_SYMMETRIC, &smooth_);
        t_->SetTextRenderingParams(smooth_.Get());
        scene();
        const float s = scale(), x = (width_ - kW * s) / 2, y = (height_ - kH * s) / 2;
        const auto page_at = [&](float shift) { t_->SetTransform(D2D1::Matrix3x2F::Scale(s, s) * D2D1::Matrix3x2F::Translation(x + shift * s, y)); };
        const float in = ease(turn_);
        if (turn_ < 1) {
            alpha_ = 1 - std::min(1.0f, in * 2);
            page_at(-14 * in);
            if (alpha_ > 0) show(old_page_);
            alpha_ = std::max(0.0f, in * 2 - 1);
        }
        items_.clear();
        page_at(14 * (1 - in));
        if (alpha_ > 0) show(page_);
        alpha_ = 1;
        page_at(0);
        if (!couch_) {
            for (const int id : {kMinimize, kClose}) {
                const Rect r = id == kClose ? RectF(kW - 46, 0, kW, 34) : RectF(kW - 92, 0, kW - 46, 34);
                const float g = lit_of(id), cx = (r.left + r.right) / 2, cy = 17;
                if (g > 0.01f) t_->FillRectangle(r, ink(id == kClose ? hue(0xC43A26, 0.9f * g) : hue(0xFFFFFF, 0.14f * g)));
                if (id == kMinimize) t_->DrawLine(Point2F(cx - 5, cy + 0.5f), Point2F(cx + 5, cy + 0.5f), ink(hue(kCream, 0.9f)), 1.2f);
                else {
                    t_->DrawLine(Point2F(cx - 4.6f, cy - 4.6f), Point2F(cx + 4.6f, cy + 4.6f), ink(hue(kCream, 0.9f)), 1.2f);
                    t_->DrawLine(Point2F(cx - 4.6f, cy + 4.6f), Point2F(cx + 4.6f, cy - 4.6f), ink(hue(kCream, 0.9f)), 1.2f);
                }
                item(id, r);
            }
        }
        t_->SetTransform(D2D1::Matrix3x2F::Identity());
    }
};

}

int run(const setup::Places &places, const Start &start) {
    // One window: a second start brings the first one back.
    const HANDLE one = CreateMutexW(nullptr, FALSE, L"Local\\DW3XLSetupWindow");
    if (GetLastError() == ERROR_ALREADY_EXISTS && start.dropped.empty() && start.problem.empty())
        if (const HWND other = FindWindowW(kClass, nullptr)) {
            if (IsWindowVisible(other)) {
                ShowWindow(other, SW_RESTORE);
                SetForegroundWindow(other);
            }
            CloseHandle(one);
            return 0;
        }
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    if (FAILED(OleInitialize(nullptr))) return 1;
    int result;
    fs::path installed;
    {
        Window w(places, start);
        result = w.run();
        installed = w.installed;
    }
    OleUninitialize();
    CloseHandle(one);
    if (!installed.empty()) {  // on to the game's own window, which looks for the discs
        STARTUPINFOW s{sizeof s};
        PROCESS_INFORMATION p{};
        std::wstring line = L"\"" + installed.wstring() + L"\"";
        if (!CreateProcessW(installed.c_str(), line.data(), nullptr, nullptr, FALSE, 0, nullptr, installed.parent_path().c_str(), &s, &p)) return 1;
        AllowSetForegroundWindow(p.dwProcessId);
        CloseHandle(p.hThread);
        CloseHandle(p.hProcess);
    }
    return result;
}

int picture(const setup::Places &places, const std::wstring &page, const fs::path &file, float scale) {
    if (FAILED(OleInitialize(nullptr))) return 1;
    Start start;
    Window w(places, start);
    return w.picture(page, file, scale);
}

}
