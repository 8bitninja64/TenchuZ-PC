// Native versions of hot guest functions (same results and side effects, faster host
// code; TENCHU_TRACE=verifynative also runs the original and reports differences,
// nonative disables them) and frame-rate fixes for code written for 30 fps.
#include "kernel.h"
#include "network.h"
#include "kernel/memory.h"
#include "host/settings.h"
#include "host/aspect.h"
#include "host/frame_delta.h"
#include "host/animation_timing.h"
#include "host/combat_shake.h"
#include "host/impact_focus.h"
#include "kernel/cheats.h"
#include "host/overlay.h"
#include "gpu/gpu_progress.h"
#include "gpu/picture_fade.h"
#include "guest/host.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <unordered_map>
#include <vector>

using namespace tz;

// The network object's destructor joins its worker. That worker drains TCP
// until peer EOF (82377B10); two native peers can otherwise both wait forever.
// Send FIN first, retaining the socket and the original receive/cleanup path.
TZ_OVERRIDE(82375C10) {
    if (net::enabled() && ctx.r3.u32) net::beginDisconnect(load32(ctx.r3.u32 + 8));
    __imp__sub_82375C10(ctx, base);
}

// Ultrawide ([display] aspect_ratio, host/aspect.h): the camera's aspect getter (its only
// caller is the camera setup sub_823E0F90, which feeds the projection sub_823E1128 and the
// game's view culling). The vertical field of view stays: Hor+. The renderer draws the
// scene that much wider and keeps the HUD at 16:9.
TZ_OVERRIDE(822A6C30) {
    __imp__sub_822A6C30(ctx, base);
    const float wide = host::wideFactor();
    if (wide > 1.0f) ctx.f1.f64 = double(float(ctx.f1.f64 * wide));
}

// System Link can run without voice chat. The title ignores XHV engine creation
// failure, then calls through the null engine in these voice-manager methods.
// Preserve the original behavior when an engine exists; no voice state is
// fabricated. Addresses and the engine field were checked against the disc.
#define TZ_VOICE_GUARD(address) \
    TZ_OVERRIDE(address) { \
        if (net::enabled() && ctx.r3.u32 && !load32(ctx.r3.u32)) { ctx.r3.u64 = 0; return; } \
        __imp__sub_##address(ctx, base); \
    }
TZ_VOICE_GUARD(823781D0)
TZ_VOICE_GUARD(82378250)
TZ_VOICE_GUARD(82378320)
TZ_VOICE_GUARD(823783A0)
TZ_VOICE_GUARD(82378478)
TZ_VOICE_GUARD(82378620)
TZ_VOICE_GUARD(823786A8)
TZ_VOICE_GUARD(82378758)
#undef TZ_VOICE_GUARD

namespace {
bool nativeEnabled() {
    static const bool enabled = !traceEnabled("nonative");
    return enabled;
}
bool verifyNative() {
    static const bool verify = traceEnabled("verifynative");
    return verify;
}
}  // namespace

// D3D's GPU wait step (sub_82425790): one round of a busy wait for a fence or command buffer
// space (callers sub_82425B10, 82425BA8, 824267D0, 82431820 loop while it returns 1; 0 after a
// 5000-unit hang timeout). The Xbox 360's waiting hardware thread spins; on a PC the frame
// thread spun a whole core (99% even at 31 fps on an integrated GPU), which a 2-4 core CPU
// needs for the command processor and the graphics driver, and a laptop APU's GPU for power.
// After 50 us of spinning (short waits keep their latency) the thread sleeps until the command
// processor makes progress (gpu/gpu_progress.h), at most 1 ms at a time; the check itself stays
// the game's. TENCHU_TRACE=gpuspin keeps the original spin.
TZ_OVERRIDE(82425790) {
    static const bool spin = traceEnabled("gpuspin");
    const uint32_t seen = gpu::progress();
    __imp__sub_82425790(ctx, base);
    if (spin || ctx.r3.u32 == 0) return;
    using Clock = std::chrono::steady_clock;
    thread_local Clock::time_point spinStart, lastRound;
    const auto now = Clock::now();
    if (now - lastRound > std::chrono::microseconds(200)) spinStart = now;  // a new wait began
    lastRound = now;
    if (now - spinStart < std::chrono::microseconds(50)) return;
    gpu::waitProgress(seen, 1000);
    lastRound = Clock::now();
}

