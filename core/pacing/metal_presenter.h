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
// Hands frames to a CAMetalLayer at the right time, and tells the Refresh lock when the screen showed them. For the Metal
// renderer, and for OpenGL (gl_layer.h). Render thread
#pragma once
#import "rend/metal/metal_apple.h"
#include "refresh_lock.h"

#include <memory>

namespace pacing
{

class MetalPresenter
{
public:
	// Adds a new frame's present to its command buffer, before the commit
	void present(id<MTLCommandBuffer> buffer, id<CAMetalDrawable> drawable, bool fullscreen);
	// After the commit. A frame that is early waits here for its time, while the GPU draws it
	void committed(id<MTLCommandBuffer> buffer);
	// Shows the last frame again. False when enough frames are on their way to the screen
	bool repeat(CAMetalLayer *layer, id<MTLCommandQueue> queue);
	// The layer has new drawables: another size, or sync turned on or off
	void reset();

private:
	void countOnTheWay(id<CAMetalDrawable> drawable);

	std::shared_ptr<std::atomic<int>> onTheWay = std::make_shared<std::atomic<int>>(0);
	id<CAMetalDrawable> last = nil;
	id<CAMetalDrawable> waiting = nil;	// not handed over yet
	int64_t waitUntil = 0;
	u32 count = 0;
};

}
