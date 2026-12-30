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
// Windows: asks the graphics drivers about a screen's variable refresh rate (G-SYNC, FreeSync, Arc Sync). This only reads.
// nvidia_profile.h changes settings.
#pragma once
#include "pacing.h"

#ifdef USE_FRAME_PACING
#include <windows.h>

namespace pacing
{

enum class Driver { Unknown, Nvidia, Amd, Intel };

struct DriverVrr
{
	Driver driver = Driver::Unknown;	// the one that drives the screen
	// AMD, Intel: the user has it turned on for this screen. NVIDIA: it runs right now.
	bool on = false;
	bool capable = false;	// the screen and the card can do it
};

// What the driver's settings call it
const char *vrrName(Driver driver);

// Can take a moment: it loads the drivers' libraries
DriverVrr askDriver(HMONITOR screen);

}
#endif
