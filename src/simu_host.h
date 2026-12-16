#pragma once

#include <cstdint>

namespace simu {

struct LcdInfo {
    int width = 0;
    int height = 0;
    int depth = 16;
};

// sdPath is the simulated SD card. settingsPath may be the same directory.
bool start(const char* sdPath, const char* settingsPath);
void stop();
bool running();

LcdInfo lcdInfo();

// Copies one RGB565 frame into dst (width * height * 2 bytes). False when
// the firmware has not painted a new one.
bool takeFrame(uint8_t* dst, uint32_t dstLen);

void touchDown(int16_t x, int16_t y);
void touchUp();
void setKey(uint8_t key, bool down);
void rotary(int32_t steps);

// 0..4096, centre 2048. Turns the host into the analog source.
void pushAnalog(uint8_t idx, uint16_t value);

// state <0 up, 0 middle, >0 down. index 0 = SA. SW1 starts at 10.
void setSwitch(uint8_t index, int8_t state);

// Trim axis value, typically -100..100. Index 4 = T5, 5 = T6.
void setTrim(uint8_t index, int32_t value);

void setBattery(uint16_t millivolts, bool charging);
void setAudioPending(uint32_t bytes);

uint8_t internalModuleType();
uint8_t externalModuleType();

uint32_t takeAudio(uint8_t* dst, uint32_t maxLen);
uint32_t audioSampleRate();

}  // namespace simu
