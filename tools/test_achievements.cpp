// The achievement unlock file (host/achievements.cpp): ReXGlue's format, earlier times kept.
#include "host/achievements.h"
#include <cstdio>
#include <fstream>
#include <sstream>
#include <random>
#include <string>

static int failures = 0;
static void check(bool ok, const char* what) {
    if (!ok) { std::printf("FAIL: %s\n", what); ++failures; }
}
static std::string read(const std::filesystem::path& path) {
    std::ifstream in(path); std::stringstream s; s << in.rdbuf(); return s.str();
}

int main(int, char** argv) {
    namespace fs = std::filesystem;
    const fs::path user = fs::temp_directory_path() / ("tz_achievements_" + std::to_string(std::random_device{}()));
    const fs::path file = tz::achievements::unlockFile(user);
    check(file == user / "achievements" / "465307D7.toml", "path");
    check(tz::achievements::record(file, {3, 7}) == 2, "two new");
    const std::string first = read(file);
    check(first.find("[unlocked.3]\nfiletime = ") != std::string::npos, "entry 3");
    check(first.find("[unlocked.7]\nfiletime = ") != std::string::npos, "entry 7");
    // An existing ReXGlue file with a fixed time keeps it.
    { std::ofstream out(file); out << "# x\n\n[unlocked.5]\nfiletime = 133000000000000000\n\n"; }
    check(tz::achievements::record(file, {5}) == 0, "already unlocked");
    check(tz::achievements::record(file, {5, 9}) == 1, "one new");
    const std::string second = read(file);
    check(second.find("[unlocked.5]\nfiletime = 133000000000000000\n") != std::string::npos, "time kept");
    check(second.find("[unlocked.9]") != std::string::npos, "entry 9");
    unsigned long long t = 0;
    const auto at = second.find("[unlocked.9]\nfiletime = ");
    check(at != std::string::npos && std::sscanf(second.c_str() + at, "[unlocked.9]\nfiletime = %llu", &t) == 1 &&
          t > 133000000000000000ull, "filetime is now");
    check(!fs::exists(fs::path(file) += ".tmp"), "no temp file left");
    fs::remove_all(user);
    if (!failures) std::printf("achievements: ok\n");
    return failures ? 1 : 0;
}
