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
// Flycast's own profile in the NVIDIA driver: G-SYNC and power management for this program only. The driver reads it once, when
// Flycast loads it.
#pragma once
#include "pacing.h"

namespace pacing::nvidia
{

// config::NvidiaGSync
enum GSync { Automatic, Always, Off };

#ifdef _WIN32
// A function of the driver's library, by its id. Null: not there
void *function(u32 id);
// Whether the driver has such profiles. The first call loads its library.
bool available();
// Brings the profile up to the settings. Removes Flycast's settings when the option or the new pacing was just turned off.
// wait: until it is saved, before the driver is loaded. Otherwise on another thread
void update(bool wait);
// Whether the profile changed since the driver read it
bool restartNeeded();
// Whether the driver didn't save it
bool refused();
#else
inline bool available() { return false; }
inline void update(bool wait) {}
inline bool restartNeeded() { return false; }
inline bool refused() { return false; }
#endif

}
