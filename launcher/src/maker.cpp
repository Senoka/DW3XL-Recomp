#include "maker.hpp"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <bit>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <map>
#include <mutex>
#include <sstream>
#include <thread>

namespace maker {

namespace {

namespace fs = std::filesystem;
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
bool store(const fs::path &path, const void *data, std::size_t size) {
    std::error_code error;
    fs::create_directories(path.parent_path(), error);
    std::FILE *f = _wfopen(path.c_str(), L"wb");
    if (!f) return false;
    const bool good = std::fwrite(data, 1, size, f) == size;
    return std::fclose(f) == 0 && good;
}
bool store(const fs::path &path, const Bytes &data) { return store(path, data.data(), data.size()); }
std::uint32_t u32(const Bytes &d, std::size_t at) {
    std::uint32_t v = 0;
    if (at + 4 <= d.size()) std::memcpy(&v, &d[at], 4);
    return v;
}
std::string text_of(const fs::path &path) {
    const Bytes d = load(path);
    return {d.begin(), d.end()};
}

std::wstring quoted(const std::wstring &s) { return L"\"" + s + L"\""; }

// Runs programs that end with this one, below normal priority so the PC stays usable.
class Runner {
public:
    explicit Runner(const fs::path &folder, const fs::path &log) : folder_(folder), log_(log) {
        job_ = CreateJobObjectW(nullptr, nullptr);
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
        limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        SetInformationJobObject(job_, JobObjectExtendedLimitInformation, &limits, sizeof limits);
        SetEnvironmentVariableW(L"PS2_VU0_FLAGS_UNREAD", L"1");
    }
    ~Runner() { CloseHandle(job_); }

