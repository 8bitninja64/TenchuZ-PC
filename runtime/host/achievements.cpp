// RecompLauncher watches the unlock file ReXGlue writes for Xbox 360 recomps and passes each new
// unlock to Recomp Achievements; it reads names and gamerscore from the player's disc. Writing the
// same file is all the game needs: no library, no connection.
#include "achievements.h"
#include <chrono>
#include <cstdio>
#include <fstream>
#include <map>
#include <mutex>
#include <string>

namespace tz::achievements {
namespace {
uint64_t fileTimeNow() {
    using namespace std::chrono;
    const auto since1970 = duration_cast<microseconds>(system_clock::now().time_since_epoch()).count();
    return uint64_t(since1970) * 10 + 116444736000000000ull;  // 100 ns ticks since 1601
}
}  // namespace

std::filesystem::path unlockFile(const std::filesystem::path& userDirectory) {
    return userDirectory / "achievements" / "465307D7.toml";
}

int record(const std::filesystem::path& file, const std::vector<uint32_t>& ids) {
    static std::mutex mutex;
    std::lock_guard lock(mutex);
    std::map<uint32_t, uint64_t> unlocked;
    {
        std::ifstream in(file);
        std::string line;
        uint32_t id = 0;
        bool inEntry = false;
        while (std::getline(in, line)) {
            unsigned long long time = 0;
            if (std::sscanf(line.c_str(), "[unlocked.%u]", &id) == 1) { unlocked[id] = 0; inEntry = true; }
            else if (inEntry && std::sscanf(line.c_str(), "filetime = %llu", &time) == 1) unlocked[id] = time;
        }
    }
    int added = 0;
    for (uint32_t id : ids)
        if (unlocked.emplace(id, fileTimeNow()).second) ++added;
    if (!added) return 0;
    std::error_code error;
    std::filesystem::create_directories(file.parent_path(), error);
    std::filesystem::path temp = file;
    temp += ".tmp";
    {
        std::ofstream out(temp, std::ios::binary | std::ios::trunc);
        out << "# Tenchu Z achievement unlocks (ReXGlue's format, read by RecompLauncher)\n\n";
        for (const auto& [id, time] : unlocked) out << "[unlocked." << id << "]\nfiletime = " << time << "\n\n";
        if (!out) return -1;
    }
    std::filesystem::rename(temp, file, error);
    return error ? -1 : added;
}

}  // namespace tz::achievements
