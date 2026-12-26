#include "host/launcher_link.h"

#include <windows.h>

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>

#ifndef _WIN32
#include <unistd.h>
#endif

#include "kernel/kernel.h"

namespace fs = std::filesystem;

namespace tz::host::launcher_link {
namespace {

// The file a waiting Recomp Hub looks for when the game has closed; empty without one.
const fs::path& requestFile() {
    static const fs::path path = [] {
#ifdef _WIN32
        const wchar_t* value = _wgetenv(L"RECOMP_HUB_RETURN");
#else
        const char* value = std::getenv("RECOMP_HUB_RETURN");
#endif
        return value ? fs::path(value) : fs::path();
    }();
    return path;
}

// The game folder: an AppImage runs from a temporary mount, so the folder of its file counts.
fs::path gameFolder() {
#ifndef _WIN32
    if (const char* image = std::getenv("APPIMAGE"); image && *image) return fs::path(image).parent_path();
#endif
    wchar_t executable[MAX_PATH]{};
    GetModuleFileNameW(nullptr, executable, MAX_PATH);
    return fs::path(executable).parent_path();
}

fs::path hubProgram() {
#ifdef __ANDROID__
    return {};
#else
    // launcher(.exe) in the release packages; recomp-hub(.exe) where it was copied in by hand.
#ifdef _WIN32
    for (const wchar_t* name : {L"launcher.exe", L"recomp-hub.exe"}) {
#else
    for (const char* name : {"launcher", "recomp-hub"}) {
#endif
        const fs::path program = gameFolder() / name;
        std::error_code error;
        if (fs::is_regular_file(program, error)) return program;
    }
    return {};
#endif
}

bool start(const fs::path& program, bool showHub = true) {
    const fs::path folder = program.parent_path();
#ifdef _WIN32
    std::wstring command = L"\"" + program.wstring() + L"\"" + (showHub ? L" --show-hub" : L"");
    STARTUPINFOW startup{sizeof(startup)};
    PROCESS_INFORMATION process{};
    if (!CreateProcessW(program.c_str(), command.data(), nullptr, nullptr, FALSE, 0, nullptr, folder.c_str(), &startup, &process))
        return false;
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    return true;
#else
    if (access(program.c_str(), X_OK) != 0) return false;
    const pid_t pid = fork();
    if (pid == 0) {
        setsid();
        usleep(500000);  // let this process release the window and audio device first
        if (chdir(folder.c_str()) == 0) {
            if (showHub) execl(program.c_str(), program.c_str(), "--show-hub", static_cast<char*>(nullptr));
            else execl(program.c_str(), program.c_str(), static_cast<char*>(nullptr));
        }
        _exit(127);
    }
    return pid > 0;
#endif
}

}  // namespace

bool available() {
    static const bool value = !requestFile().empty() || !hubProgram().empty();
    return value;
}

bool open() {
    if (!requestFile().empty()) {
        std::ofstream file(requestFile(), std::ios::binary | std::ios::trunc);
        file << "open\n";
        file.close();
        if (file) {
            logf("[launcher] the launcher opens when the game has closed");
            return true;
        }
    }
    const fs::path program = hubProgram();
    const bool started = !program.empty() && start(program);
    logf("[launcher] the launcher %s", started ? "started" : "could not be opened");
    return started;
}

void forgetWaitingLauncher() {
#ifdef _WIN32
    SetEnvironmentVariableW(L"RECOMP_HUB_RETURN", nullptr);
    SetEnvironmentVariableW(L"TENCHU_NO_LAUNCHER", L"1");
#else
    unsetenv("RECOMP_HUB_RETURN");
    setenv("TENCHU_NO_LAUNCHER", "1", 1);
#endif
}

bool openInsteadOfGame() {
#ifdef __ANDROID__
    return false;
#else
    // Started by a launcher (Recomp Hub sets RECOMPLAUNCHER too), restarted, tested, multiplayer, or
    // as an AppImage (which carries no launcher): the game itself.
    for (const char* name : {"RECOMPLAUNCHER", "RECOMP_HUB_RETURN", "TENCHU_NO_LAUNCHER", "TENCHU_CONTROL", "TENCHU_DISC",
                             "TENCHU_SYSTEM_LINK", "TENCHU_HEADLESS", "APPIMAGE"}) {
        const char* value = std::getenv(name);
        if (value && *value) return false;
    }
    const fs::path program = hubProgram();
    if (program.empty()) return false;
    // Without --show-hub: the launcher's own "Skip the launcher" choice starts the game directly.
    const bool started = start(program, false);
    logf("[launcher] started on its own: %s", started ? "the launcher opens" : "the launcher could not be opened, playing");
    return started;
#endif
}

}  // namespace tz::host::launcher_link
