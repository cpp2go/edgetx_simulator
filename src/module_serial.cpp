// RF module bridge. Same rules as the Android host (RcModuleSerial):
//
//   internal slot (AUX1, port 0)  Espressif USB Serial/JTAG, VID 303A
//   external slot (AUX2, port 1)  CH340, VID 1A86, or ESP, VID 303A
//
// Only the slot the model enables is opened. Internal wins when both are on.
// The external CH340 walks baud rates until a CRC-valid CRSF frame arrives.
// Bytes the firmware transmits are written to the COM port; bytes the module
// sends are pushed back with simuAuxSerialReceive.

#include "module_serial.h"

#include "log.h"
#include "simu_api.h"
#include "simu_host.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <setupapi.h>

namespace {

constexpr uint8_t kPorts = 2;
constexpr size_t kMaxTx = 8192;
constexpr int kEspressifVid = 0x303A;
constexpr int kCh340Vid = 0x1A86;
constexpr int kModuleCrossfire = 5;
constexpr int kCrsfLockFrames = 3;
constexpr int kCrsfLockTimeoutMs = 5000;
constexpr int kAutoBaudStepMs = 3000;
constexpr int kSilentSwapMs = 3000;
constexpr int kFineSteps = 17;
constexpr double kFineStep = 0.015;
constexpr int kFineStepMs = 2000;
constexpr int kStatusMs = 5000;

constexpr int kAutoBaud[] = {460800, 921600, 230400, 115200};

constexpr int kAddrModule = 0xC8;
constexpr int kAddrReceiver = 0xEC;
constexpr int kAddrHandset = 0xEA;
constexpr int kAddrRadio = 0xEE;
constexpr int kAddrBroadcast = 0x00;
constexpr int kFramePing = 0x28;

struct PortState {
    std::mutex txMutex;
    std::deque<uint8_t> tx;
    std::atomic<uint32_t> baud{0};
    std::atomic<uint8_t> encoding{0};
    std::atomic<bool> open{false};
    std::atomic<uint32_t> txBytes{0};
    std::atomic<uint32_t> rxBytes{0};
    std::atomic<uint32_t> dropped{0};
    std::atomic<bool> loggedTx{false};
    std::atomic<bool> loggedRx{false};
};

PortState g_ports[kPorts];

struct ComDev {
    std::string name;  // "COM3"
    int vid = 0;
    int pid = 0;
    std::string text;
};

struct Link {
    uint8_t port = 0;
    const char* role = "";
    bool internal = false;
    bool active = false;

    std::string forced;
    std::string openedName;
    std::string rejected;  // sent nothing; the other candidate is tried instead
    uint64_t openedMs = 0;
    HANDLE handle = INVALID_HANDLE_VALUE;
    std::mutex io;
    std::atomic<bool> stopIo{false};
    std::thread reader;
    std::thread writer;

    int appliedBaud = -1;
    int appliedEncoding = -1;
    bool firmwareOpen = false;
    uint32_t deviceRx = 0;
    uint64_t lastOpenMs = 0;
    uint64_t lastStatusMs = 0;

    int autoIndex = -1;
    int autoPass = 0;
    uint64_t autoStepMs = 0;
    bool autoDone = false;
    int fineIndex = -1;
    uint64_t fineStepMs = 0;

    bool espressifDev = false;

    bool crsfSeen = false;
    int crsfFrames = 0;
    int lockedWanted = 0;
    uint64_t lastValidMs = 0;
    uint8_t tail[64]{};
    int tailLen = 0;
};

Link g_internal;
Link g_external;
Link* g_links[2] = {&g_internal, &g_external};
Link* g_active = nullptr;

std::atomic<bool> g_quit{false};
std::thread g_monitor;
std::mutex g_statusMutex;
std::string g_status = "module: waiting for the firmware";

uint64_t nowMs() {
    return static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now().time_since_epoch())
            .count());
}

const char* portName(uint8_t n) {
    return n == 0 ? "internal (AUX1)" : n == 1 ? "external (AUX2)" : "unknown";
}

PortState* portAt(uint8_t n) { return n < kPorts ? &g_ports[n] : nullptr; }

