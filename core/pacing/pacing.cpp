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
#include "pacing.h"
#include "even_rate.h"

#ifdef USE_FRAME_PACING
#include "refresh_lock.h"
#include "precise_wait.h"
#ifdef _WIN32
#include "nvidia_profile.h"
#include "vblank_clock_win.h"
#endif
#include "cfg/option.h"
#include "hw/sh4/sh4_sched.h"
#include "ui/measure.h"
#include "ui/gui.h"
#include "log/Log.h"
#include "oslib/i18n.h"
#include "oslib/oslib.h"
#include "stdclass.h"
#include "wsi/context.h"

#include <SDL.h>
#ifdef _WIN32
#include <SDL_syswm.h>

#include <algorithm>
#include <deque>
#endif
#include <set>
#include <tuple>
#include <vector>

namespace pacing
{

static std::atomic<int> state { -1 };	// 1: on, 0: off, -1: not read from the settings yet
static std::atomic<int64_t> wake { 0 };
static SDL_Window *gameWindow;

static bool wanted() {
	return config::NewFramePacing && config::ThreadedRendering;
}

bool enabled()
{
	if (state < 0)
		state = wanted();
	return state != 0;
}

static void hintUneven();

bool update()
{
	const bool changed = enabled() != wanted();
	if (changed)
	{
		state = wanted();
#ifdef _WIN32
		if (config::NvidiaProfile)
			nvidia::update(false);
#endif
	}
	static bool realtime;
	if (realtime != enabled())
	{
		realtime = enabled();
		setRealtimeThread(realtime);
	}
#ifdef __APPLE__
	// The user may choose another rate for the screen
	static int64_t checked;
	if (gameWindow != nullptr && steadyNow() - checked > 1'000'000'000)
	{
		checked = steadyNow();
		watchScreen(gameWindow, false);
	}
#endif
	hintUneven();
	return changed;
}

EmuThread::EmuThread() {
	if (enabled())
		setRealtimeThread(true);
}

EmuThread::~EmuThread() {
	wake = 0;
}

int64_t lastWake() {
	return wake;
}

// The game's own time between two vblanks, by the emulated clock. The game's video mode sets it.
static int64_t vblankPeriod()
{
	static u64 lastCycles;
	static int64_t last, period = 16'683'333;
	const u64 cycles = sh4_sched_now64() - lastCycles;
	lastCycles += cycles;
	const int64_t ns = cycles < SH4_MAIN_CLOCK / 20 ? (int64_t)(cycles * 1'000'000'000 / SH4_MAIN_CLOCK) : 0;
	// Twice in a row: a loaded state or a new video mode makes one odd period
	if (ns > 5'000'000 && std::abs(ns - last) < 20'000)
		period = ns;
	last = ns;
	return period;
}

static int64_t due;	// when the last vblank was due. 0: start with the next one

void waitForVblank(bool netplay)
{
	if (!enabled())
		return;
	const int64_t period = vblankPeriod();
	if (settings.input.fastForwardMode)
	{
		if (due != 0)
			setRealtimeThread(false);
		due = 0;
		wake = 0;
		return;
	}
	const int64_t now = steadyNow();
	if (settings.naomi.slave)
	{
		// The boards of a cabinet wait for each other several times per frame, so the main board's clock is enough for all
		wake = now;
		return;
	}
	if (due == 0)
		setRealtimeThread(true);
	int64_t next = due != 0 ? lockNext(due, period, netplay) : now;
	// More than a vblank behind, after a load or a stall: start over. To catch up would show the next frames too fast.
	if (now - next > period)
		next = lockRestart(now);
	MEASURE_TRACE("wake", (next - now) / 1000);
	preciseWait(next);
	MEASURE_TRACE("late", (steadyNow() - next) / 1000);
	due = next;
	wake = next;
}

void delayVblank(int64_t ns)
{
	if (due != 0)
		due += ns;
}

void waitedForCabinet(int64_t ns)
{
	// A longer stall starts over in waitForVblank
	if (due != 0 && ns < 16'000'000)
		lockWaited(ns);
}

bool showFrame(int64_t wake, bool newFrame)
{
	static bool leftOut;
	if (newFrame)
		leftOut = leaveOutFrame();
	if (!leftOut)
		frameStarted(wake, newFrame);
	return !leftOut;
}

// The game's frame rate over the last frames. Main thread
static struct Frames
{
	static constexpr int N = 32;
	int64_t times[N];
	int count;

	void add(int64_t ns) {
		times[count++ % N] = ns;
	}
	// The mean time between two. 0: unknown
	double gap() const {
		return count < N ? 0 : (times[(count - 1) % N] - times[count % N]) / (N - 1.0);
	}
	int fps() const {
		return gap() <= 0 ? 0 : (int)std::lround(1e9 / gap());
	}
} frames;

#ifdef _WIN32
// A screen that follows the game (G-SYNC, FreeSync) shows a frame as soon as it comes. So each frame waits until the GPU has
// drawn it, then goes a set time after its vblank started.
static void waitFrameTime(GraphicsContext *context)
{
	const int64_t vblank = takeFrameWake();
	if (vblank == 0)
		return;
	// Enough for the slowest of the last 120 frames, plus 0.5 ms. It rises at once and falls slowly.
	static int64_t delay = 5'000'000;
	static std::deque<int64_t> drawTimes;

	context->waitGpu(100'000'000);
	const int64_t drawTime = steadyNow() - vblank;
	if (drawTime < delay)
		preciseWait(vblank + delay);
	// A load or a stall would hold the delay up for long
	if (drawTime >= 0 && drawTime < 25'000'000)
	{
		drawTimes.push_back(drawTime);
		if (drawTimes.size() > 120)
			drawTimes.pop_front();
		const int64_t wanted = *std::max_element(drawTimes.begin(), drawTimes.end()) + 500'000;
		delay = std::max(wanted, delay - 50'000);
	}
}
#endif

static bool gamePresent;	// the present shows the game, not a menu

void beforePresent()
{
	gamePresent = !gui_is_open();
	if (gamePresent)
		frames.add(steadyNow());
#ifdef _WIN32
	GraphicsContext *context = GraphicsContext::Instance();
	if (!enabled() || context == nullptr)
		return;
	if (!gamePresent)
	{
		context->waitPresentReady();
		otherPresent();
		return;
	}
	if (variableRate() || gpuWaitTime() > 0 || settings.naomi.slave)
		context->endDrawing();
	// Before a wait for the last frame: the lock needs the time at which this one was ready
	lockBeforePresent(steadyNow());
	context->waitPresentReady();
	if (variableRate())
		waitFrameTime(context);
	else if (settings.naomi.slave)
		preciseWait(boardPresentTime(steadyNow()));
#endif
}

void afterPresent()
{
#ifdef _WIN32
	GraphicsContext *context = GraphicsContext::Instance();
	if (!enabled() || !gamePresent || context == nullptr)
		return;
	if (const int64_t wait = gpuWaitTime(); wait > 0)
	{
		const bool done = context->waitGpu(wait);
		gpuDone(steadyNow(), done, context->framesWaitInLine());
	}
#endif
}

// The rates that the window's screen has at its present size
static std::vector<int> screenRates()
{
	std::vector<int> rates;
	const int screen = gameWindow != nullptr ? SDL_GetWindowDisplayIndex(gameWindow) : -1;
	SDL_DisplayMode now, mode;
	if (screen < 0 || SDL_GetDesktopDisplayMode(screen, &now) != 0)
		return rates;
	for (int i = 0; i < SDL_GetNumDisplayModes(screen); i++)
		if (SDL_GetDisplayMode(screen, i, &mode) == 0 && mode.w == now.w && mode.h == now.h)
			rates.push_back(mode.refresh_rate);
	return rates;
}

static void checkEven(Status& status)
{
	const int64_t vblank = lock.game, refresh = lock.refresh;
	if (vblank <= 0 || refresh <= 0 || frames.gap() <= 0)
		return;
	status.gameHz = (int)std::lround(1e9 / vblank);
	if (!enabled() || !lockWanted() || variableRate())
		return;
	// A new frame every so many vblanks. Not a whole number: the game's own frames are uneven
	const double vblanks = frames.gap() / vblank;
	const double whole = std::round(vblanks);
	if (whole < 1 || std::abs(vblanks - whole) > 0.05)
		return;
	status.uneven = !fitsEvenly(1e9 / vblank / whole, 1e9 / refresh);
	if (!status.uneven)
		return;
#ifdef _WIN32
	status.betterFullscreen = !status.fullscreen && followsFullscreen();
#else
	status.betterFullscreen = !status.fullscreen && variableScreen().follows;
#endif
	// One that also fits when the game's frame rate changes
	status.betterHz = bestRate(1e9 / vblank, screenRates());
}

std::string unevenAdvice(const Status& status)
{
	if (status.betterFullscreen && status.betterHz != 0)
		return strprintf(i18n::T("For smooth motion, play in full screen or set your screen to %d Hz"), status.betterHz);
	if (status.betterFullscreen)
		return i18n::T("For smooth motion, play in full screen");
	if (status.betterHz != 0)
		return strprintf(i18n::T("For smooth motion, set your screen to %d Hz"), status.betterHz);
	return {};
}

// Main thread, once per loop: tells the user when the game can't be smooth on this screen, and what helps
static void hintUneven()
{
	static int64_t checked;
	static int seconds;
	static std::set<std::tuple<int, int, bool>> hinted;	// once until Flycast closes
	const int64_t now = steadyNow();
	if (now - checked < 1'000'000'000)
		return;
	checked = now;
	if (gui_is_open() || lastWake() == 0)
	{
		seconds = 0;
		return;
	}
	const Status status = pacing::status();
	bool uneven = status.uneven;
#ifdef _WIN32
	// The screen may still start to follow the game
	if (status.fullscreen && followsFullscreen() && status.vrr == Status::Nothing)
		uneven = false;
#endif
	seconds = uneven ? seconds + 1 : 0;
	if (seconds < 5)
		return;
	const std::string advice = unevenAdvice(status);
	if (advice.empty() || !hinted.insert({ status.gameHz, status.screenHz, status.fullscreen }).second)
		return;
	NOTICE_LOG(RENDERER, "Frame pacing: a %d Hz game doesn't fit a %d Hz screen", status.gameHz, status.screenHz);
	os_notify(strprintf(i18n::T("This %d Hz game doesn't fit your %d Hz screen"), status.gameHz, status.screenHz).c_str(), 8000,
			advice.c_str());
}

Status status()
{
	Status status;
	const int64_t refresh = lock.refresh;
	if (refresh > 0)
		status.screenHz = (int)std::lround(1e9 / refresh);
	status.fullscreen = gameWindow != nullptr && (SDL_GetWindowFlags(gameWindow) & SDL_WINDOW_FULLSCREEN_DESKTOP) != 0;
	status.gameFps = frames.fps();
#ifdef _WIN32
	status.screenSteady = !variableRate();
	status.dot = dotShown();
	screenVrrStatus(status);
#else
	if (const VariableScreen screen = variableScreen(); screen.name != nullptr)
	{
		status.canVary = true;
		status.canHold = screen.holds;
		status.vrrName = screen.name;
		status.screenSteady = !variableRate() && screen.holds && config::SteadyProMotion;
	}
#endif
	if (status.gameFps == 0)
		status.method = Status::None;
	else if (!enabled())
		status.method = Status::OldPacing;
	else if (variableRate())
		status.method = Status::VariableRate;
	else if (lock.grid != 0)
		status.method = Status::RefreshLock;
	else
		status.method = Status::NewPacing;
	status.rateFits = lockFits();
	checkEven(status);
	return status;
}

#ifdef _WIN32
void beforeWindow(int x, int y)
{
	static bool done;
	if (done)
		return;
	done = true;
	setRefresh(refreshPeriod(MonitorFromPoint({ x, y }, MONITOR_DEFAULTTOPRIMARY)));
	// Otherwise the driver's settings are the user's own
	if (config::NvidiaProfile && enabled())
		nvidia::update(true);
}

void setWindow(SDL_Window *window)
{
	gameWindow = window;
	SDL_SysWMinfo info;
	SDL_VERSION(&info.version);
	if (window == nullptr || !SDL_GetWindowWMInfo(window, &info))
		return;
	startVblankClock(info.info.win.window);
}
#else
void setWindow(SDL_Window *window)
{
	gameWindow = window;
	watchScreen(window, true);
}
#endif

}
#endif
