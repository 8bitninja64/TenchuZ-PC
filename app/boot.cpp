#include "boot.h"

#ifdef _WIN32
#include <windows.h>
#include <commdlg.h>
#include <shlobj.h>
#include <shellapi.h>
#else
#include <SDL3/SDL.h>
#include <sys/wait.h>

#include "first_start.h"
#endif

#include <cstdio>
#include <cstring>
#include <cwctype>
#include <fstream>
#include <string>

#include "gpu/d3d11/shader_cache.h"
#include "host/launcher_art.h"
#include "host/settings.h"
#include "host/portable_paths.h"
#include "kernel/kernel.h"
#include "kernel/module_loader.h"
#include "kernel/xdvdfs.h"
#include "platform/crypto.h"

namespace tz {
namespace {

// Tenchu Z (USA, Europe) disc default.xex (also checked by tools/recompile.py).
constexpr char kSupportedXex[] = "c727debeaad474dfcf8517202eebc388f9e51705ce3b01499486fa5ff47f9f06";
constexpr wchar_t kTitle[] = L"Tenchu Z Recomp";

// The files of a release that decide what the game module is built from: a module built by
// an older release is rebuilt when one of them changed. The generator counts by its source (the
// pinned upstream commit in setup_generator.py and the patch series), not by its executable,
// which differs in every release build even when nothing changed (a PE build timestamp); the
// scripts that only run the build are not part of it. Missing files mean a development build,
// which never builds modules itself (tools/build.ps1 does).
constexpr const char* kKitFiles[] = {
    "tools/setup_generator.py", "tools/patches/xenonrecomp-darkness.patch",
    "tools/patches/xenonrecomp-corrections.patch", "tools/patches/xenonrecomp-tenchuz.patch",
    "tools/recompile.py", "tools/xex_image.py", "tools/compile_module.py", "tools/xbox/xboxkrnl_table.inc",
    "tools/xbox/xam_table.inc", "config/tenchuz.toml", "config/tenchuz_switch_tables.toml",
    "config/tenchuz_switch_tables_manual.toml", "config/overrides.txt", "runtime/guest/ppc_context.template.h",
    "runtime/guest/ppc_config.h", "runtime/guest/module_abi.h", "runtime/guest/module_rt.cpp",
    "third_party/simde/x86/avx.h"};
// Needed to build a module, not part of the stamp.
constexpr const char* kKitTools[] = {
#ifdef _WIN32
    "tools/XenonRecomp.exe", "tools/make_module.ps1", "tools/vsenv.ps1", "tools/python.ps1",
    "tools/prerequisites.ps1"};
#else
    "tools/XenonRecomp", "tools/make_module.sh"};
#endif

std::filesystem::path executableDirectory() {
    wchar_t executable[MAX_PATH]{};
    GetModuleFileNameW(nullptr, executable, MAX_PATH);
    return std::filesystem::path(executable).parent_path();
}

#ifdef _WIN32
constexpr wchar_t kModuleName[] = L"tenchu_game.dll";
#else
constexpr wchar_t kModuleName[] = L"tenchu_game.so";
#endif

std::filesystem::path userDirectory() {
    const std::filesystem::path directory = userDataDirectory();
    std::error_code error;
    std::filesystem::create_directories(directory, error);
    return directory;
}

std::wstring widen(const std::string& text) {
#ifndef _WIN32
    return compat::widen(text.c_str());
#else
    std::wstring result(MultiByteToWideChar(CP_UTF8, 0, text.c_str(), int(text.size()), nullptr, 0), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.c_str(), int(text.size()), result.data(), int(result.size()));
    return result;
#endif
}

#ifdef _WIN32
void showError(const std::wstring& message) { MessageBoxW(nullptr, message.c_str(), kTitle, MB_OK | MB_ICONERROR); }
#else
void showError(const std::wstring& message) {
    const std::string text = compat::narrow(message.c_str());
    fprintf(stderr, "[boot] %s\n", text.c_str());
    SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "Tenchu Z Recomp", text.c_str(), nullptr);
}
#endif

std::string sha256(const std::vector<uint8_t>& data) { return tz::crypto::sha256Hex(data.data(), data.size()); }