void setStatus(const std::string& s) {
    std::lock_guard<std::mutex> lock(g_statusMutex);
    g_status = s;
}

int takeTx(uint8_t port, uint8_t* dst, int cap) {
    PortState* p = portAt(port);
    if (!p || cap <= 0) return 0;
    std::lock_guard<std::mutex> lock(p->txMutex);
    int n = 0;
    while (n < cap && !p->tx.empty()) {
        dst[n++] = p->tx.front();
        p->tx.pop_front();
    }
    return n;
}

void discardTx(uint8_t port) {
    PortState* p = portAt(port);
    if (!p) return;
    std::lock_guard<std::mutex> lock(p->txMutex);
    p->tx.clear();
}

void pushRx(uint8_t port, const uint8_t* data, uint32_t len) {
    PortState* p = portAt(port);
    if (!p || !data || len == 0) return;
    simuAuxSerialReceive(port, data, len);
    p->rxBytes.fetch_add(len, std::memory_order_relaxed);
    if (!p->loggedRx.exchange(true)) {
        log_line("%s first module frame in: %u byte(s), %02X %02X %02X", portName(port), len,
                 data[0], len > 1 ? data[1] : 0, len > 2 ? data[2] : 0);
    }
}

void sinkStart(uint8_t port, uint32_t baud, uint8_t encoding) {
    PortState* p = portAt(port);
    if (!p) return;
    {
        std::lock_guard<std::mutex> lock(p->txMutex);
        p->tx.clear();
    }
    p->baud.store(baud);
    p->encoding.store(encoding);
    p->open.store(true);
    p->loggedTx.store(false);
    p->loggedRx.store(false);
    log_line("%s module port opened: %u baud, %s", portName(port), baud,
             encoding == 1 ? "8E2" : "8N1");
}

void sinkStop(uint8_t port) {
    PortState* p = portAt(port);
    if (!p) return;
    p->open.store(false);
    p->baud.store(0);
    p->encoding.store(0);
    {
        std::lock_guard<std::mutex> lock(p->txMutex);
        p->tx.clear();
    }
    log_line("%s module port closed (tx %u B rx %u B dropped %u B)", portName(port),
             p->txBytes.load(), p->rxBytes.load(), p->dropped.load());
}

void sinkBaud(uint8_t port, uint32_t baud) {
    PortState* p = portAt(port);
    if (!p) return;
    if (p->baud.exchange(baud) != baud) log_line("%s module baud rate -> %u", portName(port), baud);
}

void sinkSend(uint8_t port, const uint8_t* data, uint32_t len) {
    PortState* p = portAt(port);
    if (!p || !data || len == 0) return;
    p->txBytes.fetch_add(len);
    if (!p->loggedTx.exchange(true)) {
        log_line("%s first module frame out: %u byte(s), %02X %02X %02X", portName(port), len,
                 data[0], len > 1 ? data[1] : 0, len > 2 ? data[2] : 0);
    }
    std::lock_guard<std::mutex> lock(p->txMutex);
    for (uint32_t i = 0; i < len; ++i) {
        if (p->tx.size() >= kMaxTx) {
            p->tx.pop_front();
            p->dropped.fetch_add(1);
        }
        p->tx.push_back(data[i]);
    }
}

int crc8(int crc, uint8_t value) {
    crc ^= value;
    for (int bit = 0; bit < 8; ++bit) {
        crc = (crc & 0x80) ? ((crc << 1) ^ 0xD5) & 0xFF : (crc << 1) & 0xFF;
    }
    return crc;
}

int fineRate(int wanted, int index) {
    const double offset = (index - (kFineSteps - 1) / 2.0) * kFineStep;
    return static_cast<int>(wanted * (1.0 + offset) + (offset >= 0 ? 0.5 : -0.5));
}