// Zone iterator: returns the first 80-byte record in the table at 0x833B1DD8
// ({u32 count, u32 records}) whose key (+0) matches r3 and whose order value (+4,
// signed) is greater than the cursor at 0x833B1ED4, and advances the cursor to it
// (-1 and null when there is none). Callers walk every record of a key one call at
// a time, so the original scan from the start dominated the frame thread (~1/3).
TZ_OVERRIDE(823D4440) {
    if (!nativeEnabled()) return __imp__sub_823D4440(ctx, base);
    constexpr uint32_t kTable = 0x833B1DD8, kCursor = 0x833B1ED4;
    const uint32_t records = load32(kTable + 4);
    uint32_t result = 0;
    int32_t cursor = -1;
    bool writeCursor = true;
    if (!records) {
        writeCursor = false;  // the original returns without touching the cursor
    } else {
        // An iteration (cursor -1) scans the table once and keeps the key's records
        // in table order; its next calls pick from them instead of rescanning.
        struct Match { uint32_t index; int32_t order; };
        thread_local std::vector<Match> matches;  // per thread, like the guest loop using it
        thread_local uint32_t cachedKey = 0, cachedRecords = 0, cachedCount = ~0u;
        const uint32_t count = load32(kTable);
        const int32_t after = int32_t(load32(kCursor));
        if (after == -1 || ctx.r3.u32 != cachedKey || records != cachedRecords || count != cachedCount) {
            matches.clear();
            const uint32_t key = _byteswap_ulong(ctx.r3.u32);  // compare in guest byte order
            const uint8_t* record = memory->host(records);
            for (uint32_t i = 0; i < count; ++i, record += 80)
                if (*reinterpret_cast<const uint32_t*>(record) == key)
                    matches.push_back({i, int32_t(_byteswap_ulong(*reinterpret_cast<const uint32_t*>(record + 4)))});
            cachedKey = ctx.r3.u32;
            cachedRecords = records;
            cachedCount = count;
        }
        for (const auto& match : matches) {
            if (match.order > after) {
                result = records + match.index * 80;
                cursor = match.order;
                break;
            }
        }
    }
    if (verifyNative()) {
        const uint32_t key = ctx.r3.u32, before = load32(kCursor);
        __imp__sub_823D4440(ctx, base);
        const uint32_t expectedCursor = load32(kCursor);
        store32(kCursor, before);
        if (ctx.r3.u32 != result || (writeCursor && expectedCursor != uint32_t(cursor)))
            logf("[native] sub_823D4440 mismatch: key %08X native %08X/%d original %08X/%d", key, result,
                 cursor, ctx.r3.u32, int32_t(expectedCursor));
    }
    if (writeCursor) store32(kCursor, uint32_t(cursor));
    ctx.r3.u64 = result;
}

// Frame delta (sub_8228E5C8: QueryPerformanceCounter delta in seconds at 0x82B577BC, which
// everything that moves reads through sub_8228E5B8). The title's thread wakes at irregular
// moments relative to the display, so at 120 fps the measured delta swings between 7 and
// 10 ms around 8.3 and the player's movement per frame by +-15%: it shakes against the
// smoothly following camera, a double image while running. The game gets a smoothed delta:
// the display period while it keeps up with the frame-rate limit, else a running average.
// What it did not get yet is carried, so game time still follows the clock.
TZ_OVERRIDE(8228E5C8) {
    __imp__sub_8228E5C8(ctx, base);
    static const bool raw = traceEnabled("rawdelta");
    if (raw) return;
    const uint32_t bits = load32(0x82B577BC);
    float measured;
    std::memcpy(&measured, &bits, 4);
    static host::FrameDeltaSmoother smoother;
    const float out = smoother.update(measured, host::activeFrameRateLimit(), host::overlay::takePause());
    uint32_t outBits;
    std::memcpy(&outBits, &out, 4);
    store32(0x82B577BC, outBits);
}

