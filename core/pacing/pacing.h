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
// Frame pacing: an exact clock starts every frame, instead of the sound. The Refresh lock (refresh_lock.h) then fits
// that clock to the screen. All times are steady_clock ns.
#pragma once
#include "types.h"

#include <cstdint>
#include <string>

#if defined(USE_SDL) && !defined(LIBRETRO) \
	&& ((defined(_WIN32) && !defined(TARGET_UWP)) || defined(TARGET_MAC))
#define USE_FRAME_PACING
#endif

struct SDL_Window;

namespace pacing
{

// What the game uses now, or used when it was paused. For the settings
struct Status
{
	enum Method { None, OldPacing, NewPacing, RefreshLock, VariableRate };
	Method method = None;		// None: no game yet
	int screenHz = 0;
	bool canVary = false;		// macOS: the screen can vary its rate (ProMotion, Adaptive-Sync)
	bool canHold = false;		// macOS: and Flycast can keep it steady
	bool screenSteady = true;	// the screen keeps its rate, whatever the game does
	bool rateFits = true;		// the Refresh lock can match the game's speed to the screen
	const char *vrrName = "FreeSync";	// what this screen's variable refresh rate is called
	enum Vrr { Nothing, Failed, NotOn };
	Vrr vrr = Nothing;			// Windows. Failed: on, but the screen stays steady. NotOn: the screen can do it
	bool dot = false;			// Windows: the dot is on the screen (vblank_clock_win.cpp)
	int gameFps = 0;
	bool uneven = false;		// frames can't all stay on the screen equally long, see even_rate.h
	int gameHz = 0;				// the game's vblanks per second
	// When uneven, what would help. False and 0: nothing known
	bool betterFullscreen = false;	// the screen follows the game there
	int betterHz = 0;				// a rate that this screen has
	bool fullscreen = false;
};

#ifdef USE_FRAME_PACING

// Any thread. Renderers set themselves up for the new pacing, so this only changes when they are created again.
bool enabled();
// Main thread, once per loop: follow the settings. True: the graphics context must be created again.
bool update();

// Emulation thread, as long as it runs: the system wakes it on time
class EmuThread
{
public:
	EmuThread();
	~EmuThread();
};
// Emulation thread, once per vblank: wait until the next one is due.
// netplay: a rollback game, which must keep the speed of the other player's.
void waitForVblank(bool netplay);
// Emulation thread: the next vblank starts this much later
void delayVblank(int64_t ns);
// Emulation thread: the game had to wait this long for another arcade cabinet, linked to this one. That one is slower, so this
// one's clock falls back.
void waitedForCabinet(int64_t ns);
// Emulation thread: how fast the Refresh lock makes the game run. 1: normal speed
double gameSpeed();
// Any thread: when the last vblank was due. 0: nothing paces the game.
int64_t lastWake();

// Main thread, before the game's picture is drawn to the screen. wake: lastWake() when the emulator sent it. newFrame: false for
// a picture that was shown before. False: leave this picture out.
bool showFrame(int64_t wake, bool newFrame);
// Main thread, before and after each present
void beforePresent();
void afterPresent();
#ifdef __APPLE__
// Main thread: when the screen should get the last frame again (GraphicsContext::repeatFrame). 0: not at all
int64_t nextRepeat();
// That time came
void repeatDone(bool sent);
// Main thread, before a new frame is drawn. True: the screen must get the last one again first, now
bool waitForRepeat();
#else
inline int64_t nextRepeat() { return 0; }
inline void repeatDone(bool sent) {}
inline bool waitForRepeat() { return false; }
#endif
#ifdef _WIN32
// Main thread: how long afterPresent() waits for the GPU at most (GraphicsContext::waitGpu). 0: not at all
int64_t gpuWaitTime();
// The renderer says whether it can present frames that may tear, with VSync on
void setCanTear(bool can);
// Whether they should, so that the screen follows the game (vrr_trial.h). A renderer follows this at its next present.
bool mayTear();
#else
inline int64_t gpuWaitTime() { return 0; }
inline void setCanTear(bool can) {}
inline bool mayTear() { return false; }
#endif

#ifdef _WIN32
// Main thread, before a window opens at this place: sets the graphics driver up for Flycast, as long as it isn't loaded
void beforeWindow(int x, int y);
#else
inline void beforeWindow(int x, int y) {}
#endif
// Main thread, once the window is open, and when it may have moved to another screen
void setWindow(SDL_Window *window);

Status status();
// What the user can do when a game is uneven. Empty: nothing known
std::string unevenAdvice(const Status& status);

#else

inline bool enabled() { return false; }
inline bool update() { return false; }
class EmuThread
{
public:
	EmuThread() {}
};
inline void waitForVblank(bool netplay) {}
inline void delayVblank(int64_t ns) {}
inline void waitedForCabinet(int64_t ns) {}
inline double gameSpeed() { return 1; }
inline int64_t lastWake() { return 0; }
inline bool showFrame(int64_t wake, bool newFrame) { return true; }
inline int64_t nextRepeat() { return 0; }
inline void repeatDone(bool sent) {}
inline bool waitForRepeat() { return false; }
inline void beforePresent() {}
inline void afterPresent() {}
inline int64_t gpuWaitTime() { return 0; }
inline void setCanTear(bool can) {}
inline bool mayTear() { return false; }
inline void beforeWindow(int x, int y) {}
inline void setWindow(SDL_Window *window) {}
inline Status status() { return {}; }

#endif
}