void noteFrames(Link& link, const uint8_t* data, int len) {
    std::vector<uint8_t> buf(static_cast<size_t>(link.tailLen + len));
    if (link.tailLen) std::memcpy(buf.data(), link.tail, link.tailLen);
    std::memcpy(buf.data() + link.tailLen, data, len);

    for (int i = 0; i + 3 < static_cast<int>(buf.size()); ++i) {
        const int address = buf[i];
        if (address != kAddrModule && address != kAddrRadio && address != kAddrReceiver &&
            address != kAddrHandset)
            continue;
        const int length = buf[i + 1];
        if (length < 2 || length > 64 || i + 1 + length >= static_cast<int>(buf.size())) continue;
        int crc = 0;
        for (int k = i + 2; k <= i + length; ++k) crc = crc8(crc, buf[k]);
        if (crc != buf[i + 1 + length]) continue;

        link.lastValidMs = nowMs();
        if (link.crsfSeen || !link.firmwareOpen) continue;
        if (++link.crsfFrames >= kCrsfLockFrames) {
            link.crsfSeen = true;
            log_line("%s: CRSF frames decode at %d baud", link.role, link.appliedBaud);
        }
    }

    const int keep = static_cast<int>(buf.size()) < 64 ? static_cast<int>(buf.size()) : 64;
    std::memcpy(link.tail, buf.data() + buf.size() - keep, keep);
    link.tailLen = keep;
}

bool applyParams(Link& link, int baud, int encoding) {
    if (link.handle == INVALID_HANDLE_VALUE || baud <= 0) return false;
    DCB dcb{};
    dcb.DCBlength = sizeof(dcb);
    if (!GetCommState(link.handle, &dcb)) return false;
    dcb.BaudRate = static_cast<DWORD>(baud);
    dcb.ByteSize = 8;
    dcb.fBinary = TRUE;
    dcb.fParity = encoding == 1 ? TRUE : FALSE;
    dcb.Parity = encoding == 1 ? EVENPARITY : NOPARITY;
    dcb.StopBits = encoding == 1 ? TWOSTOPBITS : ONESTOPBIT;
    dcb.fOutxCtsFlow = FALSE;
    dcb.fOutxDsrFlow = FALSE;
    dcb.fDtrControl = DTR_CONTROL_DISABLE;
    dcb.fRtsControl = RTS_CONTROL_DISABLE;
    dcb.fOutX = FALSE;
    dcb.fInX = FALSE;
    if (!SetCommState(link.handle, &dcb)) {
        log_line("%s: could not set %d baud", link.role, baud);
        link.appliedBaud = baud;
        link.appliedEncoding = encoding;
        return false;
    }
    link.appliedBaud = baud;
    link.appliedEncoding = encoding;
    log_line("%s: port set to %d %s", link.role, baud, encoding == 1 ? "8E2" : "8N1");
    return true;
}

void sendPing(Link& link) {
    PortState* p = portAt(link.port);
    if (!p) return;
    uint8_t frame[6];
    frame[0] = static_cast<uint8_t>(kAddrRadio);
    frame[1] = 4;
    frame[2] = static_cast<uint8_t>(kFramePing);
    frame[3] = static_cast<uint8_t>(kAddrBroadcast);
    frame[4] = static_cast<uint8_t>(kAddrHandset);
    int crc = crc8(0, frame[2]);
    crc = crc8(crc, frame[3]);
    frame[5] = static_cast<uint8_t>(crc8(crc, frame[4]));
    std::lock_guard<std::mutex> lock(p->txMutex);
    for (uint8_t byte : frame) {
        if (p->tx.size() >= kMaxTx) {
            p->tx.pop_front();
            p->dropped.fetch_add(1);
        }
        p->tx.push_back(byte);
    }
}

HANDLE copyHandle(Link& link) {
    std::lock_guard<std::mutex> lock(link.io);
    return link.handle;
}

bool finishIo(HANDLE handle, OVERLAPPED& ov, DWORD& n, DWORD waitMs) {
    if (WaitForSingleObject(ov.hEvent, waitMs) != WAIT_OBJECT_0) {
        CancelIoEx(handle, &ov);
        WaitForSingleObject(ov.hEvent, 50);
    }
    if (!GetOverlappedResult(handle, &ov, &n, FALSE)) return n > 0;
    return true;
}

