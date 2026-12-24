// Dynasty Warriors 3 Xtreme Legends: the one program players start.
//
//   (nothing)                the window: add your discs, change options, play
//   <image> ...              the same, with these disc images
//   --play                   starts the game straight away; opens the window only when something is missing
//   --prepare                sets the game up without a window: lines on the output, no questions
//   --game=<image>           Dynasty Warriors 3: Xtreme Legends, .iso or .chd (or one image of both games)
//   --original=<image>       Dynasty Warriors 3, for ORIGINAL (not needed)
//   --data=<folder>          keeps everything the game writes there (RECOMPLAUNCHER_DATA does the same)
//   --fullscreen, --window   how the game opens
//   anything else            goes on to the game program
//
// RecompLauncher uses --prepare and --play (recomplauncher.json): https://github.com/elripalda/RecompLauncher
#include "setup.hpp"
#include "window.hpp"

#include <windows.h>
#include <shellapi.h>

#include <cwctype>
#include <mutex>
#include <optional>

namespace {

// How --play ends when the game could not start. recomplauncher.json has a sentence for each.
enum Exit { kNoDisc = 20, kNoOriginal = 21, kWrongDisc = 22, kBroken = 23, kNotStarted = 24 };

void say(const std::string &line) {
    const HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
    if (!out || out == INVALID_HANDLE_VALUE) return;
    const std::string text = line + "\n";
    DWORD n = 0;
    WriteFile(out, text.data(), static_cast<DWORD>(text.size()), &n, nullptr);
}

struct Words {
    bool prepare = false, play = false, picture = false;
    std::optional<std::filesystem::path> game, original;
    std::filesystem::path data;
    std::optional<bool> fullscreen;
    window::Start start;
    std::vector<std::wstring> rest;
};

Words read_words() {
    Words w;
    int count = 0;
    wchar_t **words = CommandLineToArgvW(GetCommandLineW(), &count);
    for (int i = 1; words && i < count; ++i) {
        const std::wstring word = words[i];
        // --name=value, or --name value
        const auto value = [&](const wchar_t *name) -> std::optional<std::wstring> {
            const std::wstring flag = name;
            if (word == flag && i + 1 < count) return words[++i];
            if (word.starts_with(flag + L"=")) return word.substr(flag.size() + 1);
            return std::nullopt;
        };
        if (word == L"--prepare") w.prepare = true;
        else if (word == L"--play") w.play = true;
        else if (word == L"--picture") w.picture = true;
        else if (const auto v = value(L"--game")) w.game = *v;
        else if (const auto v = value(L"--original")) w.original = *v;
        else if (const auto v = value(L"--data")) w.data = *v;
        else if (word == L"--fullscreen") w.fullscreen = true;
        else if (word == L"--window") w.fullscreen = false;
        else if (!w.picture && !word.starts_with(L"-") && std::filesystem::path(word).has_extension() && w.rest.empty()) w.start.dropped.push_back(word);
        else w.rest.push_back(word);
    }
    if (words) LocalFree(words);
    return w;
}

// The setup step of a launcher: progress lines, and for a wrong file the line that names it.
int prepare(const setup::Places &places, const Words &w) {
    if (const std::string problem = setup::package_problem(places); !problem.empty()) {
        say(problem);
        return kBroken;
    }
    setup::Choices choices = setup::load_choices(places);
    std::error_code error;
    const bool ready = setup::ready(places);
    if (!w.game) {
        // No image given: nothing to do when the game is there, else the one from last time.
        if (ready) {
            if (const std::string problem = setup::prepare_folders(places); !problem.empty()) {
                say(problem);
                return 1;
            }
            say("progress 1 Already built");
            return 0;
        }
        if (choices.game.empty() || !std::filesystem::exists(choices.game, error)) {
            say("The setup needs your disc image of Dynasty Warriors 3: Xtreme Legends (USA). Give it with --game=<image>.");
            return kNoDisc;
        }
    } else {
        choices.game = *w.game;
        choices.original = w.original.value_or(std::filesystem::path());
    }
    say("progress 0.00 Checking your Xtreme Legends disc");
    const std::string wanted = setup::wanted_program(places);
    const discs::Disc game = discs::read(choices.game, wanted);
    if (game.kind != discs::Kind::Xl && game.kind != discs::Kind::Both) {
        say("wrong-input game " + (game.kind == discs::Kind::Dw3 ? std::string("That is the Dynasty Warriors 3 disc. The game itself is on the Xtreme Legends one (USA, SLUS-20617): choose that here.") : game.problem));
        return kWrongDisc;
    }
    if (!choices.original.empty()) {
        say("progress 0.01 Checking your Dynasty Warriors 3 disc");
        const discs::Disc original = discs::read(choices.original, wanted);
        if (original.kind != discs::Kind::Dw3 && original.kind != discs::Kind::Both) {
            say("wrong-input original " + (original.kind == discs::Kind::Xl ? std::string("That is the Xtreme Legends disc again. Choose the one of Dynasty Warriors 3 (USA, SLUS-20277).") : original.problem));
            return kWrongDisc;
        }
    }
    std::string problem;
    if (ready) problem = setup::prepare_folders(places);
    else problem = setup::prepare(places, game, [](double part, const std::string &text) {
        static std::mutex one;
        static std::string last;
        std::lock_guard<std::mutex> lock(one);
        char number[32];
        std::snprintf(number, sizeof number, "%.2f", part);
        const std::string line = std::string("progress ") + number + " " + text;
        if (part < 1.0 && line != last) say(last = line);
    });
    if (problem.empty() && !setup::save_choices(places, choices)) problem = "The setup could not write to its folder. Is it read-only, or the drive full?";
    if (!problem.empty()) {
        say(problem);
        return 1;
    }
    say(ready ? "progress 1 Already built" : "progress 1 Ready");
    return 0;
}

int play(const setup::Places &places, Words &w) {
    setup::Choices choices = setup::load_choices(places);
    if (w.game) {
        choices.game = *w.game;
        choices.original = w.original.value_or(std::filesystem::path());
    }
    if (w.fullscreen) choices.fullscreen = *w.fullscreen;
    wchar_t mode[32] = {};
    GetEnvironmentVariableW(L"RECOMPLAUNCHER_MODE", mode, 32);
    if (std::wstring(mode) == L"bigpicture") choices.fullscreen = true;

    std::error_code error;
    std::string problem = setup::package_problem(places);
    int code = problem.empty() ? 0 : kBroken;
    if (!code && (choices.game.empty() || !std::filesystem::exists(choices.game, error))) {
        code = kNoDisc;
        if (!choices.game.empty()) problem = "Your Xtreme Legends disc image is not there any more: " + setup::narrow(choices.game.wstring());
    }
    if (!code && !choices.original.empty() && !std::filesystem::exists(choices.original, error)) {
        code = kNoOriginal;
        problem = "Your Dynasty Warriors 3 disc image is not there any more: " + setup::narrow(choices.original.wstring());
    }
    if (!code && !setup::ready(places) && !places.launcher) return window::run(places, w.start);  // (the window shows how far it is)
    if (!code && !setup::ready(places)) {
        const discs::Disc disc = discs::read(choices.game, setup::wanted_program(places));
        problem = disc.program.empty() ? (disc.problem.empty() ? "That is the Dynasty Warriors 3 disc. The game itself is on the Xtreme Legends one." : disc.problem) : setup::prepare(places, disc, [](double, const std::string &) {});
        if (!problem.empty()) code = disc.program.empty() ? kWrongDisc : kBroken;
    }
    if (!code) {
        const unsigned long ended = setup::play(places, choices, {w.rest, {}}, problem);
        if (!ended) return 0;
        code = problem.empty() ? static_cast<int>(ended) : kNotStarted;
        if (problem.empty()) problem = "The game stopped with an error (" + std::to_string(ended) + ").";
    }
    // A launcher shows its own page for this; everyone else gets ours.
    if (places.launcher) {
        say(problem);
        return code;
    }
    // (a disc that is missing or wrong: the page for the discs says so by itself)
    if (code != kNoDisc && code != kNoOriginal && code != kWrongDisc) w.start.problem = problem;
    w.start.more = w.rest;
    return window::run(places, w.start);
}

}

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) {
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOOPENFILEERRORBOX);
    Words w = read_words();
    const setup::Places places = setup::find_places(w.data);
    if (w.picture) {
        const float scale = w.rest.size() > 2 ? static_cast<float>(std::wcstod(w.rest[2].c_str(), nullptr)) : 1.0f;
        return w.rest.size() < 2 ? 2 : window::picture(places, w.rest[0], w.rest[1], scale);
    }
    if (w.prepare) return prepare(places, w);
    if (w.play && w.start.dropped.empty()) return play(places, w);
    w.start.more = w.rest;
    return window::run(places, w.start);
}
