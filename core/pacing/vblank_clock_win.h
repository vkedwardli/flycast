/*
	Copyright 2026 Edward Li

	This file is part of Flycast.

    Flycast is free software: you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation, either version 2 of the License, or
    (at your option) any later version.

    Flycast is distributed in the hope that it will be useful,
    but WITHOUT ANY WARRANTY; without even the implied warranty of
    MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
    GNU General Public License for more details.

    You should have received a copy of the GNU General Public License
    along with Flycast.  If not, see <https://www.gnu.org/licenses/>.
*/
#pragma once
#include "pacing.h"

#ifdef USE_FRAME_PACING
#include <windows.h>

namespace pacing
{

// Main thread, when the window is open or may have moved: the clock follows its screen
void startVblankClock(HWND hwnd);
// The time between two refreshes of a screen, ns. 0: unknown
int64_t refreshPeriod(HMONITOR screen);
// Whether the window covers its whole screen
bool fillsScreen(HWND hwnd);
// Whether an NVIDIA driver drives the game's screen
bool onNvidiaScreen();
// Whether DX9's frames can go straight to the screen
void setDX9Flips(bool flips);

}
#endif
