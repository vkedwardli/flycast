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
// The Refresh lock with a clock that knows every refresh (vblank_clock_win.cpp). It works with all renderers.
#include "refresh_lock.h"
#include "precise_wait.h"

#if defined(USE_FRAME_PACING) && defined(_WIN32)
#include "log/Log.h"
#include "ui/measure.h"

#include <bitset>
#include <cstdlib>
#include <mutex>

namespace pacing
{

static std::atomic<int64_t> clockTime { 0 };	// a recent refresh. 0: the clock doesn't run
static std::atomic<bool> variable { false };
static std::atomic<bool> paused { false };
static std::atomic<Path> path { Path::Desktop };
static std::atomic<bool> everyRefresh { false };
static std::atomic<bool> menuShown { true };	// a menu may have left a frame in the line to the screen

int64_t refreshNear(int64_t ns)
{
	const int64_t clock = clockTime;
	return clock != 0 && !variable && !paused && std::llabs(ns - clock) < 200'000'000 ? clock : 0;
}

bool clockWanted() {
	return steadyNow() - lastWake() < 1'000'000'000;
}

bool variableRate() {
	return variable;
}

void pauseLock(bool pause) {
	paused = pause;
}

bool frameEveryRefresh() {
	return everyRefresh;
}

void setPath(Path path) {
	pacing::path = path;
}

bool dotShown() {
	return path == Path::Dot;
}

void otherPresent() {
	menuShown = true;
}

void setRefresh(int64_t period)
{
	lock.refresh = period;
	clockTime = 0;
	variable = false;
}

// A screen with a variable rate (G-SYNC, FreeSync) holds each refresh until the game presents, so its refreshes come at the
// game's times. A steady screen has them all on one grid. Of 17 refreshes in a row, 15 to 17 were on one grid (within
// 0.1 ms) with a steady rate, and mostly 2 to 13 with a variable one. In windows, some wakes of the clock come later than
// that, but most are still one refresh apart. One group of 17 can mislead, so a change takes 2 or 3 of them.
// Returns true when 17 more refreshes came at a variable rate.
static bool checkVariableRate(int64_t ns, int64_t refresh)
{
	constexpr int Group = 17;
	static int64_t times[Group];
	static int count, others;
	MEASURE_TRACE("vb", ns);
	if (count > 0 && ns - times[count - 1] > 200'000'000)
		// the clock was off
		count = others = 0;
	times[count++] = ns;
	if (count < Group)
		return false;
	int oneApart = 0, onGrid = 0;
	for (int i = 1; i < Group; i++)
		oneApart += std::llabs(times[i] - times[i - 1] - refresh) < refresh / 20;
	for (int i = 0; i < Group; i++)
	{
		int near = 0;
		for (int j = 0; j < Group; j++)
			near += std::abs(wrap((double)(times[j] - times[i]), (double)refresh)) < 100'000;
		onGrid = std::max(onGrid, near);
	}
	times[0] = ns;
	count = 1;
	const bool was = variable;
	const bool other = was ? oneApart >= 14 || onGrid >= 15 : oneApart <= 11 && onGrid <= 13;
	others = other ? others + 1 : 0;
	if (others >= (was ? 3 : 2))
	{
		others = 0;
		variable = !was;
		MEASURE_TRACE("vrate", !was);
		INFO_LOG(RENDERER, "Frame pacing: the screen's rate is %s", was ? "steady" : "variable");
	}
	return was && !other;
}

bool refreshTick(int64_t ns)
{
	static int64_t period;
	static int off;
	const int64_t refresh = lock.refresh;
	if (refresh <= 0)
		return false;
	const bool pause = checkVariableRate(ns, refresh);
	const int64_t last = clockTime;
	double late = 0;
	if (last != 0 && refresh == period && ns - last < 1'000'000'000)
	{
		late = wrap((double)(ns - last), (double)refresh);
		if (std::abs(late) > 1'000'000)
		{
			// The clock's thread woke late: skip this one. 10 in a row: the screen's refreshes moved, start over
			if (++off < 10)
				return pause;
			late = 0;
		}
		else
			// A wake comes at its refresh or a little after it: follow an early one fast, a late one slowly
			late *= late < 0 ? 0.5 : 0.95;
	}
	off = 0;
	period = refresh;
	clockTime = ns - (int64_t)late;
	return pause;
}

namespace
{

// How the last 300 frames spread around the usual (median) one. A vblank's start sets when a frame starts, but some frames
// take the emulator or the GPU longer. All times are ns after the usual present.
class FrameTimes
{
public:
	double slowPresent = 0;			// the slowest present. The 4th slowest: a few hitches don't count
	double slowReady = 4'000'000;	// when the GPU was done with the slowest frame, counted the same way
	double fastReady = 0;			// when it was done with a fast one (10th percentile)

	void reset() {
		*this = FrameTimes();
	}

	// work: from the vblank's start to the present, gpu: from there until the GPU was done
	void add(int64_t work, int64_t gpu, int64_t grid)
	{
		if (work <= 0 || work >= grid)
			return;
		presents[next] = (double)work;
		readies[next] = (double)(work + gpu);
		next = (next + 1) % Frames;
		count = std::min(count + 1, Frames);
		if (next % 15 != 0 || count < 60)
			return;
		const double usual = nth(presents, count / 2);
		const int slow = count - 1 - count / 100;
		slowPresent = std::max(0.0, nth(presents, slow) - usual);
		slowReady = std::max(0.0, nth(readies, slow) - usual);
		fastReady = std::max(0.0, nth(readies, count / 10) - usual);
	}

private:
	static constexpr int Frames = 300;
	double presents[Frames], readies[Frames];
	int count = 0, next = 0;

	double nth(const double *from, int n) const
	{
		double v[Frames];
		std::copy(from, from + count, v);
		std::nth_element(v, v + n, v + count);
		return v[n];
	}
};

// The line to the screen, for renderers whose frames wait in it: each frame shows at the first refresh after the GPU is done
// with it, and one refresh or more after the frame before. When the game runs at exactly the screen's rate, a frame that got
// stuck there (after a slow frame or a menu) stays, and every frame shows a refresh late.
class Line
{
public:
	int64_t drawTime = 0;	// how long the GPU drew the last frame

	// doneNs: when the GPU was done, or when the wait for it gave up (done = false). Returns how many frames are stuck, once
	// 12 frames in a row waited behind another. When frames get stuck again soon, this GPU needs the spare one: wait twice
	// as long each time before the next try.
	int stuck(int64_t presentNs, int64_t doneNs, bool done, int64_t clock, int64_t refresh)
	{
		constexpr int64_t Flip = 500'000;	// what a drawn frame needs to get to the screen
		clockNo += std::llround((double)(clock - lastClock) / refresh);
		lastClock = clock;
		const auto refreshAfter = [&](int64_t ns) {
			return clockNo + (long long)std::ceil((double)(ns - clock) / refresh);
		};
		// With two buffers, the GPU can't start to draw before the last frame is on the screen
		const int64_t freed = clock + (shown - clockNo) * refresh;
		const bool waited = freed > presentNs && (freed < doneNs || !done);
		if (waited && !done)
			doneNs = freed + quickest;
		drawTime = doneNs - (waited ? freed : presentNs);
		quickest = std::min(quickest + 10'000, drawTime);
		const long long first = refreshAfter(presentNs + quickest + Flip);	// with an empty line
		shown = std::clamp(std::max(shown + 1, refreshAfter(doneNs + Flip)), first, first + 3);
		if (menuShown.exchange(false))
			shown = first + 1;
		behind = shown > first ? behind + 1 : 0;
		if (behind < 12 || doneNs < quietUntil)
			return 0;
		behind = 0;
		pause = doneNs - quietUntil < 30'000'000'000 ? std::min<int64_t>(pause * 2, 160'000'000'000) : 1'000'000'000;
		quietUntil = doneNs + pause;
		return (int)(shown - first);
	}

private:
	int64_t lastClock = 0, quietUntil = 0, pause = 0;
	int64_t quickest = 2'000'000;		// the quickest recent frame
	long long clockNo = 0, shown = 0;	// refreshes, counted
	int behind = 0;
};

struct Presented
{
	u32 id;
	int64_t ns;
};

}

// Render thread only
static FrameTimes frameTimes;
static int64_t frameWake;		// the start of the vblank the frame came from
static bool frameNew;
static int64_t presentTime;		// the last present
static int64_t presentGap;		// the time between the last two
static int64_t frameWork;		// from the vblank's start to the present
static int64_t usualAim;		// how long before a refresh the usual frame should be presented
static double missExtra;		// how much of that came from missed refreshes
static Presented presents[16];

void frameStarted(int64_t wake, bool newFrame)
{
	frameWake = wake;
	frameNew = newFrame;
}

int64_t takeFrameWake()
{
	const bool isNew = frameNew;
	frameNew = false;
	return isNew ? frameWake : 0;
}

// The main board's clock sets when the vblanks of the other boards start, anywhere between two refreshes. So their frames go
// to the screen 1 ms after a refresh, always the same one after their vblank.
int64_t boardPresentTime(int64_t readyNs)
{
	const int64_t vblank = takeFrameWake(), clock = refreshNear(readyNs), refresh = lock.refresh;
	if (vblank == 0 || clock == 0 || refresh <= 0 || !lockWanted())
		return 0;
	const auto nearestSlot = [&](int64_t ns) {
		return clock + 1'000'000 + std::llround((double)(ns - clock - 1'000'000) / refresh) * refresh;
	};
	static int64_t ideal, lastVblank;	// ideal: between two refreshes when the game doesn't fit the screen evenly, as at 100 Hz
	static int late, early;		// frames in a row
	ideal += vblank - lastVblank;
	lastVblank = vblank;
	int64_t slot = nearestSlot(ideal);
	ideal += (slot - ideal) / 10;
	const int64_t left = slot - readyNs;
	late = left < 0 ? late + 1 : 0;
	early = left > refresh + 1'000'000 ? early + 1 : 0;
	if (late >= 3 || early >= 60 || std::llabs(left) > 3 * refresh)
	{
		late = early = 0;
		slot = ideal = nearestSlot(readyNs + refresh / 2 + 500'000);
	}
	// A wait longer than a frame of the game stops this board, and with it the whole cabinet
	const int64_t longest = std::max<int64_t>(refresh, 14'000'000) + 1'000'000;
	while (slot - readyNs > longest)
		slot -= refresh;
	MEASURE_TRACE("hold", (slot - readyNs) / 1000);
	return slot;
}

int64_t gpuWaitTime()
{
	if (lock.grid == 0 || presentTime == 0 || refreshNear(presentTime) == 0)
		return 0;
	// Don't hold up the next frame
	return std::min<int64_t>(presentGap * 3 / 4, 25'000'000);
}

void gpuDone(int64_t ns, bool done, bool inLine)
{
	static Line line;
	const int64_t clock = refreshNear(ns), refresh = lock.refresh;
	if (clock == 0 || refresh == 0)
		return;
	const int stuck = line.stuck(presentTime, ns, done, clock, refresh);
	MEASURE_TRACE("gpu", (ns - presentTime) / 1000);
	if (stuck > 0)
		MEASURE_TRACE("stuck", inLine ? stuck : -stuck);
	if (stuck > 0 && inLine)
		lock.drain = stuck;
	frameTimes.add(frameWork, line.drawTime, lock.grid);
}

// The vblanks' starts move until each frame is presented a set time before a refresh
void lockBeforePresent(int64_t ns)
{
	const int64_t clock = refreshNear(ns), refresh = lock.refresh, grid = lock.grid, phase = lock.phase;
	if (clock == 0 || grid == 0 || phase < 0)
		return;
	static int64_t timesGrid;
	if (grid != timesGrid)
	{
		timesGrid = grid;
		frameTimes.reset();
		missExtra = 0;
	}
	presentGap = ns - presentTime;
	presentTime = ns;
	frameWork = frameWake > 0 ? ns - frameWake : 0;
	static int everies;		// one bit for each of the last 5 frames
	everies = (everies << 1 | (presentGap < refresh * 3 / 2)) & 31;
	const bool every = std::bitset<5>(everies).count() >= 3;
	everyRefresh = every;

	// The time from the present to the refresh, in which the GPU draws the frame
	double aim;
	if (path == Path::Desktop && !every)
		// Windows draws the desktop when the first program has something new. Right after a refresh, that is this frame. A
		// frame for every refresh needs no such thing: one is always waiting when the refresh starts.
		aim = refresh - 1'000'000;
	else
	{
		// The slowest frame is done 2 ms before the refresh. But no fast frame may make the refresh before, and none is
		// presented before the last one is on the screen
		aim = std::max(4'000'000.0, frameTimes.slowReady + 2'000'000) + (path == Path::Direct ? missExtra : 0);
		aim = std::min(aim, refresh - 1'000'000 + (every ? 0 : frameTimes.fastReady));
	}
	usualAim = (int64_t)(aim - frameTimes.slowPresent);

	// The time left until the refresh the frame is meant for. When the aim changes, the presents move there without crossing
	// a refresh: a frame on the wrong side of one shows a refresh too early or too late.
	static double lefts[3];		// the last frames': one late frame mustn't move the vblanks
	static double left;			// the middle one
	static int next;
	const double toNext = (double)(((clock - ns) % grid + grid) % grid);
	lefts[next] = toNext + std::round((left - toNext) / grid) * grid;
	next = (next + 1) % 3;
	left = median3(lefts);
	// The frames miss their refresh, or are much too early for it: they are meant for another one
	const double move = left < -1'000'000 ? grid : left > std::max(aim, (double)grid) + 1'000'000 ? -grid : 0;
	for (double& l : lefts)
		l += move;
	left += move;
	lock.setPhase(phase + std::clamp((left - aim) * 0.05, -250'000.0, 250'000.0));
	MEASURE_TRACE("clock", (long long)((left - aim) / 1000));
}

void framePresented(u32 id, int64_t ns, bool fullscreen) {
	presents[id % std::size(presents)] = { id, ns };
}

// Whether a frame's screen time keeps the usual distance from the refreshes, within 0.5 ms. The usual distance is the one
// most of the last 61 frames share.
static bool plausible(int64_t shownNs, int64_t clock, int64_t refresh)
{
	constexpr int Frames = 61;
	static double offs[Frames];
	static double usual;
	static int count, next;
	static int64_t period;
	if (refresh != period)
	{
		period = refresh;
		count = next = 0;
	}
	const double off = wrap((double)(shownNs - clock), (double)refresh);
	offs[next] = off;
	next = (next + 1) % Frames;
	count = std::min(count + 1, Frames);
	if (count <= 10 || next % 10 == 0)
	{
		int most = 0;
		for (int i = 0; i < count; i++)
		{
			int near = 0;
			for (int j = 0; j < count; j++)
				near += std::abs(wrap(offs[i] - offs[j], (double)refresh)) <= 250'000;
			if (near > most)
			{
				most = near;
				usual = offs[i];
			}
		}
	}
	return std::abs(wrap(off - usual, (double)refresh)) <= 500'000;
}

// Frames presented on time that still missed their refresh needed longer, so the next ones go 0.5 ms earlier. One miss alone
// changes nothing: any GPU has a slow frame now and then. About 20 s without a miss: 0.25 ms later again.
// When all frames miss, they show evenly but a refresh late. Up to 6 ms earlier may save that refresh.
void frameShown(u32 id, int64_t shownNs, bool exact)
{
	const int64_t refresh = lock.refresh;
	const Presented& p = presents[id % std::size(presents)];
	const int64_t clock = p.id == id ? refreshNear(p.ns) : 0;
	if (shownNs <= 0 || refresh == 0 || clock == 0 || !plausible(shownNs, clock, refresh)
			|| path != Path::Direct || !exact)
		return;
	static int waits[9];	// the last frames: how many refreshes later than the first possible one they showed
	static int count, next, good, allLate;
	static bool gaveUp;
	static int64_t watched, lastMiss;
	if (refresh != watched)
	{
		watched = refresh;
		count = next = good = allLate = 0;
		gaveUp = false;
	}
	const int64_t left = ((clock - p.ns) % refresh + refresh) % refresh;
	const int wait = (int)std::llround((double)(shownNs - p.ns - left) / refresh);
	if (count == 9)
	{
		int v[9];
		std::copy(waits, waits + 9, v);
		std::nth_element(v, v + 4, v + 9);
		allLate = v[4] >= 1 ? allLate + 1 : 0;
		if (allLate >= 30 && !gaveUp)
		{
			allLate = good = 0;
			// No use: frames wait in line, or the GPU takes longer still
			gaveUp = missExtra >= 6'000'000;
			missExtra = gaveUp ? 0 : std::min(missExtra + 1'000'000, 6'000'000.0);
		}
		else if (wait > v[4] && left > usualAim - 1'000'000)
		{
			good = 0;
			if (p.ns - lastMiss < 5'000'000'000)
				missExtra = std::min(missExtra + 500'000, 6'000'000.0);
			lastMiss = p.ns;
		}
		else if (++good >= 900)
		{
			good = 0;
			missExtra = std::max(missExtra - 250'000, 0.0);
		}
	}
	waits[next] = wait;
	next = (next + 1) % 9;
	count = std::min(count + 1, 9);
}

}
#endif
