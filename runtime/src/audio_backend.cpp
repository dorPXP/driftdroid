#include "audio_backend.h"

#include "runtime_log.h"

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <iostream>

#include <SDL3/SDL_hints.h>
#include <SDL3/SDL_init.h>
#include <SDL3/SDL_timer.h>

AudioBackend& AudioBackend::Instance() {
    static AudioBackend instance;
    return instance;
}

float AudioBackend::EffectiveGainLocked() const {
    return m_muted ? 0.0f : m_masterVolume;
}

void AudioBackend::ApplyGainLocked() {
    if (m_stream && !SDL_SetAudioStreamGain(m_stream, EffectiveGainLocked())) {
        RT_LOG(RT_TAG_AUDIO) << "SDL_SetAudioStreamGain failed: " << SDL_GetError() << std::endl;
    }
}

void AudioBackend::SetMasterVolume(float volume) {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_masterVolume = std::clamp(volume, 0.0f, 1.0f);
    ApplyGainLocked();
}

void AudioBackend::SetMuted(bool muted) {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_muted = muted;
    ApplyGainLocked();
}

#if defined(__SWITCH__)
extern "C" void SwitchRaiseAudioOutputThread();  // runtime/src/main.cpp
#endif

bool AudioBackend::OpenStreamLocked(uint32_t sampleRate, uint32_t channels) {
#if defined(__ANDROID__)
    // Tags our AAudio stream USAGE_GAME so ExternalMediaDetector.kt can tell other apps' music
    // (USAGE_MEDIA) apart from the game's own output.
    SDL_SetHint(SDL_HINT_AUDIO_DEVICE_STREAM_ROLE, "Game");
#endif
    SDL_AudioSpec spec{};
    spec.format = SDL_AUDIO_S16LE;
    spec.channels = static_cast<int>(channels);
    spec.freq = static_cast<int>(sampleRate);

    SDL_AudioStream* stream = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, nullptr, nullptr);
    if (!stream) {
        RT_LOG(RT_TAG_AUDIO) << "SDL_OpenAudioDeviceStream failed: " << SDL_GetError() << std::endl;
        return false;
    }

    if (!SDL_ResumeAudioStreamDevice(stream)) {
        RT_LOG(RT_TAG_AUDIO) << "SDL_ResumeAudioStreamDevice failed: " << SDL_GetError() << std::endl;
        SDL_DestroyAudioStream(stream);
        return false;
    }

#if defined(__SWITCH__)
    // SDL's device thread keeps audout's buffer queue topped up (see the Switch driver in
    // aurora-main/cmake/patches/sdl3-nintendo-switch-platform.patch). As a plain std::thread it runs
    // at libnx's time-sliced 0x3B, below the GX worker and AX mix worker, and when it misses its
    // slot the queue runs dry and the audio stutters. SDL's thread-priority hint is a no-op on
    // Switch, so raise it from the postmix callback, which SDL invokes on that very thread. The
    // callback leaves the samples untouched and the thread's work per buffer is tiny.
    SDL_SetAudioPostmixCallback(
        SDL_GetAudioStreamDevice(stream),
        [](void*, const SDL_AudioSpec*, float*, int) {
            static thread_local bool raised = false;
            if (!raised) {
                raised = true;
                SwitchRaiseAudioOutputThread();
            }
        },
        nullptr);
#endif

    if (!SDL_SetAudioStreamGain(stream, EffectiveGainLocked())) {
        RT_LOG(RT_TAG_AUDIO) << "SDL_SetAudioStreamGain failed: " << SDL_GetError() << std::endl;
        SDL_DestroyAudioStream(stream);
        return false;
    }

    m_stream = stream;
    m_spec = spec;
    m_sampleRate = sampleRate;
    m_channels = channels;
    return true;
}

#if defined(__ANDROID__)
// Android can take the output device away while the app is in the background or when headphones
// disconnect, and the old stream then stays silent. Close it on the way out, open a new one on the
// way back. After KartPad (runtime ee6aef4f, KartPad #633), without its reset of all of SDL audio.
bool SDLCALL AudioBackend::OnSdlEvent(void* userdata, SDL_Event* event) {
    static_cast<AudioBackend*>(userdata)->HandleSdlEvent(*event);
    return true;
}

