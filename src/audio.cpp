#include "audio.h"

#include "log.h"
#include "simu_host.h"

#include <atomic>
#include <cstdint>
#include <thread>
#include <vector>

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <mmsystem.h>

namespace audio {
namespace {

std::atomic<bool> g_stop{false};
std::thread g_thread;
HWAVEOUT g_wave = nullptr;

constexpr int kBuffers = 4;
constexpr int kFrames = 1024;  // 32 ms at 32 kHz

struct Chunk {
    WAVEHDR hdr{};
    std::vector<uint8_t> pcm;
};

void threadMain() {
    const uint32_t rate = simu::audioSampleRate();
    if (rate == 0) return;

    WAVEFORMATEX fmt{};
    fmt.wFormatTag = WAVE_FORMAT_PCM;
    fmt.nChannels = 1;
    fmt.nSamplesPerSec = rate;
    fmt.wBitsPerSample = 16;
    fmt.nBlockAlign = 2;
    fmt.nAvgBytesPerSec = rate * 2;

    if (waveOutOpen(&g_wave, WAVE_MAPPER, &fmt, 0, 0, CALLBACK_NULL) != MMSYSERR_NOERROR) {
        log_line("audio: waveOutOpen failed");
        return;
    }

    Chunk chunks[kBuffers];
    for (Chunk& c : chunks) {
        c.pcm.resize(kFrames * 2);
        c.hdr.lpData = reinterpret_cast<LPSTR>(c.pcm.data());
        c.hdr.dwBufferLength = static_cast<DWORD>(c.pcm.size());
        waveOutPrepareHeader(g_wave, &c.hdr, sizeof(c.hdr));
        c.hdr.dwFlags |= WHDR_DONE;
    }

    while (!g_stop.load()) {
        uint32_t pending = 0;
        for (Chunk& c : chunks) {
            if (c.hdr.dwFlags & WHDR_DONE) continue;
            pending += c.hdr.dwBufferLength;
        }
        simu::setAudioPending(pending);

        bool queued = false;
        for (Chunk& c : chunks) {
            if (!(c.hdr.dwFlags & WHDR_DONE)) continue;
            const uint32_t got = simu::takeAudio(c.pcm.data(), static_cast<uint32_t>(c.pcm.size()));
            if (got < 4) continue;
            c.hdr.dwBufferLength = got & ~1u;
            c.hdr.dwFlags &= ~WHDR_DONE;
            if (waveOutWrite(g_wave, &c.hdr, sizeof(c.hdr)) == MMSYSERR_NOERROR) queued = true;
        }
        if (!queued) Sleep(5);
    }

    simu::setAudioPending(0);
    waveOutReset(g_wave);
    for (Chunk& c : chunks) waveOutUnprepareHeader(g_wave, &c.hdr, sizeof(c.hdr));
    waveOutClose(g_wave);
    g_wave = nullptr;
}

}  // namespace

void start() {
    g_stop = false;
    g_thread = std::thread(threadMain);
}

void stop() {
    g_stop = true;
    if (g_thread.joinable()) g_thread.join();
}

}  // namespace audio
