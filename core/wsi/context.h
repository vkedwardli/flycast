/*
    Created on: Oct 18, 2019

	Copyright 2019 flyinghead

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
#pragma once
#include "emulator.h"
#include <string>
#include <cassert>

void initRenderApi(void *window = nullptr, void *display = nullptr);
void termRenderApi();
void switchRenderApi();

class GraphicsContext
{
public:
	virtual ~GraphicsContext();
	virtual void resize() {}
	virtual std::string getDriverName() = 0;
	virtual std::string getDriverVersion() = 0;
	virtual bool isAMD() = 0;
	virtual bool hasPerPixel() { return false; }
	// Set the game swap interval: 1 for 60 FPS, 2 for 30 FPS
	virtual void setSwapInterval(int interval) {}

	// Frame pacing. Wait until the screen can take a new frame
	virtual void waitPresentReady() {}
	// This frame's drawing ends here, for waitGpu()
	virtual void endDrawing() {}
	// Wait until the GPU has drawn the last frame. False if it takes longer than that
	virtual bool waitGpu(int64_t timeoutNs) { return false; }
	// Whether frames wait in line for the screen. Otherwise a new frame replaces one that waits
	virtual bool framesWaitInLine() { return true; }
	// Show the last frame again. False if it can't be done now
	virtual bool repeatFrame() { return false; }

	void setWindow(void *window, void *display = nullptr) {
		this->window = window;
		this->display = display;
	}
	void getWindow(void **pwindow, void **pdisplay) const {
		*pwindow = window;
		*pdisplay = display;
	}

	static GraphicsContext *Instance() {
		return instance;
	}
	static void Term()
	{
		if (instance != nullptr) {
			delete instance;
			assert(instance == nullptr);
		}
	}

protected:
	GraphicsContext(void *window, void *display = nullptr);

	void *window = nullptr;
	void *display = nullptr;

private:
	static void onEvent(Event event, void *arg);
	static GraphicsContext *instance;
};
