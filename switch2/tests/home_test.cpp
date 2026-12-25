// SPDX-License-Identifier: GPL-2.0-only
// Which folder of the SD card the program uses, and what it brings along.
#include "home.h"
#include <cassert>
#include <chrono>
#include <fstream>
#include <iostream>
namespace fs=std::filesystem;
using band3::nx2::FindHome;
static void put(const fs::path& p,const char* text){fs::create_directories(p.parent_path());std::ofstream(p)<<text;}
static std::string get(const fs::path& p){std::string s;std::ifstream(p)>>s;return s;}
int main(int argc,char** argv){
    const fs::path base=(argc>1?fs::path(argv[1]):fs::temp_directory_path())/
        ("home-test-"+std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    int n=0;
    const auto card=[&]{const auto c=base/std::to_string(n++);fs::create_directories(c/"switch");return c;};
    {   // a clean card: the folder is made, so that it is there to paste into
        const auto c=card();
        const auto h=FindHome(c/"switch/rb3nx2.nro",c);
        assert(h.folder==c/"rb3-game" && h.moved.empty() && fs::is_directory(h.folder));
        assert(FindHome({},c).folder==c/"rb3-game");
        assert(FindHome(c/"rb3nx2.nro",c).folder==c/"rb3-game");
    }
    for(const char* older:{"rb3nx2","bandswitch","slopband3"}){   // an older install moves along, once
        const auto c=card();const auto old=c/"switch"/older;
        put(old/"game/default.xex","xex");put(old/"saves/a","score");put(old/"nx2.toml","set");put(old/"rb3nx2.nro","nro");
        const auto h=FindHome(c/"switch/rb3nx2.nro",c);
        assert(h.folder==c/"rb3-game" && h.moved==std::string(older)+": game, saves, nx2.toml");
        assert(get(h.folder/"game/default.xex")=="xex" && get(h.folder/"saves/a")=="score" && get(h.folder/"nx2.toml")=="set");
        assert(!fs::exists(old/"game") && fs::exists(old/"rb3nx2.nro"));
        assert(FindHome(c/"switch/rb3nx2.nro",c).moved.empty());
        assert(FindHome(old/"rb3nx2.nro",c).folder==c/"rb3-game");   // the old entry finds the game too
    }
    {   // what is in /rb3-game already is never touched
        const auto c=card();
        put(c/"rb3-game/saves/a","new");put(c/"switch/rb3nx2/saves/a","old");put(c/"switch/rb3nx2/game/default.xex","xex");
        const auto h=FindHome(c/"switch/rb3nx2.nro",c);
        assert(h.folder==c/"rb3-game" && h.moved.empty() && get(h.folder/"saves/a")=="new");
        assert(get(c/"switch/rb3nx2/saves/a")=="old");
    }
    {   // in a folder of its own: beside the program, as before
        const auto c=card();
        assert(FindHome(c/"switch/my games/rb3nx2.nro",c).folder==c/"switch/my games");
        assert(!fs::exists(c/"rb3-game"));
        put(c/"switch/rb3nx2/game/default.xex","xex");fs::create_directories(c/"rb3-game");
        assert(FindHome(c/"switch/rb3nx2/rb3nx2.nro",c).folder==c/"switch/rb3nx2");
    }
    // the console's own spelling
    assert(fs::path("sdmc:/switch/rb3nx2.nro").parent_path()==fs::path("sdmc:/")/"switch");
    fs::remove_all(base);
    std::cout<<"PASS the program's folder on a clean card, after an update and in a folder of its own\n";
}
