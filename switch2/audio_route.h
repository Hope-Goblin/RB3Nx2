// SPDX-License-Identifier: GPL-2.0-only
// A Rock Band guitar receiver is also a USB headset, so the console may play
// everything through the guitar. Only its own setting can change that, see
// Audio Output Source in System Settings. This tells the player where the
// sound goes. It never asks the console for anything else: 0.25.2 requested
// another target, which was accepted and had no effect.
#pragma once
#include <string>

namespace band3::nx2 {
void StartAudioRoute();
// False if the console's audio control never answered. Its thread is then
// still inside this code.
bool StopAudioRoute();
// The receiver came or went. Safe from any thread.
void AudioRouteGuitar(bool present);
// Where the console plays while a guitar is plugged in. Empty if unknown.
std::string AudioRouteTarget();
// The sound goes to a USB headset, which is the guitar.
bool AudioRouteOnGuitar();
#ifndef __SWITCH2__
void TestAudioRoute(unsigned target);
#endif
} // namespace band3::nx2
