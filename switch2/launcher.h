// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include <filesystem>
#include <vector>
#include "screen.h"
#include "library.h"
#include "install.h"
#include "audio_service.h"
#include "rexthread/library_worker.h"
#include "pads.h"
#include "src/Launcher/ui/hub_model.h"
#include "src/Launcher/ui/motion.h"
#include "src/Launcher/game_data_check.h"

namespace band3::nx2 {
class Launcher {
public:
    enum class Page { Hub, Files, Preferences, Controllers, Songs, Install, Controls };
    explicit Launcher(std::filesystem::path dir);
    bool Handle(launcher::ui::Action action, double time);
    bool Pending() const {return pending;}
    void StartPending();
    void Paint(const Canvas& screen, double now, bool docked, double fps, unsigned hz=0);
    Page Current() const {return active;}
    int Volume() const {return volume;}
    bool FastMenus() const {return fast_menus;}
    bool TapStrum() const {return tap_strum;}
    bool Microphone() const {return microphone;}
    std::string_view KindWord() const;
    int Instrument(int seat) const {return instruments.at(seat);}
    const ControlMap& Controls(int player) const;
    bool Listening() const {return listen!=Listen::Off;}
    void Suspend(){audio_service.Stop();}
    bool Scanning() const {return worker.Busy();}
    bool Installing() const {return installer.Running();}
    bool FilesPresent() const {return data.ok;}
    const std::filesystem::path& GameRoot() const {return root;}
    void Refresh();
private:
    std::filesystem::path base,root;
    std::vector<std::filesystem::path> matches;
    size_t match=0;
    launcher::GameDataCheck data;
    AudioService audio_service;
    Library library;
    LibraryWorker worker;
    InstallFiles sources;
    InstallWorker installer;
    bool installed=false,stopping=false;
    bool askDelete=false;
    uint64_t discBytes=0,zipBytes=0;       // what is left to delete after an install
    double installStart=-1;
    std::vector<launcher::ui::HubEntry> menu;
    launcher::ui::Glide glide;
    Page active=Page::Hub;
    size_t kindWord=0;
    std::array<float,5> glow{};   // brightness of the frets in the picture
    double lastPaint=-1;
    int row=0,option=0,song=0,volume=85,seat=0;
    std::array<int,4> instruments{1,1,1,1};
    // Each player's controls for each instrument, and a USB guitar's.
    std::array<std::array<ControlMap,3>,4> controls;
    ControlMap usbControls;
    int part=0;
    // Waiting for a button: first for all to be let go, then for one press,
    // then for that one to be let go as well.
    enum class Listen {Off,Ready,Press,Release} listen=Listen::Off;
    double listenEnd=0;
    bool unsaved=false;     // changed controls
    bool show_fps=false,checked_sizes=false,fast_menus=true,tap_strum=true,microphone=false;
    bool exists[5]{};
    std::string message;
    std::string image_status;
    bool image_ready=false,pending=false;
    void queueStart();
    void selectFolder();
    bool persist();
    ControlMap& controlsOf(int player);
    void sendControls();
    void listenForButton(double now);
    void open(Page to);
    void startInstall();
    void finishInstall();
    void deleteSources(bool both);
    void header(const Canvas&,const char* title);
    void loading(const Canvas&,double);
    void kind(const Canvas&);
    void home(const Canvas&,double);
    void files(const Canvas&);
    void install(const Canvas&,double);
    void settings(const Canvas&,double);
    void devices(const Canvas&);
    void songs(const Canvas&);
    void remap(const Canvas&,double);
};
}
