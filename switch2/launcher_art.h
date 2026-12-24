// SPDX-License-Identifier: GPL-2.0-only
// The launcher's picture and logo. tools/launcher_art.py draws them.
#pragma once
#include "screen.h"
#include <array>

namespace band3::nx2 {
// A guitar neck with a light in each of five frets, green to orange from the
// top. levels says how bright each one is, 0 to 1.
void DrawStage(const Canvas&,double now,const std::array<float,5>& levels);
// The same picture, unlit and dark, behind a page of text.
void DrawStageDark(const Canvas&);
void DrawLogo(const Canvas&,int x,int y);
// Gives the pictures' memory to the game. The next draw loads them again.
void ReleaseLauncherArt() noexcept;
}
