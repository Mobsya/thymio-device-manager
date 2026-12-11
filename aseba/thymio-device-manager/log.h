#pragma once
#include <fmt/format.h>
#include <spdlog/spdlog.h>
#include <iterator>
#include <utility>

namespace mobsya {

#if WIN32
extern std::string get_last_win32_error_string();
#endif

extern std::shared_ptr<spdlog::logger> logger;
extern std::string log_filename(const char* path);
template <typename... Args>
void log(spdlog::level::level_enum level, const char* file, int line, fmt::format_string<Args...> message,
         Args&&... args) {
    if(!logger->should_log(level))
        return;
    fmt::memory_buffer buffer;
    auto out = std::back_inserter(buffer);
    fmt::format_to(out, "{}@L{}:\t", log_filename(file), line);
    fmt::format_to(out, message, std::forward<Args>(args)...);
    logger->log(level, spdlog::string_view_t(buffer.data(), buffer.size()));
}

void setLogLevel(spdlog::level::level_enum level);

}  // namespace mobsya
#define _mobsya_CONCAT2(A, B) A##B
#define _mobsya_CONCAT(A, B) _mobsya_CONCAT2(A, B)
#define _mobsya_STR2(x) #x
#define _mobsya_STR(x) _mobsya_STR2(x)

#ifdef _MSC_VER
#    define mLogTrace(...) mobsya::log(spdlog::level::trace, __FILE__, __LINE__, __VA_ARGS__)
#    define mLogDebug(...) mobsya::log(spdlog::level::debug, __FILE__, __LINE__, __VA_ARGS__)
#    define mLogInfo(...) mobsya::log(spdlog::level::info, __FILE__, __LINE__, __VA_ARGS__)
#    define mLogWarn(...) mobsya::log(spdlog::level::warn, __FILE__, __LINE__, __VA_ARGS__)
#    define mLogError(...) mobsya::log(spdlog::level::err, __FILE__, __LINE__, __VA_ARGS__)
#    define mLogCritical(...) mobsya::log(spdlog::level::critical, __FILE__, __LINE__, __VA_ARGS__)
#else
#    define mLogTrace(...) mobsya::log(spdlog::level::trace, __FILE__, __LINE__, ##__VA_ARGS__)
#    define mLogDebug(...) mobsya::log(spdlog::level::debug, __FILE__, __LINE__, ##__VA_ARGS__)
#    define mLogInfo(...) mobsya::log(spdlog::level::info, __FILE__, __LINE__, ##__VA_ARGS__)
#    define mLogWarn(...) mobsya::log(spdlog::level::warn, __FILE__, __LINE__, ##__VA_ARGS__)
#    define mLogError(...) mobsya::log(spdlog::level::err, __FILE__, __LINE__, ##__VA_ARGS__)
#    define mLogCritical(...) mobsya::log(spdlog::level::critical, __FILE__, __LINE__, ##__VA_ARGS__)
#endif