// Game camera (class vtable 0x821DB970, update sub_823E1F30). It adds the frame's ms to a
// carry (+348) and advances in fixed 16 ms steps (+432: steps this frame), so above 62.5 fps
// it only moves on some frames: every other frame at 120 fps, while the player moves every
// frame (the character shook on screen while running). For the frame's view, the camera copy
// (sub_823E0C40, which hands eye +16 and target +32 to the renderer) gets the camera
// interpolated between its last two steps by the carry, as fixed-step games render: the
// interpolated eye and target are written into the camera for the copy (at its view-matrix
// call, sub_823E1328) and the true ones put back before the camera's next update.
// TENCHU_TRACE=nocamlerp disables it.
namespace {
struct CameraSteps {
    float previous[8] = {}, current[8] = {};  // eye xyzw, target xyzw
    float fraction = 1.0f;                    // carry / 16 ms
    bool shown = false;                       // the camera holds the interpolated values
};
std::unordered_map<uint32_t, CameraSteps> g_cameraSteps;  // title thread only
host::CombatShake g_combatShake;                           // the same

float loadFloat(uint32_t address) {
    const uint32_t bits = load32(address);
    float value;
    std::memcpy(&value, &bits, 4);
    return value;
}
void readCamera(uint32_t camera, float out[8]) {
    for (uint32_t i = 0; i < 4; ++i) {
        out[i] = loadFloat(camera + 16 + i * 4);
        out[4 + i] = loadFloat(camera + 32 + i * 4);
    }
}
void writeCamera(uint32_t camera, const float values[8]) {
    for (uint32_t i = 0; i < 8; ++i) {
        uint32_t bits;
        std::memcpy(&bits, &values[i], 4);
        store32(camera + (i < 4 ? 16 + i * 4 : 32 + (i - 4) * 4), bits);
    }
}
// As lvx loads it: the 16 big-endian bytes of x, y, z, w, reversed.
void setVector(PPCVRegister& v, const float values[4]) {
    uint8_t bytes[16];
    for (int i = 0; i < 4; ++i) {
        uint32_t bits;
        std::memcpy(&bits, &values[i], 4);
        bits = _byteswap_ulong(bits);
        std::memcpy(bytes + i * 4, &bits, 4);
    }
    for (int i = 0; i < 16; ++i) v.u8[i] = bytes[15 - i];
}
}  // namespace

void tz::noteCombatHit(float power) {
    g_combatShake.hit(power);
    host::g_impactFocus.hit(power);
}

TZ_OVERRIDE(823E1F30) {
    const uint32_t camera = ctx.r3.u32;
    CameraSteps& steps = g_cameraSteps[camera];
    if (steps.shown) {  // the true state back before the camera moves on
        writeCamera(camera, steps.current);
        steps.shown = false;
    }
    float before[8], after[8];
    readCamera(camera, before);
    __imp__sub_823E1F30(ctx, base);
    readCamera(camera, after);
    const uint32_t count = load32(camera + 432);
    if (count >= 1) {
        // The state one step back: several steps in a frame (60 fps and below) are taken
        // as even parts of the frame's move.
        for (int i = 0; i < 8; ++i) steps.previous[i] = before[i] + (after[i] - before[i]) * float(count - 1) / float(count);
        std::memcpy(steps.current, after, sizeof(after));
    } else if (std::memcmp(after, steps.current, sizeof(after)) != 0) {
        // Moved without a step (a cut): show the camera as it is.
        std::memcpy(steps.previous, after, sizeof(after));
        std::memcpy(steps.current, after, sizeof(after));
    }
    steps.fraction = std::clamp(loadFloat(camera + 348) / 16.0f, 0.0f, 1.0f);
}

