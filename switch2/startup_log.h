// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include <atomic>
#include <cerrno>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>
#include <string_view>
#include <utility>
namespace band3::nx2 {
// Shared across the launcher and private module. Open, flush and close at
// each checkpoint so a failure in the guest does not lose buffered lines.
// The audio workers can report beside the title.
inline std::mutex startupLogGate;
// Lines a playing scene leaves for the writer thread. A card write can take
// longer than a picture, so the title only queues them.
inline std::mutex startupLogQueue;
inline std::string startupLogPending;
inline std::atomic<void(*)()> startupLogWake{};
struct StartupLog {
    std::filesystem::path path;
    int error=0;
    bool last_ok=false;
    std::string location() const {
        auto p=path.generic_u8string();
        return {p.begin(),p.end()};
    }
    bool note(std::string_view line){
        if(path.empty())return false;
        std::lock_guard lock(startupLogGate);
        // Queued lines are older. Keep the order.
        std::string before;
        {
            std::lock_guard queue(startupLogQueue);
            before.swap(startupLogPending);
        }
        if(line.empty() && before.empty())return last_ok;
        errno=0;
        std::ofstream file(path,std::ios::app|std::ios::binary);
        if(file){
            file.write(before.data(),std::streamsize(before.size()));
            if(!line.empty()){
                file.write(line.data(),std::streamsize(line.size()));
                file.put('\n');
            }
            file.flush();
            file.close();
        }
        last_ok=bool(file);
        error=last_ok?0:(errno?errno:EIO);
        return last_ok;
    }
    // Write what later() has queued.
    bool flush(){return note({});}
    // For reports from a running scene. Written at once without a writer.
    void later(std::string_view line){
        const auto wake=startupLogWake.load(std::memory_order_acquire);
        if(!wake){note(line);return;}
        {
            std::lock_guard queue(startupLogQueue);
            if(startupLogPending.size()>256*1024)return;
            startupLogPending.append(line).push_back('\n');
        }
        wake();
    }
    void begin(const std::filesystem::path& app,bool linked){
        path=app/"nx2-startup.log";
        note(linked?"\nNX2 0.26.1 | Private ARM64 game module linked":
                    "\nNX2 0.26.1 | Launcher only. Game module absent");
    }
    std::string status() const {
        if(path.empty())return {};
        if(last_ok)return "Log saved   "+location();
        return "Log write failed ("+std::to_string(error)+")   "+location();
    }
};
inline StartupLog startupLog;
}
