// SPDX-License-Identifier: BSD-3-Clause
// NX2 adaptation of ReXGlue 0.10.1 src/core/logging.cpp, Tom Clay 2026.
// ReXGlue terms are in ../vendor/rexglue/LICENSE. The spdlog implementation
// headers are supplied with the external SDK (MIT, Gabi Melman & contributors).
// Include in a single translation unit. Do not also link a desktop spdlog.
#if !defined(SPDLOG_COMPILED_LIB) || !defined(SPDLOG_FMT_EXTERNAL) || !defined(FMT_HEADER_ONLY)
#error "Use -DSPDLOG_COMPILED_LIB -DSPDLOG_FMT_EXTERNAL -DFMT_HEADER_ONLY"
#endif

#include <rex/logging/types.h>
#include <spdlog/common-inl.h>
#include <spdlog/details/log_msg-inl.h>
#include <spdlog/details/log_msg_buffer-inl.h>
#include <spdlog/details/backtracer-inl.h>
#include <spdlog/sinks/sink-inl.h>
#include <spdlog/pattern_formatter-inl.h>
#include <spdlog/logger-inl.h>
#include <spdlog/sinks/stdout_sinks-inl.h>

#ifdef __SWITCH2__
extern "C" {
#include <switch/kernel/svc.h>
}
#include <cstdio>
#include <ctime>

// devkitA64's C library lacks the desktop timezone and process helpers used
// in spdlog/details/os-inl.h. Supply the OS calls used by this synchronous sink.
namespace spdlog::details::os {
log_clock::time_point now() noexcept {return log_clock::now();}
std::tm localtime(const std::time_t& seconds) noexcept {
    std::tm result{};
    ::localtime_r(&seconds,&result);
    return result;
}
std::tm gmtime(const std::time_t& seconds) noexcept {
    std::tm result{};
    ::gmtime_r(&seconds,&result);
    return result;
}
int utc_minutes_offset(const std::tm& local){
    using namespace std::chrono;
    auto copy=local;
    auto stamp=std::mktime(&copy);
    if(stamp==std::time_t(-1))return 0;
    auto utc=spdlog::details::os::gmtime(stamp);
    auto as_minutes=[](const std::tm& tm){
        auto day=sys_days{year(tm.tm_year+1900)/unsigned(tm.tm_mon+1)/unsigned(tm.tm_mday)};
        return floor<minutes>(day)+hours(tm.tm_hour)+minutes(tm.tm_min);
    };
    return static_cast<int>((as_minutes(local)-as_minutes(utc)).count());
}
size_t thread_id() noexcept {
    static thread_local const auto id=[](){
        u64 value{};
        return svcGetThreadId(&value,CUR_THREAD_HANDLE)==0?size_t(value):size_t(0);
    }();
    return id;
}
int pid() noexcept {
    u64 value{};
    return svcGetProcessId(&value,CUR_PROCESS_HANDLE)==0?static_cast<int>(value):-1;
}
bool fwrite_bytes(const void* bytes,size_t n,std::FILE* stream){
    return n==0 || std::fwrite(bytes,1,n,stream)==n;
}
}  // namespace spdlog::details::os
#else
#include <spdlog/details/os-inl.h>
#endif

namespace rex {
namespace {
struct Categories {
    std::mutex guard;
    std::vector<std::shared_ptr<spdlog::logger>> entries;
    std::shared_ptr<spdlog::sinks::stderr_sink_mt> sink=
        std::make_shared<spdlog::sinks::stderr_sink_mt>();
    Categories(){sink->set_pattern("[%n] [%l] %v");}
};
Categories& categories(){
    static Categories instance;
    return instance;
}
}

LogCategoryId RegisterLogCategory(const char* name){
    auto& state=categories();
    std::lock_guard lock(state.guard);
    if(!name || !name[0])name="guest";
    for(size_t i=0;i<state.entries.size();++i)
        if(state.entries[i]->name()==name)return LogCategoryId{static_cast<uint16_t>(i)};
    if(state.entries.size()>=UINT16_MAX)throw std::length_error("Log category table full");
    auto id=static_cast<uint16_t>(state.entries.size());
    auto logger=std::make_shared<spdlog::logger>(name,state.sink);
    logger->set_level(kDefaultLogLevel);
    logger->flush_on(spdlog::level::warn);
    state.entries.push_back(std::move(logger));
    return LogCategoryId{id};
}

spdlog::logger* GetLoggerRaw(LogCategoryId id){
    auto& state=categories();
    std::lock_guard lock(state.guard);
    return id.id<state.entries.size()?state.entries[id.id].get():nullptr;
}
}  // namespace rex
