// Tiny thread-safe logger with rotation (ТЗ: warnings+errors by default, 5 files × 1 MB).
#pragma once

#include <cstdarg>
#include <filesystem>
#include <string>

namespace td::log {

enum class Level { Debug = 0, Info = 1, Warn = 2, Error = 3, Off = 4 };

Level parse_level(const std::string& s);
void init(const std::filesystem::path& dir, const std::string& base_name, Level level,
          size_t max_bytes = 1024 * 1024, int max_files = 5);
void set_level(Level l);
Level level();
void also_stderr(bool on);
void write(Level l, const char* fmt, ...)
#if defined(__GNUC__)
    __attribute__((format(printf, 2, 3)))
#endif
    ;
std::filesystem::path directory();
void flush();

}  // namespace td::log

#define TD_LOGD(...) ::td::log::write(::td::log::Level::Debug, __VA_ARGS__)
#define TD_LOGI(...) ::td::log::write(::td::log::Level::Info, __VA_ARGS__)
#define TD_LOGW(...) ::td::log::write(::td::log::Level::Warn, __VA_ARGS__)
#define TD_LOGE(...) ::td::log::write(::td::log::Level::Error, __VA_ARGS__)
