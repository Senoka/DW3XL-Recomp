#include "setup.hpp"

#include "maker.hpp"

#include <windows.h>

#include <cstdio>
#include <cstring>
#include <set>

namespace setup {

namespace {

// The game's program (until 1.2 there was one for each squad size): its patches, where the patched game program goes,
// the compiled program that runs it, its list of changes made while it runs.
struct Program {
    const char *patches, *program, *exe, *list;
};
constexpr Program kPrograms[] = {
    {"program.delta", "SLUS_206.17", "ps2run.exe", "patches.txt"},
};
constexpr int kKeepLogs = 5;

using Bytes = std::vector<std::uint8_t>;

Bytes load(const fs::path &path) {
    Bytes data;
    if (std::FILE *f = _wfopen(path.c_str(), L"rb")) {
        _fseeki64(f, 0, SEEK_END);
        data.resize(static_cast<std::size_t>(_ftelli64(f)));
        _fseeki64(f, 0, SEEK_SET);
        data.resize(std::fread(data.data(), 1, data.size(), f));
        std::fclose(f);
    }
    return data;
}
std::string load_text(const fs::path &path) {
    const Bytes data = load(path);
    std::string text(data.begin(), data.end());
    if (text.starts_with("\xEF\xBB\xBF")) text.erase(0, 3);
    return text;
}
// All of it or nothing: a file that is cut off half way never takes the good one's place.
bool store(const fs::path &path, const void *data, std::size_t size) {
    std::error_code error;
    fs::create_directories(path.parent_path(), error);
    fs::path part = path;
    part += L".new";
    std::FILE *f = _wfopen(part.c_str(), L"wb");
    if (!f) return false;
    const bool written = std::fwrite(data, 1, size, f) == size;
    if (std::fclose(f) != 0 || !written || !MoveFileExW(part.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING)) {
        fs::remove(part, error);
        return false;
    }
    return true;
}
bool store(const fs::path &path, const std::string &text) { return store(path, text.data(), text.size()); }

std::uint32_t u32(const Bytes &data, std::size_t at) {
    std::uint32_t v = 0;
    if (at + 4 <= data.size()) std::memcpy(&v, &data[at], 4);
    return v;
}
std::string hex(const Bytes &data, std::size_t at, std::size_t count) {
    std::string text;
    for (std::size_t i = at; i < at + count && i < data.size(); ++i) {
        text += "0123456789ABCDEF"[data[i] >> 4];
        text += "0123456789ABCDEF"[data[i] & 15];
    }
    return text;
}
std::string trimmed(std::string s) {
    while (!s.empty() && std::strchr(" \t\r\n", s.back())) s.pop_back();
    while (!s.empty() && std::strchr(" \t\r\n", s.front())) s.erase(0, 1);
    return s;
}
std::vector<std::string> lines(const std::string &text) {
    std::vector<std::string> out;
    for (std::size_t at = 0; at < text.size();) {
        const std::size_t end = std::min(text.find('\n', at), text.size());
        out.push_back(text.substr(at, end - at));
        if (!out.back().empty() && out.back().back() == '\r') out.back().pop_back();
        at = end + 1;
    }
    return out;
}
fs::path under(const fs::path &folder, const char *name) { return folder / fs::path(name).make_preferred(); }

// Is this one of the package's patch files? (packaging/make_elf_delta.py has the layout.)
bool good_delta(const Bytes &d) { return d.size() >= 84 && std::memcmp(d.data(), "DW3D", 4) == 0 && u32(d, 4) == 1; }

// The patched program from the disc's own; empty when the patch file is damaged.
Bytes patched(const Bytes &source, const Bytes &delta) {
    Bytes out(u32(delta, 44));
    std::size_t at = 84, pos = 0;
    for (std::uint32_t i = 0, count = u32(delta, 80); i < count; ++i) {
        if (at + 5 > delta.size()) return {};
        const std::uint8_t kind = delta[at];
        const std::size_t length = u32(delta, at + 1);
        at += 5;
        if (pos + length > out.size()) return {};
        if (kind == 0) {
            const std::size_t from = u32(delta, at);
            at += 4;
            if (from + length > source.size()) return {};
            std::memcpy(&out[pos], &source[from], length);
        } else if (kind == 1) {
            if (at + length > delta.size()) return {};
            std::memcpy(&out[pos], &delta[at], length);
            at += length;
        }
        pos += length;
    }
    return pos == out.size() ? out : Bytes{};
}

// The game program takes its paths as UTF-8, which needs Windows 10 version 1903. Before that only
// the letters of the PC's own language arrive: the file's short name stands in for the others.
std::wstring usable(const fs::path &path) {
    using GetVersion = LONG(WINAPI *)(OSVERSIONINFOW *);
    static const bool any_letter = [] {
        OSVERSIONINFOW v{sizeof v};
        const auto get = reinterpret_cast<GetVersion>(reinterpret_cast<void *>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "RtlGetVersion")));
        return !get || get(&v) != 0 || v.dwBuildNumber >= 18362;
    }();
    std::wstring text = path.wstring();
    if (any_letter) return text;
    BOOL lost = FALSE;
    WideCharToMultiByte(CP_ACP, WC_NO_BEST_FIT_CHARS, text.c_str(), -1, nullptr, 0, nullptr, &lost);
    if (lost) {
        wchar_t brief[MAX_PATH * 4];
        const DWORD n = GetShortPathNameW(text.c_str(), brief, MAX_PATH * 4);
        if (n && n < MAX_PATH * 4) text = brief;
    }
    return text;
}

