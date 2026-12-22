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
// Windows: the clock of the Refresh lock. A thread waits for each refresh of the window's screen. It also tells steady screens
// from those that follow the game (G-SYNC, FreeSync).
#include "vblank_clock_win.h"

#ifdef USE_FRAME_PACING
#include "refresh_lock.h"
#include "driver_vrr.h"
#include "vrr_trial.h"
#include "precise_wait.h"
#include "cfg/option.h"
#include "log/Log.h"
#include "nvidia_profile.h"
#include "oslib/i18n.h"
#include "oslib/oslib.h"
#include "stdclass.h"
#include "ui/measure.h"
#include "windows/comptr.h"

#include <dwmapi.h>
#include <dxgi.h>

#include <cstdlib>
#include <thread>

namespace pacing
{

static std::atomic<HWND> gameWindow { nullptr };
static std::atomic<int> moves { 0 };	// the window's changes, counted
static std::atomic<bool> dx9Flips { false };
static std::atomic<Driver> screenDriver { Driver::Unknown };
static std::atomic<bool> screenFollows { false };
static std::atomic<Status::Vrr> screenVrr { Status::Nothing };
static std::atomic<bool> canTear { false };
static std::atomic<bool> tearing { false };

void setDX9Flips(bool flips) {
	dx9Flips = flips;
}

void screenVrrStatus(Status& status)
{
	status.vrrName = vrrName(screenDriver);
	status.vrr = screenVrr;
}

bool followsFullscreen() {
	return screenFollows;
}

void setCanTear(bool can) {
	canTear = can;
}

bool mayTear() {
	return tearing;
}

bool fillsScreen(HWND hwnd)
{
	RECT rect;
	MONITORINFO info {};
	info.cbSize = sizeof(info);
	return GetWindowRect(hwnd, &rect)
			&& GetMonitorInfoW(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST), &info)
			&& rect.left <= info.rcMonitor.left && rect.top <= info.rcMonitor.top
			&& rect.right >= info.rcMonitor.right && rect.bottom >= info.rcMonitor.bottom;
}

// The window's screen. Null in a remote session
static ComPtr<IDXGIOutput> findOutput(HWND hwnd)
{
	static const auto createFactory = (HRESULT (WINAPI *)(REFIID, void **))(void *)GetProcAddress(LoadLibraryW(L"dxgi.dll"), "CreateDXGIFactory1");
	const HMONITOR monitor = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
	ComPtr<IDXGIFactory1> factory;
	if (createFactory != nullptr && SUCCEEDED(createFactory(__uuidof(IDXGIFactory1), (void **)&factory.get())))
	{
		ComPtr<IDXGIAdapter1> adapter;
		for (UINT a = 0; factory->EnumAdapters1(a, &adapter.get()) == S_OK; a++, adapter.reset())
		{
			ComPtr<IDXGIOutput> output;
			for (UINT o = 0; adapter->EnumOutputs(o, &output.get()) == S_OK; o++, output.reset())
			{
				DXGI_OUTPUT_DESC desc;
				if (SUCCEEDED(output->GetDesc(&desc)) && desc.Monitor == monitor)
					return output;
			}
		}
	}
	return {};
}

// Whether Windows draws the window with the rest of the desktop. A window that covers its screen may go straight to it. Then
// there is nothing else to draw, and the desktop's last refresh gets old.
static bool drawnWithDesktop(HWND hwnd)
{
	if (!fillsScreen(hwnd))
		return true;
	DWM_TIMING_INFO info {};
	info.cbSize = sizeof(info);
	LARGE_INTEGER now, frequency;
	QueryPerformanceCounter(&now);
	QueryPerformanceFrequency(&frequency);
	return FAILED(DwmGetCompositionTimingInfo(nullptr, &info))
			|| now.QuadPart - (int64_t)info.qpcVBlank < frequency.QuadPart / 4;
}

// The dot: one pixel in the screen's corner that changes right after every refresh, too faint to see. Windows draws the
// desktop once per refresh, when the first program has something new. With the dot, that is always at the start of the
// refresh. So the game's frames always take the same time to the screen, whatever other programs draw.
class Dot
{
public:
	~Dot() {
		hide();
	}

