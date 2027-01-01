// XAudio render driver: the title's mixer callback produces 256-sample frames of
// six planar big-endian float channels at 48 kHz, which play through an XAudio2
// source voice (Linux: an SDL3 audio stream). Without an audio device the callback is ticked at the hardware
// rate and its output dropped. TENCHU_NOAUDIO=1 forces the silent path;
// TENCHU_AUDIO_DUMP=<file.wav> also records the submitted frames.
#include "audio/weather_sound.h"
#include "kernel/kernel.h"
#include "host/settings.h"
#include "host/overlay.h"
#include "guest/host.h"
#ifdef _WIN32
#include <windows.h>
#include <xaudio2.h>
#else
#include <SDL3/SDL.h>
#endif
#include <algorithm>
#include <array>
#include <atomic>
#include <cstring>
#include <chrono>
#include <mutex>
#include <thread>

using namespace tz;

namespace {
constexpr uint32_t kChannels = 6;
constexpr uint32_t kFrameSamples = 256;
constexpr uint32_t kRate = 48000;
constexpr uint32_t kBufferCount = 16;
// Frames kept queued ahead of the device (5.33 ms each). XAudio2 takes 10 ms passes; on Linux
// the device takes whole buffers (SDL's default is 1024 samples, exactly 4 frames), so the
// target there is the device's buffer plus kHeadroom frames (Output::refreshTarget).
constexpr uint32_t kQueuedTarget = 4;
constexpr uint32_t kHeadroom = 4;
#ifdef _WIN32
// KSDATAFORMAT_SUBTYPE_IEEE_FLOAT, spelled out to avoid ksmedia.h's GUID linkage.
constexpr GUID kFloatSubFormat = {0x00000003, 0x0000, 0x0010, {0x80, 0x00, 0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71}};
#endif

struct Client {
    std::atomic<uint32_t> callback{0};
    std::atomic<uint32_t> context{0};
    std::atomic<bool> active{false};
};
Client clients[8];
// What the device plays (0: no device), and a new [audio] speakers choice to apply on the audio thread.
std::atomic<uint32_t> deviceChannels{0};
std::atomic<bool> reopen{false};
std::atomic<bool> started{false};

// Underruns: the device asked for sound that was not queued (it plays silence there).
// Logged as a summary every 10 s; TENCHU_TRACE=audioq logs each one with its time.
std::atomic<uint32_t> underruns{0}, missingBytes{0};
const auto audioStart = std::chrono::steady_clock::now();
void noteUnderrun(uint32_t bytes) {
    underruns.fetch_add(1, std::memory_order_relaxed);
    missingBytes.fetch_add(bytes, std::memory_order_relaxed);
    TZ_TRACE("audioq", "[audio] underrun at %.3f s: %u bytes missing",
             std::chrono::duration<double>(std::chrono::steady_clock::now() - audioStart).count(), bytes);
}

#ifdef _WIN32
struct VoiceCallback : IXAudio2VoiceCallback {
    void STDMETHODCALLTYPE OnBufferEnd(void*) noexcept override {}
    // BytesRequired: what the voice needs now and has not got queued.
    void STDMETHODCALLTYPE OnVoiceProcessingPassStart(UINT32 required) noexcept override {
        if (required && armed) noteUnderrun(required);
    }
    std::atomic<bool> armed{false};  // after the first submission (the start is empty)
    void STDMETHODCALLTYPE OnVoiceProcessingPassEnd() noexcept override {}
    void STDMETHODCALLTYPE OnStreamEnd() noexcept override {}
    void STDMETHODCALLTYPE OnBufferStart(void*) noexcept override {}
    void STDMETHODCALLTYPE OnLoopEnd(void*) noexcept override {}
    void STDMETHODCALLTYPE OnVoiceError(void*, HRESULT error) noexcept override {
        logf("[audio] voice error %08X", uint32_t(error));
    }
};

struct Output {
    IXAudio2* engine = nullptr;
    IXAudio2MasteringVoice* master = nullptr;
    IXAudio2SourceVoice* voice = nullptr;
    VoiceCallback callback;
    std::array<std::array<float, kFrameSamples * kChannels>, kBufferCount> buffers{};
    uint32_t nextBuffer = 0;
    static constexpr uint32_t streamChannels = kChannels;
    std::mutex mutex;

