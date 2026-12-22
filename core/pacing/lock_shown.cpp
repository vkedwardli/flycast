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
// The Refresh lock on macOS. The times at which the screen showed the last frames tell where the refreshes are, and how
// long before one a frame must be presented. Also keeps a ProMotion or Adaptive-Sync screen at its full rate.
#include "refresh_lock.h"
#include "precise_wait.h"

#if defined(USE_FRAME_PACING) && defined(__APPLE__)
#include "cfg/option.h"
#include "log/Log.h"
#include "ui/measure.h"

#include <cstdlib>
#include <mutex>
#include <thread>
#include <time.h>

namespace pacing
{

static std::atomic<int64_t> lastShown { 0 };	// the last refresh that showed a frame. 0: none yet on this screen
static std::atomic<bool> screenChanged { true };
static VariableScreen variable;	// has the mutex
static std::atomic<bool> holds { false };		// VariableScreen::holds
static std::atomic<bool> following { false };	// the screen follows the game
static std::atomic<int64_t> repeatsSooner { 0 };	// see handOverTime()
// With repeats, how long a frame's vblank and drawing may take, so that the frame still goes at its time
static std::atomic<int64_t> slowWork { 0 };		// for nearly all of the last 300 frames. 0: unknown
static std::atomic<int64_t> plannedWork { 0 };	// for the last frame. 0: unknown
static std::atomic<int> usualLine { 1 };		// how many frames are on their way to the screen when the next one goes

// Render thread
static int64_t frameWake;	// the start of the last vblank before the emulator queued the frame. 0: nothing paces the game
static int64_t repeatWait;	// how long the frame waited for a repeat before it was drawn. See waitForRepeat()

struct Presented
{
	u32 id;
	int64_t ns;
	bool fullscreen;
	int64_t work;	// from the vblank's start to the present, without the wait. 0: unknown
	int64_t wait;	// for a repeat
};
static std::mutex mutex;
static Presented presents[16];

int64_t refreshNear(int64_t ns) {
	return variableRate() ? 0 : (int64_t)lastShown;
}

void setRefresh(int64_t period)
{
	lock.refresh = period;
	lastShown = 0;
	screenChanged = true;
}

int64_t steadyTime(int64_t uptimeNs) {
	return uptimeNs - (int64_t)clock_gettime_nsec_np(CLOCK_UPTIME_RAW) + steadyNow();
}

void setVariableScreen(const VariableScreen& screen)
{
	const std::lock_guard<std::mutex> _(mutex);
	variable = screen;
	holds = screen.holds;
}

VariableScreen variableScreen()
{
	const std::lock_guard<std::mutex> _(mutex);
	return variable;
}

bool variableRate() {
	return following && enabled() && config::VSync;
}

void frameStarted(int64_t wake, bool newFrame) {
	frameWake = wake;
}

void framePresented(u32 id, int64_t ns, bool fullscreen)
{
	const std::lock_guard<std::mutex> _(mutex);
	measure_present_number(id);
	presents[id % std::size(presents)] = { id, ns, fullscreen,
			frameWake > 0 && ns > frameWake + repeatWait ? ns - frameWake - repeatWait : 0, repeatWait };
}

static bool repeatsWanted() {
	return enabled() && holds && !following && config::SteadyProMotion && lockWanted() && lock.refresh > 0;
}

// With repeats: when all frames go to the screen, new ones too: this long after a refresh. A frame that goes soon enough shows
// at the second refresh from there. On an M2 Max, frames started to miss it from 4.5 ms on in windows and 7 ms on in full
// screen, so both have 2.5 ms to spare.
static double handOverTime(bool fullscreen) {
	static const double test = std::getenv("GDXSV_TEST_HAND_US") != nullptr ? std::atof(std::getenv("GDXSV_TEST_HAND_US")) * 1000 : 0;
	if (test != 0)
		return test;
	return fullscreen ? 4'500'000 : 2'000'000;
}

// Whether a frame's screen time is on the grid of the last ones, within 0.5 ms. 8 in a row that aren't mean that the grid moved.
static bool onGrid(int64_t shownNs, int64_t refresh)
{
	static int64_t period;
	static double phase = -1;
	static double offs[8];
	static int off;
	const double p = (double)(shownNs % refresh);
	if (refresh != period || phase < 0)
	{
		period = refresh;
		phase = p;
		off = 0;
		return true;
	}
	const double error = wrap(p - phase, (double)refresh);
	if (std::abs(error) <= 500'000)
	{
		off = 0;
		phase = std::fmod(phase + error * 0.1 + refresh, (double)refresh);
		return true;
	}
	offs[off++] = p;
	if (off < 8)
		return false;
	// The one nearest the others
	double best = 1e30;
	for (double candidate : offs)
	{
		double sum = 0;
		for (double other : offs)
			sum += std::abs(wrap(candidate - other, (double)refresh));
		if (sum < best)
		{
			best = sum;
			phase = candidate;
		}
	}
	off = 0;
	return std::abs(wrap(p - phase, (double)refresh)) <= 500'000;
}

static double soonest = -1;	// the shortest time from a present to the screen in this window mode. < 0: none yet

// Frames that wait in line for the screen. A frame that misses its refresh pushes all later ones a refresh back, and a screen
// about as fast as the game never catches up. So when frames keep reaching the screen too late, let it show one from the line.
// aim: how long the lock wants them to take. Unlocked: more than a refresh over the soonest is too late.
// Returns true when that didn't help: no frame was waiting, and the lock wants them sooner than they can get there.
static constexpr double Unlocked = -1, Searching = -2;
static bool checkLine(double latency, bool fullscreen, double aim)
{
	static bool lastFullscreen;
	static double last[3];
	static int seen, late, cooldown, sinceDrain, shorter, failed;
	static double drainedAt;	// the frames' latency when the last drain started
	static bool worked;
	if (screenChanged.exchange(false) || fullscreen != lastFullscreen)
	{
		lastFullscreen = fullscreen;
		soonest = -1;
		seen = late = cooldown = failed = 0;
		sinceDrain = 1000;
	}
	// Single frames were reported far too soon
	last[seen++ % 3] = latency;
	if (seen >= 3 && (soonest < 0 || median3(last) < soonest))
		soonest = median3(last);
	const int64_t refresh = lock.refresh, game = lock.game;
	if (refresh == 0 || game == 0 || refresh < game * 3 / 4)
	{
		// A faster screen empties the line by itself
		late = 0;
		return false;
	}
	sinceDrain++;
	shorter = latency < drainedAt - refresh / 2.0 ? shorter + 1 : 0;
	if (shorter >= 2)
		worked = true;
	if (cooldown > 0)
	{
		// The screen times come a few frames after the presents
		cooldown--;
		return false;
	}
	if (aim == Searching || soonest < 0)
	{
		late = 0;
		return false;
	}
	const bool tooLate = aim >= 0 ? latency - aim > refresh / 2.0 : latency - soonest > refresh + 1'500'000;
	late = tooLate ? late + 1 : 0;
	if (late < 4)
		return false;
	late = 0;
	// Once may be a slow frame during the drain
	failed = aim >= 0 && sinceDrain <= 24 && !worked ? failed + 1 : 0;
	if (failed >= 2)
	{
		failed = 0;
		sinceDrain = 1000;
		return true;
	}
	cooldown = 8;
	sinceDrain = shorter = 0;
	worked = false;
	drainedAt = latency;
	lock.drain = 1;
	return false;
}

// How much later than usual the slow frames are presented: the 2nd slowest of the last 300 (one hitch doesn't count)
// against the median
class SlowFrames
{
public:
	double median = 0;
	double extra = 0;

	void reset() {
		median = extra = 0;
		count = next = 0;
	}

	void add(int64_t work)
	{
		works[next] = (double)work;
		next = (next + 1) % Frames;
		count = std::min(count + 1, Frames);
		if (next % 15 != 0 || count < 60)
			return;
		double v[Frames];
		std::copy(works, works + count, v);
		std::nth_element(v, v + count / 2, v + count);
		median = v[count / 2];
		std::nth_element(v, v + count - 2, v + count);
		extra = std::max(0.0, v[count - 2] - median);
	}

private:
	static constexpr int Frames = 300;
	double works[Frames];
	int count = 0, next = 0;
};

// The vblanks' starts move until each frame is presented a set time before the edge: the last moment from which a frame
// still makes its refresh. The edge differs by macOS version, renderer and window mode, so find it first: let the frames go
// later and later until one misses its refresh.
void frameShown(u32 id, int64_t shownNs, bool exact)
{
	constexpr double MinMargin = 1'000'000, StartMargin = 2'000'000;
	static int64_t searchedGrid;
	static bool searchedFullscreen;
	static double edge = -1;		// the shortest time from a present to the screen. < 0: not found yet
	static double margin;			// how long before the edge the slowest frames are presented
	static double lastLatency;
	static double recent[3];
	static int recentCount, quiet, settle, tooSoonRun, sinceTooSoon, distrusted;
	static bool lastOnAim;
	static SlowFrames slow;

	const std::lock_guard<std::mutex> _(mutex);
	if (measure_trace_on)
		measure_trace("pshown", shownNs, (int)id);
	const int64_t refresh = lock.refresh, grid = lock.grid, phase = lock.phase;
	if (shownNs <= 0 || (refresh > 0 && !onGrid(shownNs, refresh)))
		return;
	lastShown = shownNs;
	const Presented p = presents[id % std::size(presents)];
	if (p.id != id || p.ns == 0)
		return;
	const double latency = (double)(shownNs - p.ns);
	const bool locked = grid != 0 && phase >= 0 && refresh != 0;
	const bool aimed = locked && grid == searchedGrid && p.fullscreen == searchedFullscreen && settle == 0 && edge >= 0;
	const bool tooSoon = checkLine(latency, p.fullscreen,
			aimed ? edge + std::min(margin + slow.extra, grid / 2.0) : locked ? Searching : Unlocked);
	if (!locked)
		return;
	if (grid != searchedGrid || p.fullscreen != searchedFullscreen)
	{
		searchedGrid = grid;
		searchedFullscreen = p.fullscreen;
		edge = lastLatency = -1;
		margin = StartMargin;
		recentCount = quiet = tooSoonRun = distrusted = 0;
		sinceTooSoon = 1000;
		lastOnAim = false;
		slow.reset();
		slowWork = 0;
		// Right after a load the GPU is slow, and frames show later than they will
		settle = 120;
	}
	if (settle > 0)
	{
		// The first frames may have filled the line to the screen, and a screen as fast as the game never empties it. So let it
		// show one from the line. If that helped, there may be a second one.
		static double before;
		settle--;
		if (refresh < lock.game * 3 / 4)
			return;
		if (settle == 80)
			before = soonest;
		if (settle == 80 || (settle == 60 && soonest < before - refresh / 2.0))
			lock.drain = 1;
		return;
	}
	// early: how much too early the frame was presented
	const auto steer = [phase](double early) {
		static double last[3];	// one late frame mustn't move the vblanks
		static int next;
		last[next] = early;
		next = (next + 1) % 3;
		lock.setPhase(phase + std::clamp(median3(last) * 0.05, -250'000.0, 250'000.0));
	};
	if (p.work > 0 && p.work < lock.game)
		slow.add(p.work);

	if (repeatsWanted())
	{
		// The frames go at the repeats' time. One that is up to 3 ms late still makes its refresh. When the slow frames take
		// longer than that, all start sooner, and the usual ones wait. At times macOS shows every frame of a window a refresh
		// later than it could: then no frame is too late.
		const int64_t planned = plannedWork;
		const double wait = planned != 0 && p.work > 0 ? (double)(planned - p.work - p.wait) : (double)repeatsSooner;
		const double sooner = latency - wait > refresh * 2.5 ? 0 : std::clamp(slow.extra - 2'000'000, 0.0, 4'000'000.0);
		repeatsSooner = (int64_t)sooner;
		slowWork = slow.median > 0 ? (int64_t)(slow.median + sooner) : 0;
		MEASURE_TRACE("plock", (long long)(wrap(latency + handOverTime(p.fullscreen) - wait, (double)grid) / 1000));
		MEASURE_TRACE("planned", (long long)(planned / 1000));
		// Usually 1. 2 when macOS shows all frames of a window a refresh later. After a skipped refresh it's one more for a moment,
		// so take the lowest of the last ones.
		static int lines[8];
		static int next;
		lines[next++ % std::size(lines)] = (int)std::lround((latency + handOverTime(p.fullscreen) - wait) / refresh) - 1;
		MEASURE_TRACE("line", lines[(next - 1) % std::size(lines)]);
		usualLine = std::clamp(*std::min_element(std::begin(lines), std::end(lines)), 1, 2);
		steer(wrap(latency + handOverTime(p.fullscreen) - wait, (double)grid));
		return;
	}

	sinceTooSoon++;
	if (tooSoon)
	{
		// The third time within 10 s: the edge itself is wrong
		tooSoonRun = sinceTooSoon < 600 ? tooSoonRun + 1 : 1;
		sinceTooSoon = 0;
		quiet = 0;
		margin = std::min(margin + 1'000'000, grid / 2.0);
		if (tooSoonRun >= 3)
		{
			tooSoonRun = recentCount = 0;
			edge = lastLatency = -1;
		}
	}
	if (edge < 0)
	{
		if (recentCount < 3 || latency <= median3(recent) + refresh / 2.0)
		{
			recent[recentCount++ % 3] = latency;
			lock.setPhase(phase + 200'000);
			lastLatency = latency;
			return;
		}
		// This one missed its refresh
		edge = median3(recent);
		MEASURE_TRACE("edge", (long long)(edge / 1000));
		if (soonest >= 0 && edge > soonest + refresh / 2.0 && refresh >= lock.game * 3 / 4)
		{
			// Frames waited in line during the search: let the screen show one and search again. After 5 times it must be
			// true: macOS shows this window another way now.
			if (++distrusted <= 5)
			{
				edge = lastLatency = -1;
				recentCount = 0;
				settle = 12;
				lock.drain = 1;
				return;
			}
			soonest = edge;
		}
		distrusted = 0;
		INFO_LOG(RENDERER, "Refresh lock: a frame needs %.1f ms to the screen", edge / 1e6);
		lastLatency = latency;
		return;
	}
	if (latency < edge - 300'000)
	{
		// Sooner than the edge allows. Most such frames were presented late, so don't follow this one
		edge = latency;
		lastOnAim = false;
		return;
	}
	const double aim = std::min(margin + slow.extra, grid / 2.0);
	// How long before the edge the frame was presented. A frame shown up to half a grid sooner than the edge was presented
	// after it and still made its refresh.
	double spare = std::fmod(latency - edge, (double)grid);
	if (spare < -grid / 2.0)
		spare += grid;
	const bool onAim = std::abs(spare - aim) < 1'000'000;
	if (lastLatency >= 0 && latency > lastLatency + refresh / 2.0 && onAim && lastOnAim)
	{
		// Presented on time, but a refresh later than the last one: macOS took longer
		margin = std::min(margin + 500'000, grid / 2.0);
		quiet = 0;
	}
	else if (++quiet > 300)
	{
		quiet = 0;
		margin = std::max(MinMargin, margin - 250'000);
	}
	lastLatency = latency;
	lastOnAim = onAim;
	MEASURE_TRACE("plock", (long long)((spare - aim) / 1000));
	steer(spare - aim);
}

// Render thread
static struct
{
	int64_t first = 0;	// when the new frame should have gone. 0: no repeats
	int step = 0;		// the next repeat goes this many refreshes later
	int expected = 0;	// the next new frame, the same way. 0: unknown
	int64_t gaps[5];	// the refreshes between the last new frames
	int64_t works[15];	// from their vblanks' start until they were ready
	int gapCount = 0, workCount = 0;
	int64_t frameCame = 0;		// when the emulator's new frame came. 0: unknown
	int64_t draws[15] {};		// how long the last ones took from there
} repeats;

// The middle one of the last N. 0: not that many yet
template<int N>
static int64_t middle(const int64_t (&values)[N], int count)
{
	if (count < N)
		return 0;
	int64_t v[N];
	std::copy(values, values + N, v);
	std::nth_element(v, v + N / 2, v + N);
	return v[N / 2];
}

// Render thread, while the screen follows the game
static struct
{
	int64_t sent = 0;	// when the last new frame went. 0: none
	int times = 1;		// how often it goes in all
	int step = 1;		// how often it went
	int64_t gap = 0;	// the usual time between new frames
	int64_t gaps[5];
	int64_t works[15];	// from their vblanks' start until they were ready
	int gapCount = 0, workCount = 0;
} follow;

static int64_t followFrame(int64_t readyNs, int64_t longest)
{
	// Not in fast forward
	const bool paced = frameWake != 0 && readyNs - frameWake < 50'000'000;
	if (paced)
		follow.works[follow.workCount++ % 15] = readyNs - frameWake;
	const int64_t work = middle(follow.works, follow.workCount);
	const int64_t at = paced && work != 0 ? std::max(readyNs, frameWake + work + 2'500'000) : readyNs;
	if (follow.sent != 0)
		follow.gaps[follow.gapCount++ % 5] = at - follow.sent;
	follow.sent = at;
	follow.step = follow.times = 1;
	follow.gap = middle(follow.gaps, follow.gapCount);
	if (follow.gap > longest && follow.gap < 100'000'000)
	{
		follow.times = (int)((follow.gap + longest - 1) / longest);
		// Not faster than the screen
		follow.times = std::clamp((int)(follow.gap / std::max<int64_t>(lock.refresh, 1)), 1, follow.times);
	}
	return at > readyNs ? at : 0;
}

int64_t holdNewFrame(int64_t readyNs, bool fullscreen)
{
	const VariableScreen screen = variableScreen();
	following = screen.follows && fullscreen;
	if (variableRate())
	{
		repeats = {};
		repeatWait = 0;
		return followFrame(readyNs, screen.longest);
	}
	follow = {};
	const int64_t refresh = lock.refresh, shown = lastShown;
	if (!repeatsWanted() || shown == 0)
	{
		repeats = {};
		repeatWait = 0;
		return 0;
	}
	const int64_t grid = shown + (int64_t)handOverTime(fullscreen);
	const auto lastBefore = [&](int64_t ns) {
		return grid + (int64_t)std::floor((double)(ns - grid) / refresh) * refresh;
	};
	constexpr int64_t LateOk = 2'500'000;	// see handOverTime()
	// Not in fast forward
	const bool paced = frameWake != 0 && readyNs - frameWake < 50'000'000;
	if (paced)
	{
		if (repeats.frameCame != 0)
			repeats.draws[repeats.workCount % 15] = readyNs - repeats.frameCame - repeatWait;
		repeats.works[repeats.workCount++ % 15] = readyNs - frameWake - repeatWait;
	}
	repeatWait = 0;
	repeats.frameCame = 0;
	// The time it should go follows from its vblank, however long it took itself: the first one that nearly all frames make.
	// When there is little to do, macOS often changes the processor's clock, and the same work takes 2 ms or 8. The faster
	// frames wait then.
	// Before that is known: the next one if it comes soon, or else the last one.
	const int64_t planned = std::max<int64_t>(middle(repeats.works, repeats.workCount), slowWork);
	plannedWork = planned;
	const int64_t first = paced && planned != 0 ? lastBefore(frameWake + planned + refresh - LateOk)
			: lastBefore(readyNs + repeatsSooner + 1'500'000);
	// Too late for it: it shows refreshes later, with no repeat until then
	const int late = readyNs > first + LateOk ? 1 + (int)((readyNs - first - LateOk) / refresh) : 0;
	const int gap = repeats.first != 0 ? (int)std::llround((double)(first - repeats.first) / refresh) : 0;
	if (gap >= 1 && gap <= 8)
		repeats.gaps[repeats.gapCount++ % 5] = gap;
	repeats.first = first;
	repeats.step = 1 + late;
	const int usualGap = (int)middle(repeats.gaps, repeats.gapCount);
	repeats.expected = usualGap != 0 ? std::max(usualGap + lock.slip, 1) : 0;
	MEASURE_TRACE("rhold", (long long)((first - readyNs) / 1000));
	return paced && first > readyNs ? first : 0;
}

int64_t nextRepeat()
{
	if (variableRate())
	{
		const auto due = [] { return follow.sent + follow.gap * follow.step / follow.times; };
		while (follow.step < follow.times && due() + 1'500'000 < steadyNow())
			follow.step++;
		return follow.step < follow.times ? due() : 0;
	}
	if (repeats.first == 0)
		return 0;
	const int64_t refresh = lock.refresh;
	// Not where the next new frame should come, and not one whose time is over. When that frame is late, the repeats go on:
	// after two refreshes without a frame, a ProMotion screen goes on half a refresh off.
	while (repeats.step == repeats.expected || repeats.first + repeats.step * refresh + 1'500'000 < steadyNow())
		repeats.step++;
	// The game stopped drawing
	if (repeats.step > 12)
	{
		repeats.first = 0;
		return 0;
	}
	return repeats.first + repeats.step * refresh;
}

void repeatDone(bool sent) {
	MEASURE_TRACE("resend", sent ? repeats.step : -repeats.step);
	repeats.step++;
	follow.step++;
}

// While a frame is drawn, and then waits for its time, no repeat can go. So the last one before that time goes first, if the
// frame can still be ready.
bool waitForRepeat()
{
	if (variableRate())
		return false;
	const int64_t now = steadyNow(), due = nextRepeat();
	repeats.frameCame = now;
	if (due == 0 || repeats.step + 1 != repeats.expected
			|| *std::max_element(std::begin(repeats.draws), std::end(repeats.draws)) > lock.refresh)
		return false;
	if (due > now)
		std::this_thread::sleep_for(std::chrono::nanoseconds(due - now));
	repeatWait = std::max<int64_t>(due - now, 0);
	MEASURE_TRACE("rfirst", (long long)(repeatWait / 1000));
	return true;
}

// Now and then macOS skips a refresh, and one more frame waits in line. The next repeat then stays out, so that the new frame
// after it isn't late. That repeat would also need a third picture of the window. macOS releases that one after 2 s without
// use, and doing so makes it skip a refresh again.
int repeatLimit() {
	static const bool old = std::getenv("GDXSV_TEST_OLDLIMIT") != nullptr;
	if (old)
		return repeats.expected != 0 && repeats.step + 1 < repeats.expected ? 3 : 2;
	return repeats.expected != 0 && repeats.step + 1 < repeats.expected ? usualLine + 1 : 2;
}

}
#endif
