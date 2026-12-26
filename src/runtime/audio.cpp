// Host audio: every block the AI DMA "plays" (32 kHz, 16-bit big-endian right/left pairs, mixed
// by src/runtime/ax.cpp) goes to an SDL audio stream. Silent with --headless, --mute or SA2_MUTE;
// --volume <percent> (or SA2_VOLUME) scales it.
#include "runtime/runtime.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <vector>

#if defined(__ANDROID__)
#include "runtime/audio_tempo.h"
#endif

namespace rt {

namespace {
SDL_AudioStream* s_stream = nullptr;
std::mutex s_audioLock;
std::atomic<int> s_beep{-1};  // the beep being mixed in: its next sample (-1: none)
#if defined(__ANDROID__)
constexpr int kBytesPerMs = 32 * 4;
constexpr int kStartMs = 180, kTargetMs = 180, kCapMs = 350, kFlushMs = 5;
bool s_streamStarted = false;
bool s_starving = false;
u64 s_refills = 0;
u64 s_drops = 0;
AudioTempo s_tempo;
#endif

// A short two-note chime (co-op chat), over the game's own sound.
void mixBeep(s16* buf, u32 frames) {
    int at = s_beep.load();
    if (at < 0) return;
    constexpr int kNote = 32000 * 7 / 100;  // 70 ms a note
    for (u32 i = 0; i < frames && at < 2 * kNote; i++, at++) {
        const int inNote = at % kNote;
        const float env = std::min(1.f, inNote / 160.f) * (1.f - float(inNote) / kNote);  // (no click in, fading out)
        const float hz = at < kNote ? 1046.5f : 1568.f;  // C6, then G6
        const int v = int(std::sin(6.2831853f * hz * float(at) / 32000.f) * 7000.f * env);
        for (int ch = 0; ch < 2; ch++) buf[i * 2 + ch] = s16(std::clamp(int(buf[i * 2 + ch]) + v, -32768, 32767));
    }
    s_beep = at < 2 * kNote ? at : -1;
}
}  // namespace

void audioBeep() { s_beep = 0; }

void audioSetVolume(float volume) {
    std::lock_guard<std::mutex> g(s_audioLock);
    if (s_stream) SDL_SetAudioStreamGain(s_stream, std::clamp(volume, 0.f, 1.f));
}

void audioPause(bool paused) {
    std::lock_guard<std::mutex> g(s_audioLock);
    if (!s_stream) return;
    if (paused) {
        SDL_PauseAudioStreamDevice(s_stream);
        SDL_ClearAudioStream(s_stream);
        SDL_SetAudioStreamFrequencyRatio(s_stream, 1.0f);
#if defined(__ANDROID__)
        s_streamStarted = false;
        s_starving = false;
        s_tempo.reset(32000);
#endif
    }
#if !defined(__ANDROID__)
    else {
        SDL_ResumeAudioStreamDevice(s_stream);
    }
#endif
    // On Android, resume rebuilds the clean 180 ms startup cushion before unpausing.
}

void audioInit(bool enabled, float volume) {
    std::lock_guard<std::mutex> g(s_audioLock);
    if (!enabled) {
        log("[audio] muted\n");
        return;
    }
#if defined(__ANDROID__)
    // Match Colosseum's proven mobile audio setup: larger AAudio buffer capacity
    // gives the Android mixer scheduling headroom without dropouts.
    SDL_SetHint(SDL_HINT_AUDIO_DEVICE_SAMPLE_FRAMES, "2048");
#endif
    if (!SDL_InitSubSystem(SDL_INIT_AUDIO)) {
        log("[audio] no audio: %s\n", SDL_GetError());
        return;
    }
    const SDL_AudioSpec spec{SDL_AUDIO_S16, 2, 32000};
    s_stream = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, nullptr, nullptr);
    if (!s_stream) {
        log("[audio] no audio device: %s\n", SDL_GetError());
        return;
    }
    SDL_SetAudioStreamGain(s_stream, std::clamp(volume, 0.f, 1.f));
#if defined(__ANDROID__)
    s_streamStarted = false;
    s_starving = false;
    s_tempo.reset(32000);
    SDL_AudioSpec output{};
    int frames = 0;
    const SDL_AudioDeviceID dev = SDL_GetAudioStreamDevice(s_stream);
    if (SDL_GetAudioDeviceFormat(dev, &output, &frames)) {
        log("[audio] %s device %d Hz, %d frames/callback; startup %d ms, target %d ms, cap %d ms, volume %.0f%%\n",
            SDL_GetCurrentAudioDriver(), output.freq, frames, kStartMs, kTargetMs, kCapMs, volume * 100);
    } else {
        log("[audio] 32 kHz stereo output (SoundTouch 180 ms cushion), volume %.0f%%\n", volume * 100);
    }
#else
    SDL_ResumeAudioStreamDevice(s_stream);
    log("[audio] 32 kHz stereo output, volume %.0f%%\n", volume * 100);
#endif
}