void dropLock(Link& link) {
    link.crsfSeen = false;
    link.crsfFrames = 0;
    link.lockedWanted = 0;
    link.autoIndex = -1;
    link.autoPass = 0;
    link.autoStepMs = 0;
    link.autoDone = false;
    link.fineIndex = -1;
    link.deviceRx = 0;
}

int resolveBaud(Link& link, int wanted) {
    if (wanted <= 0) return 0;
    if (link.espressifDev || link.crsfSeen) {
        return link.appliedBaud <= 0 ? wanted : (link.crsfSeen ? link.appliedBaud : wanted);
    }
    if (link.autoDone) return wanted;

    const uint64_t now = nowMs();
    if (link.fineIndex >= 0) {
        if (now - link.fineStepMs >= kFineStepMs) {
            link.fineIndex++;
            link.fineStepMs = now;
            if (link.fineIndex >= kFineSteps) {
                link.fineIndex = -1;
                link.autoDone = true;
                log_line("%s: no CRSF frames in the sweep either, back to %d baud. "
                         "The module may be in WiFi mode, or TX/RX are not connected.",
                         link.role, wanted);
                return wanted;
            }
            log_line("%s: trying %d baud (%u B read so far)", link.role,
                     fineRate(wanted, link.fineIndex), link.deviceRx);
        }
        return fineRate(wanted, link.fineIndex);
    }

    if (link.autoIndex < 0) {
        if (!link.firmwareOpen) {
            link.autoStepMs = now;
            return wanted;
        }
        if (link.autoStepMs == 0) {
            link.autoStepMs = now;
            return wanted;
        }
        if (now - link.autoStepMs < kAutoBaudStepMs) return wanted;
        link.autoIndex = 0;
        link.autoStepMs = now;
        log_line("%s: nothing valid at %d baud, trying %d", link.role, wanted, kAutoBaud[0]);
        return kAutoBaud[0];
    }

    if (now - link.autoStepMs < kAutoBaudStepMs) return kAutoBaud[link.autoIndex];

    link.autoIndex++;
    link.autoStepMs = now;
    if (link.autoIndex >= static_cast<int>(sizeof(kAutoBaud) / sizeof(kAutoBaud[0]))) {
        link.autoIndex = -1;
        link.fineIndex = 0;
        link.fineStepMs = now;
        log_line("%s: no standard rate answered, sweeping %d in %.1f%% steps", link.role, wanted,
                 kFineStep * 100.0);
        return fineRate(wanted, 0);
    }
    log_line("%s: nothing valid either, trying %d (%u B read so far)", link.role,
             kAutoBaud[link.autoIndex], link.deviceRx);
    return kAutoBaud[link.autoIndex];
}

void readerMain(Link* link) {
    uint8_t buf[512];
    HANDLE event = CreateEventA(nullptr, TRUE, FALSE, nullptr);
    while (!link->stopIo.load()) {
        const HANDLE handle = copyHandle(*link);
        if (handle == INVALID_HANDLE_VALUE) {
            Sleep(20);
            continue;
        }
        OVERLAPPED ov{};
        ov.hEvent = event;
        ResetEvent(event);
        DWORD got = 0;
        if (!ReadFile(handle, buf, sizeof(buf), &got, &ov)) {
            if (GetLastError() != ERROR_IO_PENDING || !finishIo(handle, ov, got, 30)) continue;
        }
        if (link->stopIo.load() || got == 0) {
            if (got == 0) Sleep(5);
            continue;
        }
        link->deviceRx += got;
        noteFrames(*link, buf, static_cast<int>(got));
        pushRx(link->port, buf, got);
    }
    CloseHandle(event);
}