// One argument for a command line, quoted the way the C runtime takes it apart again.
std::wstring quoted(const std::wstring &text) {
    if (!text.empty() && text.find_first_of(L" \t\"") == text.npos) return text;
    std::wstring out = L"\"";
    std::size_t slashes = 0;
    for (const wchar_t c : text) {
        if (c == L'\\') {
            ++slashes;
            continue;
        }
        out.append(c == L'"' ? slashes * 2 + 1 : slashes, L'\\');
        slashes = 0;
        out += c;
    }
    out.append(slashes * 2, L'\\');
    return out + L"\"";
}

fs::path environment_path(const wchar_t *name) {
    wchar_t text[32768];
    const DWORD n = GetEnvironmentVariableW(name, text, 32768);
    return n && n < 32768 ? fs::path(text) : fs::path();
}

}

std::wstring wide(const std::string &s) {
    std::wstring out(static_cast<std::size_t>(MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0)), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), static_cast<int>(out.size()));
    return out;
}
std::string narrow(const std::wstring &s) {
    std::string out(static_cast<std::size_t>(WideCharToMultiByte(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0, nullptr, nullptr)), '\0');
    WideCharToMultiByte(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), static_cast<int>(out.size()), nullptr, nullptr);
    return out;
}

Places find_places(const fs::path &given) {
    Places p;
    wchar_t self[32768];
    GetModuleFileNameW(nullptr, self, 32768);
    p.root = fs::path(self).parent_path();
    p.game = p.root / L"game";
    p.launcher = environment_path(L"RECOMPLAUNCHER") == L"1";
    // (the variable first: a launcher that runs this through Proton gives it as Windows names it)
    fs::path data = environment_path(L"RECOMPLAUNCHER_DATA");
    if (data.empty()) data = given;
    if (!data.empty()) {
        std::error_code error;
        data = fs::absolute(data, error);
        p.programs = data / L"build";
        p.settings = data / L"settings.ini";
        p.saves = data / L"saves";
        p.logs = data / L"logs";
        p.choices = data / L"setup.txt";
    } else {
        p.programs = p.game / L"data";
        p.settings = p.root / L"settings.ini";
        p.saves = p.root / L"saves";
        p.logs = p.game / L"logs";
        p.choices = p.programs / L"setup.txt";
    }
    return p;
}

Choices load_choices(const Places &places) {
    Choices c;
    std::error_code error;
    if (fs::exists(places.choices, error)) {
        for (const std::string &line : lines(load_text(places.choices))) {
            const auto eq = line.find('=');
            if (eq == std::string::npos) continue;
            const std::string key = line.substr(0, eq), value = line.substr(eq + 1);
            if (key == "game") c.game = wide(value);
            else if (key == "original") c.original = wide(value);
            else if (key == "fullscreen") c.fullscreen = value == "1";
        }
        // (until 1.12 it was kept here; now it is one of the settings, which the game changes as well)
        if (c.fullscreen && prepare_folders(places).empty() && save_values(places.settings, {{"full_screen", "1"}})) c.fullscreen = false, save_choices(places, c);
        return c;
    }
    // The packages before this program kept the paths in two files, in the console's letters.
    const auto old = [&](const wchar_t *name) {
        const auto all = lines(load_text(places.programs / name));
        if (all.empty()) return fs::path();
        const std::string line = trimmed(all[0]);
        std::wstring text(line.size(), L'\0');
        text.resize(static_cast<std::size_t>(std::max(0, MultiByteToWideChar(CP_OEMCP, 0, line.data(), static_cast<int>(line.size()), text.data(), static_cast<int>(text.size())))));
        return fs::path(text);
    };
    c.game = old(L"disc_path.txt");
    c.original = old(L"original_disc_path.txt");
    return c;
}

bool save_choices(const Places &places, const Choices &c) {
    return store(places.choices, "game=" + narrow(c.game.wstring()) + "\r\noriginal=" + narrow(c.original.wstring()) + "\r\nfullscreen=" + (c.fullscreen ? "1" : "0") + "\r\n");
}