	void show(HMONITOR screen)
	{
		if (screen == this->screen)
			return;
		hide();
		this->screen = screen;
		MONITORINFO info {};
		info.cbSize = sizeof(info);
		if (!GetMonitorInfoW(screen, &info))
			return;
		static const bool registered = [] {
			WNDCLASSW wc {};
			wc.lpfnWndProc = windowProc;
			wc.hInstance = GetModuleHandleW(nullptr);
			wc.lpszClassName = ClassName;
			return RegisterClassW(&wc) != 0;
		}();
		if (!registered)
			return;
		// A window with an owner is no main window of its program, for tools that look for that
		owner = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, ClassName, L"", WS_POPUP, 0, 0, 0, 0, nullptr, nullptr,
				GetModuleHandleW(nullptr), nullptr);
		window = CreateWindowExW(WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_TOPMOST,
				ClassName, L"", WS_POPUP, info.rcMonitor.left, info.rcMonitor.top, 1, 1, owner, nullptr,
				GetModuleHandleW(nullptr), nullptr);
		if (window == nullptr)
			return;
		SetLayeredWindowAttributes(window, 0, 1, LWA_ALPHA);
		ShowWindow(window, SW_SHOWNOACTIVATE);
	}

	void hide()
	{
		if (window != nullptr)
			DestroyWindow(window);
		if (owner != nullptr)
			DestroyWindow(owner);
		window = owner = nullptr;
		screen = nullptr;
	}

	bool shown() const {
		return window != nullptr;
	}

	void change()
	{
		odd = !odd;
		SetLayeredWindowAttributes(window, 0, odd ? 2 : 1, LWA_ALPHA);
	}

	void handleMessages()
	{
		MSG msg;
		while (window != nullptr && PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE))
			DispatchMessageW(&msg);
	}

private:
	static LRESULT CALLBACK windowProc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam)
	{
		// The focus belongs to the game
		if (message == WM_ACTIVATE && LOWORD(wparam) != WA_INACTIVE)
			SetForegroundWindow(gameWindow);
		return DefWindowProcW(hwnd, message, wparam, lparam);
	}

	static constexpr const wchar_t *ClassName = L"FlycastDot";
	HWND window = nullptr;
	HWND owner = nullptr;
	HMONITOR screen = nullptr;
	bool odd = false;
};

int64_t refreshPeriod(HMONITOR screen)
{
	// In whole Hz
	int64_t period = 0;
	MONITORINFOEXW info {};
	info.cbSize = sizeof(info);
	DEVMODEW mode {};
	mode.dmSize = sizeof(mode);
	if (GetMonitorInfoW(screen, &info)
			&& EnumDisplaySettingsW(info.szDevice, ENUM_CURRENT_SETTINGS, &mode) && mode.dmDisplayFrequency > 1)
		period = 1'000'000'000 / mode.dmDisplayFrequency;
	// The desktop's own is exact, but it is the main screen's: take it when it fits
	DWM_TIMING_INFO timing {};
	timing.cbSize = sizeof(timing);
	LARGE_INTEGER frequency;
	QueryPerformanceFrequency(&frequency);
	if (SUCCEEDED(DwmGetCompositionTimingInfo(nullptr, &timing)) && timing.qpcRefreshPeriod > 0)
	{
		const int64_t exact = (int64_t)timing.qpcRefreshPeriod * 1'000'000'000 / frequency.QuadPart;
		if (period == 0 || std::llabs(exact - period) < period / 50)
			period = exact;
	}
	return period;
}

// Lets the game's screen follow the game when its driver has that turned on. NVIDIA's needs no tearing for it, but a profile
// (nvidia_profile.h).
class ScreenVrr
{
public:
	void check(HWND hwnd)
	{
		const int64_t now = steadyNow();
		const HMONITOR monitor = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
		// At 60 Hz, a screen that follows the game often has no time to show a 30 fps frame twice
		const bool fits = config::VSync && !settings.input.fastForwardMode && lock.refresh > 0 && lock.refresh < 1'000'000'000 / 61
				&& fillsScreen(hwnd) && GetForegroundWindow() == hwnd;
		const bool changed = monitor != screen || lock.refresh != refresh;
		// The user may have changed the driver's settings while another program was in front
		if (changed || (fits && !fitted))
		{
			const DriverVrr before = answer;
			answer = askDriver(monitor);
			if (changed || answer.driver != before.driver || (answer.driver != Driver::Nvidia && answer.on != before.on))
			{
				trial.reset();
				steadySince = 0;
				screenVrr = Status::Nothing;
			}
		}
		screen = monitor;
		refresh = lock.refresh;
		fitted = fits;
		screenDriver = answer.driver;
		screenFollows = lock.refresh > 0 && lock.refresh < 1'000'000'000 / 61 && !trial.gaveUp()
				&& (answer.driver == Driver::Nvidia ? answer.capable && config::NvidiaGSync != nvidia::Off && !nvidia::refused()
						: canTear && answer.on);
		tryTearing(now, fits && !changed && canTear && answer.on && answer.driver != Driver::Nvidia);
		hint(now, fits && !changed);
	}

private:
	void tryTearing(int64_t now, bool allowed)
	{
		const VrrTrial before = trial;
		tearing = trial.update(now, allowed, variableRate());
		pauseLock(trial.needsNoLock());
		const char *name = vrrName(answer.driver);
		const int number = trial.number();
		if (trial.trying() && !before.trying())
		{
			NOTICE_LOG(RENDERER, "Frame pacing: try %d of %d to let the screen follow the game", number, VrrTrial::MaxFailures);
			// The first one often fails because the game still loads
			if (number > 1)
				os_notify(strprintf(i18n::T("Trying to turn on %s again (%d/%d)"), name, number, VrrTrial::MaxFailures).c_str(), 5000,
						i18n::T("The picture may judder or tear for a moment"));
		}
		else if (trial.on() && !before.on())
		{
			NOTICE_LOG(RENDERER, "Frame pacing: the screen follows the game");
			if (before.number() > 1)
				os_notify(strprintf(i18n::T("%s is on"), name).c_str(), 3000);
		}
		else if (before.trying() && !trial.trying() && allowed)
		{
			NOTICE_LOG(RENDERER, "Frame pacing: the screen stays steady");
			if (trial.gaveUp())
			{
				screenVrr = Status::Failed;
				os_notify(strprintf(i18n::T("%s didn't start"), name).c_str(), 6000,
						i18n::T("Using VSync and the Refresh lock instead"));
			}
		}
	}

