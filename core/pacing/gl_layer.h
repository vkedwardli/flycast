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
// macOS: OpenGL draws as always, but its frames reach the window through a Metal layer over it. OpenGL itself shows 60 frames
// a second at most and doesn't tell when. Through the layer it gets the same pacing as the Metal renderer.
#pragma once
#include "pacing.h"

namespace pacing::gllayer
{

// Main thread, once the GL context exists. False: OpenGL shows its frames itself
bool init(SDL_Window *window);
void term();
bool active();
// Shows the back buffer. sync: at a refresh. False: the window has a new size, swap once so that OpenGL notices
bool present(int width, int height, bool fullscreen, bool sync);
// Shows the last frame again
bool repeat();

}
