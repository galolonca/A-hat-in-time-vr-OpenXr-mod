#pragma once

#include <string>

namespace HatVR {

enum class LogLevel {
    Debug,
    Info,
    Warn,
    Error,
};

void InitLogger(const std::wstring& exeDir);
void ShutdownLogger();
void Log(LogLevel level, const char* fmt, ...);

#define LOG_DBG(...)  ::HatVR::Log(::HatVR::LogLevel::Debug, __VA_ARGS__)
#define LOG_INFO(...) ::HatVR::Log(::HatVR::LogLevel::Info,  __VA_ARGS__)
#define LOG_WARN(...) ::HatVR::Log(::HatVR::LogLevel::Warn,  __VA_ARGS__)
#define LOG_ERR(...)  ::HatVR::Log(::HatVR::LogLevel::Error, __VA_ARGS__)

} // namespace HatVR
