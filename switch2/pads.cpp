#include "pads.h"
#include "pad_history.h"
#include "usb_guitar.h"
#include "audio_route.h"
#include "microphone.h"
#include "guest/menu_backdrop.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <mutex>
#include <switch.h>
#ifdef __SWITCH2__
#include "startup_log.h"
#endif

#include "src/Input/player_slots.h"

namespace band3::nx2 {
namespace {

using launcher::ui::Action;
namespace xbox = input::xbox;
static_assert(input::kPlayers == 4);

// Keep handheld separate from controller 1. Mixing them in one PadState loses
// the identity of the active device when a wireless controller connects.
constexpr HidNpadIdType ids[] = {
    HidNpadIdType_Handheld, HidNpadIdType_No1, HidNpadIdType_No2,
    HidNpadIdType_No3, HidNpadIdType_No4,
};
// Style of a USB guitar, which has no npad.
constexpr uint32_t kUsbStyle = 1u << 31;

struct Source {
    PadState pad{};
    uint64_t connection = 0;
    uint32_t style = 0;
    int seat = 0;
    launcher::ui::PadActions nav;
    StickDirection direction;
    PadHistory history;
    PadHistory gamepad;
    WhammyRest whammy;
    int guitar = -1;         // index of a USB guitar instead of an npad
    uint64_t plugged = 0;    // its connection as last seen
};

std::array<Source, std::size(ids) + kUsbGuitars> sources;
uint64_t last_connection = 0;
uint64_t selected = 0;
std::array<PadInfo, input::kPlayers> players;
std::array<ControlMap, input::kPlayers> controls;
ControlMap usbControls;
std::mutex captureLock;
bool topologyChanged{};
#ifdef __SWITCH2__
Thread sampler{};
std::atomic<bool> sampling{false};
#endif

const char* Name(uint32_t style) {
    if (style & HidNpadStyleTag_NpadHandheld) return "Handheld";
    if (style & HidNpadStyleTag_NpadJoyDual) return "Joy-Con pair";
    if (style & HidNpadStyleTag_NpadJoyLeft) return "Joy-Con L";
    if (style & HidNpadStyleTag_NpadJoyRight) return "Joy-Con R";
    if (style & HidNpadStyleTag_NpadFullKey) return "Pro Controller";
    return "Controller";
}

struct Button {
    uint64_t bit;
    const char* label;
    uint16_t action;
};

constexpr Button bindings[] = {
    {HidNpadButton_A, "A", xbox::kButtonA},
    {HidNpadButton_B, "B", xbox::kButtonB},
    {HidNpadButton_X, "X", xbox::kButtonX},
    {HidNpadButton_Y, "Y", xbox::kButtonY},
    {HidNpadButton_Up, "Up", xbox::kDpadUp},
    {HidNpadButton_Down, "Down", xbox::kDpadDown},
    {HidNpadButton_Left, "Left", xbox::kDpadLeft},
    {HidNpadButton_Right, "Right", xbox::kDpadRight},
    {HidNpadButton_Plus, "+", xbox::kStart},
    {HidNpadButton_Minus, "-", xbox::kBack},
    {HidNpadButton_L, "L", xbox::kLeftShoulder},
    {HidNpadButton_R, "R", xbox::kRightShoulder},
    {HidNpadButton_ZL, "ZL", 0},
    {HidNpadButton_ZR, "ZR", 0},
    {HidNpadButton_StickL, "LS", xbox::kLeftThumb},
    {HidNpadButton_StickR, "RS", xbox::kRightThumb},
    {HidNpadButton_AnySL, "SL", xbox::kLeftShoulder},
    {HidNpadButton_AnySR, "SR", xbox::kRightShoulder},
};

uint64_t Millis() {
    using namespace std::chrono;
    return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
}

int16_t Axis(int32_t value) {
    return static_cast<int16_t>(std::clamp<int32_t>(value, -32768, 32767));
}

float Direction(int16_t primary, int16_t alternate) {
    const float a = launcher::StickAmount(primary);
    const float b = launcher::StickAmount(alternate);
    return a * a >= b * b ? a : b;
}

uint16_t Buttons(uint32_t style, uint64_t held) {
    uint16_t bits = 0;
    for (const auto& binding : bindings)
        if (held & binding.bit) bits |= binding.action;
    // A single left Joy-Con has no A or B. Use its right and down buttons
    // for those actions, leaving navigation to its stick.
    if (style & HidNpadStyleTag_NpadJoyLeft) {
        bits &= ~(xbox::kDpadRight | xbox::kDpadDown);
        if (held & HidNpadButton_Right) bits |= xbox::kButtonA;
        if (held & HidNpadButton_Down) bits |= xbox::kButtonB;
    }
    return bits;
}

const ControlMap& ControlsOf(const Source& source) {
    static const ControlMap standard;
    return source.guitar >= 0 ? usbControls : source.seat ? controls[source.seat - 1] : standard;
}
// The solo flag belongs to the frets that are held. It is not a button.
uint16_t GuitarButtons(uint16_t bits) {
    return usbControls.apply(GuitarFeed::queued(bits)) | (bits & xbox::kLeftThumb);
}

// Whether this source is present, and as what. Counts each new connection.
bool Detect(Source& source) {
    uint32_t style = 0;
    bool changed = false;
    if (source.guitar >= 0) {
        const auto now = UsbGuitar(size_t(source.guitar)).connection;
        changed = now != source.plugged;
        source.plugged = now;
        style = now ? kUsbStyle : 0;
    } else {
        padUpdate(&source.pad);
        style = padIsConnected(&source.pad) ? padGetStyleSet(&source.pad) : 0;
    }
    if (source.style == style && !changed) return false;
    source.style = style;
    source.connection = style ? ++last_connection : 0;
    // Prime each new controller separately so a held A cannot open a screen
    // when another pad was already active.
    source.nav = {};
    source.whammy = {};
    return true;
}

launcher::NavPad ReadGuitar(const Source& source, PadInfo& info) {
    const auto guitar = UsbGuitar(size_t(source.guitar));
    const auto& s = guitar.live;
    info = {};
    info.connected = true;
    info.connection = source.connection;
    info.guitar = true;
    info.strings = s;
    info.strings.buttons = GuitarButtons(s.buttons);
    info.name = guitar.name;
    info.physical = GuitarFeed::queued(s.buttons);
    info.buttons = GuitarFeed::queued(info.strings.buttons);
    constexpr std::pair<uint16_t, const char*> labels[] = {
        {xbox::kButtonA, "Green"}, {xbox::kButtonB, "Red"}, {xbox::kButtonY, "Yellow"},
        {xbox::kButtonX, "Blue"}, {xbox::kLeftShoulder, "Orange"}, {xbox::kLeftThumb, "Solo"},
        {xbox::kDpadUp, "Strum up"}, {xbox::kDpadDown, "Strum down"}, {xbox::kDpadLeft, "Left"},
        {xbox::kDpadRight, "Right"}, {xbox::kStart, "Start"}, {xbox::kBack, "Overdrive"}};
    for (const auto& [bit, text] : labels) {
        if (!(s.buttons & bit)) continue;
        if (!info.pressed.empty()) info.pressed += ' ';
        info.pressed += text;
    }
    const auto in = input::DecodeGuitar(s);
    if (info.pressed.empty())
        info.pressed = "Whammy " + std::to_string(int(in.whammy * 100)) + "%   Tilt " + std::to_string(int(guitar.tilt * 100)) + "%" + (in.tilt > .5f ? "  Overdrive" : "");
    launcher::NavPad nav{};
    nav.buttons = info.physical;
    return nav;
}

launcher::NavPad Read(Source& source, PadInfo& info) {
    if (source.guitar >= 0) return ReadGuitar(source, info);
    info.guitar = false;
    const uint64_t held = padGetButtons(&source.pad);
    info.connected = true;
    info.connection = source.connection;
    const auto standard = Buttons(source.style, held);
    info.physical = GamepadSample(standard, held & HidNpadButton_ZL, held & HidNpadButton_ZR);
    ReadGamepadSample(info, ControlsOf(source).apply(info.physical));
    info.name = Name(source.style);
    info.pressed.clear();
    for (const auto& binding : bindings) {
        if (!(held & binding.bit)) continue;
        if (!info.pressed.empty()) info.pressed += ' ';
        info.pressed += binding.label;
    }
    if (info.pressed.empty()) info.pressed = "None";
    const int primary = (source.style & HidNpadStyleTag_NpadJoyRight) ? 1 : 0;
    const auto stick = padGetStickPos(&source.pad, primary);
    const auto other = padGetStickPos(&source.pad, 1 - primary);
    info.x = Axis(stick.x);
    info.y = Axis(stick.y);
    // Only the right stick of a whole controller can be a whammy bar.
    info.other_x = primary ? Axis(other.x) : source.whammy.sample(Millis(), Axis(other.x));
    info.other_y = Axis(other.y);
    // That guitar's tilt is up and down here. Lowering the neck is no whammy.
    if (!primary && source.whammy.restsLeft()) info.other_y = std::max<int16_t>(info.other_y, 0);
    launcher::NavPad nav{};
    nav.buttons = standard;
    nav.left_x = Direction(info.x, info.other_x);
    nav.left_y = Direction(info.y, Axis(other.y));
    return nav;
}

// Reassign only when device topology changes. A seat stays with a controller
// through another controller's disconnect.
void Assign() {
    std::vector<input::SlotDevice> devices;
    devices.reserve(sources.size());
    for (const auto& source : sources) {
        using Kind = input::SlotDevice::Kind;
        devices.push_back({source.style ? Kind::kPad : Kind::kSkipped, 0, source.seat});
    }
    const auto seats = input::AssignPlayers(devices, {});
    for (auto& source : sources) source.seat = 0;
    for (size_t player = 0; player < players.size(); ++player) {
        players[player] = {};
        if (!seats[player].empty()) sources[seats[player][0]].seat = static_cast<int>(player) + 1;
    }
}

// Someone who plugs in a guitar wants to play it. The game keeps its profile
// and its first instrument at player one, so that is where it sits.
void SeatGuitarFirst() {
    Source *first = nullptr, *guitar = nullptr;
    for (auto& source : sources) {
        if (source.seat == 1) first = &source;
        if (source.guitar >= 0 && source.seat && !guitar) guitar = &source;
    }
    if (guitar && first && first->guitar < 0) std::swap(guitar->seat, first->seat);
}

// Only the HID worker and synchronous fallback touch PadState during the
// game. No SDK calls, dynamic allocations, file access or guest code on
// the capture thread. A separate history belongs to each physical device.
void Capture(uint64_t now, bool prime = false) {
    for (auto& source : sources) {
        const bool changed = Detect(source);
        if (changed) topologyChanged = true;
        const uint32_t style = source.style;
        if (prime || changed) source.direction = {};
        if (!style) continue;
        if (source.guitar >= 0) {
            // The USB thread has queued every report already.
            if (prime) PrimeUsbGuitar(size_t(source.guitar));
            continue;
        }
        const auto stick = padGetStickPos(&source.pad, (style & HidNpadStyleTag_NpadJoyRight) ? 1 : 0);
        const auto held=padGetButtons(&source.pad);
        // Sample triggers at HID speed for Deluxe's standard controller
        // layout. Its left stick is analog, independent of the D-pad.
        const auto raw=ControlsOf(source).apply(GamepadSample(Buttons(style, held),
            held&HidNpadButton_ZL,held&HidNpadButton_ZR));
        const uint16_t digital=raw&~(kSampleZL|kSampleZR);
        const auto bits=source.direction.sample(digital, Axis(stick.x), Axis(stick.y));
        if (prime || changed) {
            source.history.connect(bits);
            source.gamepad.connect(raw);
        } else {
            source.history.observe(now,bits);
            source.gamepad.observe(now,raw);
        }
    }
}

void AssignRuntime(bool handoff) {
    Assign();
    Source* first = nullptr;
    Source* preferred = nullptr;
    for (auto& source : sources) {
        if (!source.seat) continue;
        if (source.seat == 1) first = &source;
        if (!preferred || (handoff && source.connection == selected)) preferred = &source;
    }
    // Route the pad which launched the game to user zero. Other controllers
    // keep their seats unless user zero disconnects, e.g. when docking.
    if (preferred && !first) preferred->seat = 1;
    else if (handoff && preferred && preferred->connection == selected)
        std::swap(preferred->seat, first->seat);
    if (handoff) SeatGuitarFirst();
    topologyChanged = false;
}

void RefreshGame(bool consume, const std::array<int, 4>* instruments = nullptr, bool onStage = true) {
    std::lock_guard lock(captureLock);
    const auto now = Millis();
    Capture(now);
    if (topologyChanged) AssignRuntime(false);
    for (auto& source : sources) {
        if (!source.seat) continue;
        auto& info = players[source.seat - 1];
        Read(source, info);
        if (consume && source.guitar >= 0) {
            info.strings = PollUsbGuitar(size_t(source.guitar), now, onStage);
            info.strings.buttons = GuitarButtons(info.strings.buttons);
            info.buttons = GuitarFeed::queued(info.strings.buttons);
            continue;
        }
        if (consume) {
            const auto type=instruments?(*instruments)[source.seat-1]:0;
            if (type==input::kSubtypeGamepad) {
                ReadGamepadSample(info,source.gamepad.poll(now));
                continue;
            }
            const bool stageGuitar=onStage && type==input::kSubtypeGuitarAlternate;
            info.buttons = source.history.poll(now, stageGuitar, tapStrum);
            // This sample already includes the stick direction. Do not mix
            // a newer direction into a queued release. Whammy stays live.
            info.x = info.y = 0;
        }
    }
}

#ifdef __SWITCH2__
void SampleLoop(void*) {
    while (sampling.load(std::memory_order_acquire)) {
        {
            std::lock_guard lock(captureLock);
            Capture(Millis());
        }
        svcSleepThread(4'000'000);
    }
}
#endif

}  // namespace

void InitPads() {
    padConfigureInput(input::kPlayers, HidNpadStyleSet_NpadStandard);
    players = {};
    sources = {};
    selected = 0;
    for (size_t i = 0; i < std::size(ids); ++i) {
        padInitializeWithMask(&sources[i].pad, uint64_t{1} << ids[i]);
    }
    for (size_t i = 0; i < kUsbGuitars; ++i) sources[std::size(ids) + i].guitar = int(i);
    StartAudioRoute();
    StartUsbGuitars();
}

bool ClosePads() {
    const bool route = StopAudioRoute(), mic = StopMicrophone();
    return StopUsbGuitars() && route && mic;
}

std::vector<Action> PollPads(double now_seconds) {
    bool changed = false;
    for (auto& source : sources) changed |= Detect(source);
    if (changed) {
        Assign();
        SeatGuitarFirst();
    }

    std::vector<Action> actions;
    for (auto& source : sources) {
        if (!source.seat) continue;
        auto nav = Read(source, players[source.seat - 1]);
        for (auto action : source.nav.Step(nav, now_seconds)) {
            if (action == Action::kSelect || action == Action::kSecondary || action == Action::kPlay)
                selected = source.connection;
            if (std::find(actions.begin(), actions.end(), action) == actions.end())
                actions.push_back(action);
        }
    }
    return actions;
}

const std::array<PadInfo, 4>& Pads() { return players; }

void SetControls(const std::array<ControlMap, 4>& seats, const ControlMap& usbGuitar) {
    std::lock_guard lock(captureLock);
    controls = seats;
    usbControls = usbGuitar;
}

void StartGamePads() {
    Capture(Millis(), true);
    AssignRuntime(true);
    // Another seat can have other controls. A button that is still held from
    // the launcher has to be ignored as what it is now.
    Capture(Millis(), true);
#ifdef __SWITCH2__
    // A pad state keeps only its most recent sample. A stalled game can
    // also outlast the 17 records held by the native HID history.
    if (R_SUCCEEDED(threadCreate(&sampler, SampleLoop, nullptr, nullptr, 64 * 1024, 0x2c, -2))) {
        sampling.store(true, std::memory_order_release);
        if (R_FAILED(threadStart(&sampler))) {
            sampling.store(false, std::memory_order_release);
            threadClose(&sampler);
        }
    }
    try {
        const char* primary = "disconnected";
        {
            std::lock_guard lock(captureLock);
            for (auto& source : sources) if (source.seat == 1) primary = source.guitar >= 0 ? "USB guitar" : Name(source.style);
        }
        startupLog.note(std::string(sampling.load() ? "4 ms HID sampler active" : "HID sampler unavailable, synchronous input") +
                        ", player 1 " + primary);
    } catch (...) {}
#endif
}

void StopGamePads() {
#ifdef __SWITCH2__
    if (sampling.exchange(false)) {
        threadWaitForExit(&sampler);
        threadClose(&sampler);
    }
#endif
    // The last asynchronous sample may have changed the topology. Apply it
    // before returning to the launcher's single-threaded input path.
    if (topologyChanged) Assign();
    topologyChanged = false;
    selected = 0;
    for (auto& source : sources) source.nav = {};
}

void SampleGamePads() { RefreshGame(false); }
const std::array<PadInfo, 4>& PollGamePads(const std::array<int, 4>* instruments, bool onStage) {
    RefreshGame(true,instruments,onStage);
    return players;
}

}  // namespace band3::nx2
