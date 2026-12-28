#pragma once
#include <array>
#include <cstdint>
#include <string>
#include <vector>

#include "controls.h"
#include "src/Input/instruments.h"
#include "src/Launcher/ui/navigation.h"

namespace band3::nx2 {

struct PadInfo {
    bool connected = false;
    uint64_t connection = 0;
    int16_t other_x = 0, other_y = 0;
    bool zl = false, zr = false;
    uint16_t buttons = 0;  // Launcher button bits (input::xbox), as remapped.
    uint16_t physical = 0; // What is really held, as a GamepadSample.
    int16_t x = 0, y = 0; // Primary stick, up and right positive.
    std::string name;
    std::string pressed;   // Physical labels, including triggers.
    // A real guitar on its USB receiver. It is always a guitar, whatever the
    // seat's instrument setting, and never needs tap to strum.
    bool guitar = false;
    input::Gamepad360 strings{};
};

void InitPads();
// False if the process should exit instead of returning to its loader.
bool ClosePads();
std::vector<launcher::ui::Action> PollPads(double now_seconds);
const std::array<PadInfo, 4>& Pads();
// One for each seat, and one for a guitar on its own USB receiver, whatever
// its seat. The launcher's own menus always use the standard controls.
void SetControls(const std::array<ControlMap, 4>& seats, const ControlMap& usbGuitar);

// Active only while the game owns input. Display refresh can inspect current
// hardware (including the exit chord) without consuming queued game presses.
void StartGamePads();
void StopGamePads();
void SampleGamePads();
const std::array<PadInfo, 4>& PollGamePads(const std::array<int, 4>* instruments = nullptr, bool onStage = true);

}  // namespace band3::nx2