void writerMain(Link* link) {
    uint8_t buf[512];
    HANDLE event = CreateEventA(nullptr, TRUE, FALSE, nullptr);
    bool loggedStall = false;
    while (!link->stopIo.load()) {
        const int n = takeTx(link->port, buf, sizeof(buf));
        if (n <= 0) {
            Sleep(2);
            continue;
        }
        const HANDLE handle = copyHandle(*link);
        if (handle == INVALID_HANDLE_VALUE) continue;
        OVERLAPPED ov{};
        ov.hEvent = event;
        ResetEvent(event);
        DWORD wrote = 0;
        const BOOL started = WriteFile(handle, buf, static_cast<DWORD>(n), &wrote, &ov);
        if (!started && GetLastError() != ERROR_IO_PENDING) {
            if (!loggedStall) {
                log_line("%s: write failed (%lu)", link->role, GetLastError());
                loggedStall = true;
            }
            continue;
        }
        if (!started && !finishIo(handle, ov, wrote, 150)) {
            if (!loggedStall) {
                log_line("%s: port is not accepting bytes, writes are dropped", link->role);
                loggedStall = true;
            }
        }
    }
    CloseHandle(event);
}

void closeLink(Link& link) {
    link.stopIo.store(true);
    HANDLE handle = INVALID_HANDLE_VALUE;
    {
        std::lock_guard<std::mutex> lock(link.io);
        handle = link.handle;
        if (handle != INVALID_HANDLE_VALUE) CancelIoEx(handle, nullptr);
    }
    if (link.reader.joinable()) link.reader.join();
    if (link.writer.joinable()) link.writer.join();
    {
        std::lock_guard<std::mutex> lock(link.io);
        if (link.handle != INVALID_HANDLE_VALUE) {
            CloseHandle(link.handle);
            link.handle = INVALID_HANDLE_VALUE;
        }
        link.openedName.clear();
    }
    link.stopIo.store(false);
    link.appliedBaud = -1;
    link.appliedEncoding = -1;
    link.firmwareOpen = false;
    dropLock(link);
    link.tailLen = 0;
}

bool openCom(Link& link, const std::string& name) {
    const std::string path = "\\\\.\\" + name;
    HANDLE h = CreateFileA(path.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
                           FILE_FLAG_OVERLAPPED, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        const DWORD err = GetLastError();
        log_line("%s: cannot open %s (%lu)%s", link.role, name.c_str(), err,
                 err == ERROR_ACCESS_DENIED ? " - the port is in use by another program" : "");
        return false;
    }
    COMMTIMEOUTS to{};
    to.ReadIntervalTimeout = MAXDWORD;
    to.ReadTotalTimeoutMultiplier = MAXDWORD;
    to.ReadTotalTimeoutConstant = 20;
    to.WriteTotalTimeoutConstant = 200;
    to.WriteTotalTimeoutMultiplier = 0;
    SetCommTimeouts(h, &to);
    SetupComm(h, 16384, 16384);
    EscapeCommFunction(h, CLRDTR);
    EscapeCommFunction(h, CLRRTS);
    PurgeComm(h, PURGE_RXCLEAR | PURGE_TXCLEAR);

    {
        std::lock_guard<std::mutex> lock(link.io);
        link.handle = h;
        link.openedName = name;
        link.openedMs = nowMs();
    }
    PortState* state = portAt(link.port);
    const int baud = state && state->baud.load() > 0 ? static_cast<int>(state->baud.load()) : 400000;
    const int encoding = state ? static_cast<int>(state->encoding.load()) : 0;
    applyParams(link, baud, encoding);
    link.stopIo.store(false);
    link.reader = std::thread(readerMain, &link);
    link.writer = std::thread(writerMain, &link);
    log_line("%s: opened %s", link.role, name.c_str());
    return true;
}

int parseVid(const char* id) {
    if (!id) return 0;
    const char* p = std::strstr(id, "VID_");
    if (!p) p = std::strstr(id, "Vid_");
    if (!p || std::strlen(p) < 8) return 0;
    return static_cast<int>(std::strtoul(p + 4, nullptr, 16));
}

int parsePid(const char* id) {
    if (!id) return 0;
    const char* p = std::strstr(id, "PID_");
    if (!p) p = std::strstr(id, "Pid_");
    if (!p || std::strlen(p) < 8) return 0;
    return static_cast<int>(std::strtoul(p + 4, nullptr, 16));
}

