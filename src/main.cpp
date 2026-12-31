// Windows host. The chrome matches the Companion simulator panel:
// ticked sliders, notched dials, stick squares with trims, then the firmware LCD.

#include "audio.h"
#include "log.h"
#include "module_serial.h"
#include "simu_api.h"
#include "simu_host.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

#define WIN32_LEAN_AND_MEAN
#define DIRECTINPUT_VERSION 0x0800
#include <windows.h>
#include <dinput.h>

namespace fs = std::filesystem;

namespace {

constexpr COLORREF kPaper = RGB(247, 247, 248);
constexpr COLORREF kRule = RGB(218, 218, 220);
constexpr COLORREF kInk = RGB(55, 55, 58);
constexpr COLORREF kMute = RGB(110, 110, 114);
constexpr COLORREF kGroove = RGB(188, 188, 192);
constexpr COLORREF kTick = RGB(168, 168, 172);
constexpr COLORREF kHandle = RGB(38, 166, 186);
constexpr COLORREF kWell = RGB(236, 236, 238);
constexpr COLORREF kBall = RGB(242, 196, 28);
constexpr COLORREF kStage = RGB(0, 0, 0);
constexpr COLORREF kBtn = RGB(206, 206, 210);

struct Stick {
    RECT box{};
    RECT vTrim{};
    RECT hTrim{};
    RECT vUp{};
    RECT vDn{};
    RECT hL{};
    RECT hR{};
    RECT xRead{};
    RECT yRead{};
    RECT icon[4]{};
    float x = 0.5f;
    float y = 0.5f;
    uint8_t analogX = 0;
    uint8_t analogY = 0;
    bool invertY = true;
};

enum class DragKind { None, Switch, Pot, Lux, Fader, Stick, Trim, Touch };

HWND g_hwnd = nullptr;
Stick g_left{};
Stick g_right{};
float g_s1 = 0.5f;
float g_s2 = 0.5f;
float g_lux = 0.5f;
float g_ls = 0.5f;
float g_rs = 0.5f;
float g_trim[6] = {0.5f, 0.5f, 0.5f, 0.5f, 0.5f, 0.5f};
int8_t g_switches[16];
bool g_shLock = false;
bool g_fixX[2]{};
bool g_fixY[2]{};
bool g_hold[2][4]{};
RECT g_swRect[8]{};
RECT g_shLockRect{};
RECT g_potRect[3]{};
RECT g_cfsRect[6]{};
RECT g_lsRect{};
RECT g_rsRect{};
RECT g_t5{};
RECT g_t6{};
RECT g_t5Up{};
RECT g_t5Dn{};
RECT g_t6Up{};
RECT g_t6Dn{};
RECT g_lcdRect{};
RECT g_keys[7]{};
const wchar_t* g_keyLabel[7] = {L"SYS", L"PAGE<", L"RTN", L"MDL", L"PAGE>", L"TELE", L"Enter"};
const int g_keyId[7] = {kKeySys, kKeyPageUp, kKeyExit, kKeyModel, kKeyPageDn, kKeyTele, kKeyEnter};
int g_panelBottom = 360;
int g_layoutW = 0;
int g_layoutH = 0;
int g_viewX = 0;
int g_viewY = 0;
int g_viewW = 0;
int g_viewH = 0;
bool g_touching = false;
bool g_joy = false;
// Bits 0..7: left X/Y, right X/Y, S1, S2, left slider, right slider.
uint8_t g_usbAxis = 0;
// Button index exists on the connected device (not whether it is held).
bool g_usbHasBtn[40] = {};
int g_heldKey = -1;
int g_heldSw = -1;
uint32_t g_cfsColor[6] = {};
DragKind g_drag = DragKind::None;
int g_dragIndex = -1;
float g_dragV = 0.5f;
int g_dragY = 0;
std::vector<uint8_t> g_frame;
std::vector<uint32_t> g_frame32;
int g_lcdW = 0;
int g_lcdH = 0;
HFONT g_font = nullptr;
HFONT g_fontSm = nullptr;
HFONT g_fontKey = nullptr;
std::wstring g_badgeText;

std::wstring widen(const std::string& s) {
    if (s.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, nullptr, 0);
    std::wstring w(n > 0 ? n - 1 : 0, L'\0');
    if (n > 1) MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, w.data(), n);
    return w;
}

uint16_t axisOf(float unit, bool invert) {
    if (unit < 0.f) unit = 0.f;
    if (unit > 1.f) unit = 1.f;
    int v = static_cast<int>(unit * 4096.f);
    if (v > 4096) v = 4096;
    if (invert) v = 4096 - v;
    return static_cast<uint16_t>(v);
}

int percentOf(float unit, bool invert) {
    return static_cast<int>(std::lround(axisOf(unit, invert) / 4096.f * 200.f - 100.f));
}

void pushStick(const Stick& s) {
    simu::pushAnalog(s.analogX, axisOf(s.x, false));
    simu::pushAnalog(s.analogY, axisOf(s.y, s.invertY));
}

void publishAnalogs() {
    pushStick(g_left);
    pushStick(g_right);
    simu::pushAnalog(4, axisOf(g_s1, false));
    simu::pushAnalog(5, axisOf(g_s2, false));
    simu::pushAnalog(6, axisOf(g_ls, false));
    simu::pushAnalog(7, axisOf(g_rs, false));
    simu::pushAnalog(12, axisOf(g_lux, false));
}

void publishTrim(int index) {
    const int value = static_cast<int>(std::lround((0.5f - g_trim[index]) * 250.f));
    simu::setTrim(static_cast<uint8_t>(index), value);
}

void nudgeTrim(int index, float delta);

void applyJoyStick(uint16_t value, Stick& stick, bool horizontal) {
    const float u = value / 4096.f;
    if (horizontal) stick.x = u;
    else stick.y = stick.invertY ? 1.f - u : u;
}

// First USB game controller. Axes, in order: left X/Y, right X/Y, S1, S2,
// left slider, right slider. Buttons, in order:
//   0..13   SA..SG, two each (toward the top of the panel, then the bottom;
//           neither held is the center)
//   14      SH held down
//   15..20  SW1..SW6 held down
//   21..27  SYS, PAGE<, RTN, MDL, PAGE>, TELE, Enter
//   28..39  trims 0..5, two each (decrease, then increase)
// The hat scrolls the roller.
bool usbHasBtn(int index) {
    return index >= 0 && index < 40 && g_usbHasBtn[index];
}

bool usbOwnsSwitch(int index) {
    if (index >= 0 && index < 7) return usbHasBtn(index * 2) && usbHasBtn(index * 2 + 1);
    if (index == 7) return usbHasBtn(14);
    if (index >= 10 && index < 16) return usbHasBtn(15 + (index - 10));
    return false;
}

struct UsbDevice {
    IDirectInput8W* di = nullptr;
    IDirectInputDevice8W* dev = nullptr;
    bool axisOn[8] = {};
    int pov = -1;
    uint32_t trimMs = 0;
    bool keyDown[7] = {};
};

UsbDevice g_usb;

struct UsbPick {
    IDirectInput8W* di = nullptr;
    IDirectInputDevice8W* dev = nullptr;
    wchar_t name[MAX_PATH] = {};
};

BOOL CALLBACK pickUsbDevice(const DIDEVICEINSTANCEW* inst, void* ctx) {
    auto* pick = static_cast<UsbPick*>(ctx);
    if (FAILED(pick->di->CreateDevice(inst->guidInstance, &pick->dev, nullptr))) return DIENUM_CONTINUE;
    wcsncpy(pick->name, inst->tszProductName, MAX_PATH - 1);
    return DIENUM_STOP;
}

struct UsbObjects {
    IDirectInputDevice8W* dev = nullptr;
    bool axisOn[8] = {};
    bool button[40] = {};
};

