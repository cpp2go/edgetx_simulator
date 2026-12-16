#include "log.h"

#include <cstdarg>
#include <cstdio>
#include <io.h>
#include <mutex>
#include <string>

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

namespace {

std::mutex g_lock;
FILE* g_file = nullptr;

}  // namespace

void log_set_file(const char* path) {
    std::lock_guard<std::mutex> lock(g_lock);
    if (g_file) {
        std::fclose(g_file);
        g_file = nullptr;
    }
    if (path && path[0]) g_file = std::fopen(path, "a");
}

void log_line(const char* fmt, ...) {
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);

    std::lock_guard<std::mutex> lock(g_lock);
    // No console when the log window is hidden. Skip stderr so those writes
    // are not lost into a detached handle.
    int fd = _fileno(stderr);
    HANDLE console = fd >= 0 ? reinterpret_cast<HANDLE>(_get_osfhandle(fd)) : INVALID_HANDLE_VALUE;
    DWORD mode = 0;
    int wide = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, buf, -1, nullptr, 0);
    if (console != INVALID_HANDLE_VALUE && GetConsoleMode(console, &mode) && wide > 1) {
        std::wstring line(static_cast<size_t>(wide), L'\0');
        MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, buf, -1, line.data(), wide);
        DWORD wrote = 0;
        WriteConsoleW(console, line.c_str(), static_cast<DWORD>(wide - 1), &wrote, nullptr);
        WriteConsoleW(console, L"\r\n", 2, &wrote, nullptr);
    } else if (GetConsoleWindow()) {
        std::fputs(buf, stderr);
        std::fputc('\n', stderr);
        std::fflush(stderr);
    }
    if (g_file) {
        std::fputs(buf, g_file);
        std::fputc('\n', g_file);
        std::fflush(g_file);
    }
}