TZ_OVERRIDE(823E1328) {
    static const bool off = traceEnabled("nocamlerp");
    if (!off && uint32_t(ctx.lr) == 0x823E0D3C) {  // the per-frame camera copy (r31: the camera)
        const uint32_t camera = ctx.r31.u32;
        const auto it = g_cameraSteps.find(camera);
        float now[8];
        if (it != g_cameraSteps.end() && !it->second.shown &&
            (readCamera(camera, now), std::memcmp(now, it->second.current, sizeof(now)) == 0)) {
            CameraSteps& steps = it->second;
            float shown[8];
            for (int i = 0; i < 8; ++i) shown[i] = steps.previous[i] + (steps.current[i] - steps.previous[i]) * steps.fraction;
            // Not in the kills' own camera either.
            if (load32(camera + 420) == 28) host::g_impactFocus.clear();
            else host::g_impactFocus.advance(std::clamp(loadFloat(0x82B577BC), 0.0f, 0.05f));
            if (host::g_impactFocus.strength() > 0.0f)
                TZ_TRACE("impact", "[impact] strength %.2f, frame %.1f ms", host::g_impactFocus.strength(), loadFloat(0x82B577BC) * 1000.0f);
            // [extras] combat_shake, for this view only. Not in the kills' own camera (mode 28).
            if (g_combatShake.active()) {
                const float strength = load32(camera + 420) == 28 ? 0.0f : float(host::settings().combatShake) / 100.0f;
                g_combatShake.apply(std::clamp(loadFloat(0x82B577BC), 0.0f, 0.05f), strength, shown, shown + 4);
                TZ_TRACE("shake", "[shake] eye %.2f %.2f %.2f, true %.2f %.2f %.2f", shown[0], shown[1], shown[2],
                         steps.current[0], steps.current[1], steps.current[2]);
            }
            writeCamera(camera, shown);  // the copy stores these after this call
            steps.shown = true;
            setVector(ctx.v1, shown);      // eye
            setVector(ctx.v2, shown + 4);  // target
        }
    }
    __imp__sub_823E1328(ctx, base);
}

// Frame time (sub_822929D0 stores milliseconds per frame at 0x82B57824). Effect code
// rounds it to whole 30 Hz ticks, int(ms * 0.03 + 0.5), which is 0 at 120 fps (water
// ripples never expired), or to whole milliseconds. The midasm hooks in config/tenchuz.toml
// give those sites carried whole values whose running sum follows real time.
namespace {
std::atomic<float> g_quantizedStep{0.0f};
std::atomic<float> g_ticks30{0.0f};
}
TZ_OVERRIDE(822929D0) {
    __imp__sub_822929D0(ctx, base);
    static double carry = 0.0;
    uint32_t bits = load32(0x82B57824);
    float step;
    std::memcpy(&step, &bits, 4);
    carry += step;
    const double whole = std::floor(carry);
    carry -= whole;
    g_quantizedStep.store(float(whole), std::memory_order_relaxed);
    // 30 Hz ticks for sites computing int(ms * 0.03 + 0.5): carried so that the ticks
    // follow real time at any rate (1 per frame at 30 fps as before; 0,0,0,1... at 120).
    static double ticks = 0.0;
    ticks += step * 0.03;
    const double tickCount = std::floor(ticks + 0.5);
    ticks -= tickCount;
    g_ticks30.store(float(tickCount), std::memory_order_relaxed);
}

