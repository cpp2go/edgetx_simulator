#pragma once

// Symbols exported by libedgetx-<flavour>-simulator.dll.
// C++ linkage, same names as radio/src/targets/simu/simulib.h. The Windows
// host and the Android host call the same entry points.

#include <cstdint>

void simuInit();
void simuFatfsSetPaths(const char* sdPath, const char* settingsPath);
void simuCreateDefaults();
void simuSetSplashStartup();
void simuStart(bool tests, int32_t utcOffset);
void simuStop();
bool simuIsRunning();

bool simuLcdChanged();
uint32_t simuLcdCopy(uint8_t* buf, uint32_t maxLen);
uint32_t simuLcdGetWidth();
uint32_t simuLcdGetHeight();
uint32_t simuLcdGetDepth();
void simuLcdFlushed();

void simuTouchDown(int16_t x, int16_t y);
void simuTouchUp();
void simuTouchCancel();
void simuRotaryEncoderEvent(int32_t steps);
void simuSetKey(uint8_t key, bool state);
void simuSetSwitch(uint8_t swtch, int8_t state);
void simuSetTrim(uint8_t trim, bool state);
void simuSetTrimValue(uint8_t idx, int32_t value);

void edgetxAndroidSetAnalog(uint8_t idx, uint16_t value);
void edgetxAndroidSetAnalogExternal(uint8_t on);
void edgetxAndroidSetSwitch(uint8_t index, int8_t state);
void edgetxAndroidSetBattery(uint16_t millivolts, uint8_t charging);
void edgetxAndroidSetHostAudioPending(uint32_t bytes);

uint8_t edgetxAndroidInternalModuleType();
uint8_t edgetxAndroidExternalModuleType();

struct edgetxAndroidSerialSink {
    void (*start)(uint8_t port_nr, uint32_t baudrate, uint8_t encoding);
    void (*stop)(uint8_t port_nr);
    void (*setBaudrate)(uint8_t port_nr, uint32_t baudrate);
    void (*send)(uint8_t port_nr, const uint8_t* data, uint32_t len);
};

void edgetxAndroidSetAuxSerialSink(const edgetxAndroidSerialSink* sink);
void simuAuxSerialReceive(uint8_t port_nr, const uint8_t* data, uint32_t len);

uint8_t simuGetNumCustomSwitches();
uint32_t simuGetCustomSwitchColor(uint8_t idx);

uint32_t edgetxAndroidTakeAudio(uint8_t* dst, uint32_t maxLen);
uint32_t edgetxAndroidAudioSampleRate();

// EnumKeys (radio/src/hal/key_driver.h). The colour LCD uses EXIT, ENTER,
// PAGEUP, PAGEDN, MODEL, TELE and SYS. Up/down are the rotary encoder.
constexpr uint8_t kKeyMenu = 0;
constexpr uint8_t kKeyExit = 1;
constexpr uint8_t kKeyEnter = 2;
constexpr uint8_t kKeyPageUp = 3;
constexpr uint8_t kKeyPageDn = 4;
constexpr uint8_t kKeyLeft = 7;
constexpr uint8_t kKeyRight = 8;
constexpr uint8_t kKeyModel = 11;
constexpr uint8_t kKeyTele = 12;
constexpr uint8_t kKeySys = 13;