void audioPushAi(u32 addr, u32 bytes) {
    // SA2_AUDIO_DUMP=<file>: also write everything played as raw 32 kHz 16-bit stereo (even muted).
    static std::FILE* s_dump = std::getenv("SA2_AUDIO_DUMP") ? std::fopen(std::getenv("SA2_AUDIO_DUMP"), "wb") : nullptr;
    std::lock_guard<std::mutex> g(s_audioLock);
    if (!s_stream && !s_dump) return;
    static std::vector<s16> buf;
    const u32 frames = bytes / 4;
    buf.resize(frames * 2);
    for (u32 i = 0; i < frames; i++) {  // (address 0: silence)
        buf[i * 2] = addr ? s16(rd16(addr + i * 4 + 2)) : 0;  // left
        buf[i * 2 + 1] = addr ? s16(rd16(addr + i * 4)) : 0;  // right
    }
    mixBeep(buf.data(), frames);
    if (s_dump) std::fwrite(buf.data(), 4, frames, s_dump);
    if (!s_stream) return;
#if defined(__ANDROID__)
    const int queued = SDL_GetAudioStreamQueued(s_stream);
    const bool starving = s_streamStarted && queued < kBytesPerMs * kFlushMs;
    if (starving && !s_starving) {
        ++s_refills;
        if (s_refills <= 3 || s_refills % 30 == 0)
            log("[audio] starvation event %llu (continuous playback, tempo %.3f)\n",
                (unsigned long long)s_refills, s_tempo.current_tempo());
    }
    s_starving = starving;
    const auto stretched = s_tempo.push(buf, 32000, float(queued) / float(kBytesPerMs));
    const int playbackBytes = int(stretched.size() * sizeof(s16));
    if (queued > kBytesPerMs * kCapMs) {
        s_drops++;
        if (s_drops <= 3 || s_drops % 120 == 0)
            log("[audio] dropped block (%llu total, queued %d ms)\n", (unsigned long long)s_drops, queued / kBytesPerMs);
    } else if (playbackBytes > 0) {
        SDL_PutAudioStreamData(s_stream, stretched.data(), playbackBytes);
        if (!s_streamStarted && queued + playbackBytes >= kBytesPerMs * kStartMs) {
            SDL_ResumeAudioStreamDevice(s_stream);
            s_streamStarted = true;
            log("[audio] playback started with %d ms cushion\n", (queued + playbackBytes) / kBytesPerMs);
        }
    }
#else
    // The AI is paced by the host clock and the device by its own, and the AI thread wakes a little
    // early or late: a cushion of ~60 ms stays queued. The two clocks drift apart slowly, so the
    // device plays a fraction of a percent faster or slower to hold the cushion (inaudible) instead
    // of blocks being dropped or the queue running dry (clicks, crackle). Should it run dry anyway
    // (the host stalled), silence refills the cushion at once: one gap, not a crackle per block.
    constexpr int kBytesPerMs = 32 * 4, kTarget = 60 * kBytesPerMs;
    const int queued = SDL_GetAudioStreamQueued(s_stream);
    static u32 s_refills = 0, s_drops = 0, s_pushes = 0;
    if (queued < 15 * kBytesPerMs) {
        static const std::vector<u8> s_silence(size_t(kTarget), 0);
        SDL_PutAudioStreamData(s_stream, s_silence.data(), kTarget - queued - int(frames * 4) > 0 ? kTarget - queued - int(frames * 4) : 0);
        if (s_pushes) s_refills++;
    }
    if (queued > 4 * kTarget) s_drops++;  // far behind (a long stall): let this block go
    else SDL_PutAudioStreamData(s_stream, buf.data(), int(frames * 4));
    const float off = float(queued - kTarget) / float(kTarget);  // -1 (dry) .. +1 (twice the cushion)
    SDL_SetAudioStreamFrequencyRatio(s_stream, 1.f + std::clamp(off, -1.f, 1.f) * 0.005f);
    if (++s_pushes % 6000 == 0 && (s_refills || s_drops)) {
        log("[audio] queue ran dry %u times, %u blocks dropped (last %u blocks)\n", s_refills, s_drops, 6000u);
        s_refills = s_drops = 0;
    }
#endif
}

}  // namespace rt