BOOL CALLBACK scanUsbObjects(const DIDEVICEOBJECTINSTANCEW* obj, void* ctx) {
    auto* scan = static_cast<UsbObjects*>(ctx);
    if (obj->dwType & DIDFT_AXIS) {
        DIPROPRANGE range{};
        range.diph.dwSize = sizeof(range);
        range.diph.dwHeaderSize = sizeof(range.diph);
        range.diph.dwHow = DIPH_BYID;
        range.diph.dwObj = obj->dwType;
        range.lMin = 0;
        range.lMax = 4096;
        scan->dev->SetProperty(DIPROP_RANGE, &range.diph);
        const DWORD ofs = obj->dwOfs;
        if (ofs == DIJOFS_X) scan->axisOn[0] = true;
        else if (ofs == DIJOFS_Y) scan->axisOn[1] = true;
        else if (ofs == DIJOFS_Z) scan->axisOn[2] = true;
        else if (ofs == DIJOFS_RX) scan->axisOn[3] = true;
        else if (ofs == DIJOFS_RY) scan->axisOn[4] = true;
        else if (ofs == DIJOFS_RZ) scan->axisOn[5] = true;
        else if (ofs == DIJOFS_SLIDER(0)) scan->axisOn[6] = true;
        else if (ofs == DIJOFS_SLIDER(1)) scan->axisOn[7] = true;
    } else if (obj->dwType & DIDFT_BUTTON) {
        for (int i = 0; i < 40; ++i) {
            if (obj->dwOfs == static_cast<DWORD>(DIJOFS_BUTTON(i))) scan->button[i] = true;
        }
    }
    return DIENUM_CONTINUE;
}

void closeUsb() {
    if (g_usb.dev) {
        g_usb.dev->Unacquire();
        g_usb.dev->Release();
        g_usb.dev = nullptr;
    }
    if (g_usb.di) {
        g_usb.di->Release();
        g_usb.di = nullptr;
    }
    g_joy = false;
    g_usbAxis = 0;
    std::fill(std::begin(g_usbHasBtn), std::end(g_usbHasBtn), false);
    g_usb.pov = -1;
    std::fill(std::begin(g_usb.keyDown), std::end(g_usb.keyDown), false);
}

bool openUsb() {
    closeUsb();
    if (FAILED(DirectInput8Create(GetModuleHandleW(nullptr), DIRECTINPUT_VERSION, IID_IDirectInput8W,
                                  reinterpret_cast<void**>(&g_usb.di), nullptr))) {
        g_usb.di = nullptr;
        return false;
    }
    UsbPick pick;
    pick.di = g_usb.di;
    g_usb.di->EnumDevices(DI8DEVCLASS_GAMECTRL, pickUsbDevice, &pick, DIEDFL_ATTACHEDONLY);
    if (!pick.dev) {
        closeUsb();
        return false;
    }
    g_usb.dev = pick.dev;
    if (FAILED(g_usb.dev->SetDataFormat(&c_dfDIJoystick2)) ||
        FAILED(g_usb.dev->SetCooperativeLevel(g_hwnd, DISCL_BACKGROUND | DISCL_NONEXCLUSIVE))) {
        closeUsb();
        return false;
    }
    DIPROPDWORD mode{};
    mode.diph.dwSize = sizeof(mode);
    mode.diph.dwHeaderSize = sizeof(mode.diph);
    mode.diph.dwObj = 0;
    mode.diph.dwHow = DIPH_DEVICE;
    mode.dwData = DIPROPAXISMODE_ABS;
    g_usb.dev->SetProperty(DIPROP_AXISMODE, &mode.diph);

    UsbObjects scan;
    scan.dev = g_usb.dev;
    g_usb.dev->EnumObjects(scanUsbObjects, &scan, DIDFT_AXIS | DIDFT_BUTTON);
    int axes = 0;
    int buttons = 0;
    g_usbAxis = 0;
    for (int i = 0; i < 8; ++i) {
        g_usb.axisOn[i] = scan.axisOn[i];
        if (!scan.axisOn[i]) continue;
        g_usbAxis = static_cast<uint8_t>(g_usbAxis | (1u << i));
        ++axes;
    }
    for (int i = 0; i < 40; ++i) {
        g_usbHasBtn[i] = scan.button[i];
        if (scan.button[i]) ++buttons;
    }
    if (FAILED(g_usb.dev->Acquire())) {
        closeUsb();
        return false;
    }
    g_joy = true;
    char name[MAX_PATH * 3] = {};
    WideCharToMultiByte(CP_UTF8, 0, pick.name, -1, name, sizeof(name), nullptr, nullptr);
    log_line("usb: %s  axes %d  buttons %d", name[0] ? name : "game controller", axes, buttons);
    return true;
}

float usbUnit(LONG value) {
    if (value < 0) value = 0;
    if (value > 4096) value = 4096;
    return static_cast<float>(value) / 4096.f;
}

bool usbDown(const DIJOYSTATE2& st, int index) {
    return usbHasBtn(index) && (st.rgbButtons[index] & 0x80) != 0;
}

void applyUsbSwitch(int index, int8_t state) {
    if (g_switches[index] == state) return;
    g_switches[index] = state;
    simu::setSwitch(static_cast<uint8_t>(index), state);
}

bool pollJoystick() {
    if (!g_usb.dev) {
        static uint32_t nextTry = 0;
        const uint32_t now = GetTickCount();
        if (now < nextTry) return false;
        nextTry = now + 1000;
        if (!openUsb()) return false;
    }
    HRESULT hr = g_usb.dev->Poll();
    if (FAILED(hr)) hr = g_usb.dev->Acquire();
    if (hr == DIERR_INPUTLOST || hr == DIERR_NOTACQUIRED) {
        closeUsb();
        return false;
    }
    DIJOYSTATE2 st{};
    if (FAILED(g_usb.dev->GetDeviceState(sizeof(st), &st))) {
        closeUsb();
        return false;
    }

    const bool dragLeft = g_drag == DragKind::Stick && g_dragIndex == 0;
    const bool dragRight = g_drag == DragKind::Stick && g_dragIndex == 1;
    auto axis16 = [](LONG value) {
        if (value < 0) value = 0;
        if (value > 4096) value = 4096;
        return static_cast<uint16_t>(value);
    };
    if (!dragLeft && g_usb.axisOn[0]) g_left.x = usbUnit(st.lX);
    if (!dragLeft && g_usb.axisOn[1]) applyJoyStick(static_cast<uint16_t>(4096 - axis16(st.lY)), g_left, false);
    if (!dragRight && g_usb.axisOn[2]) g_right.x = usbUnit(st.lZ);
    if (!dragRight && g_usb.axisOn[3]) applyJoyStick(static_cast<uint16_t>(4096 - axis16(st.lRx)), g_right, false);
    if (!(g_drag == DragKind::Pot && g_dragIndex == 0) && g_usb.axisOn[4]) g_s1 = usbUnit(st.lRy);
    if (!(g_drag == DragKind::Pot && g_dragIndex == 1) && g_usb.axisOn[5]) g_s2 = usbUnit(st.lRz);
    if (!(g_drag == DragKind::Fader && g_dragIndex == 0) && g_usb.axisOn[6]) g_ls = usbUnit(st.rglSlider[0]);
    if (!(g_drag == DragKind::Fader && g_dragIndex == 1) && g_usb.axisOn[7]) g_rs = usbUnit(st.rglSlider[1]);

    for (int i = 0; i < 7; ++i) {
        if (!usbOwnsSwitch(i)) continue;
        if (g_drag == DragKind::Switch && g_dragIndex == i) continue;
        int8_t state = 0;
        if (usbDown(st, i * 2)) state = -1;
        else if (usbDown(st, i * 2 + 1)) state = 1;
        applyUsbSwitch(i, state);
    }
    if (usbOwnsSwitch(7) && !(g_drag == DragKind::Switch && g_dragIndex == 7)) {
        if (usbDown(st, 14)) applyUsbSwitch(7, 1);
        else if (!g_shLock) applyUsbSwitch(7, -1);
    }
    for (int i = 0; i < 6; ++i) {
        if (!usbOwnsSwitch(10 + i) || g_heldSw == i) continue;
        applyUsbSwitch(10 + i, usbDown(st, 15 + i) ? 1 : -1);
    }

    for (int i = 0; i < 7; ++i) {
        if (!usbHasBtn(21 + i)) continue;
        const bool down = usbDown(st, 21 + i);
        if (down == g_usb.keyDown[i]) continue;
        g_usb.keyDown[i] = down;
        if (!down && g_heldKey == g_keyId[i]) continue;
        simu::setKey(static_cast<uint8_t>(g_keyId[i]), down);
    }

    const uint32_t now = GetTickCount();
    if (now - g_usb.trimMs >= 48) {
        bool nudged = false;
        for (int t = 0; t < 6; ++t) {
            if (g_drag == DragKind::Trim && g_dragIndex == t) continue;
            float delta = 0.f;
            if (usbDown(st, 28 + t * 2)) delta -= 0.02f;
            if (usbDown(st, 29 + t * 2)) delta += 0.02f;
            if (delta == 0.f) continue;
            nudgeTrim(t, delta);
            nudged = true;
        }
        if (nudged) g_usb.trimMs = now;
    }

    int pov = -1;
    if (st.rgdwPOV[0] != 0xFFFFFFFF) {
        const DWORD hat = st.rgdwPOV[0];
        if (hat < 4500 || hat > 31500) pov = 0;
        else if (hat > 13500 && hat < 22500) pov = 1;
    }
    if (pov != g_usb.pov) {
        if (pov == 0) simu::rotary(-1);
        else if (pov == 1) simu::rotary(1);
        g_usb.pov = pov;
    }

    publishAnalogs();
    return true;
}

