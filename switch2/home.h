// SPDX-License-Identifier: GPL-2.0-only
// Where everything of this port is on the SD card. The program alone in the
// switch folder keeps its game, saves and settings in /rb3-game. In a folder
// of its own it keeps them beside itself, as every version before 0.28.0 did.
#pragma once
#include <filesystem>
#include <string>
#include <system_error>

namespace band3::nx2 {
struct Home {
    std::filesystem::path folder;
    std::string moved;   // what came along from an older folder, for the log
};
// exe: the NRO's path, or empty when the loader did not tell it.
inline Home FindHome(const std::filesystem::path& exe,const std::filesystem::path& card="sdmc:/"){
    namespace fs=std::filesystem;
    std::error_code ec;
    const auto there=[](const fs::path& p){std::error_code quiet;return fs::exists(p,quiet);};
    const fs::path home=card/"rb3-game",apps=card/"switch",beside=exe.parent_path();
    const bool alone=exe.empty() || beside==apps || beside==card;
    if(!alone && (there(beside/"game") || there(beside/"saves") || !there(home)))return {beside,{}};
    if(alone && !there(home/"game") && !there(home/"saves")){
        // Folders are renamed and not copied, so this takes no time or space.
        for(const char* older:{"rb3nx2","bandswitch","slopband3"}){
            const auto from=apps/older;
            if(!there(from/"game") && !there(from/"saves"))continue;
            fs::create_directories(home,ec);
            Home out{home,{}};
            for(const char* name:{"game","saves","songs","nx2.toml"}){
                if(!there(from/name) || there(home/name))continue;
                fs::rename(from/name,home/name,ec);
                if(ec && !out.moved.size())return {from,{}};   // the card refused: use them where they are
                if(!ec)out.moved+=(out.moved.empty()?std::string(older)+": ":", ")+std::string(name);
            }
            return out;
        }
    }
    fs::create_directories(home,ec);
    return {home,{}};
}
}
