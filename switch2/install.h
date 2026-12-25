// SPDX-License-Identifier: GPL-2.0-only
// Makes the game folder on the console, from the player's own disc image and
// the Deluxe ZIP. tools/prepare_assets.py does the same on a PC.
#pragma once
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>

namespace band3::nx2 {
// What the launcher found beside its own NRO. A problem is a sentence for the
// player. Without a file and without a problem there was nothing to look at.
struct InstallFiles {
    std::filesystem::path iso,zip;
    std::string isoProblem,zipProblem;
    uint64_t bytes=0;               // size of the finished game folder
    std::optional<uint64_t> free;   // on the card, when it can be told
    bool ready() const {return !iso.empty() && !zip.empty() && isoProblem.empty() && zipProblem.empty();}
};
// Reads directory tables and the start of both programs, so it is quick.
InstallFiles FindInstallFiles(const std::filesystem::path& folder);

// The one default.xex that the compiled game matches. Zero means any TU5 one.
struct InstallProgram {
    uint64_t size=0,fingerprint=0;
};
struct InstallStatus {
    uint64_t done=0,total=0;        // bytes
    uint64_t copied=0;              // without files that were already there
    std::string file;
};
struct InstallResult {
    bool ok=false,stopped=false;
    std::string problem;
};
// Copies on its own thread. The program is written last, so an interrupted
// install is never taken for a game. The next one continues where it stopped.
class InstallWorker {
public:
    InstallWorker();
    ~InstallWorker();               // stops and waits
    InstallWorker(const InstallWorker&)=delete;
    InstallWorker& operator=(const InstallWorker&)=delete;
    bool Start(const InstallFiles& files,std::filesystem::path game,InstallProgram program);
    void Stop();
    bool Running() const;
    InstallStatus Status() const;
    std::optional<InstallResult> Poll();   // once per install
private:
    struct State;
    std::unique_ptr<State> state;
};

// Raw DEFLATE. next() returns the following input and an empty span at its
// end. write() gets the output in order. False when the data is damaged.
bool InflateStream(const std::function<std::span<const uint8_t>()>& next,
                   const std::function<void(std::span<const uint8_t>)>& write);
}
