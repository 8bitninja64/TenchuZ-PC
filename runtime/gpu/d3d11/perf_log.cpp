#include "perf_log.h"

#include "host/settings.h"
#include "kernel/kernel.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <vector>
#ifndef _WIN32
#include <dirent.h>
#include <unistd.h>
#endif

namespace tz::gpu::perf {
namespace {
using Clock = std::chrono::steady_clock;

bool enabled() {
#ifdef __ANDROID__
    return true;
#else
    static const bool on = traceEnabled("perf");
    return on;
#endif
}

// GPU time from the frame's first draw to its last, read some frames later without waiting.
struct Timer {
    ID3D11Query* disjoint = nullptr;
    ID3D11Query* begin = nullptr;
    ID3D11Query* end = nullptr;
    bool pending = false;
};
Timer timers[8];
uint32_t nextTimer = 0;
Timer* open = nullptr;
bool ended = false, begun = false, createFailed = false;

Clock::time_point windowStart, lastFrame;
uint32_t frames = 0, gpuFrames = 0;
uint64_t drawTotal = 0;
double slowestMs = 0, gpuMs = 0, gpuSlowestMs = 0;

bool create(ID3D11Device* device, Timer& timer) {
    if (timer.end) return true;
    if (createFailed) return false;
    D3D11_QUERY_DESC desc{D3D11_QUERY_TIMESTAMP_DISJOINT, 0};
    createFailed = FAILED(device->CreateQuery(&desc, &timer.disjoint));
    desc.Query = D3D11_QUERY_TIMESTAMP;
    createFailed = createFailed || FAILED(device->CreateQuery(&desc, &timer.begin)) ||
                   FAILED(device->CreateQuery(&desc, &timer.end));
    return !createFailed;
}

void collect(ID3D11DeviceContext* context) {
    for (Timer& timer : timers) {
        if (!timer.pending) continue;
        D3D11_QUERY_DATA_TIMESTAMP_DISJOINT range{};
        uint64_t begin = 0, end = 0;
        constexpr UINT kNoFlush = D3D11_ASYNC_GETDATA_DONOTFLUSH;
        if (context->GetData(timer.disjoint, &range, sizeof(range), kNoFlush) != S_OK ||
            context->GetData(timer.begin, &begin, sizeof(begin), kNoFlush) != S_OK ||
            context->GetData(timer.end, &end, sizeof(end), kNoFlush) != S_OK)
            continue;
        timer.pending = false;
        if (range.Disjoint || !range.Frequency || end < begin) continue;
        const double ms = double(end - begin) * 1000.0 / double(range.Frequency);
        gpuMs += ms;
        gpuSlowestMs = (std::max)(gpuSlowestMs, ms);
        ++gpuFrames;
    }
}

// The process's busiest threads since the last call, in percent of one core. DXVK's own threads
// are only visible this way.
std::string busiestThreads(double seconds) {
    std::string line;
#ifndef _WIN32
    static std::map<int, uint64_t> before;  // thread id -> ticks
    struct Busy { uint64_t ticks; std::string name; };
    std::map<int, uint64_t> now;
    std::vector<Busy> busy;
    uint64_t total = 0;
    DIR* tasks = opendir("/proc/self/task");
    if (!tasks) return line;
    while (const dirent* entry = readdir(tasks)) {
        const int id = atoi(entry->d_name);
        if (id <= 0) continue;
        char path[64], text[512];
        snprintf(path, sizeof(path), "/proc/self/task/%d/stat", id);
        FILE* file = fopen(path, "r");
        if (!file) continue;
        const size_t size = fread(text, 1, sizeof(text) - 1, file);
        fclose(file);
        text[size] = 0;
        // "id (name) state ppid ...": the name may hold anything, so search from its last ')'.
        const char* open = strchr(text, '(');
        const char* close = strrchr(text, ')');
        if (!open || !close || close < open) continue;
        unsigned long user = 0, system = 0;
        if (sscanf(close + 1, " %*c %*d %*d %*d %*d %*d %*u %*u %*u %*u %*u %lu %lu", &user, &system) != 2) continue;
        const uint64_t ticks = uint64_t(user) + system;
        now[id] = ticks;
        const auto old = before.find(id);
        const uint64_t spent = old == before.end() || ticks < old->second ? 0 : ticks - old->second;
        total += spent;
        busy.push_back({spent, std::string(open + 1, close)});
    }
    closedir(tasks);
    const bool first = before.empty();
    before = std::move(now);
    if (first) return line;
    const double percent = 100.0 / double(sysconf(_SC_CLK_TCK)) / seconds;
    std::sort(busy.begin(), busy.end(), [](const Busy& a, const Busy& b) { return a.ticks > b.ticks; });
    char part[96];
    snprintf(part, sizeof(part), ", CPU %.0f%%:", double(total) * percent);
    line = part;
    for (size_t i = 0; i < busy.size() && i < 5; ++i) {
        snprintf(part, sizeof(part), "%s %s %.0f%%", i ? "," : "", busy[i].name.c_str(), double(busy[i].ticks) * percent);
        line += part;
    }
#else
    (void)seconds;
#endif
    return line;
}
}  // namespace

void frameBegin(ID3D11Device* device, ID3D11DeviceContext* context) {
    if (begun || !enabled()) return;
    begun = true;
    Timer& timer = timers[nextTimer];
    if (timer.pending || !create(device, timer)) return;  // the GPU is far behind: skip this frame
    nextTimer = (nextTimer + 1) % uint32_t(std::size(timers));
    context->Begin(timer.disjoint);
    context->End(timer.begin);
    open = &timer;
    ended = false;
}

void frameEnd(ID3D11DeviceContext* context) {
    if (!open || ended) return;
    context->End(open->end);
    context->End(open->disjoint);
    open->pending = true;
    open = nullptr;
    ended = true;
}

void framePresented(ID3D11DeviceContext* context, uint64_t draws) {
    if (!enabled()) return;
    begun = false;
    collect(context);
    const auto now = Clock::now();
    if (windowStart == Clock::time_point{}) {
        windowStart = lastFrame = now;
        busiestThreads(1);
        return;
    }
    ++frames;
    drawTotal += draws;
    slowestMs = (std::max)(slowestMs, std::chrono::duration<double, std::milli>(now - lastFrame).count());
    lastFrame = now;
    const double seconds = std::chrono::duration<double>(now - windowStart).count();
    if (seconds < 10.0) return;
    const host::Settings& settings = host::settings();
    const std::string threads = busiestThreads(seconds);
    char gpu[96] = "GPU time unknown";
    if (gpuFrames) snprintf(gpu, sizeof(gpu), "GPU %.1f ms a frame (slowest %.1f)", gpuMs / gpuFrames, gpuSlowestMs);
    logf("[perf] %.1f fps (limit %d), slowest frame %.0f ms, %s, %.0f draws a frame%s; scale %g, msaa %d",
         frames / seconds, host::activeFrameRateLimit(), slowestMs, gpu, double(drawTotal) / frames, threads.c_str(),
         double(settings.resolutionScale), int(settings.msaa));
    windowStart = now;
    frames = gpuFrames = 0;
    drawTotal = 0;
    slowestMs = gpuMs = gpuSlowestMs = 0;
}

}  // namespace tz::gpu::perf
