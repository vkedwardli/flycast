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
// Some drivers only let the screen follow the game when frames may tear. Whether the screen then really follows shows in its
// refreshes. So try it for a moment, and go back when it doesn't.
#pragma once
#include <cstdint>

namespace pacing
{

class VrrTrial
{
public:
	// Call this a few times per second while a game runs. Times are in ns.
	// allowed: nothing speaks against a try. variable: the screen follows the game.
	// Returns whether frames may tear.
	bool update(int64_t now, bool allowed, bool variable)
	{
		if (now - last > MaxGap)
			// A menu was open
			started = now;
		last = now;
		if (!allowed)
			state = Idle;
		else switch (state)
		{
		case Idle:
			started = now;
			state = gaveUp() || now < nextTry ? Pausing : Watching;
			break;
		case Watching:
			// Some drivers let the screen follow the game without tearing. Then there is nothing to do
			if (variable)
				started = now;
			else if (now - started >= WatchTime)
				start(now);
			break;
		case Pausing:
			if (!variable && !gaveUp() && now >= nextTry)
				start(now);
			break;
		case Trying:
			if (variable)
			{
				state = On;
				failures = 0;
			}
			else if (now - started >= TryTime)
			{
				// A loading screen can hide it, so try again later
				failures++;
				pause(now);
			}
			break;
		case On:
			if (!variable)
				pause(now);
			break;
		}
		return trying() || on();
	}
	// Something has changed that can make a new try work
	void reset() {
		*this = VrrTrial();
	}

	bool trying() const {
		return state == Trying;
	}
	bool on() const {
		return state == On;
	}
	// A game that runs in step with the screen can hide that the screen follows it
	bool needsNoLock() const {
		return state == Watching || state == Trying;
	}
	// While trying: which try this is, from 1
	int number() const {
		return failures + 1;
	}
	bool gaveUp() const {
		return failures >= MaxFailures;
	}

	static constexpr int64_t WatchTime = 3'000'000'000;
	static constexpr int64_t TryTime = 2'500'000'000;
	static constexpr int64_t Pause = 15'000'000'000;
	static constexpr int64_t MaxGap = 1'000'000'000;
	static constexpr int MaxFailures = 3;

private:
	enum { Idle, Watching, Pausing, Trying, On } state = Idle;
	int64_t started = 0;
	int64_t last = 0;
	int64_t nextTry = INT64_MIN;
	int failures = 0;

	void start(int64_t now)
	{
		state = Trying;
		started = now;
	}
	void pause(int64_t now)
	{
		state = Pausing;
		nextTry = now + Pause;
	}
};

}
