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
#include "metal_presenter.h"
#include "precise_wait.h"
#include "ui/measure.h"

#include <thread>

namespace pacing
{

void MetalPresenter::countOnTheWay(id<CAMetalDrawable> drawable)
{
	if (@available(macOS 10.15.4, *))
	{
		++*onTheWay;
		[drawable addPresentedHandler:[count = onTheWay](id<MTLDrawable>) {
			--*count;
		}];
	}
}

void MetalPresenter::reset()
{
	last = waiting = nil;
	onTheWay = std::make_shared<std::atomic<int>>(0);
}

void MetalPresenter::present(id<MTLCommandBuffer> buffer, id<CAMetalDrawable> drawable, bool fullscreen)
{
	if (@available(macOS 10.15.4, *))
	{
		const u32 number = count++;
		framePresented(number, steadyNow(), fullscreen);
		[drawable addPresentedHandler:^(id<MTLDrawable> shown) {
			if (shown.presentedTime > 0)
				frameShown(number, steadyTime((int64_t)(shown.presentedTime * 1e9)), true);
		}];
	}
	if (measure_trace_on)
	{
		const int n = (int)count - 1;
		[buffer addCompletedHandler:^(id<MTLCommandBuffer> done) {
			measure_trace("gpustart", steadyTime((int64_t)(done.GPUStartTime * 1e9)), n);
			measure_trace("gpuend", steadyTime((int64_t)(done.GPUEndTime * 1e9)), n);
		}];
	}
	countOnTheWay(drawable);
	last = drawable;
	waitUntil = holdNewFrame(steadyNow(), fullscreen);
	if (waitUntil != 0)
		waiting = drawable;
	else
		[buffer presentDrawable:drawable];
}

void MetalPresenter::committed(id<MTLCommandBuffer> buffer)
{
	if (waiting == nil)
		return;
	if (const int64_t left = waitUntil - steadyNow(); left > 0)
		std::this_thread::sleep_for(std::chrono::nanoseconds(left));
	// The screen only waits for drawing that is in the GPU's line already
	[buffer waitUntilScheduled];
	[waiting present];
	waiting = nil;
}

bool MetalPresenter::repeat(CAMetalLayer *layer, id<MTLCommandQueue> queue)
{
	if (last == nil || *onTheWay >= repeatLimit())
		return false;
	@autoreleasepool
	{
		id<CAMetalDrawable> drawable = [layer nextDrawable];
		if (drawable == nil)
			return false;
		// The last frame can still be read: it is on the screen, or on its way there
		id<MTLTexture> from = last.texture;
		id<MTLTexture> to = drawable.texture;
		if (from.width != to.width || from.height != to.height)
			return false;
		id<MTLCommandBuffer> buffer = [queue commandBuffer];
		buffer.label = @"Repeat Frame";
		id<MTLBlitCommandEncoder> blit = [buffer blitCommandEncoder];
		[blit copyFromTexture:from toTexture:to];
		[blit endEncoding];
		countOnTheWay(drawable);
		if (measure_trace_on)
		{
			[buffer addCompletedHandler:^(id<MTLCommandBuffer> done) {
				measure_trace("rgpustart", steadyTime((int64_t)(done.GPUStartTime * 1e9)));
				measure_trace("rgpuend", steadyTime((int64_t)(done.GPUEndTime * 1e9)));
			}];
			if (@available(macOS 10.15.4, *))
				[drawable addPresentedHandler:^(id<MTLDrawable> shown) {
					measure_trace("rshown", shown.presentedTime > 0 ? steadyTime((int64_t)(shown.presentedTime * 1e9)) : 0);
				}];
		}
		[buffer presentDrawable:drawable];
		[buffer commit];
		last = drawable;
	}
	return true;
}

}
