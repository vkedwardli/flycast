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
#include "refresh_lock.h"

#ifdef USE_FRAME_PACING
#include "cfg/option.h"
#include "log/Log.h"
#include "ui/measure.h"

#include <algorithm>

namespace pacing
{

Lock lock;
static double speed = 1;

double gameSpeed() {
	return speed;
}

bool lockWanted() {
	return config::RefreshLock && config::VSync && !settings.input.fastForwardMode;
}

static void unlock()
{
	if (lock.grid.exchange(0) != 0)
		INFO_LOG(RENDERER, "Refresh lock off");
	lock.phase = -1;
	speed = 1;
}

// The fewest vblanks that fit a whole number of refreshes: 1 for 59.94 Hz on 60 or 120 Hz, 5 for 50 Hz on 60 Hz
struct Fit
{
	int vblanks = 0;	// 0: none fit
	int refreshes = 0;
};

static Fit findFit(int64_t period, int64_t refresh)
{
	constexpr double MaxSpeedChange = 0.005;
	for (int n = 1; n <= 5; n++)
	{
		const double fit = (double)n * period / refresh;
		const int whole = (int)std::lround(fit);
		if (whole >= 1 && std::abs(fit - whole) <= fit * MaxSpeedChange)
			return { n, whole };
	}
	return {};
}

bool lockFits()
{
	const int64_t refresh = lock.refresh, game = lock.game;
	return refresh <= 0 || game <= 0 || findFit(game, refresh).vblanks != 0;
}

static int64_t lockedNext(int64_t due, int64_t period, bool netplay)
{
	const int64_t refresh = lock.refresh;
	const int64_t vsync = refresh > 0 && lockWanted() ? refreshNear(due) : 0;
	const Fit fit = vsync != 0 ? findFit(period, refresh) : Fit();
	int vblanks = fit.vblanks;
	const int refreshes = fit.refreshes;
	// A netplay game slips back to its own speed (lockNext)
	if (vblanks != 0)
		speed = netplay ? 1 : (double)vblanks * period / refresh / refreshes;
	// Netplay can't slow down to a screen that shows fewer frames than the game has
	if (netplay && refreshes == vblanks && refresh > period + period / 20000)
		vblanks = 0;
	if (vblanks == 0)
	{
		unlock();
		return due + period;
	}
	int64_t next = due + (int64_t)std::llround((double)refreshes * refresh / vblanks);
	const int64_t grid = refresh / vblanks;
	if (lock.grid.exchange(grid) != grid)
	{
		lock.setPhase((double)(next - vsync));
		INFO_LOG(RENDERER, "Refresh lock on: %d vblanks per %d refreshes of %.3f ms", vblanks, refreshes, refresh / 1e6);
	}
	const double off = wrap((double)(next - vsync - lock.phase), (double)grid);
	MEASURE_TRACE("lock", (long long)(off / 1000));
	return next - (int64_t)std::clamp(off * 0.1, -250000.0, 250000.0);
}

static int64_t waited;	// in the last vblank, for a linked cabinet

void lockWaited(int64_t ns) {
	waited = ns;
}

int64_t lockNext(int64_t due, int64_t period, bool netplay)
{
	const int64_t refresh = lock.refresh;
	lock.game = period;
	lock.slip = 0;
	int64_t next = lockedNext(due, period, netplay);
	const int stuck = lock.drain.exchange(0);
	if (stuck > 0)
		MEASURE_TRACE("ldrain", stuck);
	static int64_t ahead;	// netplay: how far the lock is ahead of the game's own speed
	if (!netplay)
	{
		ahead = 0;
		// The link keeps two cabinets together. The faster one falls back by its wait, or by a refresh when it is locked: then it
		// needn't wait again for a while.
		if (lock.grid == 0)
			next += waited > 100'000 ? waited : 0;
		else if (waited > 1'000'000 && stuck == 0)
		{
			MEASURE_TRACE("lslip", waited / 1000);
			next += refresh;
		}
		waited = 0;
		return next + stuck * refresh;
	}
	if (stuck > 0)
		lock.leaveOut = stuck;
	// Both players must run at the game's own speed. Half a refresh ahead of it, this vblank starts a refresh later, and one
	// frame shows that much longer.
	ahead += period - (next - due);
	int64_t slip = 0;
	if (lock.grid == 0)
		slip = ahead;
	else if (ahead > refresh / 2)
		slip = refresh;
	else if (ahead < -refresh / 2 - 1'000'000 && next - refresh > due + 5'000'000)
		slip = -refresh;
	if (lock.grid != 0)
		lock.slip = slip > 0 ? 1 : slip < 0 ? -1 : 0;
	ahead -= slip;
	return next + slip;
}

int64_t lockRestart(int64_t ns)
{
	const int64_t grid = lock.grid, phase = lock.phase;
	const int64_t vsync = refreshNear(ns);
	if (grid == 0 || phase < 0 || vsync == 0)
		return ns;
	return ns - ((ns - vsync - phase) % grid + grid) % grid;
}

bool leaveOutFrame()
{
	if (lock.leaveOut <= 0)
		return false;
	lock.leaveOut--;
	return true;
}

}
#endif
