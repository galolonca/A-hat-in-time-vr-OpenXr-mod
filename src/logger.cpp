#include "logger.h"

#include <Windows.h>
#include <cstdarg>
#include <cstdio>
#include <mutex>

namespace HatVR {

namespace {
std::mutex g_logMutex;
FILE* g_logFile = nullptr;
bool g_initialized = false;

const char* LevelToStr(LogLevel level) {
    switch (level) {
    case LogLevel::Debug: return "DBG";
    case LogLevel::Info:  return "INF";
    case LogLevel::Warn:  return "WRN";
    case LogLevel::Error: return "ERR";
    default:              return "???";
    }
}
} // namespace

void InitLogger(const std::wstring& exeDir) {
    std::lock_guard<std::mutex> lock(g_logMutex);
    if (g_initialized) {
        return;
    }
    std::wstring path = exeDir;
    if (!path.empty() && path.back() != L'\\' && path.back() != L'/') {
        path.push_back(L'\\');
    }
    path += L"HatInTimeVR.log";

    _wfopen_s(&g_logFile, path.c_str(), L"w");
    g_initialized = true;

    if (g_logFile) {
        SYSTEMTIME st{};
        GetLocalTime(&st);
        std::fprintf(g_logFile,
            "[%04u-%02u-%02u %02u:%02u:%02u.%03u][T%lu][INF] === HatInTimeVR log started ===\n",
            st.wYear, st.wMonth, st.wDay,
            st.wHour, st.wMinute, st.wSecond, st.wMilliseconds,
            GetCurrentThreadId());
        std::fflush(g_logFile);
    }
}

void ShutdownLogger() {
    std::lock_guard<std::mutex> lock(g_logMutex);
    if (g_logFile) {
        std::fflush(g_logFile);
        std::fclose(g_logFile);
        g_logFile = nullptr;
    }
    g_initialized = false;
}

void Log(LogLevel level, const char* fmt, ...) {
    char msg[2048];
    va_list args;
    va_start(args, fmt);
    std::vsnprintf(msg, sizeof(msg), fmt, args);
    va_end(args);

    SYSTEMTIME st{};
    GetLocalTime(&st);

    char line[2304];
    std::snprintf(line, sizeof(line),
        "[%02u:%02u:%02u.%03u][T%lu][%s] %s\n",
        st.wHour, st.wMinute, st.wSecond, st.wMilliseconds,
        GetCurrentThreadId(),
        LevelToStr(level),
        msg);

    OutputDebugStringA(line);

    std::lock_guard<std::mutex> lock(g_logMutex);
    if (g_logFile) {
        std::fputs(line, g_logFile);
        std::fflush(g_logFile);
    }
}

} // namespace HatVR
