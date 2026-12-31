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
#define Rect AppleRect
#define RGBColor AppleRGBColor
#import <AppKit/AppKit.h>
#undef Rect
#undef RGBColor

#include <SDL.h>
#include <SDL_syswm.h>

namespace pacing
{

void watchScreen(SDL_Window *window, bool moved)
{
	SDL_SysWMinfo info;
	SDL_VERSION(&info.version);
	if (window == nullptr || !SDL_GetWindowWMInfo(window, &info) || info.subsystem != SDL_SYSWM_COCOA)
		return;
	NSScreen *screen = info.info.cocoa.window.screen;
	int64_t period = 0;
	VariableScreen variable;
	if (@available(macOS 12.0, *))
	{
		if (screen != nil && screen.maximumFramesPerSecond > 0)
		{
			period = 1'000'000'000 / screen.maximumFramesPerSecond;
			const CGDirectDisplayID display = [screen.deviceDescription[@"NSScreenNumber"] unsignedIntValue];
			// Set to a fixed rate in the Displays settings, it reports that rate only
			if (screen.maximumRefreshInterval > screen.minimumRefreshInterval * 1.5)
			{
				const bool builtin = CGDisplayIsBuiltin(display);
				variable.name = builtin ? "ProMotion" : "Adaptive-Sync";
				variable.follows = !builtin;
				variable.holds = screen.maximumFramesPerSecond == 120;
				// After its longest time, the screen starts a refresh by itself, and a frame that comes then must wait for the
				// next one. At 50 fps on a 48 Hz screen, 0.8 ms to spare was too little.
				variable.longest = (int64_t)(screen.maximumRefreshInterval * 1e9) - 1'800'000;
			}
			else {
				variable.holds = screen.maximumFramesPerSecond == 100 || screen.maximumFramesPerSecond == 120;
			}
		}
	}
	setVariableScreen(variable);
	if (moved || period != lock.refresh)
		setRefresh(period);
}

}