// Before the fctiwz of int(ms * 0.03 + 0.5): the carried tick count (+0.25 truncates to it).
void FrameTicks30MidAsmHook(PPCRegister& f0) {
    static const bool off = traceEnabled("noquantstep");
    if (!off) f0.f64 = g_ticks30.load(std::memory_order_relaxed) + 0.25;
}
TZ_MIDASM_HOOK1(FrameTicks30MidAsmHook);

// After loads of the frame time that are truncated to whole milliseconds.
void QuantizedFrameStepMidAsmHook(PPCRegister& f0) {
    static const bool off = traceEnabled("noquantstep");
    if (!off) f0.f64 = g_quantizedStep.load(std::memory_order_relaxed);
}
TZ_MIDASM_HOOK1(QuantizedFrameStepMidAsmHook);

// HUD indicator (sub_822BE208). Its fade rates are computed once from the tick count
// (64 or 32 per tick) and then applied every frame; with ticks they would latch 0 on
// most frames above 30 fps. These give the per-frame rate for the real frame time
// instead (16 and 8 at 120 fps; 64 and 32 at 30 fps as before).
namespace {
float frameMilliseconds() {
    const uint32_t bits = load32(0x82B57824);
    float ms;
    std::memcpy(&ms, &bits, 4);
    return ms;
}
}  // namespace

void IndicatorFadeInRateMidAsmHook(PPCRegister& r11) {
    r11.u64 = uint64_t((std::max)(1, int(64.0f * frameMilliseconds() * 0.03f + 0.5f)));
}
TZ_MIDASM_HOOK1(IndicatorFadeInRateMidAsmHook);

void IndicatorFadeOutRateMidAsmHook(PPCRegister& r9) {
    r9.u64 = uint64_t((std::max)(1, int(32.0f * frameMilliseconds() * 0.03f + 0.5f)));
}
TZ_MIDASM_HOOK1(IndicatorFadeOutRateMidAsmHook);

// The display timer (+288) is pinned at 150 while the indicator fades out; a frame that
// adds no tick must not drop back to the "not expired" branch (which restores alpha).
void IndicatorHoldMidAsmHook(PPCRegister& r11, PPCRegister& r29) {
    if (r29.s32 == 0 && r11.s32 == 150) r11.s64 = 151;
}
TZ_MIDASM_HOOK2(IndicatorHoldMidAsmHook);

// Wave water (sub_823C30E8, type 1): each wave's phase advances by a constant per
// frame (the type 2 water beside it uses the frame time). Scaled to the real frame
// time so the waves keep their 30 fps speed (unchanged at 30 fps).
void WavePhaseStepMidAsmHook(PPCRegister& f0) {
    f0.f64 *= frameMilliseconds() * 0.03;
}
TZ_MIDASM_HOOK1(WavePhaseStepMidAsmHook);