// FNV-1a 64 over each kit file's name and bytes; "" without a complete kit.
std::string kitStamp() {
    uint64_t hash = 1469598103934665603ull;
    auto mix = [&](const char* bytes, size_t size) {
        for (size_t i = 0; i < size; ++i) hash = (hash ^ uint8_t(bytes[i])) * 1099511628211ull;
    };
    std::error_code error;
    for (const char* name : kKitTools)
        if (!std::filesystem::exists(executableDirectory() / std::filesystem::u8path(name), error)) return {};
    for (const char* name : kKitFiles) {
        std::ifstream file(executableDirectory() / std::filesystem::u8path(name), std::ios::binary);
        if (!file) return {};
        mix(name, std::strlen(name) + 1);
        const std::string bytes((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
        mix(bytes.data(), bytes.size());
    }
    char text[17];
    snprintf(text, sizeof(text), "%016llx", (unsigned long long)hash);
    return text;
}

std::string readText(const std::filesystem::path& path) {
    std::ifstream file(path, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
}

// Beside the module's stamp, under the same name on every system: RecompLauncher's prepare.done
// (recomplauncher.json). Written after a build has finished, removed before one starts.
constexpr wchar_t kReadyName[] = L"game_code.ready";

void markBuilt(const std::filesystem::path& user, const std::string& stamp) {
    std::ofstream(user / (std::wstring(kModuleName) + L".stamp"), std::ios::binary | std::ios::trunc) << stamp;
    std::ofstream(user / kReadyName, std::ios::binary | std::ios::trunc) << stamp;
}

void unmarkBuilt(const std::filesystem::path& user) {
    std::error_code error;
    std::filesystem::remove(user / kReadyName, error);
    std::filesystem::remove(user / (std::wstring(kModuleName) + L".stamp"), error);
}

// default.xex itself stands for its folder: the file picker cannot choose folders (#13).
std::filesystem::path gamePath(const std::filesystem::path& path) {
    std::wstring name = path.filename().wstring();
    for (auto& c : name) c = wchar_t(towlower(c));
    return name == L"default.xex" ? path.parent_path() : path;
}

// A disc image or an extracted folder with the supported default.xex (or that file itself).
bool openGame(const std::filesystem::path& given, GameSource& source, std::wstring& problem) {
    source = {};
    const std::filesystem::path path = gamePath(given);
    std::error_code error;
    if (std::filesystem::is_directory(path, error)) {
        std::ifstream file(path / "default.xex", std::ios::binary);
        if (!file) {
            problem = L"'" + path.wstring() + L"' has no default.xex.";
            return false;
        }
        source.xex.assign(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
        source.folder = path;
    } else {
        std::string reason;
        source.disc = DiscImage::open(path, reason);
        if (!source.disc) {
            problem = widen(reason) + L": '" + path.wstring() + L"'.";
            return false;
        }
        if (!source.disc->readFile("default.xex", source.xex)) {
            problem = L"'" + path.wstring() + L"' has no default.xex: it is not an Xbox 360 game disc.";
            return false;
        }
    }
    const std::string hash = sha256(source.xex);
    if (hash != kSupportedXex) {
        problem = L"'" + path.wstring() + L"' is not Tenchu Z (USA, Europe).\n\ndefault.xex SHA-256 " + widen(hash) +
                  L"\nexpected " + widen(kSupportedXex);
        return false;
    }
    return true;
}

#ifndef _WIN32
// Single-quoted for /bin/sh.
std::string shellQuote(const std::string& text) {
    std::string quoted = "'";
    for (char c : text) quoted += c == '\'' ? std::string("'\\''") : std::string(1, c);
    return quoted + "'";
}

// The desktop's file chooser (zenity on GNOME, SteamOS and most others; kdialog on KDE), as the
// NFL Blitz 2003 port does.
std::filesystem::path pickDisc(const std::filesystem::path& start) {
    const std::string folder = start.empty() ? std::string(".") : utf8(start.parent_path());
    const std::string commands[] = {
        "zenity --file-selection --title='Select your Tenchu Z (USA, Europe) disc image, or default.xex in its folder' "
        "--file-filter='Disc image or default.xex | *.[iI][sS][oO] [dD][eE][fF][aA][uU][lL][tT].[xX][eE][xX]' "
        "--file-filter='All files | *' --filename=" +
            shellQuote(folder + "/") + " 2>/dev/null",
        "kdialog --title 'Select your Tenchu Z (USA, Europe) disc image, or default.xex in its folder' "
        "--getopenfilename " + shellQuote(folder) + " 'Disc image or default.xex (*.iso *.ISO default.xex)' 2>/dev/null"};
    for (const std::string& command : commands) {
        FILE* pipe = popen(command.c_str(), "r");
        if (!pipe) continue;
        std::string out;
        char buffer[512];
        while (size_t count = fread(buffer, 1, sizeof(buffer), pipe)) out.append(buffer, count);
        const int status = pclose(pipe);
        while (!out.empty() && (out.back() == '\n' || out.back() == '\r')) out.pop_back();
        if (status == 0 && !out.empty()) return std::filesystem::u8path(out);
        if (WIFEXITED(status) && WEXITSTATUS(status) == 1) return {};  // cancelled
    }
    showError(L"No file chooser (zenity or kdialog) could be shown. Start the game with the path of your "
              L"disc image: TenchuZ <disc image>");
    return {};
}
#else
std::filesystem::path pickDisc(const std::filesystem::path& start) {
    wchar_t file[MAX_PATH]{};
    const std::wstring folder = start.empty() ? std::wstring() : start.parent_path().wstring();
    OPENFILENAMEW dialog{sizeof(dialog)};
    dialog.lpstrTitle = L"Select your Tenchu Z (USA, Europe) disc image, or default.xex in its folder";
    dialog.lpstrFilter = L"Disc image or default.xex (*.iso; default.xex)\0*.iso;default.xex\0All files\0*.*\0";
    dialog.lpstrFile = file;
    dialog.nMaxFile = MAX_PATH;
    dialog.lpstrInitialDir = folder.empty() ? nullptr : folder.c_str();
    dialog.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR | OFN_EXPLORER;
    return GetOpenFileNameW(&dialog) ? std::filesystem::path(file) : std::filesystem::path();
}
#endif

// The extracted disc next to the executable or above it (the repository layout).
std::filesystem::path findGameFolder() {
    for (auto directory = executableDirectory(); !directory.empty(); directory = directory.parent_path()) {
        if (std::filesystem::exists(directory / "game" / "default.xex")) return directory / "game";
        if (directory == directory.parent_path()) break;
    }
    return {};
}

// The disc: the command line (a file or folder), TENCHU_DISC, the remembered disc, an
// extracted folder (development), or the player's choice.
bool chooseGame(int argc, wchar_t** argv, GameSource& source) {
    auto& settings = host::editableSettings();
    const auto remember = [&](const std::filesystem::path& path) {
        settings.disc = utf8(host::rememberDiscPath(path, executableDirectory()));
        host::saveSettings();
    };
    std::wstring problem;
    std::filesystem::path given;
    for (int i = 1; i < argc; ++i) {
        if (std::wstring(argv[i]) == L"--disc" && i + 1 < argc) given = argv[++i];
        else if (argv[i][0] != L'-') given = argv[i];
    }
    wchar_t value[MAX_PATH]{};
    if (given.empty() && GetEnvironmentVariableW(L"TENCHU_DISC", value, MAX_PATH)) given = value;
    if (!given.empty()) {
        if (openGame(given, source, problem)) {
            if (host::portableMode(executableDirectory())) remember(gamePath(given));
            return true;
        }
        showError(problem);
        return false;
    }
    std::filesystem::path remembered;
    try {
        remembered = host::resolveDiscPath(std::filesystem::u8path(settings.disc), executableDirectory());
    } catch (const std::exception&) {
    }
    std::error_code error;
    if (!remembered.empty() && std::filesystem::exists(remembered, error) && openGame(remembered, source, problem)) {
        if (host::portableMode(executableDirectory())) remember(remembered);
        return true;
    }
    if (const auto folder = findGameFolder(); !folder.empty() && openGame(folder, source, problem)) return true;
    std::filesystem::path start = remembered;
    for (;;) {
        const std::filesystem::path chosen = pickDisc(start);
        if (chosen.empty()) {
            showError(L"No Tenchu Z disc image was selected.");
            return false;
        }
        if (openGame(chosen, source, problem)) {
            remember(gamePath(chosen));  // the folder, for an extracted copy
            return true;
        }
        showError(problem);
        start = chosen;
    }
}

bool tryModule(const std::filesystem::path& path, const std::string& xexHash, bool report) {
    std::error_code error;
    if (!std::filesystem::exists(path, error)) return false;
    std::string why;
    if (loadGameModule(path, why, xexHash)) return true;
    logf("[boot] %s", why.c_str());
    if (report) showError(L"The game module could not be loaded:\n" + widen(why));
    return false;
}

#ifdef _WIN32
// Runs tools/make_module.ps1 in its own console window and waits for it.
bool buildModule(const std::filesystem::path& xexPath, const std::filesystem::path& out,
                 const std::filesystem::path& work, const std::wstring& extra = L"") {
    const auto script = executableDirectory() / "tools" / "make_module.ps1";
    wchar_t system[MAX_PATH]{};
    GetSystemDirectoryW(system, MAX_PATH);
    const std::wstring powershell = std::wstring(system) + L"\\WindowsPowerShell\\v1.0\\powershell.exe";
    std::wstring command = L"\"" + powershell + L"\" -NoProfile -ExecutionPolicy Bypass -File \"" + script.wstring() +
                           L"\" -Xex \"" + xexPath.wstring() + L"\" -Out \"" + out.wstring() + L"\" -Work \"" +
                           work.wstring() + L"\" -PauseOnError" + extra;
    STARTUPINFOW startup{sizeof(startup)};
    PROCESS_INFORMATION process{};
    const std::wstring directory = executableDirectory().wstring();
    // The build ends with the game: closing or killing it also stops the compile.
    HANDLE job = CreateJobObjectW(nullptr, nullptr);
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (job) SetInformationJobObject(job, JobObjectExtendedLimitInformation, &limits, sizeof(limits));
    if (!CreateProcessW(powershell.c_str(), command.data(), nullptr, nullptr, FALSE, CREATE_NEW_CONSOLE | CREATE_SUSPENDED,
                        nullptr, directory.c_str(), &startup, &process)) {
        if (job) CloseHandle(job);
        showError(L"Cannot start PowerShell to compile the game code (error " + std::to_wstring(GetLastError()) + L").");
        return false;
    }
    if (job) AssignProcessToJobObject(job, process.hProcess);
    ResumeThread(process.hThread);
    WaitForSingleObject(process.hProcess, INFINITE);
    DWORD exitCode = 1;
    GetExitCodeProcess(process.hProcess, &exitCode);
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    if (job) CloseHandle(job);
    if (exitCode != 0) {
        showError(L"Compiling the game code failed. The log is in\n" + (work / "build.log").wstring());
        return false;
    }
    return true;
}
#endif

// A module translated from this default.xex: TENCHU_MODULE, the one next to the executable
// (a source build), or the one this release built in the user folder; otherwise build one.
bool loadModule(const GameSource& source) {
    const std::string xexHash = sha256(source.xex);
    wchar_t value[MAX_PATH]{};
    if (GetEnvironmentVariableW(L"TENCHU_MODULE", value, MAX_PATH)) {
        if (tryModule(value, xexHash, true)) return true;
        showError(L"TENCHU_MODULE does not name a usable game module:\n" + std::wstring(value));
        return false;
    }
    if (tryModule(executableDirectory() / kModuleName, xexHash, false)) return true;

    const std::string stamp = kitStamp();
    if (stamp.empty()) {
        showError(L"This build has no game module and cannot compile one.\n\nBuild it with tools/build.ps1 "
                  L"(Linux: tools/build_linux.sh), or use a release of Tenchu Z Recomp.");
        return false;
    }
    const auto user = userDirectory();
    const auto built = user / kModuleName;
    const auto stampFile = user / (std::wstring(kModuleName) + L".stamp");
    if (readText(stampFile) == stamp && tryModule(built, xexHash, false)) return true;
    // A module from an earlier release: rebuilt without asking (compile_module.py keeps it when
    // the update did not change the game code, in seconds).
    std::error_code existing;
    const bool updating = std::filesystem::exists(built, existing);

    // One build at a time.
    const auto work = user / L"module_build";
    std::error_code error;
    std::filesystem::create_directories(work, error);
#ifndef _WIN32
    // The first-start window asks, locks the work folder and shows the build (first_start_linux.cpp).
    const auto xexPath = work / "default.xex";
    {
        std::ofstream file(xexPath, std::ios::binary | std::ios::trunc);
        file.write(reinterpret_cast<const char*>(source.xex.data()), std::streamsize(source.xex.size()));
        if (!file) {
            showError(L"Cannot write " + xexPath.wstring());
            return false;
        }
    }
    unmarkBuilt(user);
    if (!firststart::build(utf8(executableDirectory() / "tools" / "make_module.sh"), utf8(xexPath), utf8(built),
                           !updating && !GetEnvironmentVariableW(L"TENCHU_AUTO_BUILD", nullptr, 0)))
        return false;
    if (!tryModule(built, xexHash, true)) return false;
    markBuilt(user, stamp);
    std::filesystem::remove(xexPath, error);
    return true;
#else
    HANDLE lock = CreateFileW((work / L"lock").c_str(), GENERIC_WRITE, 0, nullptr, OPEN_ALWAYS,
                              FILE_ATTRIBUTE_NORMAL | FILE_FLAG_DELETE_ON_CLOSE, nullptr);
    if (lock == INVALID_HANDLE_VALUE) {
        showError(L"Another copy of Tenchu Z is compiling the game code. Start the game again when it has finished.");
        return false;
    }
    struct Unlock { HANDLE handle; ~Unlock() { CloseHandle(handle); } } unlock{lock};

    if (!updating && !GetEnvironmentVariableW(L"TENCHU_AUTO_BUILD", nullptr, 0) &&
        MessageBoxW(nullptr,
                    L"Tenchu Z needs to compile the game code from your disc. This is done once and takes "
                    L"a few minutes (about 2 on an 8-core PC, longer on fewer cores).\n\n"
                    L"Everything needed is included in the release. No additional software or "
                    L"downloads are required.\n\nPrepare the game now?",
                    L"Tenchu Z Recomp - first start", MB_YESNO | MB_ICONINFORMATION) != IDYES)
        return false;

    const auto xexPath = work / L"default.xex";
    {
        std::ofstream file(xexPath, std::ios::binary | std::ios::trunc);
        file.write(reinterpret_cast<const char*>(source.xex.data()), std::streamsize(source.xex.size()));
        if (!file) {
            showError(L"Cannot write " + xexPath.wstring());
            return false;
        }
    }
    unmarkBuilt(user);
    if (!buildModule(xexPath, built, work)) return false;
    if (!tryModule(built, xexHash, true)) return false;
    markBuilt(user, stamp);
    std::filesystem::remove(xexPath, error);
    return true;
#endif
}

}  // namespace

#ifndef __ANDROID__
// TenchuZ --android-module [arm64-v8a|x86_64] [disc]: the Android APK's game module, built on this PC
// from the player's disc (make_module with the Android kit), saved as <user dir>/android/<abi>/
// tenchu_game.so for copying to the phone (docs/ANDROID_PORT.md).
int buildAndroidModule(int argc, wchar_t** argv) {
    std::wstring abi = L"arm64-v8a";
    std::vector<wchar_t*> rest{argv[0]};
    for (int i = 2; i < argc; ++i) {
        const std::wstring argument = argv[i];
        if (argument == L"arm64-v8a" || argument == L"x86_64") abi = argument;
        else rest.push_back(argv[i]);
    }
    GameSource source;
    if (!chooseGame(int(rest.size()), rest.data(), source)) return 1;
    const auto user = userDataDirectory();
    const auto work = user / L"android_build";
    const auto out = user / L"android" / abi / L"tenchu_game.so";
    std::error_code error;
    std::filesystem::create_directories(work, error);
    std::filesystem::create_directories(out.parent_path(), error);
    const auto xexPath = work / L"default.xex";
    {
        std::ofstream file(xexPath, std::ios::binary | std::ios::trunc);
        file.write(reinterpret_cast<const char*>(source.xex.data()), std::streamsize(source.xex.size()));
        if (!file) {
            showError(L"Cannot write " + xexPath.wstring());
            return 1;
        }
    }
#ifdef _WIN32
    const bool built = buildModule(xexPath, out, work, L" -AndroidAbi " + abi);
#else
    setenv("TENCHU_ANDROID_ABI", utf8(abi).c_str(), 1);
    const bool built = firststart::build(utf8(executableDirectory() / "tools" / "make_module.sh"), utf8(xexPath),
                                         utf8(out), false);
#endif
    std::filesystem::remove(xexPath, error);
    if (!built) return 1;
    const std::wstring message =
        L"The Android game code is ready:\n" + out.wstring() +
        L"\n\nCopy tenchu_game.so to your phone, into the folder\nAndroid/data/io.github.tenchuzpc/files\n"
        L"(next to your disc: an .iso, or the extracted disc as a folder named \"game\").\n\n"
        L"Use the APK from the same release: game code from another version does not load.";
#ifdef _WIN32
    // Show the file in Explorer, then the instructions.
    ShellExecuteW(nullptr, L"open", L"explorer.exe", (L"/select,\"" + out.wstring() + L"\"").c_str(), nullptr,
                  SW_SHOWNORMAL);
    MessageBoxW(nullptr, message.c_str(), kTitle, MB_OK | MB_ICONINFORMATION);
#else
    const std::string text = compat::narrow(message.c_str());
    printf("%s\n", text.c_str());
    SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_INFORMATION, "Tenchu Z Recomp", text.c_str(), nullptr);
#endif
    return 0;
}
#endif

#ifndef __ANDROID__
namespace {

void say(const std::string& line) {
    std::fwrite(line.data(), 1, line.size(), stdout);
    std::fputc('\n', stdout);
    std::fflush(stdout);
}

// The build's output (make_module, compile_module.py), echoed with RecompLauncher's progress lines.
struct BuildProgress {
    int total = 0;
    int lastPercent = -1;
    void step(double fraction, const std::string& text) {
        char value[16];
        snprintf(value, sizeof(value), "%.3f", fraction);
        say(std::string("progress ") + value + " " + text);
    }
    void line(std::string text) {
        while (!text.empty() && (text.back() == '\r' || text.back() == '\n')) text.pop_back();
        say(text);
        int done = 0, count = 0;
        if (text.rfind("# Compiling ", 0) == 0 && sscanf(text.c_str(), "# Compiling %d files", &count) == 1) {
            total = count;
            step(0.10, "Compiling the game code");
        } else if (total > 0 && sscanf(text.c_str(), "[%d/%d]", &done, &count) == 2 && count > 0) {
            const int percent = done * 100 / count;
            if (percent == lastPercent) return;
            lastPercent = percent;
            step(0.10 + 0.85 * done / count, "Compiling the game code (" + std::to_string(percent) + "%)");
        } else if (text.rfind("# Preparing the included compiler", 0) == 0 || text.rfind("# Unpacking the compiler", 0) == 0) {
            step(0.02, "Preparing the included compiler");
        } else if (text.rfind("# Translating the game code", 0) == 0) {
            step(0.05, "Translating the game code");
        } else if (text.rfind("# The game code is unchanged", 0) == 0) {
            step(0.95, "The game code is unchanged");
        } else if (text.rfind("# Linking", 0) == 0) {
            step(0.96, "Linking the game code");
        }
    }
};

#ifdef _WIN32
// tools/make_module.ps1 without a window, its output read line by line. Ends with this process.
bool buildModuleHidden(const std::filesystem::path& xexPath, const std::filesystem::path& out,
                       const std::filesystem::path& work, BuildProgress& progress) {
    const auto script = executableDirectory() / "tools" / "make_module.ps1";
    wchar_t system[MAX_PATH]{};
    GetSystemDirectoryW(system, MAX_PATH);
    const std::wstring powershell = std::wstring(system) + L"\\WindowsPowerShell\\v1.0\\powershell.exe";
    std::wstring command = L"\"" + powershell + L"\" -NoProfile -NonInteractive -ExecutionPolicy Bypass -File \"" +
                           script.wstring() + L"\" -Xex \"" + xexPath.wstring() + L"\" -Out \"" + out.wstring() +
                           L"\" -Work \"" + work.wstring() + L"\"";
    SECURITY_ATTRIBUTES inherit{sizeof(inherit), nullptr, TRUE};
    HANDLE readEnd = nullptr, writeEnd = nullptr;
    if (!CreatePipe(&readEnd, &writeEnd, &inherit, 0)) {
        say("Cannot start the compiler (pipe).");
        return false;
    }
    SetHandleInformation(readEnd, HANDLE_FLAG_INHERIT, 0);
    HANDLE nul = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &inherit, OPEN_EXISTING, 0, nullptr);
    STARTUPINFOW startup{sizeof(startup)};
    startup.dwFlags = STARTF_USESTDHANDLES;
    startup.hStdInput = nul;
    startup.hStdOutput = writeEnd;
    startup.hStdError = writeEnd;
    PROCESS_INFORMATION process{};
    HANDLE job = CreateJobObjectW(nullptr, nullptr);
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (job) SetInformationJobObject(job, JobObjectExtendedLimitInformation, &limits, sizeof(limits));
    const std::wstring directory = executableDirectory().wstring();
    const bool started = CreateProcessW(powershell.c_str(), command.data(), nullptr, nullptr, TRUE,
                                        CREATE_NO_WINDOW | CREATE_SUSPENDED, nullptr, directory.c_str(), &startup, &process);
    CloseHandle(writeEnd);
    if (nul != INVALID_HANDLE_VALUE) CloseHandle(nul);
    if (!started) {
        CloseHandle(readEnd);
        if (job) CloseHandle(job);
        say("Cannot start PowerShell to compile the game code (error " + std::to_string(GetLastError()) + ").");
        return false;
    }
    if (job) AssignProcessToJobObject(job, process.hProcess);
    ResumeThread(process.hThread);
    std::string pending;
    char buffer[4096];
    DWORD read = 0;
    while (ReadFile(readEnd, buffer, sizeof(buffer), &read, nullptr) && read) {
        pending.append(buffer, read);
        for (size_t end; (end = pending.find('\n')) != std::string::npos; pending.erase(0, end + 1))
            progress.line(pending.substr(0, end));
    }
    if (!pending.empty()) progress.line(pending);
    CloseHandle(readEnd);
    WaitForSingleObject(process.hProcess, INFINITE);
    DWORD exitCode = 1;
    GetExitCodeProcess(process.hProcess, &exitCode);
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    if (job) CloseHandle(job);
    return exitCode == 0;
}
#endif

// The disc of a launcher's step: --disc <path>, --disc=<path> or the path alone. False (said on
// the output) when there is none or it is not the game.
bool openStepDisc(int argc, wchar_t** argv, GameSource& source) {
    std::filesystem::path given;
    for (int i = 2; i < argc; ++i) {
        const std::wstring argument = argv[i];
        if (argument == L"--disc" && i + 1 < argc) given = argv[++i];
        else if (argument.rfind(L"--disc=", 0) == 0) given = argument.substr(7);
        else if (!argument.empty() && argument[0] != L'-') given = argument;
    }
    if (given.empty()) {
        say("wrong-input game No disc was given: choose your Tenchu Z disc image (.iso) or its folder.");
        return false;
    }
    BuildProgress().step(0, "Checking your disc");
    std::wstring problem;
    if (openGame(given, source, problem)) return true;
    for (auto& c : problem)
        if (c == L'\n' || c == L'\r') c = L' ';
    say("wrong-input game " + utf8(std::filesystem::path(problem)));
    return false;
}

// Reads a file of the disc by its path there, in any letter case as on the console.
bool readGameFile(const GameSource& source, const std::string& path, std::vector<uint8_t>& bytes) {
    if (source.disc) return source.disc->readFile(path, bytes);
    const auto lower = [](const std::filesystem::path& name) {
        std::wstring text = name.wstring();
        for (auto& c : text) c = wchar_t(towlower(c));
        return text;
    };
    std::filesystem::path at = source.folder;
    std::error_code error;
    for (const auto& part : std::filesystem::path(path)) {
        std::filesystem::path match;
        for (const auto& entry : std::filesystem::directory_iterator(at, error))
            if (lower(entry.path().filename()) == lower(part)) match = entry.path();
        if (match.empty()) return false;
        at = match;
    }
    std::ifstream file(at, std::ios::binary);
    bytes.assign(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
    return !bytes.empty();
}

}  // namespace

int writeLauncherArt(int argc, wchar_t** argv) {
    GameSource source;
    if (!openStepDisc(argc, argv, source)) return 2;
    BuildProgress progress;
    progress.step(0.1, "Reading the title screen from your disc");
    std::string problem;
    const auto read = [&](const std::string& path, std::vector<uint8_t>& bytes) { return readGameFile(source, path, bytes); };
    const auto folder = userDataDirectory() / "launcher";
    const bool made = host::launcher_art::write(read, folder, problem);
    // Only the launcher's looks: what could not be made never stops the player from playing. The
    // marker tells the launcher that this step has run.
    std::ofstream marker(folder / "ready", std::ios::binary | std::ios::trunc);
    marker << (made ? "complete" : problem) << '\n';
    marker.close();
    if (!marker) {
        say("Cannot write " + utf8(folder / "ready"));
        return 1;
    }
    progress.step(1, made ? "The launcher has the game's look" : problem + " The launcher keeps its own look.");
    return 0;
}

int compileShaders(int argc, wchar_t** argv) {
    GameSource source;
    if (!openStepDisc(argc, argv, source)) return 2;
    BuildProgress progress;
    const auto result = gpu::shader_cache::prepare(
        [&](const std::string& path, std::vector<uint8_t>& bytes) { return readGameFile(source, path, bytes); },
        [&](int done, int total) {
            progress.step(double(done) / (std::max)(total, 1),
                          "Compiling shaders (" + std::to_string(done) + " of " + std::to_string(total) + ")");
        });
    if (!result.problem.empty()) {
        say(result.problem);
        return 1;
    }
    if (result.failed) {
        say(std::to_string(result.failed) + " of " + std::to_string(result.total) +
            " shaders could not be compiled or saved. The game compiles those while playing.");
        return 1;
    }
    say(std::to_string(result.total) + " shaders are ready (" + std::to_string(result.compiled) + " compiled now).");
    return 0;
}

// RecompLauncher's setup step (recomplauncher.json "prepare"): TenchuZ --prepare <disc>. No window and
// no questions: checks the disc, compiles the game code into the user folder unless this release
// already did, and prints "progress <0-1> <text>" lines. 0 when the game is ready to play.
int prepareForLauncher(int argc, wchar_t** argv) {
    GameSource source;
    if (!openStepDisc(argc, argv, source)) return 2;
    BuildProgress progress;
    const std::string stamp = kitStamp();
    if (stamp.empty()) {
        say("This build cannot compile the game code. Use a release of Tenchu Z Recomp.");
        return 1;
    }
    const auto user = userDataDirectory();
    std::error_code error;
    std::filesystem::create_directories(user, error);
    const auto built = user / kModuleName;
    if (readText(user / (std::wstring(kModuleName) + L".stamp")) == stamp && std::filesystem::exists(built, error)) {
        if (readText(user / kReadyName) != stamp) markBuilt(user, stamp);  // built by an earlier first start
        progress.step(1, "Already built");
        return 0;
    }
    const auto work = user / L"module_build";
    std::filesystem::create_directories(work, error);
    const auto xexPath = work / L"default.xex";
#ifdef _WIN32
    // One build at a time; the lock goes with this process however it ends.
    HANDLE lock = CreateFileW((work / L"lock").c_str(), GENERIC_WRITE, 0, nullptr, OPEN_ALWAYS,
                              FILE_ATTRIBUTE_NORMAL | FILE_FLAG_DELETE_ON_CLOSE, nullptr);
    if (lock == INVALID_HANDLE_VALUE) {
        say("Tenchu Z is compiling the game code already. Close it, then set the game up again.");
        return 1;
    }
    struct Unlock { HANDLE handle; ~Unlock() { CloseHandle(handle); } } unlock{lock};
#endif
    {
        std::ofstream file(xexPath, std::ios::binary | std::ios::trunc);
        file.write(reinterpret_cast<const char*>(source.xex.data()), std::streamsize(source.xex.size()));
        if (!file) {
            say("Cannot write " + utf8(xexPath));
            return 1;
        }
    }
    unmarkBuilt(user);
#ifdef _WIN32
    const bool ok = buildModuleHidden(xexPath, built, work, progress);
#else
    const bool ok = firststart::build(utf8(executableDirectory() / "tools" / "make_module.sh"), utf8(xexPath),
                                      utf8(built), false, [&](const std::string& line) { progress.line(line); });
#endif
    std::filesystem::remove(xexPath, error);
    if (!ok) {
        say("Compiling the game code failed. All of its output is in " + utf8(work / L"build.log"));
        return 1;
    }
    markBuilt(user, stamp);
    progress.step(1, "Ready to play");
    return 0;
}
#endif

bool prepareGame(int argc, wchar_t** argv, GameSource& source) {
    (void)host::gameLanguage();  // Freeze the startup language before the menu or guest threads run.
    if (!chooseGame(argc, argv, source)) return false;
    logf("[boot] game: %s", utf8(source.disc ? source.disc->path() : source.folder).c_str());
    return loadModule(source);
}

}  // namespace tz