bool inRect(const RECT& r, int x, int y) {
    return r.right > r.left && x >= r.left && x < r.right && y >= r.top && y < r.bottom;
}

RECT rectOf(int x, int y, int w, int h) { return RECT{x, y, x + w, y + h}; }

RECT inflate(RECT r, int pad) {
    r.left -= pad;
    r.top -= pad;
    r.right += pad;
    r.bottom += pad;
    return r;
}

void layout(int w, int h) {
    const int sliderH = 56;
    const int dial = 42;
    const int top = 8;
    const int margin = 18;
    const float span = static_cast<float>(w - margin * 2);
    auto slot = [&](int i) { return margin + static_cast<int>(span * i / 10.f); };
    for (int i = 0; i < 4; ++i)
        g_swRect[i] = rectOf(slot(i) - 4, top, 8, sliderH);
    for (int i = 0; i < 3; ++i)
        g_potRect[i] = rectOf(slot(4 + i) - dial / 2, top + 6, dial, dial);
    for (int i = 0; i < 4; ++i)
        g_swRect[4 + i] = rectOf(slot(7 + i) - 4, top, 8, sliderH);
    g_swRect[7].bottom = g_swRect[7].top + 44;
    g_shLockRect = rectOf(g_swRect[7].left - 1, g_swRect[7].bottom + 2, 10, 10);

    const int row2 = top + sliderH + 36;
    for (int i = 0; i < 6; ++i) {
        const int cx = margin + static_cast<int>(span * (i + 0.5f) / 6.f);
        g_cfsRect[i] = rectOf(cx - 15, row2, 30, 22);
    }

    const int row3 = row2 + 42;
    const int stick = (std::min)(148, (std::max)(112, (h - row3 - 220) > 112 ? 132 : 112));
    const int edge = 8;

    auto placeStick = [&](Stick& s, int boxX, bool right) {
        const int iconX = right ? boxX + stick + 6 : boxX - 26;
        const int trimX = right ? boxX - 22 : boxX + stick + 8;
        s.box = rectOf(boxX, row3, stick, stick);
        for (int i = 0; i < 4; ++i)
            s.icon[i] = rectOf(iconX, row3 + 6 + i * 26, 22, 22);
        s.vUp = rectOf(trimX, row3 + 2, 16, 16);
        s.vDn = rectOf(trimX, row3 + stick - 18, 16, 16);
        s.vTrim = rectOf(trimX + 4, row3 + 22, 8, stick - 44);
        s.hL = rectOf(boxX, s.box.bottom + 16, 16, 16);
        s.hR = rectOf(boxX + stick - 16, s.box.bottom + 16, 16, 16);
        s.hTrim = rectOf(boxX + 18, s.box.bottom + 20, stick - 36, 8);
        if (right) {
            s.yRead = rectOf(s.hL.left - 42, s.box.bottom + 10, 40, 28);
            s.xRead = rectOf(s.hR.right + 6, s.box.bottom + 10, 40, 28);
        } else {
            s.xRead = rectOf(s.hL.left - 42, s.box.bottom + 10, 40, 28);
            s.yRead = rectOf(s.hR.right + 6, s.box.bottom + 10, 40, 28);
        }
    };
    placeStick(g_left, edge + 52, false);
    placeStick(g_right, w - edge - 52 - stick, true);

    const int mid = (g_left.vTrim.right + g_right.vTrim.left) / 2;
    auto placeCenter = [&](RECT& up, RECT& groove, RECT& down, int centerX) {
        up = rectOf(centerX - 8, row3 + 2, 16, 16);
        down = rectOf(centerX - 8, row3 + stick - 18, 16, 16);
        groove = rectOf(centerX - 4, row3 + 22, 8, stick - 44);
    };
    placeCenter(g_t5Up, g_t5, g_t5Dn, mid - 22);
    placeCenter(g_t6Up, g_t6, g_t6Dn, mid + 22);
    g_lsRect = RECT{};
    g_rsRect = RECT{};

    g_panelBottom = g_left.hTrim.bottom + 26;
    if (g_panelBottom > h - 180) g_panelBottom = h - 180;

    const int stageH = h - g_panelBottom;
    const int btnW = 72;
    const int btnH = 32;
    const int btnGap = 8;
    const int lcdGap = 10;
    const int outer = 12;
    const int side = outer + btnW + lcdGap;
    const int availW = w - 2 * side;
    const int availH = stageH - 16;
    const float aspect = (g_lcdW > 0 && g_lcdH > 0) ? static_cast<float>(g_lcdW) / g_lcdH : 800.f / 480.f;
    int bw = availW > 40 ? availW : 40;
    int bh = static_cast<int>(bw / aspect);
    if (availH > 40 && bh > availH) {
        bh = availH;
        bw = static_cast<int>(bh * aspect);
    }
    const int ox = side + (availW - bw) / 2;
    const int oy = g_panelBottom + 8 + (availH - bh) / 2;
    g_lcdRect = rectOf(ox, oy, bw, bh);

    const int leftBlock = 3 * btnH + 2 * btnGap;
    int by = g_lcdRect.top + (bh - leftBlock) / 2;
    for (int i = 0; i < 3; ++i) {
        g_keys[i] = rectOf(g_lcdRect.left - lcdGap - btnW, by, btnW, btnH);
        by += btnH + btnGap;
    }
    const int rightBlock = 4 * btnH + 3 * btnGap;
    by = g_lcdRect.top + (bh - rightBlock) / 2;
    for (int i = 0; i < 4; ++i) {
        g_keys[3 + i] = rectOf(g_lcdRect.right + lcdGap, by, btnW, btnH);
        by += btnH + btnGap;
    }
}

// The panel is laid out at most this big, then scaled to fit the window.
// Stretching the controls across a maximized monitor pulls the sticks apart
// and makes the LCD blit draw a second copy.
constexpr int kLayoutMaxW = 1100;
constexpr int kLayoutMaxH = 900;

void fitView(int cw, int ch) {
    int lw = cw > 0 ? cw : kLayoutMaxW;
    int lh = ch > 0 ? ch : kLayoutMaxH;
    if (lw > kLayoutMaxW) lw = kLayoutMaxW;
    if (lh > kLayoutMaxH) lh = kLayoutMaxH;
    layout(lw, lh);
    g_layoutW = lw;
    g_layoutH = lh;
    if (cw <= 0 || ch <= 0) {
        g_viewX = g_viewY = 0;
        g_viewW = lw;
        g_viewH = lh;
        return;
    }
    const float s = (std::min)(static_cast<float>(cw) / lw, static_cast<float>(ch) / lh);
    g_viewW = (std::max)(1, static_cast<int>(lw * s));
    g_viewH = (std::max)(1, static_cast<int>(lh * s));
    g_viewX = (cw - g_viewW) / 2;
    g_viewY = (ch - g_viewH) / 2;
}

void toLayout(int& x, int& y) {
    if (g_viewW <= 0 || g_viewH <= 0 || g_layoutW <= 0 || g_layoutH <= 0) return;
    x = (x - g_viewX) * g_layoutW / g_viewW;
    y = (y - g_viewY) * g_layoutH / g_viewH;
}

float unitFromY(const RECT& track, int y) {
    const float h = static_cast<float>(track.bottom - track.top);
    if (h <= 1.f) return 0.5f;
    float u = (y - track.top) / h;
    if (u < 0) u = 0;
    if (u > 1) u = 1;
    return u;
}