// Stage texture atlases (including the water caustics on mission 1's walls).
// [graphics] smooth_caustics: marks the picture's offset with the time towards the next one
// (gpu/picture_fade.h). The title's own code always finds the offset it wrote.
TZ_OVERRIDE(823A0AB0) {
    struct Marked {
        float offset[2], marked[2];
    };
    static std::unordered_map<uint32_t, Marked> marks;  // by material; title thread only
    const uint32_t material = ctx.r3.u32, offset = material + 280;
    const auto write = [&](const float values[2]) {
        for (uint32_t i = 0; i < 2; ++i) {
            uint32_t bits;
            std::memcpy(&bits, &values[i], 4);
            store32(offset + i * 4, bits);
        }
    };
    if (const auto it = marks.find(material); it != marks.end()) {
        if (loadFloat(offset) == it->second.marked[0] && loadFloat(offset + 4) == it->second.marked[1])
            write(it->second.offset);
        marks.erase(it);
    }
    const double delay = ctx.f1.f64, ticks = ctx.f2.f64;
    const int32_t count = ctx.r5.s32;
    float size[4];  // the atlas's and a picture's width and height, x first (v1 is stored reversed)
    for (int i = 0; i < 4; ++i) std::memcpy(&size[i], &ctx.v1.u8[12 - i * 4], 4);
    // f2 is already elapsed time in 30 Hz ticks, but the original zero-delay branch
    // advances once per call, even when only a fraction of a tick has passed.
    const auto advance = [&] {
        if (ctx.f1.f64 != 0.0 || ctx.r5.s32 <= 0)
            return __imp__sub_823A0AB0(ctx, base);
        uint32_t bits = load32(material + 0x130);
        float fraction;
        std::memcpy(&fraction, &bits, sizeof(fraction));
        uint32_t frame = load32(material + 0x134);
        const uint32_t count = ctx.r5.u32;
        const bool step = host::advanceFrameAtlas(fraction, frame, ctx.f2.f64, count);
        if (step) {
            // Use the original atlas UV calculation, including its row layout.
            store32(material + 0x134, frame ? frame - 1 : count - 1);
            store32(material + 0x130, 0);
            ctx.f2.f64 = 1.0;
            __imp__sub_823A0AB0(ctx, base);
        }
        std::memcpy(&bits, &fraction, sizeof(bits));
        store32(material + 0x130, bits);
    };
    advance();
    if (!host::settings().smoothCaustics || count < 2 || !(size[2] > 0.0f) || !(size[3] > 0.0f)) return;
    const float columns = size[0] / size[2], rows = size[1] / size[3];
    if (!(columns >= 1.0f && rows >= 1.0f && columns <= 16.0f && rows <= 16.0f)) return;
    // The next picture's offset, computed as the title does (its rows count by `rows` too).
    const int32_t next = int32_t(load32(material + 0x134)) + 1 < count ? int32_t(load32(material + 0x134)) + 1 : 0;
    const auto wrap = [](float x) { return x > 1.0f ? 0.0f : x; };
    const float nextU = wrap(float(next % int32_t(columns)) / columns), nextV = wrap(float(next / int32_t(rows)) / rows);
    // Without a delay the material holds a fraction of a tick, with one the ticks shown so far.
    const float waited = loadFloat(material + 0x130);
    const float blend = delay > 0.0 ? waited / float(delay + ticks) : waited;
    Marked m{{loadFloat(offset), loadFloat(offset + 4)}, {}};
    std::copy_n(m.offset, 2, m.marked);
    if (!gpu::markPictureFade(m.marked[0], m.marked[1], nextU == 1.0f ? 0.0f : nextU, nextV == 1.0f ? 0.0f : nextV, blend)) return;
    write(m.marked);
    marks[material] = m;
}

// In-engine cutscene player: the event script advances a 16-bit frame at +0x22
// (822733E4), and the camera advances its frame at +0x1968 (82273494). Events use
// exact frame equality, so keep the whole scene at its authored rate rather than
// skipping script frames or changing just the camera. The hold expires when the
// player stops being called, restoring the selected gameplay limit.
TZ_OVERRIDE(82273428) {
    const uint32_t player = ctx.r3.u32;
    if (player && load32(player + 0xC) && memory->host(player + 8)[0] == 0)
        host::noteCutsceneFrame();
    __imp__sub_82273428(ctx, base);
}

// Front end (title screen, load prompt, main menu): the game mode's per-frame
// callbacks (task at the head of the scheduler, +24/+28). Their animations (the
// flashing "Press Start", the burning Z) advance per frame, so presents are held to
// 30 fps while they run (host::activeFrameRateLimit).
#define TZ_FRONT_END(address) \
    TZ_OVERRIDE(address) { \
        host::noteFrontEndFrame(); \
        __imp__sub_##address(ctx, base); \
    }
TZ_FRONT_END(822A5CB8)  // title screen
TZ_FRONT_END(822A2370)
TZ_FRONT_END(822A2CC0)  // "Load game?"
TZ_FRONT_END(822A55B8)  // main menu
TZ_FRONT_END(822A24B8)