	// Tells the user when the screen could follow the game, but doesn't
	void hint(int64_t now, bool fits)
	{
		if (variableRate())
			screenVrr = Status::Nothing;
		const bool nvidiaScreen = answer.driver == Driver::Nvidia;
		// NVIDIA's driver doesn't say if the user has it turned on. But then the screen would follow the game by now
		const bool notOn = answer.capable && !variableRate()
				&& (nvidiaScreen ? config::NvidiaGSync != nvidia::Off && !nvidia::restartNeeded() && !nvidia::refused()
						: canTear && !answer.on);
		if (!fits || !notOn)
		{
			steadySince = 0;
			return;
		}
		if (steadySince == 0)
			steadySince = now;
		if (now - steadySince < 5'000'000'000 || screenVrr == Status::NotOn)
			return;
		screenVrr = Status::NotOn;
		if (hinted)
			return;
		hinted = true;
		const char *name = vrrName(answer.driver);
		NOTICE_LOG(RENDERER, "Frame pacing: the screen supports %s, but it isn't on", name);
		os_notify(strprintf(i18n::T("Your screen supports %s, but it isn't on"), name).c_str(), 7000,
				i18n::T("See Settings > Frame Pacing"));
	}

	HMONITOR screen = nullptr;
	int64_t refresh = 0;
	bool fitted = false;
	DriverVrr answer;
	VrrTrial trial;
	int64_t steadySince = 0;
	bool hinted = false;	// once until Flycast closes
};

static void clockThread()
{
	SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
	ComPtr<IDXGIOutput> output;
	Dot dot;
	ScreenVrr vrr;
	int seen = -1;
	int64_t last = 0, checked = 0;
	bool holdSteady = false;
	while (true)
	{
		if (!clockWanted())
		{
			dot.hide();
			checked = 0;
			std::this_thread::sleep_for(std::chrono::milliseconds(100));
			continue;
		}
		const HWND hwnd = gameWindow;
		if (moves != seen)
		{
			seen = moves;
			output = findOutput(hwnd);
			checked = 0;
			holdSteady = false;
		}
		if (steadyNow() - checked > 500'000'000)
		{
			checked = steadyNow();
			if (const int64_t period = refreshPeriod(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST)); std::llabs(period - lock.refresh) > period / 50)
			{
				// Another display mode
				setRefresh(period);
				holdSteady = false;
			}
			vrr.check(hwnd);
			// At 60 Hz, a screen that follows the game often has no time to show a 30 fps frame twice. The dot makes it steady,
			// because Windows then draws every refresh.
			if (variableRate() && lock.refresh > 1'000'000'000 / 61)
				holdSteady = true;
			// Not over a full screen game whose frames can go straight to the screen: the dot would stop that
			const bool direct = fillsScreen(hwnd) && (config::RendererType != RenderType::DirectX9 || dx9Flips);
			if (config::CompositorDot && lockWanted() && (holdSteady || (!variableRate() && !direct)))
				dot.show(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST));
			else
				dot.hide();
			const Path p = dot.shown() ? Path::Dot : drawnWithDesktop(hwnd) ? Path::Desktop : Path::Direct;
			static int traced = -1;
			if (traced != (int)p)
				MEASURE_TRACE("path", traced = (int)p);
			setPath(p);
		}
		if (!output || FAILED(output->WaitForVBlank()))
		{
			std::this_thread::sleep_for(std::chrono::milliseconds(100));
			seen = -1;
			continue;
		}
		const int64_t now = steadyNow();
		// With a frame for every refresh, one is always waiting when the refresh starts
		if (dot.shown() && !frameEveryRefresh())
			dot.change();
		dot.handleMessages();
		if (now - last < 1'000'000)
			// With the screen off, the wait returns at once
			std::this_thread::sleep_for(std::chrono::milliseconds(10));
		else if (refreshTick(now) && !dot.shown())
			// The screen follows the game: look again later
			std::this_thread::sleep_for(std::chrono::seconds(2));
		last = now;
	}
}

void startVblankClock(HWND hwnd)
{
	setRefresh(refreshPeriod(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST)));
	gameWindow = hwnd;
	moves++;
	static const bool started = [] {
		std::thread(clockThread).detach();
		return true;
	}();
	(void)started;
}

}
#endif
