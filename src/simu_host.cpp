#include "simu_host.h"

#include "log.h"
#include "simu_api.h"

#include <atomic>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace simu {
namespace {

std::thread g_thread;
std::atomic<bool> g_started{false};
LcdInfo g_lcd;
std::vector<uint8_t> g_frame;
std::mutex g_frameMutex;

void firmwareMain(std::string sdPath, std::string settingsPath) {
    log_line("firmware: simuInit");
    simuInit();
    simuFatfsSetPaths(sdPath.c_str(), settingsPath.c_str());
    simuCreateDefaults();

    // Switches come up "up", which is what the boot check expects. The library
    // keeps a copy because the boot resets them after this call.
    for (uint8_t i = 0; i < 16; ++i) setSwitch(i, -1);

    log_line("firmware: simuStart sd=%s", sdPath.c_str());
    simuSetSplashStartup();
    simuStart(false, 0);
    log_line("firmware: simuStart returned");
    g_started = false;
}

}  // namespace

bool start(const char* sdPath, const char* settingsPath) {
    if (g_started || simuIsRunning()) return true;
    if (g_thread.joinable()) g_thread.join();
    g_started = true;
    g_thread = std::thread(firmwareMain, std::string(sdPath), std::string(settingsPath));
    return true;
}

void stop() {
    if (!g_started && !simuIsRunning()) return;
    log_line("firmware: simuStop");
    simuStop();
    if (g_thread.joinable()) g_thread.join();
    g_started = false;
}

bool running() { return simuIsRunning() || g_started.load(); }

LcdInfo lcdInfo() {
    if (g_lcd.width == 0) {
        g_lcd.width = static_cast<int>(simuLcdGetWidth());
        g_lcd.height = static_cast<int>(simuLcdGetHeight());
        g_lcd.depth = static_cast<int>(simuLcdGetDepth());
        log_line("LCD %dx%d depth %d", g_lcd.width, g_lcd.height, g_lcd.depth);
    }
    return g_lcd;
}

bool takeFrame(uint8_t* dst, uint32_t dstLen) {
    if (!simuLcdChanged()) return false;
    std::lock_guard<std::mutex> lock(g_frameMutex);
    const LcdInfo info = lcdInfo();
    const uint32_t bytes = static_cast<uint32_t>(info.width) * static_cast<uint32_t>(info.height) * 2u;
    if (bytes == 0 || dst == nullptr || dstLen < bytes) {
        simuLcdFlushed();
        return false;
    }
    if (g_frame.size() < bytes) g_frame.resize(bytes);
    simuLcdCopy(g_frame.data(), bytes);
    std::memcpy(dst, g_frame.data(), bytes);
    simuLcdFlushed();
    return true;
}

void touchDown(int16_t x, int16_t y) { simuTouchDown(x, y); }
void touchUp() { simuTouchUp(); }
void setKey(uint8_t key, bool down) { simuSetKey(key, down); }
void rotary(int32_t steps) { simuRotaryEncoderEvent(steps); }

void pushAnalog(uint8_t idx, uint16_t value) {
    edgetxAndroidSetAnalogExternal(1);
    edgetxAndroidSetAnalog(idx, value);
}

void setSwitch(uint8_t index, int8_t state) {
    simuSetSwitch(index, state);
    edgetxAndroidSetSwitch(index, state);
}

void setTrim(uint8_t index, int32_t value) { simuSetTrimValue(index, value); }

void setBattery(uint16_t millivolts, bool charging) {
    edgetxAndroidSetBattery(millivolts, charging ? 1 : 0);
}

void setAudioPending(uint32_t bytes) { edgetxAndroidSetHostAudioPending(bytes); }

uint8_t internalModuleType() { return edgetxAndroidInternalModuleType(); }
uint8_t externalModuleType() { return edgetxAndroidExternalModuleType(); }

uint32_t takeAudio(uint8_t* dst, uint32_t maxLen) { return edgetxAndroidTakeAudio(dst, maxLen); }
uint32_t audioSampleRate() { return edgetxAndroidAudioSampleRate(); }

}  // namespace simu