std::string package_problem(const Places &places) {
    std::error_code error;
    std::vector<std::string> needed{"SDL2.dll", "wgpu_native.dll", "libunwind.dll", "program_id.txt", "settings.default.ini"};
    for (const char *name : {"make/id.txt", "make/bin/eerecomp.exe", "make/bin/vurecomp.exe", "make/bin/ioprecomp.exe", "make/engine/libps2runtime.a", "make/llvm/bin/clang++.exe", "make/llvm/bin/ld.lld.exe", "make/recipe/vu.txt"}) needed.push_back(name);
    for (const Program &s : kPrograms) needed.insert(needed.end(), {s.patches, s.list});
    for (const std::string &name : needed)
        if (!fs::exists(places.game / name, error)) return "This folder is not complete: game\\" + name + " is missing. Unpack the whole download again.";
    std::string wanted;
    for (const Program &s : kPrograms) {
        const Bytes delta = load(places.game / s.patches);
        const std::string here = hex(delta, 12, 32);
        if (!good_delta(delta) || (!wanted.empty() && here != wanted)) return std::string("game\\") + s.patches + " is damaged. Unpack the whole download again.";
        wanted = here;
    }
    return "";
}

std::string stopped(unsigned long code) {
    if (code == 0xC0000135) return "A file the game needs is missing (3221225781). Unpack or install the whole download again.";
    return "The game stopped with an error (" + std::to_string(code) + ").";
}

std::string wanted_program(const Places &places) { return hex(load(places.game / kPrograms[0].patches), 12, 32); }

bool ready(const Places &places) {
    const std::string id = trimmed(load_text(places.game / L"program_id.txt"));
    if (id.empty() || trimmed(load_text(places.programs / L"ready.txt")) != id) return false;
    std::error_code error;
    for (const Program &s : kPrograms)
        if (fs::file_size(under(places.programs, s.program), error) != u32(load(places.game / s.patches), 44) || error || !fs::exists(places.programs / s.exe, error)) return false;
    return true;
}

std::string prepare_folders(const Places &places) {
    std::error_code error;
    fs::create_directories(places.saves, error);
    fs::create_directories(places.logs, error);
    if (!fs::exists(places.settings, error)) {
        const Bytes defaults = load(places.game / L"settings.default.ini");
        if (!store(places.settings, defaults.data(), defaults.size())) return "The settings could not be written to " + narrow(places.settings.wstring()) + ". Is the folder read-only, or the drive full?";
    }
    return "";
}

std::string prepare(const Places &places, const discs::Disc &disc, const std::function<void(double, const std::string &)> &progress) {
    const Bytes &program = disc.program;
    const std::string full = "The game could not be written to " + narrow(places.programs.wstring()) + ". Is the folder read-only, or the drive full?";
    std::error_code error;
    fs::create_directories(places.programs, error);
    // Gone until everything is there: a setup that was cut short never looks finished.
    fs::remove(places.programs / L"ready.txt", error);
    // What versions before 1.3 made for the other squad sizes.
    for (const wchar_t *old : {L"2x", L"max", L"4x", L"100"}) {
        fs::remove(places.programs / (std::wstring(L"ps2run-") + old + L".exe"), error);
        fs::remove(places.programs / old / L"SLUS_206.17", error);
        fs::remove(places.programs / old, error);
        fs::remove(places.game / (std::wstring(L"program_") + old + L".delta"), error);
        fs::remove(places.game / (std::wstring(L"patches_") + old + L".txt"), error);
    }
    std::vector<maker::Version> versions;
    for (const Program &s : kPrograms) {
        const Bytes delta = load(places.game / s.patches);
        const std::string result = hex(delta, 48, 32);
        const fs::path file = under(places.programs, s.program);
        versions.push_back({file, s.exe});
        if (fs::exists(file, error) && discs::sha256(load(file)) == result) continue;
        const Bytes made = good_delta(delta) ? patched(program, delta) : Bytes{};
        if (made.empty() || discs::sha256(made) != result) return std::string("game\\") + s.patches + " is damaged. Unpack the whole download again.";
        if (!store(file, made.data(), made.size())) return full;
    }
    if (const std::string problem = prepare_folders(places); !problem.empty()) return problem;
    if (const std::string problem = maker::make(places, program, disc.overlays, disc.modules, versions, progress); !problem.empty()) return problem;
    if (!store(places.programs / L"ready.txt", trimmed(load_text(places.game / L"program_id.txt")) + "\r\n")) return full;
    progress(1.0, "Ready");
    return "";
}

Values load_values(const fs::path &file) {
    Values values;
    for (const std::string &line : lines(load_text(file))) {
        const auto eq = line.find('=');
        if (line.empty() || line[0] == '#' || line[0] == ';' || eq == std::string::npos) continue;
        values[trimmed(line.substr(0, eq))] = trimmed(line.substr(eq + 1));
    }
    return values;
}

