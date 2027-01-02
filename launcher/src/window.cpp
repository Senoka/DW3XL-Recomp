#include "window.hpp"
#include "art.hpp"
#include "install.hpp"
#include "options.hpp"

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
#include <future>
#include <map>
#include <memory>
#include <mutex>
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
constexpr unsigned kCream = 0xF4F2EC, kPale = 0xC9C2B8, kDim = 0x968E84, kGold = 0xF0CC3A, kBad = 0xFF8A66;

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
        defaults_ = setup::load_values(places_.game / L"settings.default.ini");
        options_ = options::rows(defaults_);
        broken_ = setup::package_problem(places_);
        wanted_ = setup::wanted_program(places_);
        made_ = broken_.empty() && setup::ready(places_);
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
        c.lpszClassName = kClass;
        c.hbrBackground = CreateSolidBrush(RGB(18, 10, 6));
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
            if (first_look_.valid() && first_look_.wait_for(std::chrono::seconds(0)) == std::future_status::ready) dress(first_look_.get());
            if (seen && (dirty_ || busy())) paint();
            else MsgWaitForMultipleObjects(0, nullptr, FALSE, seen ? 60 : 250, QS_ALLINPUT);
        }
    }

    int picture(const std::wstring &name, const fs::path &file, float scale) {
        const UINT h = static_cast<UINT>(kH * scale), w = GetEnvironmentVariableW(L"DW3XL_PICTURE_WIDE", nullptr, 0) ? h * 16 / 9 : static_cast<UINT>(kW * scale);  // (tests: a whole screen)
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
        if (!install_ && name != L"empty" && !choices_.game.empty()) dress(art::load(choices_.game));
        if (name == L"icon") return icon_file().empty() ? 1 : 0;
        step(0.016f);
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
    setup::Values defaults_;   // settings.default.ini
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
        std::shared_ptr<const art::Art> look;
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
    float mouse_x_ = kW / 2, mouse_y_ = kH / 2;
    double time_ = 0;
    ULONGLONG last_ = 0;
    std::shared_ptr<const art::Art> art_;  // the game's own look: from the first good disc on
    std::atomic<bool> dressed_{false};
    std::future<std::shared_ptr<const art::Art>> first_look_;

    // --- drawing ----------------------------------------------------------------------------------
    ComPtr<ID2D1Factory> factory_;
    ComPtr<IDWriteFactory> write_;
    ComPtr<IWICImagingFactory> wic_;
    ComPtr<ID2D1HwndRenderTarget> screen_;
    ID2D1RenderTarget *t_ = nullptr, *target_ = nullptr;
    float ox_ = 0, oy_ = 0;             // where the page begins in the window
    ComPtr<ID2D1SolidColorBrush> brush_;
    std::map<std::pair<int, int>, ComPtr<IDWriteTextFormat>> formats_;
    ComPtr<IDWriteRenderingParams> smooth_;
    float alpha_ = 1;                   // of what is drawn now (pages fade into each other)

    enum Font { kTitleFont, kText, kStrong, kSmall, kMono };
    // A picture of the game in the size it is drawn in.
    struct Piece {
        ComPtr<ID2D1Bitmap> bitmap;
        float w = 0, h = 0;  // in the page's units, as it was made
    };
    // One of the game's fonts in one size: every letter brought to its size on the screen.
    struct Sheet {
        ComPtr<ID2D1Bitmap> bitmap;
        std::map<wchar_t, D2D1_RECT_F> at;
    };
    Piece title_, wall_, guard_, sage_, pad_, discs_, plate_, lit_, panel_, choice_, back_, bar_;
    std::map<std::pair<const art::Font *, int>, Sheet> sheets_;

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
        // The look of the known disc, before the window is seen; a drive that has to wake up first is not waited for.
        if (!choices_.game.empty() && fs::exists(choices_.game, error)) {
            first_look_ = std::async(std::launch::async, [path = choices_.game] { return art::load(path); });
            if (first_look_.wait_for(std::chrono::milliseconds(1500)) == std::future_status::ready) dress(first_look_.get());
        }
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
                Result r{job, discs::read(job.path, wanted_), nullptr};
                if (!dressed_ && (r.disc.kind == discs::Kind::Xl || r.disc.kind == discs::Kind::Both)) r.look = art::load(job.path);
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
            dress(r.look);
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
        now.insert(defaults_.begin(), defaults_.end());   // (settings that are newer than the file)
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
            if (const fs::path icon = icon_file(); !icon.empty()) link->SetIconLocation(icon.c_str(), 0);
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
        text(L"Dynasty Warriors 3 Xtreme Legends", RectF(kLeft, 150, kW - kLeft, 210), kTitleFont, 40, hue(kCream));
        std::error_code error;
        const bool update = fs::exists(folder_ / L"game" / L"program_id.txt", error);
        if (installing_) {
            text(L"Installing", RectF(kLeft, 286, kLeft + 300, 314), kText, 16, hue(kCream));
            gauge(RectF(kLeft, 322, kLeft + 460, 338), part_);
        } else {
            const float x = kLeft + 262;
            button(kInstall, RectF(kLeft, 298, kLeft + 236, 364), update ? L"Update" : L"Install", true, 24);
            if (!notice_.empty()) text(notice_, RectF(x, 302, x + 428, 368), kText, 14.5f, hue(kBad), kLeftSide, 3);
            else text(update ? L"Your saves and settings stay." : L"Needs about 1 GB, and no administrator rights.", RectF(x, 317, x + 440, 345), kText, 15.5f, hue(kCream));
            const float w = text(L"Goes into " + folder_.wstring(), RectF(kLeft + 1, 384, kLeft + 640, 408), kSmall, 13.5f, hue(kPale));
            link(kFolder, kLeft + w + 16, 382, L"Change", 14);
        }
        footer();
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
        if (!from && page_ == Page::Options) {
            focus_ = kRow;
            return;
        }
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
        for (auto &[id, g] : glow_) {
            const float to = id && id == lit() ? 1.0f : 0.0f;
            g += (to - g) * std::min(1.0f, dt * 14);
            if (std::abs(to - g) < 0.002f) g = to;
        }
    }

    // --- the game's look ---------------------------------------------------------------------------
    void dress(std::shared_ptr<const art::Art> look) {
        if (!look || art_) return;
        art_ = std::move(look);
        dressed_ = true;
        screen_.Reset();
        dirty_ = true;
        if (hwnd_)
            for (const auto &[which, size] : {std::pair{ICON_BIG, SM_CXICON}, std::pair{ICON_SMALL, SM_CXSMICON}})
                if (const HICON icon = icon_of(art_->emblem, GetSystemMetricsForDpi(size, GetDpiForWindow(hwnd_)))) SendMessageW(hwnd_, WM_SETICON, which, reinterpret_cast<LPARAM>(icon));
    }
    // A picture in another size, with a good filter. (Pbgra, as the window wants it)
    ComPtr<IWICBitmapSource> sized(const art::Picture &p, UINT w, UINT h) {
        ComPtr<IWICBitmap> bitmap;
        ComPtr<IWICFormatConverter> plain;
        ComPtr<IWICBitmapScaler> scaler;
        if (FAILED(wic_->CreateBitmapFromMemory(static_cast<UINT>(p.w), static_cast<UINT>(p.h), GUID_WICPixelFormat32bppRGBA, static_cast<UINT>(p.w) * 4, static_cast<UINT>(p.dots.size()), const_cast<BYTE *>(p.dots.data()), &bitmap))
            || FAILED(wic_->CreateFormatConverter(&plain)) || FAILED(plain->Initialize(bitmap.Get(), GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom))
            || FAILED(wic_->CreateBitmapScaler(&scaler)) || FAILED(scaler->Initialize(plain.Get(), std::max(w, 1u), std::max(h, 1u), WICBitmapInterpolationModeHighQualityCubic))) return nullptr;
        return scaler;
    }
    HICON icon_of(const art::Picture &p, int size) {
        const auto from = sized(p, static_cast<UINT>(size), static_cast<UINT>(size));
        std::vector<BYTE> dots(static_cast<std::size_t>(size) * size * 4), mask(static_cast<std::size_t>((size + 15) / 16 * 2) * size);
        if (!from || FAILED(from->CopyPixels(nullptr, static_cast<UINT>(size) * 4, static_cast<UINT>(dots.size()), dots.data()))) return nullptr;
        ICONINFO info{TRUE, 0, 0, CreateBitmap(size, size, 1, 1, mask.data()), CreateBitmap(size, size, 1, 32, dots.data())};
        const HICON icon = CreateIconIndirect(&info);
        DeleteObject(info.hbmMask);
        DeleteObject(info.hbmColor);
        return icon;
    }
    // The same as a file, for the shortcut: one PNG with the few bytes of an .ico before it.
    fs::path icon_file() {
        if (!art_) return {};
        constexpr UINT size = 256;
        const fs::path file = places_.choices.parent_path() / L"icon.ico";
        const auto from = sized(art_->emblem, size, size);
        ComPtr<IStream> stream;
        ComPtr<IWICBitmapEncoder> encoder;
        ComPtr<IWICBitmapFrameEncode> frame;
        WICPixelFormatGUID format = GUID_WICPixelFormat32bppBGRA;
        ComPtr<IWICFormatConverter> plain;
        if (!from || FAILED(CreateStreamOnHGlobal(nullptr, TRUE, &stream)) || FAILED(wic_->CreateFormatConverter(&plain)) || FAILED(plain->Initialize(from.Get(), format, WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom))
            || FAILED(wic_->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder)) || FAILED(encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache)) || FAILED(encoder->CreateNewFrame(&frame, nullptr)) || FAILED(frame->Initialize(nullptr))
            || FAILED(frame->SetSize(size, size)) || FAILED(frame->SetPixelFormat(&format)) || FAILED(frame->WriteSource(plain.Get(), nullptr)) || FAILED(frame->Commit()) || FAILED(encoder->Commit())) return {};
        STATSTG about{};
        HGLOBAL memory = nullptr;
        if (FAILED(stream->Stat(&about, STATFLAG_NONAME)) || FAILED(GetHGlobalFromStream(stream.Get(), &memory))) return {};
        const auto bytes = static_cast<std::uint32_t>(about.cbSize.QuadPart);
        const std::uint8_t head[22] = {0, 0, 1, 0, 1, 0, 0, 0, 0, 0, 1, 0, 32, 0, static_cast<std::uint8_t>(bytes), static_cast<std::uint8_t>(bytes >> 8), static_cast<std::uint8_t>(bytes >> 16), static_cast<std::uint8_t>(bytes >> 24), 22, 0, 0, 0};
        std::FILE *f = _wfopen(file.c_str(), L"wb");
        if (!f) return {};
        const bool good = std::fwrite(head, 1, sizeof head, f) == sizeof head && std::fwrite(GlobalLock(memory), 1, bytes, f) == bytes;
        GlobalUnlock(memory);
        return std::fclose(f) == 0 && good ? file : fs::path{};
    }

    // --- drawing: the tools ------------------------------------------------------------------------
    // `k`: units of the page for one dot of the game's.
    Piece piece(const art::Picture &p, float k) {
        Piece out{nullptr, static_cast<float>(p.w) * k, static_cast<float>(p.h) * k};
        const float s = scale();
        if (const auto from = sized(p, static_cast<UINT>(std::lround(out.w * s)), static_cast<UINT>(std::lround(out.h * s)))) target_->CreateBitmapFromWicBitmap(from.Get(), nullptr, &out.bitmap);
        return out;
    }

    // Everything that belongs to one render target.
    bool make(ID2D1RenderTarget *target) {
        target_ = target;
        brush_.Reset();
        sheets_.clear();
        target->CreateSolidColorBrush(ColorF(0), &brush_);
        if (!art_) return brush_ != nullptr;
        const float cover = std::max(width_ / 640, height_ / 448) / scale();
        title_ = piece(art_->title, width_ / 640 / scale());
        wall_ = piece(art_->wall, cover);
        guard_ = piece(art_->guard, 1.75f);
        sage_ = piece(art_->sage, 1.75f);
        pad_ = piece(art_->pad, 1.7f);
        discs_ = piece(art_->discs.cut(16, 72, 224, 192), 0.44f);
        plate_ = piece(art_->plate, 54.0f / 85);
        panel_ = piece(art_->panel, 0.75f);
        choice_ = piece(art_->choice, 1.05f);
        back_ = piece(art_->back, 1.5f);
        bar_ = piece(art_->bar, 2.2f);
        // The light only adds to what is under it (its alpha is 0).
        art::Picture light = art_->lit;
        for (std::size_t i = 0; i < light.dots.size(); i += 4) {
            std::uint8_t *d = &light.dots[i];
            const auto more = [](int v) { return static_cast<std::uint8_t>(std::min(v * 2, 255)); };
            const std::uint8_t r = more(d[0]), b = more(d[2]);
            d[0] = b, d[1] = more(d[1]), d[2] = r, d[3] = 0;
        }
        lit_ = {nullptr, static_cast<float>(light.w), static_cast<float>(light.h)};
        target->CreateBitmap(D2D1::SizeU(static_cast<UINT>(light.w), static_cast<UINT>(light.h)), light.dots.data(), static_cast<UINT>(light.w) * 4, D2D1::BitmapProperties(D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED)), &lit_.bitmap);
        return brush_ && title_.bitmap && wall_.bitmap && plate_.bitmap && panel_.bitmap && lit_.bitmap;
    }

    void paint() {
        if (!screen_) {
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

    const Sheet &sheet(const art::Font &font, float k) {
        Sheet &out = sheets_[{&font, static_cast<int>(std::lround(k * 1000))}];
        if (out.bitmap) return out;
        const float whole_f = k * scale() / 4;  // (the sheet's letters are four times as large)
        constexpr int wide = 1024;
        std::vector<std::uint8_t> dots;
        int x = 0, y = 0, line = 0;
        for (const auto &[c, l] : font.letters) {
            if (!l.w) continue;
            const float f = whole_f * l.high * 4 / static_cast<float>(l.h);  // (some letters are larger on the game's page)
            const int w = std::min(wide, static_cast<int>(std::ceil(static_cast<float>(l.w) * f))), h = static_cast<int>(std::ceil(static_cast<float>(l.h) * f));
            if (x + w > wide) x = 0, y += line + 1, line = 0;
            line = std::max(line, h);
            dots.resize(static_cast<std::size_t>(wide) * (y + line + 1));
            for (int py = 0; py < h; ++py)
                for (int px = 0; px < w; ++px) {
                    // The middle of all that falls on this dot.
                    float sum = 0, all = 0;
                    const float x0 = static_cast<float>(px) / f, x1 = static_cast<float>(px + 1) / f, y0 = static_cast<float>(py) / f, y1 = static_cast<float>(py + 1) / f;
                    for (int yy = static_cast<int>(y0); static_cast<float>(yy) < y1; ++yy)
                        for (int xx = static_cast<int>(x0); static_cast<float>(xx) < x1; ++xx) {
                            const float part = (std::min(x1, static_cast<float>(xx + 1)) - std::max(x0, static_cast<float>(xx))) * (std::min(y1, static_cast<float>(yy + 1)) - std::max(y0, static_cast<float>(yy)));
                            all += part;
                            if (xx < l.w && yy < l.h) sum += part * font.solid[static_cast<std::size_t>(l.y + yy) * font.w + l.x + xx];
                        }
                    dots[static_cast<std::size_t>(y + py) * wide + x + px] = static_cast<std::uint8_t>(all > 0 ? sum / all : 0);
                }
            out.at[c] = RectF(static_cast<float>(x), static_cast<float>(y), static_cast<float>(x + w), static_cast<float>(y + h));
            x += w + 1;
        }
        target_->CreateBitmap(D2D1::SizeU(wide, static_cast<UINT>(dots.size() / wide)), dots.data(), wide, D2D1::BitmapProperties(D2D1::PixelFormat(DXGI_FORMAT_A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED)), &out.bitmap);
        return out;
    }

    enum Align { kLeftSide, kMiddle, kRightSide };
    // Text in the game's letters; false when they lack one of these (a file's name in another alphabet).
    bool letters(const std::wstring &given, Rect box, Font font, float size, Color c, Align align, int lines, float &width) {
        if (!art_) return false;
        std::wstring s;
        for (const wchar_t q : given) q == 0x2026 ? s += L"..." : s += q == L'\t' ? L' ' : q == L'\\' ? L'/' : q;  // (the game has another sign in the backslash's place)
        const art::Font *f = &art_->text;
        if (font == kTitleFont || font == kStrong) {
            std::wstring big = s;
            for (wchar_t &q : big) q = static_cast<wchar_t>(std::towupper(q));
            if (std::all_of(big.begin(), big.end(), [&](wchar_t q) { return art_->words.find(q); })) f = &art_->words, s = big;
        }
        if (!std::all_of(s.begin(), s.end(), [&](wchar_t q) { return f->find(q); })) return false;
        const bool words = f == &art_->words;
        const float k = words ? size / 18.6f : size / 22, high = size * 1.32f, middle = words ? 7.5f : 11.0f, room = box.right - box.left;
        const auto length = [&](const std::wstring &t) {
            float w = 0;
            for (const wchar_t q : t) w += f->find(q)->step * k;
            return w;
        };
        // Lines: as many as there may be, the last one cut with "...".
        std::vector<std::wstring> all;
        while (static_cast<int>(all.size()) < lines && !s.empty()) {
            const bool last = static_cast<int>(all.size()) == lines - 1;
            std::size_t n = 0, gap = 0;
            float w = 0;
            for (; n < s.size(); ++n) {
                if (w += f->find(s[n])->step * k; w > room + 2) break;
                if (s[n] == L' ') gap = n;
            }
            if (n == s.size()) {
                all.push_back(s);
                break;
            }
            if (last) {
                std::wstring cut = s.substr(0, n);
                const std::wstring dots = words ? L"" : L"...";
                while (!cut.empty() && length(cut + dots) > room) cut.pop_back();
                all.push_back(cut + dots);
                break;
            }
            const std::size_t end = gap ? gap : std::max<std::size_t>(n, 1);
            all.push_back(s.substr(0, end));
            s.erase(0, gap ? end + 1 : end);
        }
        const Sheet &from = sheet(*f, k);
        if (!from.bitmap) return false;
        const float z = scale();
        t_->SetTransform(D2D1::Matrix3x2F::Identity());
        t_->SetAntialiasMode(D2D1_ANTIALIAS_MODE_ALIASED);
        width = 0;
        for (std::size_t i = 0; i < all.size(); ++i) {
            const float w = length(all[i]);
            width = std::max(width, w);
            const float left = align == kMiddle ? (box.left + box.right - w) / 2 : align == kRightSide ? box.right - w : box.left;
            const float top = (lines > 1 ? box.top + high * (static_cast<float>(i) + 0.5f) : (box.top + box.bottom) / 2) - middle * k;
            for (const bool shade : {true, false}) {
                ID2D1SolidColorBrush *brush = ink(shade ? hue(0, 0.85f * c.a) : c);
                const float off = shade ? std::max(1.0f, std::round(1.3f * z)) : 0;
                float x = left;
                for (const wchar_t q : all[i]) {
                    const art::Letter *l = f->find(q);
                    if (const auto it = from.at.find(q); it != from.at.end()) {
                        const Rect r = it->second;
                        const float px = std::round(ox_ + (x + l->left * k) * z) + off, py = std::round(oy_ + (top + l->top * k) * z) + off;
                        t_->FillOpacityMask(from.bitmap.Get(), brush, D2D1_OPACITY_MASK_CONTENT_GRAPHICS, RectF(px, py, px + r.right - r.left, py + r.bottom - r.top), r);
                    }
                    x += l->step * k;
                }
            }
        }
        t_->SetAntialiasMode(D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
        page_place();
        return true;
    }

    IDWriteTextFormat *format(Font font, float size) {
        auto &f = formats_[{font, static_cast<int>(size * 10)}];
        if (!f) {
            const bool heavy = font == kStrong || font == kTitleFont;
            write_->CreateTextFormat(font == kMono ? L"Consolas" : heavy ? L"Segoe UI Semibold" : L"Segoe UI", nullptr, heavy ? DWRITE_FONT_WEIGHT_SEMI_BOLD : DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, size, L"en-us", &f);
            f->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
        }
        return f.Get();
    }
    // Text in a box; returns its width. One line is cut when it is too long; `lines` more than 1 wraps.
    // In the game's letters once there is a disc to read them from; before that in a font of Windows.
    float text(const std::wstring &s, Rect box, Font font, float size, Color c, Align align = kLeftSide, int lines = 1) {
        if (float w = 0; letters(s, box, font, size, c, align, lines, w)) return w;
        ComPtr<IDWriteTextLayout> layout;
        if (FAILED(write_->CreateTextLayout(s.c_str(), static_cast<UINT32>(s.size()), format(font, size), box.right - box.left, box.bottom - box.top, &layout))) return 0;
        layout->SetTextAlignment(align == kMiddle ? DWRITE_TEXT_ALIGNMENT_CENTER : align == kRightSide ? DWRITE_TEXT_ALIGNMENT_TRAILING : DWRITE_TEXT_ALIGNMENT_LEADING);
        layout->SetParagraphAlignment(lines > 1 ? DWRITE_PARAGRAPH_ALIGNMENT_NEAR : DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        if (lines > 1) layout->SetWordWrapping(DWRITE_WORD_WRAPPING_WRAP);
        DWRITE_TRIMMING trim{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
        ComPtr<IDWriteInlineObject> dots;
        write_->CreateEllipsisTrimmingSign(format(font, size), &dots);
        layout->SetTrimming(&trim, dots.Get());
        t_->DrawTextLayout(Point2F(box.left, box.top), layout.Get(), ink(c), D2D1_DRAW_TEXT_OPTIONS_CLIP);
        DWRITE_TEXT_METRICS m{};
        layout->GetMetrics(&m);
        return m.width;
    }
    float text(const std::string &s, Rect box, Font font, float size, Color c, Align align = kLeftSide, int lines = 1) { return text(setup::wide(s), box, font, size, c, align, lines); }

    void box(Rect r, Color fill, Color edge) {
        if (fill.a > 0) t_->FillRectangle(r, ink(fill));
        if (edge.a > 0) t_->DrawRectangle(RectF(r.left + 0.5f, r.top + 0.5f, r.right - 0.5f, r.bottom - 0.5f), ink(edge), 1);
    }
    void whole(const Piece &p, float x, float y, float strength = 1) {
        if (p.bitmap) t_->DrawBitmap(p.bitmap.Get(), RectF(x, y, x + p.w, y + p.h), strength * alpha_, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
    }
    // A frame in any size: its corners stay as they are, what is between them is drawn out. The corners
    // are parts of the picture; k: how large they become.
    void frame(const Piece &p, Rect r, Rect corner, float k, float strength = 1) {
        if (!p.bitmap) return;
        const D2D1_SIZE_F all = p.bitmap->GetSize();
        const float fx = all.width / p.w, fy = all.height / p.h;
        const float from_x[] = {0, corner.left, p.w - corner.right, p.w}, from_y[] = {0, corner.top, p.h - corner.bottom, p.h};
        const float to_x[] = {r.left, r.left + corner.left * k, r.right - corner.right * k, r.right}, to_y[] = {r.top, r.top + corner.top * k, r.bottom - corner.bottom * k, r.bottom};
        t_->SetAntialiasMode(D2D1_ANTIALIAS_MODE_ALIASED);  // (no seams)
        for (int y = 0; y < 3; ++y)
            for (int x = 0; x < 3; ++x)
                if (to_x[x + 1] > to_x[x] && to_y[y + 1] > to_y[y])
                    t_->DrawBitmap(p.bitmap.Get(), RectF(to_x[x], to_y[y], to_x[x + 1], to_y[y + 1]), strength * alpha_, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR, RectF(from_x[x] * fx, from_y[y] * fy, from_x[x + 1] * fx, from_y[y + 1] * fy));
        t_->SetAntialiasMode(D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
    }
    void panel(Rect r, float k = 1) {
        if (art_) {
            frame(panel_, r, RectF(6, 6, 6, 6), k);
            t_->FillRectangle(RectF(r.left + 3, r.top + 3, r.right - 3, r.bottom - 3), ink(hue(0, 0.30f)));
        } else box(r, hue(0x000000, 0.35f), hue(kGold, 0.35f));
    }
    void item(int id, Rect r) { items_.push_back({id, r}); }
    float lit_of(int id) const {
        const auto it = glow_.find(id);
        return it == glow_.end() ? 0 : it->second;
    }

    void button(int id, Rect r, const std::wstring &label, bool on = true, float size = 17, bool here = false) {
        const float g = on ? lit_of(id) : 0;
        if (down_ == id && on) r.top += 1, r.bottom += 1;
        if (art_) {
            const float k = (r.bottom - r.top) / plate_.h, q = (r.bottom - r.top) / lit_.h;
            frame(plate_, r, RectF(33, 0, 6, 0), k, on ? 1.0f : 0.6f);
            if (g > 0.01f || here) frame(lit_, r, RectF(56, 0, 24, 0), q, here ? 1.0f : g);
        } else box(r, hue(g > 0.01f ? 0x4A2A14 : 0x1E120B, on ? 1.0f : 0.5f), hue(kGold, on ? 0.45f + 0.5f * g : 0.2f));
        text(label, RectF(r.left + (art_ ? 8 : 0), r.top, r.right, r.bottom), kTitleFont, size, hue(g > 0.4f && !art_ ? kGold : kCream, on ? 1.0f : 0.4f), kMiddle);
        item(id, r);
    }
    // A word to press; returns where the next one starts.
    float link(int id, float x, float y, const std::wstring &label, float size = 15.5f) {
        const float g = lit_of(id);
        const float w = text(label, RectF(x, y, x + 400, y + 26), kText, size, hue(g > 0.4f ? kGold : kCream));
        item(id, RectF(x - 8, y - 5, x + w + 8, y + 31));
        return x + w + 30;
    }

    // --- drawing: the background and the pages ---------------------------------------------------------
    static bool titled(Page page) { return page == Page::Home; }
    void scene() {
        t_->SetTransform(D2D1::Matrix3x2F::Identity());
        t_->Clear(hue(0x120A06));
        if (!art_) return;
        const auto all = [&](const Piece &p, float y, float strength) {
            const float w = p.w * scale(), h = p.h * scale(), x = (width_ - w) / 2;
            t_->DrawBitmap(p.bitmap.Get(), RectF(x, y, x + w, y + h), strength, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
        };
        const float in = ease(turn_), title = titled(page_) ? (titled(old_page_) ? 1 : in) : titled(old_page_) ? 1 - in : 0;
        alpha_ = 1;
        if (title < 1) {
            all(wall_, (height_ - wall_.h * scale()) / 2, 1);
            t_->FillRectangle(RectF(0, 0, width_, height_), ink(hue(0, 0.35f)));
        }
        // (a little of its top is left out, so that the buttons have room under the name)
        if (title > 0) all(title_, (height_ - kH * scale()) / 2 - 22 * width_ / 640, title);
    }

    void footer() {
        text(L"A fan project, not connected with KOEI TECMO. It plays from your own discs.", RectF(kLeft, 640, 800, 664), kSmall, 12.5f, hue(kDim));
        if (!places_.launcher && page_ == Page::Home && !install_)
            button(kShortcut, RectF(kW - kLeft - 306, 635, kW - kLeft, 671), shortcut_ ? L"Shortcut created" : L"Create desktop shortcut", true, 13.5f);
    }

    // The buttons of the first pages.
    void row() {
        const float y = 574, h = 54, w = 186;
        float x = kLeft;
        std::string problem;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            problem = build_problem_;
        }
        if (!building_ && !problem.empty()) button(kBuild, RectF(x, y, x + 200, y + h), L"Try again", true, 21);
        else button(kPlay, RectF(x, y, x + 200, y + h), playing_ ? L"Starting" : L"Play", can_play(), 24);
        x += 212;
        for (const auto &[id, name] : {std::pair{kOptions, L"Options"}, std::pair{kControls, L"Controls"}, std::pair{kDiscs, L"Discs"}, std::pair{kSaves, L"Saves"}}) {
            button(id, RectF(x, y, x + w, y + h), name, true, 18, id == kDiscs && page_ == Page::Discs);
            x += w + 12;
        }
    }

    Rect card(int i) const { return RectF(kLeft, 100.0f + i * 134, kLeft + 640, 220.0f + i * 134); }

    void disc_card(int i) {
        const Slot &s = slots_[i];
        const bool included = i == 1 && both_ && (s.state == State::Empty || (s.state == State::Good && s.by_itself));
        const Rect r = card(i);
        const bool over = dragging_ && (drag_slot_ == i || drag_slot_ < 0);
        panel(r);
        if (over) t_->FillRectangle(RectF(r.left + 4, r.top + 4, r.right - 4, r.bottom - 4), ink(hue(kGold, 0.18f)));
        const State shown = included ? State::Good : s.state;
        float x = r.left + 24;
        if (art_) {
            whole(discs_, r.left + 16, r.top + 18, shown == State::Good ? 1.0f : shown == State::Checking ? 0.55f + 0.35f * std::sin(static_cast<float>(time_) * 6) : 0.25f);
            x = r.left + 128;
        }
        const float right = r.right - 138;
        const bool two = s.state == State::Bad;
        text(i ? L"Original" : L"Xtreme Legends", RectF(x, r.top + (two ? 12 : 24), right, r.top + (two ? 38 : 54)), kTitleFont, 21, hue(kCream));
        std::string line;
        Color c = hue(kPale);
        if (included) line = "In the same image as Xtreme Legends", c = hue(kGold);
        else if (s.state == State::Empty) line = dragging_ ? "Drop it here" : i ? "Dynasty Warriors 3 (USA). Not needed." : "Dynasty Warriors 3 Xtreme Legends (USA)";
        else if (s.state == State::Checking) line = "Checking " + setup::narrow(s.path.filename().wstring());
        else if (s.state == State::Good) line = setup::narrow(s.path.filename().wstring()), c = hue(kGold);
        else line = s.note, c = hue(kBad);
        if (two) text(line, RectF(x, r.top + 42, right, r.bottom - 6), kText, 14, c, kLeftSide, 4);
        else text(line, RectF(x, r.top + 62, right, r.top + 90), kText, 14.5f, c);
        if (!included && s.state != State::Checking) {
            const bool take_out = i == 1 && s.state != State::Empty;
            button(i ? kChooseDw3 : kChooseXl, RectF(r.right - 130, r.top + (take_out ? 22.0f : 41.0f), r.right - 18, r.top + (take_out ? 60.0f : 79.0f)), s.state == State::Empty ? L"Choose" : L"Change", true, 13.5f);
            if (take_out) button(kRemoveDw3, RectF(r.right - 130, r.top + 66, r.right - 18, r.top + 104), L"Remove", true, 13.5f);
        }
    }

    void gauge(Rect r, float part) {
        if (art_) {
            // The volume's bar, as far as it has come.
            t_->FillRectangle(r, ink(hue(0, 0.8f)));
            const auto from = bar_.bitmap->GetSize();
            const auto draw_to = [&](float to, float strength) { t_->DrawBitmap(bar_.bitmap.Get(), RectF(r.left, r.top, r.left + (r.right - r.left) * to, r.bottom), strength * alpha_, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR, RectF(0, 0, from.width * to, from.height)); };
            draw_to(1, 0.22f);
            if (part > 0.002f) draw_to(std::min(part, 1.0f), 1);
        } else {
            box(r, hue(0, 0.5f), hue(kGold, 0.5f));
            t_->FillRectangle(RectF(r.left + 3, r.top + 3, r.left + 3 + (r.right - r.left - 6) * part, r.bottom - 3), ink(hue(kGold)));
        }
    }

    // The bar while the game is made, or why that stopped, or what else is wrong. False: nothing to show.
    bool making(float y) {
        std::string line, problem;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            line = build_text_;
            problem = build_problem_;
        }
        if (building_) {
            const float w = text(line, RectF(kLeft, y, kLeft + 620, y + 26), kText, 16, hue(kCream));
            text(L"Only once.", RectF(kLeft + w + 14, y, kLeft + 800, y + 26), kText, 14.5f, hue(kPale));
            gauge(RectF(kLeft, y + 25, kLeft + 640, y + 37), build_part_);
            return true;
        }
        if (!broken_.empty()) problem = broken_;
        if (problem.empty()) problem = notice_;
        if (problem.empty()) return false;
        const Rect r = RectF(kLeft, y - 24, kLeft + 760, y + 42);
        panel(r);
        text(problem, RectF(r.left + 14, r.top + 7, r.right - 14, r.bottom - 5), kText, 14, hue(kBad), kLeftSide, 3);
        return true;
    }

    void page_home() {
        if (!art_) text(L"Dynasty Warriors 3 Xtreme Legends", RectF(0, 250, kW, 310), kTitleFont, 40, hue(kCream), kMiddle);
        if (!making(530) && slots_[0].state == State::Checking && !art_) text(L"Checking your discs", RectF(kLeft, 530, kLeft + 400, 556), kText, 15.5f, hue(kPale));
        row();
        footer();
    }

    void page_discs() {
        back_heading(L"Discs", L"", slots_[0].state == State::Good || !broken_.empty());
        if (art_) whole(guard_, 516, 40);
        disc_card(0);
        disc_card(1);
        if (!making(400)) {
            std::wstring line;
            const bool two = both_ || slots_[1].state == State::Good;
            if (searching_ && !(slots_[0].state == State::Good && two)) line = L"Looking for your discs on this PC" + std::wstring(1 + static_cast<std::size_t>(time_ * 3) % 3, L'.');
            else if (slots_[0].state == State::Empty) line = L"Choose your .iso or .chd files, or drop them here.";
            text(line, RectF(kLeft, 380, kLeft + 620, 408), kText, 15.5f, hue(kCream));
        }
        row();
        footer();
    }

    void back_heading(const std::wstring &name, const std::wstring &more, bool back = true) {
        float x = kLeft;
        if (back) {
            const float g = lit_of(kBack);
            const Rect r = RectF(kLeft - 12, 34, kLeft + 26, 80);
            if (art_) whole(back_, kLeft - g * 3, 43, 0.75f + 0.25f * g);
            else text(L"<", r, kTitleFont, 26, hue(g > 0.4f ? kCream : kGold), kMiddle);
            item(kBack, r);
            x += 34;
        }
        const float w = text(name, RectF(x, 32, x + 600, 82), kTitleFont, 31, hue(kCream));
        if (!more.empty()) text(more, RectF(x + w + 24, 46, kLeft + 960, 76), kText, 14, hue(kPale));
    }

    void page_options() {
        if (art_) whole(sage_, 640, 60);
        back_heading(L"Options", L"The rest is in the game: OPTIONS, then GRAPHICS.");
        setup::Values now = values_;
        if (!now.contains("full_screen")) now["full_screen"] = choices_.fullscreen ? "1" : "0";   // (settings from 1.12 or older)
        now.insert(defaults_.begin(), defaults_.end());   // (settings that are newer than the file)
        const float top = 104, high = std::min(46.0f, 460.0f / static_cast<float>(options_.size())), right = kLeft + 660;
        panel(RectF(kLeft - 14, top - 10, right + 14, top + high * options_.size() + 10));
        int shown = 0;
        for (int i = 0; i < static_cast<int>(options_.size()); ++i) {
            const options::Row &row = options_[i];
            const float y = top + high * i;
            item(kRow + i, RectF(kLeft - 6, y, right + 6, y + high));
            const float g = std::max({lit_of(kRow + i), lit_of(kLess + i), lit_of(kMore + i)});
            const int l = lit();
            if (l == kRow + i || l == kLess + i || l == kMore + i) shown = i;
            text(row.label, RectF(kLeft + 8, y, kLeft + 330, y + high), kTitleFont, 17, hue(g > 0.4f ? kGold : kCream));
            const int at = options::current(row, now);
            const Rect r = RectF(right - 300, y + 5, right - 4, y + high - 5);
            if (art_) {
                t_->FillRectangle(r, ink(hue(0, 0.5f)));
                frame(choice_, r, RectF(12, 14, 12, 14), (r.bottom - r.top) / choice_.h, 0.45f + 0.55f * g);
            } else {
                box(r, hue(0, 0.4f), hue(kGold, 0.35f + 0.6f * g));
                text(L"<", RectF(r.left, r.top, r.left + 26, r.bottom), kText, 16, hue(kGold), kMiddle);
                text(L">", RectF(r.right - 26, r.top, r.right, r.bottom), kText, 16, hue(kGold), kMiddle);
            }
            item(kLess + i, RectF(r.left, y + 2, r.left + 44, y + high - 2));
            item(kMore + i, RectF(r.right - 44, y + 2, r.right, y + high - 2));
            text(at < 0 ? "Your own choice" : row.choices[at].label, RectF(r.left + 24, r.top, r.right - 24, r.bottom), kText, 16.5f, hue(at < 0 ? kPale : g > 0.4f ? kGold : kCream), kMiddle);
        }
        text(options_[shown].help, RectF(kLeft - 2, top + high * options_.size() + 18, 900, top + high * options_.size() + 46), kText, 15, hue(kCream));
        footer();
    }

    // A key's cap; returns where the next thing starts.
    float cap(float x, float y, const std::wstring &name) {
        const float w = std::max(30.0f, 18.0f + 8.4f * static_cast<float>(name.size()));
        panel(RectF(x, y, x + w, y + 28), 0.7f);
        text(name, RectF(x, y, x + w, y + 28), kText, 14, hue(kCream), kMiddle);
        return x + w + 5;
    }

    void page_controls() {
        back_heading(L"Controls", L"");
        if (art_) whole(pad_, 786, 230);
        panel(RectF(kLeft - 14, 94, kLeft + 700, 606));
        struct Line {
            std::vector<const wchar_t *> keys;
            const wchar_t *pad, *what;
        };
        const Line lines[] = {
            {{L"\u2190", L"\u2191", L"\u2193", L"\u2192"}, L"Left stick", L"Move"},
            {{L"A"}, L"Square / X", L"Attack"},
            {{L"S"}, L"Triangle / Y", L"Charge attack"},
            {{L"X"}, L"Circle / B", L"Musou attack"},
            {{L"Z"}, L"Cross / A", L"Jump, get on a horse, confirm"},
            {{L"Q"}, L"L1 / LB", L"Guard, camera behind you"},
            {{L"W"}, L"R1 / RB", L"Bow"},
            {{L"1"}, L"L2 / LT", L"Officers' names and health"},
            {{L"2"}, L"R2 / RT", L"Whole map or local map"},
            {{L"3"}, L"L3 / left stick", L"Your horse, if Summon horse is on"},
            {{L"Enter"}, L"Start", L"Pause"},
            {{L"Backspace"}, L"Select / Back", L"Select"},
            {{L"F10"}, L"", L"All settings, in the game"},
            {{L"F11"}, L"", L"Full screen on and off"},
        };
        text(L"Keyboard", RectF(kLeft + 8, 104, kLeft + 200, 130), kStrong, 13.5f, hue(kGold));
        text(L"Controller", RectF(kLeft + 200, 104, kLeft + 400, 130), kStrong, 13.5f, hue(kGold));
        float y = 136;
        for (const Line &l : lines) {
            float x = kLeft + 8;
            for (const wchar_t *k : l.keys) x = cap(x, y, k);
            text(l.pad, RectF(kLeft + 200, y, kLeft + 380, y + 28), kText, 15, hue(kPale));
            text(l.what, RectF(kLeft + 390, y, kLeft + 694, y + 28), kText, 15, hue(kCream));
            y += 33;
        }
        footer();
    }

    void page_stopped() {
        if (art_) whole(sage_, 640, 60);
        back_heading(L"The game stopped", L"");
        text(stopped_, RectF(kLeft, 92, kLeft + 700, 134), kText, 16, hue(kCream), kLeftSide, 2);
        text(L"Often a newer driver for the graphics card fixes this. Check too that your discs are still in their place.", RectF(kLeft, 138, kLeft + 700, 184), kText, 15, hue(kPale), kLeftSide, 2);
        if (!log_.empty()) {
            panel(RectF(kLeft - 2, 196, kLeft + 740, 418));
            float y = 208;
            for (const std::string &line : log_) {
                text(line, RectF(kLeft + 14, y, kLeft + 726, y + 20), kMono, 12.5f, hue(kPale));
                y += 22;
            }
        }
        const float y = log_.empty() ? 214.0f : 444.0f;
        button(kPlay, RectF(kLeft, y, kLeft + 230, y + 54), L"Play again", can_play(), 21);
        button(kOpenLog, RectF(kLeft + 242, y + 6, kLeft + 442, y + 48), L"Open the log", true, 15);
        button(kCopy, RectF(kLeft + 454, y + 6, kLeft + 714, y + 48), L"Copy for a report", true, 15);
        footer();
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

    // From the page's units to the window's dots.
    void page_place() { t_->SetTransform(D2D1::Matrix3x2F::Scale(scale(), scale()) * D2D1::Matrix3x2F::Translation(ox_, oy_)); }

    void draw(ID2D1RenderTarget *target) {
        t_ = target;
        t_->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
        if (!smooth_) write_->CreateCustomRenderingParams(1.8f, 0.4f, 0, DWRITE_PIXEL_GEOMETRY_FLAT, DWRITE_RENDERING_MODE_NATURAL_SYMMETRIC, &smooth_);
        t_->SetTextRenderingParams(smooth_.Get());
        scene();
        const float s = scale(), x = (width_ - kW * s) / 2, y = (height_ - kH * s) / 2;
        const auto page_at = [&](float shift) {
            ox_ = x + shift * s, oy_ = y;
            page_place();
        };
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
        if (!couch_)
            for (const int id : {kMinimize, kClose}) {
                const Rect r = id == kClose ? RectF(kW - 46, 0, kW, 34) : RectF(kW - 92, 0, kW - 46, 34);
                text(id == kClose ? L"\u00D7" : L"-", r, kText, id == kClose ? 17.0f : 24.0f, hue(lit_of(id) > 0.4f ? kGold : kCream), kMiddle);
                item(id, r);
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