float unitFromX(const RECT& track, int x) {
    const float w = static_cast<float>(track.right - track.left);
    if (w <= 1.f) return 0.5f;
    float u = (x - track.left) / w;
    if (u < 0) u = 0;
    if (u > 1) u = 1;
    return u;
}

int8_t switchState(int index, float unit) {
    const bool two = index == 7 || index >= 10;
    if (two) return unit < 0.5f ? -1 : 1;
    if (unit < 0.34f) return -1;
    if (unit > 0.66f) return 1;
    return 0;
}

float switchUnit(int index) {
    const int8_t s = g_switches[index];
    if (index == 7) return s > 0 ? 1.f : 0.f;
    if (s < 0) return 0.f;
    if (s > 0) return 1.f;
    return 0.5f;
}

void applySwitchUnit(int index, float unit) {
    g_switches[index] = switchState(index, unit);
    simu::setSwitch(static_cast<uint8_t>(index), g_switches[index]);
}

bool lcdPoint(int x, int y, int16_t& lx, int16_t& ly) {
    if (g_lcdW <= 0 || g_lcdH <= 0 || !inRect(g_lcdRect, x, y)) return false;
    const int dw = g_lcdRect.right - g_lcdRect.left;
    const int dh = g_lcdRect.bottom - g_lcdRect.top;
    if (dw <= 0 || dh <= 0) return false;
    lx = static_cast<int16_t>((x - g_lcdRect.left) * g_lcdW / dw);
    ly = static_cast<int16_t>((y - g_lcdRect.top) * g_lcdH / dh);
    return true;
}

void textIn(HDC dc, RECT r, const wchar_t* s, COLORREF c, UINT fmt) {
    SetTextColor(dc, c);
    DrawTextW(dc, s, -1, &r, fmt | DT_NOPREFIX);
}

void fillRound(HDC dc, RECT r, int rad, COLORREF fill, COLORREF edge) {
    HBRUSH b = CreateSolidBrush(fill);
    HPEN p = CreatePen(PS_SOLID, 1, edge);
    HGDIOBJ ob = SelectObject(dc, b);
    HGDIOBJ op = SelectObject(dc, p);
    RoundRect(dc, r.left, r.top, r.right, r.bottom, rad, rad);
    SelectObject(dc, ob);
    SelectObject(dc, op);
    DeleteObject(b);
    DeleteObject(p);
}

void handleDot(HDC dc, int x, int y) {
    HBRUSH face = CreateSolidBrush(RGB(252, 252, 253));
    HPEN edge = CreatePen(PS_SOLID, 1, RGB(150, 170, 176));
    HGDIOBJ ob = SelectObject(dc, face);
    HGDIOBJ op = SelectObject(dc, edge);
    Ellipse(dc, x - 7, y - 7, x + 8, y + 8);
    HBRUSH core = CreateSolidBrush(kHandle);
    SelectObject(dc, core);
    SelectObject(dc, GetStockObject(NULL_PEN));
    Ellipse(dc, x - 3, y - 3, x + 4, y + 4);
    SelectObject(dc, ob);
    SelectObject(dc, op);
    DeleteObject(face);
    DeleteObject(edge);
    DeleteObject(core);
}

void vSlider(HDC dc, RECT groove, float unit, int ticks) {
    const int cx = (groove.left + groove.right) / 2;
    HPEN pen = CreatePen(PS_SOLID, 3, kHandle);
    HGDIOBJ old = SelectObject(dc, pen);
    MoveToEx(dc, cx, groove.top, nullptr);
    LineTo(dc, cx, groove.bottom);
    HPEN tick = CreatePen(PS_SOLID, 1, kTick);
    SelectObject(dc, tick);
    const int n = ticks < 2 ? 2 : ticks;
    for (int i = 0; i < n; ++i) {
        const int y = groove.top + (groove.bottom - groove.top) * i / (n - 1);
        MoveToEx(dc, cx - 7, y, nullptr);
        LineTo(dc, cx - 3, y);
        MoveToEx(dc, cx + 3, y, nullptr);
        LineTo(dc, cx + 7, y);
    }
    SelectObject(dc, old);
    DeleteObject(pen);
    DeleteObject(tick);
    const int y = groove.top + static_cast<int>((groove.bottom - groove.top) * unit);
    handleDot(dc, cx, y);
}

void hSlider(HDC dc, RECT groove, float unit) {
    const int cy = (groove.top + groove.bottom) / 2;
    HPEN pen = CreatePen(PS_SOLID, 3, kHandle);
    HGDIOBJ old = SelectObject(dc, pen);
    MoveToEx(dc, groove.left, cy, nullptr);
    LineTo(dc, groove.right, cy);
    SelectObject(dc, old);
    DeleteObject(pen);
    const int x = groove.left + static_cast<int>((groove.right - groove.left) * unit);
    handleDot(dc, x, cy);
}

void arrowBtn(HDC dc, RECT r, int dir) {
    fillRound(dc, r, 3, RGB(244, 244, 246), RGB(190, 190, 194));
    const int cx = (r.left + r.right) / 2;
    const int cy = (r.top + r.bottom) / 2;
    POINT p[3];
    if (dir == 0) { p[0] = {cx, cy - 4}; p[1] = {cx - 4, cy + 3}; p[2] = {cx + 4, cy + 3}; }
    else if (dir == 1) { p[0] = {cx, cy + 4}; p[1] = {cx - 4, cy - 3}; p[2] = {cx + 4, cy - 3}; }
    else if (dir == 2) { p[0] = {cx - 4, cy}; p[1] = {cx + 3, cy - 4}; p[2] = {cx + 3, cy + 4}; }
    else { p[0] = {cx + 4, cy}; p[1] = {cx - 3, cy - 4}; p[2] = {cx - 3, cy + 4}; }
    HBRUSH b = CreateSolidBrush(RGB(70, 70, 74));
    HGDIOBJ old = SelectObject(dc, b);
    Polygon(dc, p, 3);
    SelectObject(dc, old);
    DeleteObject(b);
}

void paintDial(HDC dc, RECT box, float unit) {
    const int cx = (box.left + box.right) / 2;
    const int cy = (box.top + box.bottom) / 2;
    const int rad = (box.right - box.left) / 2;
    HPEN notch = CreatePen(PS_SOLID, 1, RGB(150, 150, 154));
    HGDIOBJ old = SelectObject(dc, notch);
    for (int i = 0; i <= 10; ++i) {
        const float a = (-3.14159f * 0.75f) + 4.71239f * (i / 10.f);
        const int x1 = cx + static_cast<int>(std::cos(a) * (rad + 1));
        const int y1 = cy + static_cast<int>(std::sin(a) * (rad + 1));
        const int x2 = cx + static_cast<int>(std::cos(a) * (rad + 5));
        const int y2 = cy + static_cast<int>(std::sin(a) * (rad + 5));
        MoveToEx(dc, x1, y1, nullptr);
        LineTo(dc, x2, y2);
    }
    HBRUSH face = CreateSolidBrush(RGB(252, 252, 253));
    HPEN edge = CreatePen(PS_SOLID, 1, RGB(176, 176, 180));
    SelectObject(dc, face);
    SelectObject(dc, edge);
    Ellipse(dc, cx - rad, cy - rad, cx + rad, cy + rad);
    const float ang = -1.5708f + (unit - 0.5f) * 4.71239f;
    HPEN ptr = CreatePen(PS_SOLID, 2, RGB(40, 40, 44));
    SelectObject(dc, ptr);
    MoveToEx(dc, cx, cy, nullptr);
    LineTo(dc, cx + static_cast<int>(std::cos(ang) * (rad - 5)),
           cy + static_cast<int>(std::sin(ang) * (rad - 5)));
    SelectObject(dc, old);
    DeleteObject(notch);
    DeleteObject(face);
    DeleteObject(edge);
    DeleteObject(ptr);
}