void AudioBackend::HandleSdlEvent(const SDL_Event& event) {
    if (event.type == SDL_EVENT_AUDIO_DEVICE_REMOVED) {
        // No lock: SDL may send this from inside a call made with m_mutex held.
        if (!event.adevice.recording) {
            m_reopenStream.store(true, std::memory_order_release);
        }
    } else if (event.type == SDL_EVENT_WILL_ENTER_BACKGROUND) {
        m_inBackground.store(true, std::memory_order_release);
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_stream) {
            SDL_DestroyAudioStream(m_stream);
            m_stream = nullptr;
        }
    } else if (event.type == SDL_EVENT_DID_ENTER_FOREGROUND) {
        // The next block of sound opens the stream again.
        m_inBackground.store(false, std::memory_order_release);
    }
}

bool AudioBackend::EnsureAndroidStreamLocked() {
    if (m_inBackground.load(std::memory_order_acquire)) {
        return false;
    }
    const uint64_t now = SDL_GetTicks();
    if (m_stream && !m_reopenStream.load(std::memory_order_acquire)) {
        return true;
    }
    if (now < m_nextOpenAttemptMs) {
        return m_stream != nullptr;
    }
    m_nextOpenAttemptMs = now + 500;
    if (m_stream) {
        SDL_DestroyAudioStream(m_stream);
        m_stream = nullptr;
    }
    m_reopenStream.store(false, std::memory_order_release);
    if (!OpenStreamLocked(m_sampleRate, m_channels)) {
        return false;
    }
    RT_LOG(RT_TAG_AUDIO) << "sound output opened again" << std::endl;
    return true;
}
#endif

bool AudioBackend::EnsureInitializedLocked(uint32_t sampleRate, uint32_t channels) {
    if (m_initialized && m_sampleRate == sampleRate && m_channels == channels) {
        return true;
    }

    if (m_stream) {
        SDL_DestroyAudioStream(m_stream);
        m_stream = nullptr;
    }

    if (!SDL_InitSubSystem(SDL_INIT_AUDIO)) {
        RT_LOG(RT_TAG_AUDIO) << "SDL_InitSubSystem(SDL_INIT_AUDIO) failed: " << SDL_GetError() << std::endl;
        return false;
    }
#if defined(__ANDROID__)
    if (!m_eventWatchAdded) {
        m_eventWatchAdded = SDL_AddEventWatch(&AudioBackend::OnSdlEvent, this);
    }
#endif
    if (!OpenStreamLocked(sampleRate, channels)) {
        return false;
    }
    m_initialized = true;
    return true;
}

bool AudioBackend::Init(uint32_t sampleRate, uint32_t channels) {
    std::lock_guard<std::mutex> lock(m_mutex);
    return EnsureInitializedLocked(sampleRate, channels);
}

void AudioBackend::Shutdown() {
#if defined(__ANDROID__)
    // Before taking m_mutex: removing a watch waits for a running one, which may want the mutex.
    if (m_eventWatchAdded) {
        SDL_RemoveEventWatch(&AudioBackend::OnSdlEvent, this);
        m_eventWatchAdded = false;
    }
#endif
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_stream) {
        SDL_DestroyAudioStream(m_stream);
        m_stream = nullptr;
    }
    if (m_initialized) {
        SDL_QuitSubSystem(SDL_INIT_AUDIO);
    }
    m_initialized = false;
    m_sampleRate = 0;
    m_channels = 0;
    m_reportedDroppedBlock = false;
    m_convertBuffer.clear();
}

uint32_t AudioBackend::QueueLimitBytesLocked() const {
    constexpr uint32_t queueMs = 120;

    const uint64_t bytesPerSecond = static_cast<uint64_t>(m_spec.freq) *
                                    static_cast<uint64_t>(m_spec.channels) *
                                    sizeof(int16_t);
    return static_cast<uint32_t>((bytesPerSecond * queueMs) / 1000u);
}

