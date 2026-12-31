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
// The Refresh lock. A screen shows a new frame only at a refresh. When the game's speed is within 0.5% of one that fits
// the screen (59.94 Hz on 60 or 120 Hz, 50 Hz on 60 Hz: 5 vblanks per 6 refreshes), the game runs at exactly that speed,
// and every vblank starts at the same point between two refreshes. Each frame then makes the refresh it is meant for, and
// none stays on screen for too long. The sound follows by resampling (audiostream.cpp).
// Where the refreshes are comes from a clock that waits for each of them (Windows, lock_clock.cpp), or from the times at
// which the screen showed the last frames (macOS, lock_shown.cpp).
#pragma once
#include "pacing.h"

#ifdef USE_FRAME_PACING
#include <algorithm>
#include <atomic>
#include <cmath>

namespace pacing
{

struct Lock
{
	std::atomic<int64_t> refresh { 0 };	// the time between two refreshes of the window's screen. 0: unknown
	std::atomic<int64_t> game { 0 };	// the time between the game's last two vblanks
	std::atomic<int64_t> grid { 0 };	// the time between two places where a vblank may start. 0: not locked
	std::atomic<int64_t> phase { -1 };	// these places: this long after a refresh, less than the grid
	// Frames that wait in line for the screen. The next vblank starts this many refreshes later, so that the screen shows them.
	std::atomic<int> drain { 0 };
	std::atomic<int> leaveOut { 0 };	// the same in netplay, where the game can't wait: frames not to show
	std::atomic<int> slip { 0 };		// netplay: refreshes the next vblank starts later or sooner than usual

	void setPhase(double ns) {
		const double g = (double)grid;
		phase = (int64_t)std::fmod(std::fmod(ns, g) + g, g);
	}
};
extern Lock lock;

// Emulation thread: when the next vblank starts. due: when the last one did, period: the game's own time between them
int64_t lockNext(int64_t due, int64_t period, bool netplay);
// Emulation thread: the game waited this long for a linked cabinet, in this vblank
void lockWaited(int64_t ns);
// Emulation thread, to start over after a stall: the last time before ns where a vblank may start
int64_t lockRestart(int64_t ns);
// Render thread, before a new frame's present: whether to leave this frame out
bool leaveOutFrame();
// Whether the settings allow the lock
bool lockWanted();
// Whether it can match the game's speed to the screen. True as long as one of them is unknown
bool lockFits();

// From lock_clock.cpp or lock_shown.cpp
// A refresh near that time. 0: not known, or the screen has no steady rate.
int64_t refreshNear(int64_t ns);
// Main thread: the window is on a screen with this time between refreshes. 0: unknown
void setRefresh(int64_t period);
// Render thread, before each present: the last vblank's start before the emulator queued it. newFrame: false when the game shows
// the last picture again
void frameStarted(int64_t wake, bool newFrame);
// Render thread, at each present: an id for it
void framePresented(u32 id, int64_t ns, bool fullscreen);
// Any thread: when the screen showed it. exact: false when that may be a refresh too late
void frameShown(u32 id, int64_t ns, bool exact);

// Whether the screen follows the game (G-SYNC, FreeSync, Adaptive-Sync). There is nothing to lock to then.
bool variableRate();

#ifdef _WIN32
// The clock's thread, right after each refresh. True: the screen's rate varies, no need for the next refreshes.
bool refreshTick(int64_t ns);
// Whether a game runs
bool clockWanted();
// Whether the lock must pause, to find out if the screen would follow the game (vrr_trial.h)
void pauseLock(bool pause);
// Whether the game has a new frame for every refresh
bool frameEveryRefresh();
// How frames reach the screen
enum class Path {
	Direct,		// straight to the screen
	Desktop,	// Windows draws them with the rest of the desktop, once per refresh, when the first program has something new
	Dot,		// the same, but always at the start of a refresh (vblank_clock_win.cpp)
};
void setPath(Path path);
bool dotShown();

// Render thread: that vblank's start, once for each new frame. 0: none
int64_t takeFrameWake();
// Render thread, on a cabinet's other boards: when to present a frame that is ready. 0: at once
int64_t boardPresentTime(int64_t readyNs);
// Render thread, around each present
void otherPresent();	// a menu
void lockBeforePresent(int64_t ns);
// done: false when it took longer than that. inLine: frames wait in line for the screen, a new one doesn't replace them
void gpuDone(int64_t ns, bool done, bool inLine);
#else
// Render thread. In full screen, an Adaptive-Sync screen follows the game: each frame goes a set time after its vblank. One
// that stays longer than the screen can hold a picture goes again in between, at even times.
// A ProMotion screen, and any variable screen with the game in a window, only shows frames evenly if it gets one at every
// refresh. On a fixed 100 or 120 Hz screen, macOS now and then shows a frame a refresh late without that. So the last frame
// goes again at each refresh without a new one. All go at the same time after a refresh.
// A new frame is ready: when it should go. 0: at once
int64_t holdNewFrame(int64_t readyNs, bool fullscreen);
// How many frames may be on their way to the screen before a repeat
int repeatLimit();
// Main thread: read the window's screen (screen_mac.mm). moved: the window may be on another one
void watchScreen(SDL_Window *window, bool moved);
// A time that Metal or Vulkan reports. Their clock stops while the Mac sleeps.
int64_t steadyTime(int64_t uptimeNs);
// A screen that can vary its rate
struct VariableScreen
{
	const char *name = nullptr;	// ProMotion or Adaptive-Sync. Null: it can't
	bool follows = false;		// it follows the game in full screen
	bool holds = false;			// it gets a frame at every refresh, a fixed screen too. The times for that are measured at 100 and 120 Hz.
	int64_t longest = 0;		// a frame that stays longer than this must go again
};
VariableScreen variableScreen();
void setVariableScreen(const VariableScreen& screen);
#endif

static inline double wrap(double x, double grid)
{
	x = std::fmod(x, grid);
	if (x >= grid / 2)
		x -= grid;
	else if (x < -grid / 2)
		x += grid;
	return x;
}

static inline double median3(const double *v) {
	return std::max(std::min(v[0], v[1]), std::min(std::max(v[0], v[1]), v[2]));
}

}
#endif