void paintStick(HDC dc, const Stick& s) {
    HBRUSH b = CreateSolidBrush(kWell);
    HPEN p = CreatePen(PS_SOLID, 1, RGB(214, 214, 216));
    HGDIOBJ ob = SelectObject(dc, b);
    HGDIOBJ op = SelectObject(dc, p);
    Rectangle(dc, s.box.left, s.box.top, s.box.right, s.box.bottom);
    const int rad = 11;
    const int kx = s.box.left + rad + static_cast<int>((s.box.right - s.box.left - rad * 2) * s.x);
    const int ky = s.box.top + rad + static_cast<int>((s.box.bottom - s.box.top - rad * 2) * s.y);
    HBRUSH ball = CreateSolidBrush(kBall);
    HPEN rim = CreatePen(PS_SOLID, 1, RGB(196, 150, 16));
    SelectObject(dc, ball);
    SelectObject(dc, rim);
    Ellipse(dc, kx - 12, ky - 12, kx + 13, ky + 13);
    SelectObject(dc, ob);
    SelectObject(dc, op);
    DeleteObject(b);
    DeleteObject(p);
    DeleteObject(ball);
    DeleteObject(rim);
}

void paintReadout(HDC dc, RECT r, const wchar_t* name, int value) {
    wchar_t num[16];
    swprintf(num, 16, L"%d", value);
    RECT a = r;
    a.bottom = r.top + 14;
    RECT b = r;
    b.top = a.bottom;
    SelectObject(dc, g_fontSm);
    textIn(dc, a, name, kMute, DT_CENTER | DT_TOP | DT_SINGLELINE);
    textIn(dc, b, num, kInk, DT_CENTER | DT_TOP | DT_SINGLELINE);
}

void chevron(HDC dc, int cx, int cy, int dir) {
    if (dir == 0) {
        MoveToEx(dc, cx - 4, cy + 2, nullptr);
        LineTo(dc, cx, cy - 2);
        LineTo(dc, cx + 4, cy + 2);
    } else if (dir == 1) {
        MoveToEx(dc, cx - 4, cy - 2, nullptr);
        LineTo(dc, cx, cy + 2);
        LineTo(dc, cx + 4, cy - 2);
    } else if (dir == 2) {
        MoveToEx(dc, cx + 2, cy - 4, nullptr);
        LineTo(dc, cx - 2, cy);
        LineTo(dc, cx + 2, cy + 4);
    } else {
        MoveToEx(dc, cx - 2, cy - 4, nullptr);
        LineTo(dc, cx + 2, cy);
        LineTo(dc, cx - 2, cy + 4);
    }
}

void dashLine(HDC dc, int x0, int y0, int x1, int y1) {
    const int n = 4;
    for (int i = 0; i < n; ++i) {
        const float a = i / static_cast<float>(n);
        const float b = (i + 0.55f) / n;
        MoveToEx(dc, x0 + static_cast<int>((x1 - x0) * a), y0 + static_cast<int>((y1 - y0) * a), nullptr);
        LineTo(dc, x0 + static_cast<int>((x1 - x0) * b), y0 + static_cast<int>((y1 - y0) * b));
    }
}

void paintIcon(HDC dc, RECT r, int kind, bool on) {
    if (on) fillRound(dc, r, 4, RGB(226, 236, 238), RGB(190, 206, 210));
    const int cx = (r.left + r.right) / 2;
    const int cy = (r.top + r.bottom) / 2;
    HPEN pen = CreatePen(PS_SOLID, 1, RGB(20, 20, 20));
    HGDIOBJ old = SelectObject(dc, pen);
    SelectObject(dc, GetStockObject(NULL_BRUSH));
    Ellipse(dc, cx - 4, cy - 4, cx + 5, cy + 5);
    Ellipse(dc, cx - 2, cy - 2, cx + 3, cy + 3);
    if (kind == 0) {
        chevron(dc, cx, cy - 9, 0);
        chevron(dc, cx, cy - 7, 0);
        chevron(dc, cx, cy + 7, 1);
        chevron(dc, cx, cy + 9, 1);
    } else if (kind == 3) {
        chevron(dc, cx - 9, cy, 2);
        chevron(dc, cx - 7, cy, 2);
        chevron(dc, cx + 7, cy, 3);
        chevron(dc, cx + 9, cy, 3);
    } else if (kind == 1) {
        dashLine(dc, r.left + 1, cy, cx - 5, cy);
        dashLine(dc, cx + 5, cy, r.right - 1, cy);
    } else {
        dashLine(dc, cx, r.top + 1, cx, cy - 5);
        dashLine(dc, cx, cy + 5, cx, r.bottom - 1);
    }
    SelectObject(dc, old);
    DeleteObject(pen);
}

void paintLock(HDC dc, RECT r, bool locked) {
    HPEN pen = CreatePen(PS_SOLID, 1, locked ? kHandle : RGB(120, 120, 124));
    HGDIOBJ old = SelectObject(dc, pen);
    SelectObject(dc, GetStockObject(NULL_BRUSH));
    Arc(dc, r.left + 4, r.top, r.right - 4, r.top + 10, r.left + 4, r.top + 6, r.right - 4, r.top + 6);
    HBRUSH b = CreateSolidBrush(locked ? kHandle : RGB(90, 90, 94));
    SelectObject(dc, b);
    Rectangle(dc, r.left + 3, r.top + 6, r.right - 3, r.bottom);
    SelectObject(dc, old);
    DeleteObject(pen);
    DeleteObject(b);
}

void labelUnder(HDC dc, RECT groove, int extra, const wchar_t* text) {
    RECT lab{groove.left - 28, groove.bottom + extra, groove.right + 28, groove.bottom + extra + 16};
    textIn(dc, lab, text, kInk, DT_CENTER | DT_TOP | DT_SINGLELINE);
}

void paintLcd(HDC dc) {
    if (g_frame.empty() || g_lcdW <= 0 || g_lcdH <= 0) {
        HBRUSH frame = CreateSolidBrush(RGB(0, 0, 0));
        FillRect(dc, &g_lcdRect, frame);
        DeleteObject(frame);
        return;
    }
    const int pixels = g_lcdW * g_lcdH;
    g_frame32.resize(static_cast<size_t>(pixels));
    const auto* src = reinterpret_cast<const uint16_t*>(g_frame.data());
    for (int i = 0; i < pixels; ++i) {
        const uint16_t p = src[i];
        uint32_t r = (p >> 11) & 31u;
        uint32_t g = (p >> 5) & 63u;
        uint32_t b = p & 31u;
        r = (r << 3) | (r >> 2);
        g = (g << 2) | (g >> 4);
        b = (b << 3) | (b >> 2);
        g_frame32[static_cast<size_t>(i)] = (r << 16) | (g << 8) | b;
    }
    BITMAPINFOHEADER hdr{};
    hdr.biSize = sizeof(hdr);
    hdr.biWidth = g_lcdW;
    hdr.biHeight = -g_lcdH;
    hdr.biPlanes = 1;
    hdr.biBitCount = 32;
    hdr.biCompression = BI_RGB;
    const int prev = SetStretchBltMode(dc, COLORONCOLOR);
    StretchDIBits(dc, g_lcdRect.left, g_lcdRect.top, g_lcdRect.right - g_lcdRect.left,
                  g_lcdRect.bottom - g_lcdRect.top, 0, 0, g_lcdW, g_lcdH, g_frame32.data(),
                  reinterpret_cast<BITMAPINFO*>(&hdr), DIB_RGB_COLORS, SRCCOPY);
    if (prev) SetStretchBltMode(dc, prev);
}

void rule(HDC dc, int y, int w) {
    HPEN pen = CreatePen(PS_SOLID, 1, kRule);
    HGDIOBJ old = SelectObject(dc, pen);
    MoveToEx(dc, 0, y, nullptr);
    LineTo(dc, w, y);
    SelectObject(dc, old);
    DeleteObject(pen);
}