    bool open() {
        char value[8]{};
        if (GetEnvironmentVariableA("TENCHU_NOAUDIO", value, sizeof(value)) && value[0] == '1') return false;
        if (FAILED(CoInitializeEx(nullptr, COINIT_MULTITHREADED))) return false;
        if (FAILED(XAudio2Create(&engine, 0, XAUDIO2_DEFAULT_PROCESSOR))) return false;
        // The game's mix is 5.1. By default the mastering voice has the device's channels and XAudio2
        // folds the mix down to them; [audio] speakers asks for a layout whatever the device says.
        const int speakers = host::settings().speakers;
        const UINT32 wanted = speakers == 1 ? 2 : speakers == 2 ? 6 : XAUDIO2_DEFAULT_CHANNELS;
        if (FAILED(engine->CreateMasteringVoice(&master, wanted))) {
            if (wanted == XAUDIO2_DEFAULT_CHANNELS) return fail("mastering voice");
            logf("[audio] the sound device refused %u channels; using its own layout", wanted);
            if (FAILED(engine->CreateMasteringVoice(&master))) return fail("mastering voice");
        }
        master->SetVolume(host::settings().mute ? 0.0f : host::settings().volume / 100.0f);
        WAVEFORMATEXTENSIBLE format{};
        format.Format.wFormatTag = WAVE_FORMAT_EXTENSIBLE;
        format.Format.nChannels = kChannels;
        format.Format.nSamplesPerSec = kRate;
        format.Format.wBitsPerSample = 32;
        format.Format.nBlockAlign = kChannels * 4;
        format.Format.nAvgBytesPerSec = kRate * kChannels * 4;
        format.Format.cbSize = sizeof(format) - sizeof(WAVEFORMATEX);
        format.Samples.wValidBitsPerSample = 32;
        format.dwChannelMask = SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT | SPEAKER_FRONT_CENTER |
                               SPEAKER_LOW_FREQUENCY | SPEAKER_BACK_LEFT | SPEAKER_BACK_RIGHT;
        format.SubFormat = kFloatSubFormat;
        if (FAILED(engine->CreateSourceVoice(&voice, &format.Format, 0, XAUDIO2_DEFAULT_FREQ_RATIO, &callback)))
            return fail("source voice");
        voice->Start();
        XAUDIO2_VOICE_DETAILS details{};
        master->GetVoiceDetails(&details);
        DWORD mask = 0;
        master->GetChannelMask(&mask);
        deviceChannels = details.InputChannels;
        logf("[audio] XAudio2 output ready: 5.1 mix to %u channels (speaker mask %X)", details.InputChannels,
             uint32_t(mask));
        if (traceEnabled("audioq") && details.InputChannels <= 8) {
            float matrix[8 * kChannels]{};
            voice->GetOutputMatrix(master, kChannels, details.InputChannels, matrix);
            for (UINT32 to = 0; to < details.InputChannels; ++to) {
                const float* m = matrix + to * kChannels;
                logf("[audio]   out %u = FL %.3f FR %.3f FC %.3f LFE %.3f BL %.3f BR %.3f", to, m[0], m[1], m[2], m[3],
                     m[4], m[5]);
            }
        }
        return true;
    }
    void close() {
        callback.armed = false;
        if (voice) voice->DestroyVoice();
        if (master) master->DestroyVoice();
        if (engine) engine->Release();
        voice = nullptr, master = nullptr, engine = nullptr;
        deviceChannels = 0;
    }
    bool fail(const char* what) {
        logf("[audio] cannot create %s; audio disabled", what);
        close();
        return false;
    }
#else
// Linux: an SDL3 audio stream in the title's format (SDL's 5.1 order matches XAudio's).
struct Output {
    SDL_AudioStream* stream = nullptr;
    std::atomic<bool> armed{false};  // after the first submission (the start is empty)
    std::array<float, kFrameSamples * kChannels> buffer{};
    uint32_t streamChannels = kChannels;  // 2 when [audio] speakers = stereo
    std::atomic<uint32_t> queuedTarget{kQueuedTarget};
    std::mutex mutex;

