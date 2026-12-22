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
#include <chrono>
#include <cstdint>

namespace pacing
{

// steady_clock, ns
inline int64_t steadyNow() {
	return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

// Waits until that time, to a few microseconds
void preciseWait(int64_t untilNs);
#ifdef _WIN32
// Less than a millisecond, to poll the GPU with. Sleep() can take many times that
void shortSleep();
#endif

// macOS: the calling thread gets the CPU at once when a wait ends. The system takes this away from a thread that runs for long
// without a wait, so give it back in time.
void setRealtimeThread(bool on);

}