void paintAll(HWND hwnd) {
    PAINTSTRUCT ps;
    HDC dc = BeginPaint(hwnd, &ps);
    RECT client;
    GetClientRect(hwnd, &client);
    const int cw = client.right > 0 ? client.right : 1;
    const int ch = client.bottom > 0 ? client.bottom : 1;
    if (g_layoutW <= 0 || g_layoutH <= 0) fitView(cw, ch);
    HDC mem = CreateCompatibleDC(dc);
    HBITMAP bmp = CreateCompatibleBitmap(dc, g_layoutW > 0 ? g_layoutW : 1,
                                        g_layoutH > 0 ? g_layoutH : 1);
    if (!bmp) {
        DeleteDC(mem);
        EndPaint(hwnd, &ps);
        return;
    }
    HGDIOBJ oldBmp = SelectObject(mem, bmp);
    RECT paper{0, 0, g_layoutW, g_panelBottom};
    RECT stage{0, g_panelBottom, g_layoutW, g_layoutH};
    HBRUSH paperBr = CreateSolidBrush(kPaper);
    HBRUSH stageBr = CreateSolidBrush(kStage);
    FillRect(mem, &paper, paperBr);
    FillRect(mem, &stage, stageBr);
    DeleteObject(paperBr);
    DeleteObject(stageBr);
    SetBkMode(mem, TRANSPARENT);
    SelectObject(mem, g_fontSm);

    const wchar_t* swName[] = {L"SA", L"SB", L"SC", L"SD", L"SE", L"SF", L"SG", L"SH"};
    for (int i = 0; i < 8; ++i) {
        vSlider(mem, g_swRect[i], switchUnit(i), i == 7 ? 2 : 3);
        labelUnder(mem, g_swRect[i], i == 7 ? 16 : 4, swName[i]);
    }
    paintLock(mem, g_shLockRect, g_shLock);
    const wchar_t* potName[] = {L"S1", L"S2", L"Ambient light"};
    const float potV[] = {g_s1, g_s2, g_lux};
    for (int i = 0; i < 3; ++i) {
        paintDial(mem, g_potRect[i], potV[i]);
        RECT lab{g_potRect[i].left - 24, g_swRect[0].bottom + 4, g_potRect[i].right + 24, g_swRect[0].bottom + 20};
        textIn(mem, lab, potName[i], kInk, DT_CENTER | DT_TOP | DT_SINGLELINE);
    }
    rule(mem, g_swRect[0].bottom + 28, g_layoutW);

    for (int i = 0; i < 6; ++i) {
        const uint32_t color = g_cfsColor[i];
        const COLORREF face = RGB((color >> 16) & 0xFF, (color >> 8) & 0xFF, color & 0xFF);
        fillRound(mem, g_cfsRect[i], 10, face, RGB(120, 120, 124));
        wchar_t name[8];
        swprintf(name, 8, L"SW%d", i + 1);
        RECT lab{g_cfsRect[i].left - 10, g_cfsRect[i].bottom + 2, g_cfsRect[i].right + 10, g_cfsRect[i].bottom + 18};
        textIn(mem, lab, name, kInk, DT_CENTER | DT_TOP | DT_SINGLELINE);
    }
    rule(mem, g_cfsRect[0].bottom + 24, g_layoutW);

    auto paintSide = [&](const Stick& s, int side, int vTrim, int hTrim) {
        for (int i = 0; i < 4; ++i) paintIcon(mem, s.icon[i], i, g_hold[side][i]);
        paintStick(mem, s);
        arrowBtn(mem, s.vUp, 0);
        arrowBtn(mem, s.vDn, 1);
        vSlider(mem, s.vTrim, g_trim[vTrim], 5);
        arrowBtn(mem, s.hL, 2);
        arrowBtn(mem, s.hR, 3);
        hSlider(mem, s.hTrim, g_trim[hTrim]);
        paintReadout(mem, s.xRead, L"X %", percentOf(s.x, false));
        paintReadout(mem, s.yRead, L"Y %", percentOf(s.y, s.invertY));
    };
    paintSide(g_left, 0, 1, 0);
    paintSide(g_right, 1, 2, 3);

    arrowBtn(mem, g_t5Up, 0);
    arrowBtn(mem, g_t5Dn, 1);
    vSlider(mem, g_t5, g_trim[4], 5);
    labelUnder(mem, g_t5, 24, L"T5");
    arrowBtn(mem, g_t6Up, 0);
    arrowBtn(mem, g_t6Dn, 1);
    vSlider(mem, g_t6, g_trim[5], 5);
    labelUnder(mem, g_t6, 24, L"T6");

    SelectObject(mem, g_fontKey ? g_fontKey : g_font);
    for (int i = 0; i < 7; ++i) {
        fillRound(mem, g_keys[i], 6, kBtn, RGB(150, 150, 154));
        textIn(mem, g_keys[i], g_keyLabel[i], RGB(45, 45, 48), DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    }
    paintLcd(mem);

    // Present in one blit. Filling the window first, then stretching the panel
    // over it, shows a black frame on every refresh while the splash is moving.
    const bool identity = g_viewX == 0 && g_viewY == 0 && g_viewW == g_layoutW &&
                          g_viewH == g_layoutH && g_viewW == cw && g_viewH == ch;
    if (identity) {
        BitBlt(dc, 0, 0, cw, ch, mem, 0, 0, SRCCOPY);
    } else {
        HDC screen = CreateCompatibleDC(dc);
        HBITMAP screenBmp = CreateCompatibleBitmap(dc, cw, ch);
        if (screenBmp) {
            HGDIOBJ oldScreen = SelectObject(screen, screenBmp);
            HBRUSH border = CreateSolidBrush(kStage);
            RECT box{0, 0, cw, ch};
            FillRect(screen, &box, border);
            DeleteObject(border);
            SetStretchBltMode(screen, HALFTONE);
            SetBrushOrgEx(screen, 0, 0, nullptr);
            StretchBlt(screen, g_viewX, g_viewY, g_viewW, g_viewH, mem, 0, 0, g_layoutW, g_layoutH,
                       SRCCOPY);
            BitBlt(dc, 0, 0, cw, ch, screen, 0, 0, SRCCOPY);
            SelectObject(screen, oldScreen);
            DeleteObject(screenBmp);
        }
        DeleteDC(screen);
    }
    SelectObject(mem, oldBmp);
    DeleteObject(bmp);
    DeleteDC(mem);
    EndPaint(hwnd, &ps);
}

void nudgeTrim(int index, float delta) {
    g_trim[index] += delta;
    if (g_trim[index] < 0) g_trim[index] = 0;
    if (g_trim[index] > 1) g_trim[index] = 1;
    publishTrim(index);
}

void onKey(WPARAM key, bool down, bool repeat) {
    uint8_t id = 0xFF;
    switch (key) {
        case VK_ESCAPE:
        case VK_BACK: id = kKeyExit; break;
        case VK_RETURN:
        case VK_SPACE: id = kKeyEnter; break;
        case VK_PRIOR: id = kKeyPageUp; break;
        case VK_NEXT: id = kKeyPageDn; break;
        case 'M': id = kKeyModel; break;
        case 'T': id = kKeyTele; break;
        case 'S': id = kKeySys; break;
        case VK_UP:
            if (down && !repeat) simu::rotary(-1);
            return;
        case VK_DOWN:
            if (down && !repeat) simu::rotary(1);
            return;
        default: return;
    }
    if (!repeat) simu::setKey(id, down);
}

void seedCard(const fs::path& from, const fs::path& to) {
    std::error_code ec;
    fs::create_directories(to, ec);
    if (from.empty() || !fs::exists(from)) {
        log_line("sdcard: no bundled card at %s", from.string().c_str());
        log_line("sdcard: root %s", to.string().c_str());
        return;
    }
    unsigned copied = 0;
    unsigned kept = 0;
    for (const auto& entry : fs::recursive_directory_iterator(from)) {
        if (!entry.is_regular_file()) continue;
        const fs::path rel = fs::relative(entry.path(), from, ec);
        if (ec) continue;
        const std::string relStr = rel.generic_string();
        if (relStr == "RADIO/radio.yml" || relStr == "RADIO/radio_error.yml") continue;
        const fs::path dst = to / rel;
        if (fs::exists(dst) && fs::file_size(dst, ec) > 0) {
            ++kept;
            continue;
        }
        fs::create_directories(dst.parent_path(), ec);
        fs::copy_file(entry.path(), dst, fs::copy_options::overwrite_existing, ec);
        if (!ec) ++copied;
    }
    log_line("sdcard: root %s", to.string().c_str());
    log_line("sdcard: %u copied, %u kept", copied, kept);
}

fs::path exeDir() {
    std::wstring buf(32768, L'\0');
    const DWORD n = GetModuleFileNameW(nullptr, buf.data(), static_cast<DWORD>(buf.size()));
    buf.resize(n);
    return fs::path(buf).parent_path();
}

// A card shipped beside the program (the installer layout) wins. A dev build
// has no card there and keeps using the tree next to the sources.
fs::path defaultSd() {
    const fs::path beside = exeDir() / "sdcard";
    std::error_code ec;
    if (fs::exists(beside / "RADIO", ec) || fs::exists(beside / "MODELS", ec) ||
        fs::exists(beside / "SCRIPTS", ec)) {
        return beside;
    }
    return fs::path(EDGETX_SD_DIR);
}

std::string argValue(int argc, char** argv, const char* key) {
    for (int i = 1; i + 1 < argc; ++i) {
        if (std::strcmp(argv[i], key) == 0) return argv[i + 1];
    }
    return {};
}

int readStickMode(const fs::path& radioYml) {
    FILE* f = fopen(radioYml.string().c_str(), "r");
    if (!f) return 1;
    char line[256];
    int mode = 1;
    while (fgets(line, sizeof(line), f)) {
        int v = 0;
        if (sscanf(line, "stickMode: %d", &v) == 1) {
            mode = v;
            break;
        }
    }
    fclose(f);
    if (mode < 0 || mode > 3) mode = 1;
    return mode;
}

void applyStickMode(int mode) {
    // Left stick rests at the bottom. The right stick starts centered.
    (void)mode;
    g_left.y = 1.f;
    g_right.y = 0.5f;
}

void moveDrag(int x, int y) {
    if (g_drag == DragKind::Switch) {
        applySwitchUnit(g_dragIndex, unitFromY(g_swRect[g_dragIndex], y));
        return;
    }
    if (g_drag == DragKind::Stick) {
        Stick& s = g_dragIndex == 0 ? g_left : g_right;
        const float w = static_cast<float>(s.box.right - s.box.left);
        const float h = static_cast<float>(s.box.bottom - s.box.top);
        if (w > 1 && h > 1) {
            if (!g_fixX[g_dragIndex]) {
                s.x = (x - s.box.left) / w;
                if (s.x < 0) s.x = 0;
                if (s.x > 1) s.x = 1;
            }
            if (!g_fixY[g_dragIndex]) {
                s.y = (y - s.box.top) / h;
                if (s.y < 0) s.y = 0;
                if (s.y > 1) s.y = 1;
            }
            pushStick(s);
        }
        return;
    }
    if (g_drag == DragKind::Trim) {
        const RECT* tracks[] = {&g_left.hTrim, &g_left.vTrim, &g_right.vTrim, &g_right.hTrim, &g_t5, &g_t6};
        const bool horizontal = g_dragIndex == 0 || g_dragIndex == 3;
        g_trim[g_dragIndex] = horizontal ? unitFromX(*tracks[g_dragIndex], x) : unitFromY(*tracks[g_dragIndex], y);
        publishTrim(g_dragIndex);
        return;
    }
    if (g_drag == DragKind::Fader) {
        if (g_dragIndex == 0) g_ls = 1.f - unitFromY(g_lsRect, y);
        else g_rs = 1.f - unitFromY(g_rsRect, y);
        publishAnalogs();
        return;
    }
    float* v = g_drag == DragKind::Lux ? &g_lux : g_dragIndex == 0 ? &g_s1 : &g_s2;
    *v = g_dragV - (y - g_dragY) / 80.f;
    if (*v < 0) *v = 0;
    if (*v > 1) *v = 1;
    publishAnalogs();
}

LRESULT CALLBACK wndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_ERASEBKGND:
            return 1;
        case WM_SIZE: {
            RECT r;
            GetClientRect(hwnd, &r);
            if (r.right > 0 && r.bottom > 0) fitView(r.right, r.bottom);
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        }
        case WM_LBUTTONDOWN: {
            int x = static_cast<short>(LOWORD(lp));
            int y = static_cast<short>(HIWORD(lp));
            toLayout(x, y);
            SetCapture(hwnd);
            g_drag = DragKind::None;
            g_heldSw = -1;
            if (inRect(inflate(g_shLockRect, 2), x, y)) {
                g_shLock = !g_shLock;
                if (!g_shLock) {
                    g_switches[7] = -1;
                    simu::setSwitch(7, -1);
                }
            }
            for (int i = 0; i < 8 && g_drag == DragKind::None; ++i) {
                if (usbOwnsSwitch(i) || !inRect(inflate(g_swRect[i], 10), x, y)) continue;
                g_drag = DragKind::Switch;
                g_dragIndex = i;
                applySwitchUnit(i, unitFromY(g_swRect[i], y));
            }
            for (int i = 0; i < 2 && g_drag == DragKind::None; ++i) {
                if ((g_usbAxis & (1u << (4 + i))) || !inRect(inflate(g_potRect[i], 6), x, y)) continue;
                g_drag = DragKind::Pot;
                g_dragIndex = i;
                g_dragV = i == 0 ? g_s1 : g_s2;
                g_dragY = y;
            }
            if (g_drag == DragKind::None && inRect(inflate(g_potRect[2], 6), x, y)) {
                g_drag = DragKind::Lux;
                g_dragV = g_lux;
                g_dragY = y;
            }
            for (int i = 0; i < 6 && g_drag == DragKind::None && g_heldSw < 0; ++i) {
                if (usbOwnsSwitch(10 + i) || !inRect(g_cfsRect[i], x, y)) continue;
                g_heldSw = i;
                g_switches[10 + i] = 1;
                simu::setSwitch(static_cast<uint8_t>(10 + i), 1);
            }
            Stick* sides[2] = {&g_left, &g_right};
            for (int s = 0; s < 2 && g_drag == DragKind::None; ++s) {
                for (int i = 0; i < 4; ++i) {
                    if (!inRect(sides[s]->icon[i], x, y)) continue;
                    g_hold[s][i] = !g_hold[s][i];
                    if (i == 1) g_fixY[s] = g_hold[s][i];
                    if (i == 2) g_fixX[s] = g_hold[s][i];
                }
            }
            auto hitArrow = [&](RECT r, int index, float delta) {
                if (g_drag != DragKind::None || !inRect(r, x, y)) return;
                nudgeTrim(index, delta);
                g_drag = DragKind::None;
                g_dragIndex = -2;
            };
            hitArrow(g_left.vUp, 1, -0.04f);
            hitArrow(g_left.vDn, 1, 0.04f);
            hitArrow(g_left.hL, 0, -0.04f);
            hitArrow(g_left.hR, 0, 0.04f);
            hitArrow(g_right.vUp, 2, -0.04f);
            hitArrow(g_right.vDn, 2, 0.04f);
            hitArrow(g_right.hL, 3, -0.04f);
            hitArrow(g_right.hR, 3, 0.04f);
            hitArrow(g_t5Up, 4, -0.04f);
            hitArrow(g_t5Dn, 4, 0.04f);
            hitArrow(g_t6Up, 5, -0.04f);
            hitArrow(g_t6Dn, 5, 0.04f);
            if (g_drag == DragKind::None && g_dragIndex != -2 && (g_usbAxis & 0x3) == 0 && inRect(g_left.box, x, y)) {
                g_drag = DragKind::Stick;
                g_dragIndex = 0;
                moveDrag(x, y);
            } else if (g_drag == DragKind::None && g_dragIndex != -2 && (g_usbAxis & 0xC) == 0 && inRect(g_right.box, x, y)) {
                g_drag = DragKind::Stick;
                g_dragIndex = 1;
                moveDrag(x, y);
            } else if (g_drag == DragKind::None && g_dragIndex != -2 && inRect(inflate(g_left.vTrim, 8), x, y)) {
                g_drag = DragKind::Trim;
                g_dragIndex = 1;
                moveDrag(x, y);
            } else if (g_drag == DragKind::None && g_dragIndex != -2 && inRect(inflate(g_left.hTrim, 8), x, y)) {
                g_drag = DragKind::Trim;
                g_dragIndex = 0;
                moveDrag(x, y);
            } else if (g_drag == DragKind::None && g_dragIndex != -2 && inRect(inflate(g_right.vTrim, 8), x, y)) {
                g_drag = DragKind::Trim;
                g_dragIndex = 2;
                moveDrag(x, y);
            } else if (g_drag == DragKind::None && g_dragIndex != -2 && inRect(inflate(g_right.hTrim, 8), x, y)) {
                g_drag = DragKind::Trim;
                g_dragIndex = 3;
                moveDrag(x, y);
            } else if (g_drag == DragKind::None && g_dragIndex != -2 && inRect(inflate(g_t5, 8), x, y)) {
                g_drag = DragKind::Trim;
                g_dragIndex = 4;
                moveDrag(x, y);
            } else if (g_drag == DragKind::None && g_dragIndex != -2 && inRect(inflate(g_t6, 8), x, y)) {
                g_drag = DragKind::Trim;
                g_dragIndex = 5;
                moveDrag(x, y);
            } else if (g_drag == DragKind::None && g_dragIndex != -2 && (g_usbAxis & 0x40) == 0 && inRect(inflate(g_lsRect, 8), x, y)) {
                g_drag = DragKind::Fader;
                g_dragIndex = 0;
                moveDrag(x, y);
            } else if (g_drag == DragKind::None && g_dragIndex != -2 && (g_usbAxis & 0x80) == 0 && inRect(inflate(g_rsRect, 8), x, y)) {
                g_drag = DragKind::Fader;
                g_dragIndex = 1;
                moveDrag(x, y);
            }
            if (g_dragIndex == -2) g_dragIndex = -1;
            if (g_drag == DragKind::None && g_heldSw < 0) {
                for (int i = 0; i < 7; ++i) {
                    if (!inRect(g_keys[i], x, y)) continue;
                    simu::setKey(static_cast<uint8_t>(g_keyId[i]), true);
                    g_heldKey = g_keyId[i];
                    break;
                }
            }
            if (g_drag == DragKind::None && g_heldKey < 0 && g_heldSw < 0) {
                int16_t lx = 0, ly = 0;
                if (lcdPoint(x, y, lx, ly)) {
                    g_drag = DragKind::Touch;
                    g_touching = true;
                    simu::touchDown(lx, ly);
                }
            }
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        }
        case WM_MOUSEMOVE: {
            if (!(wp & MK_LBUTTON) || g_drag == DragKind::None) return 0;
            int x = static_cast<short>(LOWORD(lp));
            int y = static_cast<short>(HIWORD(lp));
            toLayout(x, y);
            if (g_drag == DragKind::Touch) {
                int16_t lx = 0, ly = 0;
                if (lcdPoint(x, y, lx, ly)) simu::touchDown(lx, ly);
            } else {
                moveDrag(x, y);
            }
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        }
        case WM_LBUTTONUP: {
            if (g_drag == DragKind::Switch && g_dragIndex == 7 && !g_shLock) {
                g_switches[7] = -1;
                simu::setSwitch(7, -1);
            }
            g_drag = DragKind::None;
            if (g_heldSw >= 0) {
                g_switches[10 + g_heldSw] = -1;
                simu::setSwitch(static_cast<uint8_t>(10 + g_heldSw), -1);
                g_heldSw = -1;
            }
            if (g_heldKey >= 0) {
                simu::setKey(static_cast<uint8_t>(g_heldKey), false);
                g_heldKey = -1;
            }
            if (g_touching) {
                g_touching = false;
                simu::touchUp();
            }
            ReleaseCapture();
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        }
        case WM_MOUSEWHEEL: {
            const int delta = GET_WHEEL_DELTA_WPARAM(wp);
            if (delta != 0) simu::rotary(delta > 0 ? -1 : 1);
            return 0;
        }
        case WM_KEYDOWN:
            onKey(wp, true, (lp & (1 << 30)) != 0);
            return 0;
        case WM_KEYUP:
            onKey(wp, false, false);
            return 0;
        case WM_TIMER: {
            pollJoystick();
            const std::wstring badge = widen(module_serial::linkBadge());
            if (badge != g_badgeText) {
                g_badgeText = badge;
                SetWindowTextW(hwnd, (L"EdgeTX   " + badge).c_str());
            }
            if (g_lcdW == 0) {
                const simu::LcdInfo info = simu::lcdInfo();
                if (info.width > 0 && info.height > 0) {
                    g_lcdW = info.width;
                    g_lcdH = info.height;
                    g_frame.assign(static_cast<size_t>(g_lcdW) * g_lcdH * 2, 0);
                    RECT r;
                    GetClientRect(hwnd, &r);
                    fitView(r.right, r.bottom);
                }
            }
            bool leds = false;
            if (g_lcdW != 0) {
                const uint8_t nled = simuGetNumCustomSwitches();
                for (uint8_t i = 0; i < nled && i < 6; ++i) {
                    const uint32_t c = simuGetCustomSwitchColor(i);
                    if (g_cfsColor[i] != c) {
                        g_cfsColor[i] = c;
                        leds = true;
                    }
                }
            }
            const bool frame = !g_frame.empty() &&
                               simu::takeFrame(g_frame.data(), static_cast<uint32_t>(g_frame.size()));
            if (frame || g_joy || leds) InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        }
        case WM_PAINT:
            paintAll(hwnd);
            return 0;
        case WM_DESTROY:
            KillTimer(hwnd, 1);
            closeUsb();
            PostQuitMessage(0);
            return 0;
        default:
            return DefWindowProcW(hwnd, msg, wp, lp);
    }
}

}  // namespace