    bool open() {
        char value[8]{};
        if (GetEnvironmentVariableA("TENCHU_NOAUDIO", value, sizeof(value)) && value[0] == '1') return false;
        if (!SDL_InitSubSystem(SDL_INIT_AUDIO)) {
            logf("[audio] SDL audio unavailable (%s); audio disabled", SDL_GetError());
            return false;
        }
        // Six channels: the sound server plays them as they are or folds them down to the device.
        streamChannels = host::settings().speakers == 1 ? 2 : kChannels;
#ifdef __ANDROID__
        // Phones take a six-channel stream but play only part of it: the narrator (center) and the
        // positioned effects (rear) were missing (#22). Fold it here unless 5.1 is chosen.
        if (host::settings().speakers != 2) streamChannels = 2;
#endif
        const SDL_AudioSpec spec{SDL_AUDIO_F32, int(streamChannels), int(kRate)};
        // The sound server opens whatever is asked for and folds it down itself: the device's own
        // format says how many speakers there are, and only while it is not open.
        SDL_AudioSpec device{};
        int sampleFrames = 0;
        if (!SDL_GetAudioDeviceFormat(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &device, &sampleFrames))
            device.channels = int(streamChannels);
        stream = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, nullptr, nullptr);
        if (!stream) {
            logf("[audio] cannot open an audio device (%s); audio disabled", SDL_GetError());
            return false;
        }
        SDL_SetAudioStreamGain(stream, host::settings().mute ? 0.0f : host::settings().volume / 100.0f);
        // Called on SDL's audio thread whenever the device pulls; it only watches for underruns.
        SDL_SetAudioStreamGetCallback(
            stream,
            [](void* self, SDL_AudioStream*, int additional, int) {
                if (additional > 0 && static_cast<Output*>(self)->armed) noteUnderrun(uint32_t(additional));
            },
            this);
        SDL_ResumeAudioStreamDevice(stream);
        deviceChannels = streamChannels < kChannels ? streamChannels : uint32_t(device.channels);
        logf("[audio] SDL audio output ready (%s): sending %u channels, the device has %d",
             SDL_GetCurrentAudioDriver(), streamChannels, device.channels);
        refreshTarget();
        return true;
    }
    void close() {
        armed = false;
        if (stream) SDL_DestroyAudioStream(stream);  // closes its device too
        stream = nullptr;
        deviceChannels = 0;
    }
    // Queue the device's buffer plus headroom: with exactly one buffer queued, each pull
    // depends on the tick landing before it, and the two clocks drift (Steam Deck: a 3 s
    // stutter every 80 s, #12). PipeWire can resize the buffer after the start, so this
    // is read again every 10 s.
    void refreshTarget() {
        SDL_AudioSpec device{};
        int sampleFrames = 0;
        if (!SDL_GetAudioDeviceFormat(SDL_GetAudioStreamDevice(stream), &device, &sampleFrames) || sampleFrames <= 0)
            return;
        // Device frames at the device's rate, in 256-sample frames at 48 kHz (rounded up).
        const double seconds = double(sampleFrames) / double(device.freq > 0 ? device.freq : int(kRate));
        const uint32_t frames = uint32_t(seconds * kRate / kFrameSamples + 0.999);
        // TENCHU_AUDIO_HEADROOM=<frames> overrides the headroom (tuning).
        static const uint32_t headroom = [] {
            char value[8]{};
            return GetEnvironmentVariableA("TENCHU_AUDIO_HEADROOM", value, sizeof(value)) ? uint32_t(atoi(value))
                                                                                          : kHeadroom;
        }();
        const uint32_t target = (std::min)((std::max)(frames + headroom, kQueuedTarget), kBufferCount - 2);
        if (queuedTarget.exchange(target) != target)
            logf("[audio] device buffer %d samples at %d Hz: keeping %u frames queued", sampleFrames, device.freq,
                 target);
    }
    uint32_t target() const { return queuedTarget; }
    uint32_t queued() {
        const int bytes = SDL_GetAudioStreamQueued(stream);
        return bytes > 0 ? uint32_t(bytes) / (kFrameSamples * streamChannels * 4) : 0;
    }
    void pause(bool paused) {
        std::lock_guard lock(mutex);
        if (paused) SDL_PauseAudioStreamDevice(stream);
        else SDL_ResumeAudioStreamDevice(stream);
    }
    void setVolume(float volume) {
        if (stream) SDL_SetAudioStreamGain(stream, volume);
    }
    void submit(uint32_t samples) {
        std::lock_guard lock(mutex);
        if (!stream) return;  // reopening failed
        if (queued() >= kBufferCount - 1) return;  // device stalled: drop rather than queue forever
        for (uint32_t channel = 0; channel < kChannels; ++channel)
            for (uint32_t i = 0; i < kFrameSamples; ++i) {
                const uint32_t bits = load32(samples + (channel * kFrameSamples + i) * 4);
                std::memcpy(&buffer[i * kChannels + channel], &bits, 4);
            }
        tz::audio::mixWeather(buffer.data(), kFrameSamples);
        record(buffer.data());
        if (streamChannels == kChannels) {
            SDL_PutAudioStreamData(stream, buffer.data(), int(sizeof(buffer)));
        } else {
            // ITU fold-down, as XAudio2 does it: center and rears at -3 dB, no subwoofer.
            constexpr float kSide = 0.7071f;
            std::array<float, kFrameSamples * 2> stereo;
            for (uint32_t i = 0; i < kFrameSamples; ++i) {
                const float* s = &buffer[i * kChannels];
                stereo[i * 2] = std::clamp(s[0] + kSide * (s[2] + s[4]), -1.0f, 1.0f);
                stereo[i * 2 + 1] = std::clamp(s[1] + kSide * (s[2] + s[5]), -1.0f, 1.0f);
            }
            SDL_PutAudioStreamData(stream, stereo.data(), int(sizeof(stereo)));
        }
        armed = true;
    }
#endif
    // Six-channel float WAV of everything submitted (debugging).
    FILE* dump = nullptr;
    uint32_t dumpedBytes = 0;
    void record(const float* frame) {
        static const bool enabled = [this] {
            char path[MAX_PATH]{};
            if (!GetEnvironmentVariableA("TENCHU_AUDIO_DUMP", path, sizeof(path))) return false;
            dump = fopen(path, "wb");
            return dump != nullptr;
        }();
        if (!enabled) return;
        const uint32_t bytes = kFrameSamples * kChannels * 4;
        dumpedBytes += bytes;
        // Rewrite the header each time so the file stays valid if the process exits.
        struct Header {
            char riff[4] = {'R', 'I', 'F', 'F'};
            uint32_t riffSize;
            char wave[4] = {'W', 'A', 'V', 'E'}, fmt[4] = {'f', 'm', 't', ' '};
            uint32_t fmtSize = 16;
            uint16_t formatTag = 3, channels = kChannels;
            uint32_t rate = kRate, byteRate = kRate * kChannels * 4;
            uint16_t blockAlign = kChannels * 4, bits = 32;
            char data[4] = {'d', 'a', 't', 'a'};
            uint32_t dataSize;
        } header;
        header.riffSize = 36 + dumpedBytes;
        header.dataSize = dumpedBytes;
        fseek(dump, 0, SEEK_SET);
        fwrite(&header, sizeof(header), 1, dump);
        fseek(dump, 0, SEEK_END);
        fwrite(frame, bytes, 1, dump);
        fflush(dump);
    }
#ifdef _WIN32
    void setVolume(float volume) {
        if (master) master->SetVolume(volume);
    }
    uint32_t target() const { return kQueuedTarget; }
    void refreshTarget() {}
    uint32_t queued() {
        XAUDIO2_VOICE_STATE state{};
        voice->GetState(&state, XAUDIO2_VOICE_NOSAMPLESPLAYED);
        return state.BuffersQueued;
    }
    // While the menu pauses the game the device stops (queued sound waits too).
    void pause(bool paused) {
        std::lock_guard lock(mutex);
        if (paused) voice->Stop();
        else voice->Start();
    }
    void submit(uint32_t samples) {
        std::lock_guard lock(mutex);
        if (!voice) return;  // reopening failed
        if (queued() >= kBufferCount - 1) return;  // device stalled: drop rather than overwrite
        auto& buffer = buffers[nextBuffer++ % kBufferCount];
        // Planar big-endian channels to interleaved host floats.
        for (uint32_t channel = 0; channel < kChannels; ++channel)
            for (uint32_t i = 0; i < kFrameSamples; ++i) {
                const uint32_t bits = load32(samples + (channel * kFrameSamples + i) * 4);
                std::memcpy(&buffer[i * kChannels + channel], &bits, 4);
            }
        tz::audio::mixWeather(buffer.data(), kFrameSamples);
        record(buffer.data());
        XAUDIO2_BUFFER submission{};
        submission.AudioBytes = UINT32(sizeof(buffer));
        submission.pAudioData = reinterpret_cast<const BYTE*>(buffer.data());
        voice->SubmitSourceBuffer(&submission);
        callback.armed = true;
    }
#endif
};
Output output;
std::atomic<bool> outputReady{false};

void runClients() {
    for (auto& client : clients)
        if (client.active) callGuest(client.callback, {client.context.load()});
}

void audioMain() {
    createSystemThread("audio-driver");
    outputReady = output.open();
    // The callback only wakes the title's mixer thread, which submits a frame
    // later; tick at the hardware rate and skip ticks while the device queue is
    // full, so the device's consumption paces the mixer.
    // Ticks at exactly 256 samples at 48 kHz (5333.33 us) from a start time. Steps of 5333 us
    // ran 62.5 ppm fast: the ticks slid past the device's pulls by a frame every 85 s.
    auto tickStart = std::chrono::steady_clock::now();
    uint64_t ticks = 0;
    const auto tickTime = [&](uint64_t n) {
        return tickStart + std::chrono::nanoseconds(n * 1000000000ull * kFrameSamples / kRate);
    };
    auto summaryAt = tickStart + std::chrono::seconds(10);
    bool paused = false;
    for (;;) {
        if (std::chrono::steady_clock::now() >= summaryAt) {
            summaryAt += std::chrono::seconds(10);
            if (outputReady) output.refreshTarget();
            if (const uint32_t count = underruns.exchange(0)) {
                const double ms = double(missingBytes.exchange(0)) / (kRate * output.streamChannels * 4) * 1000.0;
                logf("[audio] %u underruns in the last 10 s (%.0f ms of sound missing)", count, ms);
            }
        }
        // A new speaker layout needs a new device stream.
        if (reopen.exchange(false)) {
            {
                std::lock_guard lock(output.mutex);
                output.close();
                outputReady = output.open();
            }
            if (outputReady && paused) output.pause(true);
        }
        // The menu pauses the game: no mixing and no sound until it closes.
        if (host::overlay::pausesGame() != paused) {
            paused = !paused;
            if (outputReady) output.pause(paused);
        }
        if (paused) {
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
            tickStart = std::chrono::steady_clock::now();
            ticks = 0;
            continue;
        }
        auto next = tickTime(++ticks);
        const auto now = std::chrono::steady_clock::now();
        if (next < now - std::chrono::milliseconds(50)) {  // resync after a stall
            tickStart = next = now;
            ticks = 0;
        }
        std::this_thread::sleep_until(next);
        if (outputReady && output.queued() >= output.target()) continue;
        runClients();
    }
}
}  // namespace