bool AudioBackend::QueueHasCapacityLocked(int incomingBytes) {
    if (!m_stream) {
        return false;
    }
    const int queued = SDL_GetAudioStreamQueued(m_stream);
    if (queued < 0) {
        return true;
    }
    const uint32_t maxQueued = QueueLimitBytesLocked();
    if (static_cast<uint64_t>(queued) + static_cast<uint64_t>(std::max(incomingBytes, 0)) > maxQueued) {
        // Match Dolphin's FIFO overflow behavior: preserve the continuous audio
        // already queued and discard the new block.  Clearing SDL's entire
        // stream creates an audible discontinuity (the severe crackle seen when
        // VI-batched DMA briefly outran playback).
        // A drop is audible; report the first one so it is not invisible.
        if (!m_reportedDroppedBlock) {
            m_reportedDroppedBlock = true;
            RT_LOG(RT_TAG_AUDIO) << "output queue full (" << queued << "/" << maxQueued
                      << " bytes); dropping blocks to preserve continuity" << std::endl;
        }
        return false;
    }
    return true;
}

bool AudioBackend::PushWiiAiSamplesBE16(const uint8_t* data, size_t bytes) {
    if (!data || bytes == 0) {
        return false;
    }

    std::lock_guard<std::mutex> lock(m_mutex);
#if defined(__ANDROID__)
    if (m_initialized && !EnsureAndroidStreamLocked()) {
        return false;
    }
#endif
    if (!m_initialized || !m_stream) {
        return false;
    }

    const size_t sampleCount = bytes / sizeof(int16_t);
    if (sampleCount == 0) {
        return false;
    }

    if (m_convertBuffer.size() < sampleCount) {
        m_convertBuffer.resize(sampleCount);
    }

    const size_t frameCount = sampleCount / 2;
    for (size_t frame = 0; frame < frameCount; ++frame) {
        const size_t rightOffset = frame * 4;
        const size_t leftOffset = rightOffset + 2;
        const uint16_t right = static_cast<uint16_t>(data[rightOffset]) << 8 |
                               static_cast<uint16_t>(data[rightOffset + 1]);
        const uint16_t left = static_cast<uint16_t>(data[leftOffset]) << 8 |
                              static_cast<uint16_t>(data[leftOffset + 1]);
        m_convertBuffer[frame * 2] = static_cast<int16_t>(left);
        m_convertBuffer[frame * 2 + 1] = static_cast<int16_t>(right);
    }

    const int lenBytes = static_cast<int>(frameCount * 2 * sizeof(int16_t));
    if (!QueueHasCapacityLocked(lenBytes)) {
        return true;
    }
    if (!SDL_PutAudioStreamData(m_stream, m_convertBuffer.data(), lenBytes)) {
        RT_LOG(RT_TAG_AUDIO) << "SDL_PutAudioStreamData failed: " << SDL_GetError() << std::endl;
#if defined(__ANDROID__)
        m_reopenStream.store(true, std::memory_order_release);
#endif
        return false;
    }

    return true;
}

bool AudioBackend::PushSamplesLE16(const int16_t* samples, size_t sampleCount) {
    if (!samples || sampleCount == 0) {
        return false;
    }

    std::lock_guard<std::mutex> lock(m_mutex);
#if defined(__ANDROID__)
    if (m_initialized && !EnsureAndroidStreamLocked()) {
        return false;
    }
#endif
    if (!m_initialized || !m_stream) {
        return false;
    }

    const int lenBytes = static_cast<int>(sampleCount * sizeof(int16_t));
    if (!QueueHasCapacityLocked(lenBytes)) {
        return true;
    }
    if (!SDL_PutAudioStreamData(m_stream, samples, lenBytes)) {
        RT_LOG(RT_TAG_AUDIO) << "SDL_PutAudioStreamData failed: " << SDL_GetError() << std::endl;
#if defined(__ANDROID__)
        m_reopenStream.store(true, std::memory_order_release);
#endif
        return false;
    }

    return true;
}
