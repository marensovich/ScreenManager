#include "log.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <ctime>
#include <mutex>

namespace td::log {

namespace {
std::mutex g_mu;
std::FILE* g_file = nullptr;
std::filesystem::path g_dir;
std::string g_base;
size_t g_max_bytes = 1024 * 1024;
int g_max_files = 5;
size_t g_written = 0;
std::atomic<Level> g_level{Level::Warn};
std::atomic<bool> g_stderr{false};

std::filesystem::path file_n(int n) {
    return g_dir / (n == 0 ? g_base + ".log" : g_base + "." + std::to_string(n) + ".log");
}

void open_current() {
    std::error_code ec;
    std::filesystem::create_directories(g_dir, ec);
    g_file = std::fopen(file_n(0).string().c_str(), "ab");
    g_written = 0;
    if (g_file) {
        std::fseek(g_file, 0, SEEK_END);
        g_written = size_t(std::ftell(g_file));
    }
}

void rotate() {
    if (g_file) std::fclose(g_file);
    g_file = nullptr;
    std::error_code ec;
    std::filesystem::remove(file_n(g_max_files - 1), ec);
    for (int i = g_max_files - 2; i >= 0; --i) std::filesystem::rename(file_n(i), file_n(i + 1), ec);
    open_current();
}

const char* tag(Level l) {
    switch (l) {
        case Level::Debug: return "D";
        case Level::Info: return "I";
        case Level::Warn: return "W";
        case Level::Error: return "E";
        default: return "?";
    }
}
}  // namespace

Level parse_level(const std::string& s) {
    if (s == "debug") return Level::Debug;
    if (s == "info") return Level::Info;
    if (s == "error") return Level::Error;
    if (s == "off") return Level::Off;
    return Level::Warn;
}

void init(const std::filesystem::path& dir, const std::string& base, Level level, size_t max_bytes, int max_files) {
    std::lock_guard lk(g_mu);
    if (g_file) std::fclose(g_file);
    g_dir = dir;
    g_base = base;
    g_max_bytes = max_bytes;
    g_max_files = max_files < 1 ? 1 : max_files;
    g_level = level;
    open_current();
}

void set_level(Level l) { g_level = l; }
Level level() { return g_level; }
void also_stderr(bool on) { g_stderr = on; }
std::filesystem::path directory() { return g_dir; }

void flush() {
    std::lock_guard lk(g_mu);
    if (g_file) std::fflush(g_file);
}

void write(Level l, const char* fmt, ...) {
    if (l < g_level.load()) return;
    char msg[2048];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);

    auto now = std::chrono::system_clock::now();
    auto t = std::chrono::system_clock::to_time_t(now);
    auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()).count() % 1000;
    std::tm tm{};
#if defined(_WIN32)
    localtime_s(&tm, &t);
#else
    localtime_r(&t, &tm);
#endif
    char line[2200];
    int n = std::snprintf(line, sizeof line, "%04d-%02d-%02d %02d:%02d:%02d.%03d %s %s\n", tm.tm_year + 1900,
                          tm.tm_mon + 1, tm.tm_mday, tm.tm_hour, tm.tm_min, tm.tm_sec, int(ms), tag(l), msg);
    if (n < 0) return;
    size_t len = size_t(n) < sizeof line ? size_t(n) : sizeof line - 1;

    std::lock_guard lk(g_mu);
    if (g_stderr) std::fwrite(line, 1, len, stderr);
    if (!g_file) return;
    if (g_written + len > g_max_bytes) rotate();
    if (!g_file) return;
    std::fwrite(line, 1, len, g_file);
    g_written += len;
    // warnings/errors hit the disk at once; chatty levels at most once a second (a killed process loses ≤1 s)
    static std::chrono::steady_clock::time_point last_flush;
    auto mono = std::chrono::steady_clock::now();
    if (l >= Level::Warn || mono - last_flush > std::chrono::seconds(1)) {
        std::fflush(g_file);
        last_flush = mono;
    }
}

}  // namespace td::log
