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
#include "dx_present.h"

#ifdef USE_FRAME_PACING
#include "refresh_lock.h"
#include "precise_wait.h"
#include "vblank_clock_win.h"
#include "windows/comptr.h"

#include <d3d9.h>
#include <dxgi1_3.h>

namespace pacing
{

// The screen showed present number `present` at the refresh `shown`. `refresh` was at the time `qpc`
static void reportShown(UINT present, UINT shown, UINT refresh, int64_t qpc, bool exact)
{
	LARGE_INTEGER now, frequency;
	QueryPerformanceCounter(&now);
	QueryPerformanceFrequency(&frequency);
	const int64_t refreshTime = steadyNow() + (qpc - now.QuadPart) * 1'000'000'000 / frequency.QuadPart;
	frameShown(present, refreshTime - (int64_t)(refresh - shown) * lock.refresh, exact);
}

void dx11Presented(IDXGISwapChain *swapchain, HWND hwnd, int64_t ns)
{
	static UINT last;
	UINT count;
	if (FAILED(swapchain->GetLastPresentCount(&count)))
		return;
	framePresented(count, ns, fillsScreen(hwnd));
	DXGI_FRAME_STATISTICS stats {};
	if (FAILED(swapchain->GetFrameStatistics(&stats)) || stats.PresentCount == 0 || stats.PresentCount == last)
		return;
	last = stats.PresentCount;
	// The refresh is exact only for a frame that went straight to the screen. Otherwise it may be a later one.
	bool exact = false;
	ComPtr<IDXGISwapChainMedia> media;
	DXGI_FRAME_STATISTICS_MEDIA mediaStats {};
	if (SUCCEEDED(swapchain->QueryInterface(IID_PPV_ARGS(&media.get())))
			&& SUCCEEDED(media->GetFrameStatisticsMedia(&mediaStats)))
		exact = mediaStats.CompositionMode == DXGI_FRAME_PRESENTATION_MODE_OVERLAY;
	reportShown(stats.PresentCount, stats.PresentRefreshCount, stats.SyncRefreshCount, stats.SyncQPCTime.QuadPart, exact);
}

void dx9Presented(IDirect3DDevice9 *device, HWND hwnd, int64_t ns)
{
	static UINT last;
	ComPtr<IDirect3DSwapChain9> swapchain;
	ComPtr<IDirect3DSwapChain9Ex> swapchainEx;
	UINT count;
	if (FAILED(device->GetSwapChain(0, &swapchain.get())) || FAILED(swapchain.as(swapchainEx))
			|| FAILED(swapchainEx->GetLastPresentCount(&count)))
		return;
	framePresented(count, ns, fillsScreen(hwnd));
	D3DPRESENTSTATS stats {};
	if (FAILED(swapchainEx->GetPresentStats(&stats)) || stats.PresentCount == 0 || stats.PresentCount == last)
		return;
	last = stats.PresentCount;
	reportShown(stats.PresentCount, stats.PresentRefreshCount, stats.SyncRefreshCount, stats.SyncQPCTime.QuadPart, true);
}

}
#endif