    unsigned long run(const fs::path &program, const std::wstring &words) {
        SECURITY_ATTRIBUTES inherit{sizeof inherit, nullptr, TRUE};
        const HANDLE out = CreateFileW(log_.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, &inherit, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        STARTUPINFOEXW start{};
        start.StartupInfo.cb = sizeof start;
        start.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
        start.StartupInfo.hStdOutput = start.StartupInfo.hStdError = out == INVALID_HANDLE_VALUE ? nullptr : out;
        // Only this handle goes along: many programs start at the same time.
        SIZE_T size = 0;
        InitializeProcThreadAttributeList(nullptr, 1, 0, &size);
        std::vector<std::uint8_t> room(size);
        start.lpAttributeList = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(room.data());
        InitializeProcThreadAttributeList(start.lpAttributeList, 1, 0, &size);
        HANDLE handles[1] = {out};
        if (out != INVALID_HANDLE_VALUE) UpdateProcThreadAttribute(start.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, handles, sizeof handles, nullptr, nullptr);
        std::wstring line = quoted(program.wstring()) + L" " + words;
        PROCESS_INFORMATION p{};
        const BOOL made = CreateProcessW(program.c_str(), line.data(), nullptr, nullptr, out != INVALID_HANDLE_VALUE, CREATE_SUSPENDED | CREATE_NO_WINDOW | BELOW_NORMAL_PRIORITY_CLASS | EXTENDED_STARTUPINFO_PRESENT, nullptr, folder_.c_str(),
                                         &start.StartupInfo, &p);
        const DWORD why = GetLastError();
        DeleteProcThreadAttributeList(start.lpAttributeList);
        if (out != INVALID_HANDLE_VALUE) CloseHandle(out);
        if (!made) {
            blocked = why == ERROR_ACCESS_DENIED || why == ERROR_VIRUS_INFECTED || why == 4551;
            return 0xFFFF0000u | (why & 0xFFFF);
        }
        AssignProcessToJobObject(job_, p.hProcess);
        ResumeThread(p.hThread);
        WaitForSingleObject(p.hProcess, INFINITE);
        DWORD code = 1;
        GetExitCodeProcess(p.hProcess, &code);
        CloseHandle(p.hThread);
        CloseHandle(p.hProcess);
        return code;
    }
    std::atomic<bool> blocked{false};

private:
    fs::path folder_, log_;
    HANDLE job_;
};

// LINKOVL.BNS: parts of the program that are loaded one at a time, each with a 0x80-byte header (as dw3xl/make_overlays.py).
bool write_overlays(const Bytes &data, const fs::path &folder) {
    std::size_t at = 0;
    while (at + 0x80 <= data.size() && std::memcmp(&data[at], "MWo3", 4) == 0) {
        const std::size_t size = 0x80 + static_cast<std::size_t>(u32(data, at + 12)) + u32(data, at + 16);
        if (at + size > data.size()) return false;
        std::string name(reinterpret_cast<const char *>(&data[at + 0x20]), strnlen(reinterpret_cast<const char *>(&data[at + 0x20]), 0x40));
        name = name.substr(0, name.rfind('.'));
        for (const char c : name)
            if (!std::isalnum(static_cast<unsigned char>(c)) && c != '_') return false;
        Bytes image(data.begin() + static_cast<std::ptrdiff_t>(at), data.begin() + static_cast<std::ptrdiff_t>(at + size));
        image.resize((image.size() + 3) & ~std::size_t{3});
        char base[16];
        std::snprintf(base, sizeof base, "%08X_", u32(data, at + 8));
        if (!store(folder / (base + name + ".bin"), image)) return false;
        at += (size + 0x7FF) & ~std::size_t{0x7FF};
    }
    return at != 0;
}

// The recorded vector-unit programs, out of the disc's files by the list in recipe\vu.txt.
bool write_vu(const std::string &recipe, const Bytes &slus, const Bytes &overlays, const fs::path &folder) {
    std::istringstream in(recipe);
    std::string line, where, name, sum;
    Bytes image;
    const auto finish = [&] { return name.empty() || (discs::sha256(image) == sum && store(folder / where / name, image)); };
    while (std::getline(in, line)) {
        std::istringstream words(line);
        std::string kind;
        words >> kind;
        if (kind == "P") {
            if (!finish()) return false;
            std::size_t size = 0;
            words >> where >> name >> size >> sum;
            image.assign(size, 0);
        } else if (kind == "C") {
            std::size_t to = 0, source = 0, from = 0, length = 0;
            words >> to >> source >> from >> length;
            const Bytes &data = source ? overlays : slus;
            if (to + length > image.size() || from + length > data.size()) return false;
            std::memcpy(&image[to], &data[from], length);
        }
    }
    return !name.empty() && finish();
}

struct Part {
    fs::path source;
    std::wstring version;
    std::string key;
    std::size_t size;
};

}

std::string make(const setup::Places &places, const Bytes &slus, const Bytes &overlays, const std::map<std::string, Bytes> &modules, const std::vector<Version> &versions, const std::function<void(double, const std::string &)> &progress) {
    const fs::path kit = places.game / L"make", work = places.programs / L"work", parts = places.programs / L"parts", log = places.logs / L"build.log";
    const std::string full = "The game could not be written. Is the drive full? It needs about 1 GB while it is made.";
    const std::string look = " The details are in " + setup::narrow(log.wstring());
    std::error_code error;
    fs::remove_all(work, error);  // what a run that was cut short left
    fs::create_directories(work, error);
    fs::create_directories(parts, error);
    fs::create_directories(places.logs, error);
    fs::remove(log, error);
    ULARGE_INTEGER room{};
    if (GetDiskFreeSpaceExW(places.programs.c_str(), &room, nullptr, nullptr) && room.QuadPart < (1ull << 30)) return "There is not enough room on this drive. The game needs 1 GB while it is made.";

    progress(0.01, "Reading the game from your disc");
    if (!write_overlays(overlays, work / L"overlays") || !write_vu(text_of(kit / L"recipe" / L"vu.txt"), slus, overlays, work)) return "This disc image is damaged, or the drive is full.";
    for (const auto &[name, data] : modules)
        if (!store(work / L"irx" / (name + ".IRX"), data)) return full;
    fs::copy_file(kit / L"recipe" / L"edits.txt", work / L"overlays" / L"edits.txt", error);
    fs::copy_file(kit / L"recipe" / L"entries.txt", work / L"entries.txt", error);

    // 1. Translate, every version at the same time.
    DWORD_PTR mine = 0, all = 0;     // (the processors this program may use)
    GetProcessAffinityMask(GetCurrentProcess(), &mine, &all);
    const unsigned threads = std::max(1u, mine ? static_cast<unsigned>(std::popcount(static_cast<std::uint64_t>(mine))) : std::thread::hardware_concurrency());
    MEMORYSTATUSEX memory{sizeof memory};
    GlobalMemoryStatusEx(&memory);
    const unsigned at_once = std::clamp<unsigned>(static_cast<unsigned>(memory.ullAvailPhys / (600ull << 20)), 1u, threads);
    Runner runner(work, log);
    std::atomic<std::size_t> next{0}, failed{0};
    const auto in_parallel = [&](std::size_t count, unsigned most, const std::function<void(std::size_t)> &one) {
        next = 0;
        std::vector<std::thread> pool;
        for (unsigned i = 0; i < std::min<std::size_t>(most, count); ++i)
            pool.emplace_back([&] {
                for (std::size_t k; (k = next++) < count;) one(k);
            });
        for (std::thread &t : pool) t.join();
    };
    progress(0.02, "Translating the game");
    std::atomic<int> translated{0};
    in_parallel(versions.size(), at_once, [&](std::size_t i) {
        const std::wstring n = L"v" + std::to_wstring(i);
        std::error_code e;
        fs::create_directories(work / n, e);
        fs::copy_file(versions[i].program, work / (n + L".elf"), e);
        // (short names without a folder: these tools take only plain letters)
        if (runner.run(kit / L"bin" / L"eerecomp.exe", n + L".elf --entries entries.txt --overlays overlays --out " + n) != 0 || runner.run(kit / L"bin" / L"vurecomp.exe", L"vu1 " + n + L" vu0 " + n + L".elf overlays") != 0
            || runner.run(kit / L"bin" / L"ioprecomp.exe", L"irx " + n) != 0) ++failed;
        progress(0.02 + 0.06 * ++translated / static_cast<double>(versions.size()), "Translating the game");
    });
    if (runner.blocked) return "Windows did not let the setup's tools start. Your virus scanner or Smart App Control may have blocked them.";
    if (failed) return "The game could not be translated." + look;

    // 2. Compile. Most of the code is the same in every version: it is compiled once.
    std::string id = text_of(kit / L"id.txt");
    std::map<std::string, Part> wanted;
    std::vector<std::vector<std::string>> uses(versions.size());
    for (std::size_t i = 0; i < versions.size(); ++i) {
        const std::wstring n = L"v" + std::to_wstring(i);
        std::vector<fs::path> files;
        for (const auto &entry : fs::directory_iterator(work / n, error))
            if (entry.path().extension() == L".cpp") files.push_back(entry.path());
        std::sort(files.begin(), files.end());
        for (const fs::path &file : files) {
            Bytes data = load(file);
            const std::size_t size = data.size();
            data.insert(data.end(), id.begin(), id.end());
            const std::string key = discs::sha256(data).substr(0, 32);
            wanted.emplace(key, Part{file, n, key, size});
            uses[i].push_back(key);
        }
        if (files.empty()) return "The game could not be translated." + look;
    }
    std::vector<Part> list;
    double total = 0, before = 0;
    const auto weight = [](const Part &p) { return static_cast<double>(p.size) + 60000.0; };
    for (const auto &[key, part] : wanted) {
        if (fs::exists(parts / (key + ".o"), error)) continue;
        list.push_back(part);
        total += weight(part);
    }
    std::sort(list.begin(), list.end(), [](const Part &a, const Part &b) { return a.size > b.size; });
    std::mutex mutex;
    std::vector<std::size_t> again;
    const auto from = std::chrono::steady_clock::now();
    const std::wstring common = L"-DNTDDI_VERSION=0x0A00000C -DPS2_GPU -D_WIN32_WINNT=0x0A00 -DNDEBUG -std=gnu++20 -w -I" + quoted((kit / L"engine" / L"include").wstring());
    const fs::path hot = kit / L"engine" / L"hot.profdata";  // which code runs hot (ps2-web-recomp/CMakeLists.txt PS2_PROFILE_DATA)
    const std::wstring notes = fs::exists(hot, error) ? L" -fprofile-use=" + quoted(hot.generic_wstring()) : L"";
    const auto compile = [&](const Part &p, const wchar_t *level) {
        const std::wstring made = L"o_" + setup::wide(p.key) + L".o";
        std::error_code e;
        if (runner.run(kit / L"llvm" / L"bin" / L"clang++.exe", common + notes + L" " + level + L" -I" + p.version + L" -c " + p.version + L"/" + p.source.filename().wstring() + L" -o " + made) != 0) return false;
        fs::rename(work / made, parts / (p.key + ".o"), e);  // (whole, or not there)
        return !e;
    };
    const auto told = [&](const Part &p) {
        std::lock_guard<std::mutex> lock(mutex);
        before += weight(p);
        const double share = before / total, passed = std::chrono::duration<double>(std::chrono::steady_clock::now() - from).count();
        std::string text = "Building the game";
        if (share > 0.06 && passed > 4) {
            const int left = static_cast<int>(passed / share * (1 - share));
            text += left > 90 ? ", about " + std::to_string((left + 30) / 60) + " minutes left" : left > 15 ? ", about a minute left" : ", nearly done";
        }
        progress(0.08 + 0.87 * share, text);
    };
    progress(0.08, "Building the game");
    in_parallel(list.size(), at_once, [&](std::size_t i) {
        if (compile(list[i], L"-O3")) return told(list[i]);
        std::lock_guard<std::mutex> lock(mutex);
        again.push_back(i);
    });
    // One at a time now, which helps when the memory was short; then with simpler settings.
    for (const std::size_t i : again) {
        if (runner.blocked) return "Windows did not let the compiler start. Your virus scanner or Smart App Control may have blocked it.";
        if (!compile(list[i], L"-O3") && !compile(list[i], L"-O1")) return "A part of the game could not be built. Close other programs, then try again." + look;
        told(list[i]);
    }

    // 3. Put every version together.
    progress(0.95, "Putting the game together");
    std::vector<std::wstring> objects;
    for (const auto &entry : fs::directory_iterator(kit / L"engine" / L"host", error)) objects.push_back(entry.path().generic_wstring());
    std::sort(objects.begin(), objects.end());
    std::atomic<int> linked{0};
    in_parallel(versions.size(), std::min(at_once, 3u), [&](std::size_t i) {
        // (too long for a command line; the parts by short names from this folder)
        std::wstring words;
        for (const std::wstring &o : objects) words += quoted(o) + L"\n";
        for (const std::string &key : uses[i]) words += L"../parts/" + setup::wide(key) + L".o\n";
        words += quoted((kit / L"engine" / L"libps2runtime.a").generic_wstring()) + L"\n" + quoted((places.game / L"SDL2.dll").generic_wstring()) + L"\n" + quoted((places.game / L"wgpu_native.dll").generic_wstring()) + L"\n";
        const std::string file = setup::narrow(words), name = "link" + std::to_string(i) + ".txt";
        const std::wstring exe = setup::wide(versions[i].exe);
        if (!store(work / name, file.data(), file.size())
            || runner.run(kit / L"llvm" / L"bin" / L"clang++.exe", L"-O3 -static @" + setup::wide(name) + L" -o " + exe
                                                                       + L" -ldbghelp -lwinmm -ldwmapi -lsynchronization -lpsapi -lkernel32 -luser32 -lgdi32 -lwinspool -lshell32 -lole32 -loleaut32 -luuid -lcomdlg32 -ladvapi32") != 0)
            ++failed;
        progress(0.95 + 0.04 * ++linked / static_cast<double>(versions.size()), "Putting the game together");
    });
    if (failed) return "The parts of the game could not be put together. Is the drive full?" + look;
    for (const wchar_t *library : {L"SDL2.dll", L"wgpu_native.dll"})
        if (!CopyFileW((places.game / library).c_str(), (places.programs / library).c_str(), FALSE)) return full;
    for (const Version &v : versions)
        if (!MoveFileExW((work / v.exe).c_str(), (places.programs / v.exe).c_str(), MOVEFILE_REPLACE_EXISTING)) return "The game is still open, so it cannot be replaced. Close it, then try again.";
    // Parts nothing uses any more, and the translation itself, go.
    for (const auto &entry : fs::directory_iterator(parts, error))
        if (!wanted.count(entry.path().stem().string())) fs::remove(entry.path(), error);
    fs::remove_all(work, error);
    return "";
}

}
