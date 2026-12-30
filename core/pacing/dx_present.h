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
// Windows: what the DirectX renderers need for frame pacing. Main thread
#pragma once
#include "pacing.h"
#include "precise_wait.h"

#include <windows.h>
#include <dxgi.h>

struct IDirect3DDevice9;

namespace pacing
{

#ifdef USE_FRAME_PACING

// After each present, which started at ns: read when the screen showed the last frames
void dx11Presented(IDXGISwapChain *swapchain, HWND hwnd, int64_t ns);
void dx9Presented(IDirect3DDevice9 *device, HWND hwnd, int64_t ns);
// Whether the renderer can present frames that may tear
void setCanTear(bool can);
// Before a present, with VSync on: whether this frame may tear, so that the screen follows the game (vblank_clock_win.cpp)
bool mayTear();

#else

inline void shortSleep() {}
inline void dx11Presented(IDXGISwapChain *swapchain, HWND hwnd, int64_t ns) {}
inline void setCanTear(bool can) {}
inline bool mayTear() { return false; }

#endif
}