namespace tz::audio {
// Master volume (0-1) from the F1 menu.
void setOutputVolume(float volume) {
    std::lock_guard lock(output.mutex);
    output.setVolume(volume);
}
// [audio] speakers changed (F1 menu, Options > Recomp Settings): the audio thread reopens the device.
void applySpeakers() { reopen = true; }
// Channels the sound plays on (0 without a device).
uint32_t outputChannels() { return deviceChannels; }
}  // namespace tz::audio

TZ_IMPORT(XAudioRegisterRenderDriverClient) {
    // (callback* = {function, context}, driver*)
    for (uint32_t i = 0; i < 8; ++i) {
        if (clients[i].active) continue;
        clients[i].callback = load32(ctx.r3.u32);
        clients[i].context = load32(ctx.r3.u32 + 4);
        clients[i].active = true;
        store32(ctx.r4.u32, 0x41550000 | i);
        if (!started.exchange(true)) std::thread(audioMain).detach();
        ctx.r3.u64 = 0;
        return;
    }
    ctx.r3.u64 = 0x80070057;  // E_INVALIDARG
}

TZ_IMPORT(XAudioUnregisterRenderDriverClient) {
    clients[ctx.r3.u32 & 7].active = false;
    ctx.r3.u64 = 0;
}

TZ_IMPORT(XAudioSubmitRenderDriverFrame) {
    // (driver, samples*)
    static std::atomic<uint64_t> submitted{0};
    if (submitted++ % 2000 == 0)
        TZ_TRACE("audio", "[audio] frame %llu from %08X", (unsigned long long)submitted.load(), ctx.r4.u32);
    if (outputReady && ctx.r4.u32) output.submit(ctx.r4.u32);
    ctx.r3.u64 = 0;
}

TZ_IMPORT(XAudioGetVoiceCategoryVolumeChangeMask) {
    store32(ctx.r4.u32, 0);
    ctx.r3.u64 = 0;
}

TZ_IMPORT(XAudioGetVoiceCategoryVolume) {
    const float volume = 1.0f;
    uint32_t bits;
    std::memcpy(&bits, &volume, 4);
    store32(ctx.r4.u32, bits);
    ctx.r3.u64 = 0;
}

TZ_IMPORT(Refresh) { ctx.r3.u64 = 0; }