std::vector<ComDev> listComs() {
    std::vector<ComDev> out;
    const GUID guid = {0x86E0D1E0, 0x8089, 0x11D0, {0x9C, 0xE4, 0x08, 0x00, 0x3E, 0x30, 0x1F, 0x73}};
    HDEVINFO info = SetupDiGetClassDevsA(&guid, nullptr, nullptr, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    if (info == INVALID_HANDLE_VALUE) return out;

    SP_DEVINFO_DATA dev{};
    dev.cbSize = sizeof(dev);
    for (DWORD i = 0; SetupDiEnumDeviceInfo(info, i, &dev); ++i) {
        char hwid[512] = {};
        SetupDiGetDeviceRegistryPropertyA(info, &dev, SPDRP_HARDWAREID, nullptr,
                                          reinterpret_cast<BYTE*>(hwid), sizeof(hwid), nullptr);
        HKEY key = SetupDiOpenDevRegKey(info, &dev, DICS_FLAG_GLOBAL, 0, DIREG_DEV, KEY_READ);
        if (key == INVALID_HANDLE_VALUE) continue;
        char name[64] = {};
        DWORD nameLen = sizeof(name);
        DWORD type = 0;
        const bool ok =
            RegQueryValueExA(key, "PortName", nullptr, &type, reinterpret_cast<BYTE*>(name), &nameLen) ==
            ERROR_SUCCESS;
        RegCloseKey(key);
        if (!ok || std::strncmp(name, "COM", 3) != 0) continue;

        char friendly[256] = {};
        SetupDiGetDeviceRegistryPropertyA(info, &dev, SPDRP_FRIENDLYNAME, nullptr,
                                          reinterpret_cast<BYTE*>(friendly), sizeof(friendly), nullptr);
        ComDev d;
        d.name = name;
        d.vid = parseVid(hwid);
        d.pid = parsePid(hwid);
        d.text = friendly[0] ? friendly : hwid;
        out.push_back(d);
    }
    SetupDiDestroyDeviceInfoList(info);
    return out;
}

bool claimedByOther(const Link& self, const std::string& name) {
    for (Link* other : g_links) {
        if (other == &self) continue;
        if (other->openedName == name) return true;
    }
    return false;
}

bool isVirtual(const ComDev& dev) {
    return dev.text.find("com0com") != std::string::npos || dev.name.rfind("CNC", 0) == 0;
}

bool belongsTo(const Link& link, const ComDev& dev) {
    if (isVirtual(dev)) return false;
    if (link.internal) return dev.vid == kEspressifVid;
    return dev.vid == kCh340Vid;
}

const ComDev* pickCandidate(const Link& link, const std::vector<ComDev>& devs,
                            const std::string& skip) {
    for (const ComDev& dev : devs) {
        if (dev.name == skip || !belongsTo(link, dev) || claimedByOther(link, dev.name)) continue;
        return &dev;
    }
    // The external slot can also host an ESP module (OpenX1 and the like)
    // whose native USB is the CRSF port. The monitor already gives the
    // internal slot priority when both RF slots are enabled.
    if (!link.internal) {
        for (const ComDev& dev : devs) {
            if (dev.name == skip || isVirtual(dev) || dev.vid != kEspressifVid ||
                claimedByOther(link, dev.name))
                continue;
            return &dev;
        }
    }
    return nullptr;
}

const ComDev* choosePort(Link& link, const std::vector<ComDev>& devs) {
    if (const ComDev* dev = pickCandidate(link, devs, link.rejected)) return dev;
    if (link.rejected.empty()) return nullptr;
    // Nothing but the passed-over port is left, so give it another chance:
    // its module may have been plugged in since.
    link.rejected.clear();
    return pickCandidate(link, devs, {});
}

void openWhenAvailable(Link& link) {
    if (link.handle != INVALID_HANDLE_VALUE) return;
    const uint64_t now = nowMs();
    if (now - link.lastOpenMs < 1000) return;
    link.lastOpenMs = now;

    if (!link.forced.empty()) {
        if (!claimedByOther(link, link.forced)) openCom(link, link.forced);
        return;
    }

    const std::vector<ComDev> devs = listComs();
    const ComDev* chosen = choosePort(link, devs);
    if (!chosen) return;
    link.espressifDev = chosen->vid == kEspressifVid;
    log_line("%s: candidate %s %04x:%04x %s", link.role, chosen->name.c_str(), chosen->vid,
             chosen->pid, chosen->text.c_str());
    openCom(link, chosen->name);
}

bool openedPort(Link& link, std::string& name) {
    std::lock_guard<std::mutex> lock(link.io);
    if (link.handle == INVALID_HANDLE_VALUE) return false;
    name = link.openedName;
    return true;
}

void followBestPort(Link& link) {
    if (!link.forced.empty()) return;
    std::string opened;
    if (!openedPort(link, opened)) return;

    const std::vector<ComDev> devs = listComs();
    bool stillThere = false;
    for (const ComDev& dev : devs) {
        if (dev.name == opened) stillThere = true;
    }
    const ComDev* chosen = choosePort(link, devs);
    if (chosen && chosen->name == opened && stillThere) return;
    log_line("%s: leaving %s, the module port is %s", link.role, opened.c_str(),
             chosen ? chosen->name.c_str() : "gone");
    closeLink(link);
}

// A port that opens but never sends a single byte is not the module, for
// example an idle CH340 adapter sitting on the external slot while the
// module's own USB port carries the CRSF link. Switch to the other
// candidate instead of sweeping baud rates on the silent one.
bool switchSilentPort(Link& link) {
    if (!link.forced.empty() || link.handle == INVALID_HANDLE_VALUE) return false;
    if (!link.firmwareOpen || link.crsfSeen || link.deviceRx != 0) return false;
    if (link.openedMs == 0 || nowMs() - link.openedMs < kSilentSwapMs) return false;

    const std::vector<ComDev> devs = listComs();
    std::string opened;
    if (!openedPort(link, opened)) return false;
    const ComDev* other = pickCandidate(link, devs, opened);
    if (!other) return false;
    log_line("%s: %s sent nothing, trying %s", link.role, opened.c_str(), other->name.c_str());
    link.rejected = opened;
    closeLink(link);
    return true;
}

void monitorInactive(Link& link) {
    discardTx(link.port);
    if (link.handle != INVALID_HANDLE_VALUE) {
        log_line("%s: closed, the model uses the other slot (%u B read)", link.role, link.deviceRx);
        closeLink(link);
    }
}

void monitorActive(Link& link) {
    if (link.handle == INVALID_HANDLE_VALUE) {
        discardTx(link.port);
        openWhenAvailable(link);
        return;
    }
    followBestPort(link);
    if (link.handle == INVALID_HANDLE_VALUE) return;

    PortState* p = portAt(link.port);
    const int wantedRaw = p ? static_cast<int>(p->baud.load()) : 0;

    if (link.crsfSeen && wantedRaw > 0 && link.lockedWanted != 0 && wantedRaw != link.lockedWanted) {
        log_line("%s: firmware now asks for %d baud, probing again", link.role, wantedRaw);
        dropLock(link);
    }
    if (!link.crsfSeen) link.lockedWanted = 0;
    else if (link.lockedWanted == 0 && wantedRaw > 0) link.lockedWanted = wantedRaw;

    const int wanted = resolveBaud(link, wantedRaw);
    const int encoding = p ? static_cast<int>(p->encoding.load()) : 0;

    if (link.crsfSeen && link.lastValidMs != 0 &&
        nowMs() - link.lastValidMs > static_cast<uint64_t>(kCrsfLockTimeoutMs)) {
        log_line("%s: nothing valid for %d ms at %d baud, probing again", link.role,
                 kCrsfLockTimeoutMs, link.appliedBaud);
        dropLock(link);
    }

    if (wanted > 0 && (wanted != link.appliedBaud || encoding != link.appliedEncoding)) {
        applyParams(link, wanted, encoding);
    }

    const bool firmwareOpen = p && p->open.load();
    if (firmwareOpen != link.firmwareOpen) {
        link.firmwareOpen = firmwareOpen;
        log_line("%s: firmware module port %s%s", link.role, firmwareOpen ? "opened" : "closed",
                 firmwareOpen ? "" : "");
    }

    if (firmwareOpen) {
        if (!link.internal && !link.crsfSeen &&
            simu::externalModuleType() == kModuleCrossfire) {
            sendPing(link);
        }
        const uint64_t now = nowMs();
        if (now - link.lastStatusMs >= kStatusMs) {
            link.lastStatusMs = now;
            log_line("%s: tx %u B rx %u B dropped %u B, port %d baud, device %s", link.role,
                     p->txBytes.load(), p->rxBytes.load(), p->dropped.load(), link.appliedBaud,
                     link.openedName.c_str());
        }
    }

    if (switchSilentPort(link)) {
        openWhenAvailable(link);
        return;
    }

    char line[256];
    std::snprintf(line, sizeof(line), "%s  %s  %d baud  tx %u  rx %u", link.role,
                  link.openedName.c_str(), link.appliedBaud, p ? p->txBytes.load() : 0,
                  p ? p->rxBytes.load() : 0);
    setStatus(line);
}

void monitorMain() {
    bool announcedIdle = false;
    while (!g_quit.load()) {
        const bool up = simu::running();
        const int internalType = up ? simu::internalModuleType() : 0;
        const int externalType = up ? simu::externalModuleType() : 0;
        Link* active = internalType != 0 ? &g_internal : externalType != 0 ? &g_external : nullptr;

        if (active != g_active) {
            g_active = active;
            announcedIdle = false;
            if (active) active->lastOpenMs = 0;
            log_line("module: %s (internal type %d, external type %d)",
                     active ? active->role : "no module slot is enabled", internalType, externalType);
            if (!active) setStatus("module: no slot enabled");
        } else if (up && !active && !announcedIdle) {
            announcedIdle = true;
            log_line("module: no slot is enabled. Set Internal RF to CRSF (or External RF) "
                     "and the COM port for that slot opens.");
            setStatus("module: off  (model -> Internal RF -> CRSF)");
        }
        for (Link* link : g_links) link->active = (link == active);

        for (Link* link : g_links) {
            if (link == active) continue;
            monitorInactive(*link);
        }
        if (active) monitorActive(*active);
        Sleep(500);
    }
}

}  // namespace

