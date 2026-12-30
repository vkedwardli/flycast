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
// On a steady screen, motion is only smooth when every frame stays for the same number of refreshes: 60 fps on 120 Hz, but
// not 50 fps.
#pragma once
#include <algorithm>
#include <cmath>

namespace pacing
{

// The Refresh lock changes the game's speed by 0.5% at most
static inline bool fitsEvenly(double fps, double screenHz)
{
	if (fps <= 0 || screenHz <= 0)
		return true;
	const double refreshes = screenHz / fps;
	const double whole = std::round(refreshes);
	return whole >= 1 && std::abs(refreshes - whole) <= whole * 0.005;
}

// The highest of these screen rates that fits. 0: none does
template<typename Rates>
int bestRate(double fps, const Rates& rates)
{
	int best = 0;
	for (int hz : rates)
		if (hz > best && fitsEvenly(fps, hz))
			best = hz;
	return best;
}

}