bool save_values(const fs::path &file, const Values &changed) {
    std::set<std::string> written;
    std::string out;
    for (const std::string &line : lines(load_text(file))) {
        const auto eq = line.find('=');
        const std::string key = line.empty() || line[0] == '#' || line[0] == ';' || eq == std::string::npos ? "" : trimmed(line.substr(0, eq));
        const auto it = changed.find(key);
        if (key.empty() || it == changed.end()) out += line + "\n";
        else if (written.insert(key).second) out += key + "=" + it->second + "\n";
    }
    for (const auto &[key, value] : changed)
        if (!written.count(key)) out += key + "=" + value + "\n";
    return store(file, out);
}

unsigned long play(const Places &places, const Choices &choices, const Run &run, std::string &problem) {
    problem = prepare_folders(places);
    if (!problem.empty()) return 1;
    const Program &game = kPrograms[0];

    // logs\play.log, with the last few starts beside it (play-1.log is the one before this).
    std::error_code error;
    const auto log = [&](int n) { return places.logs / (n ? L"play-" + std::to_wstring(n) + L".log" : std::wstring(L"play.log")); };
    for (int n = kKeepLogs - 1; n > 0; --n) MoveFileExW(log(n - 1).c_str(), log(n).c_str(), MOVEFILE_REPLACE_EXISTING);

    std::vector<std::wstring> words{usable(places.programs / game.exe), usable(under(places.programs, game.program)), L"--patches", usable(places.game / game.list), L"--settings", usable(places.settings),
                                    L"--log-dir", usable(places.logs), L"--disc", usable(choices.game)};
    if (!choices.original.empty()) words.insert(words.end(), {L"--original-disc", usable(choices.original)});
    words.insert(words.end(), {L"--window", L"--memcard", usable(places.saves / L"dw3xl.ps2")});
    if (choices.fullscreen) words.push_back(L"--fullscreen");
    words.insert(words.end(), run.more.begin(), run.more.end());
    std::wstring line;
    for (const std::wstring &w : words) line += (line.empty() ? L"" : L" ") + quoted(w);

    // (a game made by 1.8 or older has no libunwind.dll beside it)
    for (const wchar_t *library : kLibraries)
        if (!fs::exists(places.programs / library, error)) CopyFileW((places.game / library).c_str(), (places.programs / library).c_str(), TRUE);

    SetEnvironmentVariableW(L"PS2_UPSCALER_DIR", places.game.c_str());  // (dw3_dlss.dll and what it needs)
    SetEnvironmentVariableW(L"PS2_WINDOW_TITLE", L"Dynasty Warriors 3 Xtreme Legends");
    SECURITY_ATTRIBUTES inherit{sizeof inherit, nullptr, TRUE};
    const HANDLE out = CreateFileW(log(0).c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_DELETE, &inherit, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    const HANDLE none = CreateFileW(L"NUL", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &inherit, OPEN_EXISTING, 0, nullptr);
    STARTUPINFOW start{sizeof start};
    start.dwFlags = STARTF_USESTDHANDLES;
    start.hStdInput = none;
    start.hStdOutput = start.hStdError = out == INVALID_HANDLE_VALUE ? none : out;
    PROCESS_INFORMATION process{};
    // The game ends when this program is ended (a launcher's Close Game).
    const HANDLE job = CreateJobObjectW(nullptr, nullptr);
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    SetInformationJobObject(job, JobObjectExtendedLimitInformation, &limits, sizeof limits);
    const BOOL made = CreateProcessW(words[0].c_str(), line.data(), nullptr, nullptr, TRUE, CREATE_SUSPENDED | CREATE_NO_WINDOW, nullptr, places.game.c_str(), &start, &process);
    const DWORD why = GetLastError();
    if (out != INVALID_HANDLE_VALUE) CloseHandle(out);
    if (none != INVALID_HANDLE_VALUE) CloseHandle(none);
    if (!made) {
        CloseHandle(job);
        problem = why == ERROR_VIRUS_INFECTED || why == ERROR_ACCESS_DENIED || why == 4551 ? "Windows did not let the game start. Your virus scanner or Smart App Control may have blocked " + std::string(game.exe) + "."
                                                                                         : "The game program could not be started (Windows error " + std::to_string(why) + ").";
        return 1;
    }
    AssignProcessToJobObject(job, process.hProcess);
    AllowSetForegroundWindow(process.dwProcessId);
    ResumeThread(process.hThread);
    if (run.started) run.started();
    WaitForSingleObject(process.hProcess, INFINITE);
    DWORD code = 1;
    GetExitCodeProcess(process.hProcess, &code);
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    CloseHandle(job);
    return code;
}

}