int main(int argc, char** argv) {
    // Firmware traces are UTF-8. Leave the console on the system code page and
    // a Chinese model name is printed as mojibake.
    SetConsoleOutputCP(CP_UTF8);
    SetConsoleCP(CP_UTF8);

    const fs::path sd = argValue(argc, argv, "--sd").empty() ? defaultSd()
                                                             : fs::path(argValue(argc, argv, "--sd"));
    fs::path seed = argValue(argc, argv, "--seed");
    if (seed.empty()) seed = fs::path(EDGETX_SEED_DIR);

    fs::create_directories(sd);
    log_set_file((exeDir() / "module_link.txt").string().c_str());
    log_line("EdgeTX simulator");

    const std::string internal = argValue(argc, argv, "--internal");
    const std::string external = argValue(argc, argv, "--external");
    if (!internal.empty()) module_serial::setForcedPort(true, internal);
    if (!external.empty()) module_serial::setForcedPort(false, external);

    const bool ready = fs::exists(sd / "RADIO") || fs::exists(sd / "MODELS") || fs::exists(sd / "SCRIPTS");
    if (ready) {
        log_line("sdcard: root %s", sd.string().c_str());
    } else {
        seedCard(seed, sd);
    }

    g_left.analogX = 0;
    g_left.analogY = 1;
    g_right.analogX = 3;
    g_right.analogY = 2;
    applyStickMode(readStickMode(sd / "RADIO" / "radio.yml"));
    g_badgeText = L"CRSF 未连接";
    for (int8_t& sw : g_switches) sw = -1;

    module_serial::init();
    simu::setBattery(8000, false);
    publishAnalogs();
    for (uint8_t i = 0; i < 16; ++i) simu::setSwitch(i, g_switches[i]);
    simu::start(sd.string().c_str(), sd.string().c_str());
    audio::start();

    HINSTANCE inst = GetModuleHandleW(nullptr);
    g_font = CreateFontW(13, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                         CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
    g_fontSm = CreateFontW(12, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                           CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
    g_fontKey = CreateFontW(15, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                            CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");

    HICON iconBig = static_cast<HICON>(LoadImageW(inst, MAKEINTRESOURCEW(1), IMAGE_ICON,
                                                   GetSystemMetrics(SM_CXICON), GetSystemMetrics(SM_CYICON), 0));
    HICON iconSmall = static_cast<HICON>(LoadImageW(inst, MAKEINTRESOURCEW(1), IMAGE_ICON,
                                                     GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), 0));
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = wndProc;
    wc.hInstance = inst;
    wc.lpszClassName = L"EdgeTxSimulator";
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    wc.hbrBackground = static_cast<HBRUSH>(GetStockObject(NULL_BRUSH));
    wc.hIcon = iconBig;
    wc.hIconSm = iconSmall ? iconSmall : iconBig;
    RegisterClassExW(&wc);

    g_hwnd = CreateWindowExW(0, wc.lpszClassName, L"EdgeTX   CRSF 未连接", WS_OVERLAPPEDWINDOW | WS_VISIBLE,
                             CW_USEDEFAULT, CW_USEDEFAULT, 1060, 900, nullptr, nullptr, inst, nullptr);
    SetTimer(g_hwnd, 1, 16, nullptr);

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    // Close the module port first: stopping the firmware takes a moment, and a
    // relaunch during that window would find the COM port still in use.
    module_serial::shutdown();
    audio::stop();
    simu::stop();
    if (g_font) DeleteObject(g_font);
    if (g_fontSm) DeleteObject(g_fontSm);
    if (g_fontKey) DeleteObject(g_fontKey);
    return 0;
}