namespace module_serial {

void setForcedPort(bool internal, const std::string& com) {
    (internal ? g_internal : g_external).forced = com;
}

void init() {
    g_internal.port = 0;
    g_internal.role = "internal slot";
    g_internal.internal = true;
    g_external.port = 1;
    g_external.role = "external slot";
    g_external.internal = false;

    static const edgetxAndroidSerialSink sink = {sinkStart, sinkStop, sinkBaud, sinkSend};
    edgetxAndroidSetAuxSerialSink(&sink);
    log_line("module serial bridge installed (AUX1 internal, AUX2 external)");
    g_quit = false;
    g_monitor = std::thread(monitorMain);
}

void shutdown() {
    g_quit = true;
    if (g_monitor.joinable()) g_monitor.join();
    closeLink(g_internal);
    closeLink(g_external);
}

std::string status() {
    std::lock_guard<std::mutex> lock(g_statusMutex);
    return g_status;
}

std::mutex g_badgeMu;
std::string g_badgeCache = "CRSF 未连接";

std::string linkBadge() {
    auto nameOf = [](Link& link, bool& waited) -> std::string {
        std::unique_lock<std::mutex> lock(link.io, std::try_to_lock);
        if (!lock.owns_lock()) {
            waited = false;
            return {};
        }
        if (link.handle == INVALID_HANDLE_VALUE) return {};
        return link.openedName;
    };
    bool waited = true;
    std::string name = nameOf(g_internal, waited);
    if (!waited) {
        std::lock_guard<std::mutex> lock(g_badgeMu);
        return g_badgeCache;
    }
    if (name.empty()) name = nameOf(g_external, waited);
    if (!waited) {
        std::lock_guard<std::mutex> lock(g_badgeMu);
        return g_badgeCache;
    }
    std::string badge = name.empty() ? "CRSF 未连接" : std::string("CRSF ") + name;
    std::lock_guard<std::mutex> lock(g_badgeMu);
    g_badgeCache = badge;
    return badge;
}

}  // namespace module_serial
