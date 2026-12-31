// Test only: measuring hooks for the frame pacing benchmark (see measure.h).
#include "measure.h"
#include "log/Log.h"
#include "hw/pvr/Renderer_if.h"
#include "cfg/option.h"
#include "pacing/pacing.h"
#include "pacing/nvidia_profile.h"
#include "ui/gui.h"
#include "imgui.h"
#ifdef USE_SDL
#include <SDL.h>
#endif

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#ifdef _WIN32
#include <windows.h>
#endif

bool measure_trace_on = false;

namespace {

struct Row {
	long long qpc;
	unsigned tid;
	const char *event;
	long long arg;
	int frame;
};
std::mutex traceMutex;
std::vector<Row> traceRows;
FILE *traceFile;

long long now()
{
#ifdef _WIN32
	LARGE_INTEGER t;
	QueryPerformanceCounter(&t);
	return t.QuadPart;
#else
	return std::chrono::steady_clock::now().time_since_epoch().count();
#endif
}

long long ticksPerSecond()
{
#ifdef _WIN32
	LARGE_INTEGER f;
	QueryPerformanceFrequency(&f);
	return f.QuadPart;
#else
	return std::chrono::steady_clock::period::den / std::chrono::steady_clock::period::num;
#endif
}

unsigned threadId()
{
#ifdef _WIN32
	return GetCurrentThreadId();
#else
	return (unsigned)std::hash<std::thread::id>()(std::this_thread::get_id());
#endif
}

// The rigs kill the process: writing every 100 ms loses only the last rows. GDXSV_PERF_TRACE_MS: another time between writes
void writerLoop()
{
	const char *ms = std::getenv("GDXSV_PERF_TRACE_MS");
	const int every = ms != nullptr ? std::atoi(ms) : 100;
	std::vector<Row> batch;
	batch.reserve(1 << 16);
	for (;;)
	{
		std::this_thread::sleep_for(std::chrono::milliseconds(every));
		{
			std::lock_guard<std::mutex> lock(traceMutex);
			batch.swap(traceRows);
		}
		for (const Row& r : batch)
			fprintf(traceFile, "%lld,%u,%d,%s,%lld\n", r.qpc, r.tid, r.frame, r.event, r.arg);
		fflush(traceFile);
		batch.clear();
	}
}

std::atomic<u32> endFrameId{0};
std::atomic<u32> queuedId{0};
std::atomic<u32> drawnId{0};

int markerPx()
{
	static const int px = [] {
		const char *v = std::getenv("GDXSV_TEST_FRAME_MARKER");
		return v != nullptr ? std::atoi(v) : 0;
	}();
	return px;
}

#ifdef USE_SDL
struct JoystickStep {
	u64 vblank;
	char kind;
	int index;
	int value;
};
SDL_Joystick *joystick;
std::vector<JoystickStep> steps;
size_t nextStep;
u64 joystickVblank;
std::vector<std::pair<int, int>> pressed;	// not in the trace yet

void joystickVblankTick()
{
	if (joystick == nullptr)
		return;
	joystickVblank++;
	for (; nextStep < steps.size() && steps[nextStep].vblank <= joystickVblank; nextStep++)
	{
		const JoystickStep& s = steps[nextStep];
		if (s.kind == 'b') {
			pressed.emplace_back(s.value, s.index);
			SDL_JoystickSetVirtualButton(joystick, s.index, (Uint8)s.value);
		}
		else if (s.kind == 'a') {
			pressed.emplace_back(s.value, 100 + s.index);
			SDL_JoystickSetVirtualAxis(joystick, s.index, (Sint16)s.value);
		}
		else
			SDL_JoystickSetVirtualHat(joystick, s.index, (Uint8)s.value);
	}
}
#endif

}	// namespace

static long long traceRow(const char *event, long long arg, int frame)
{
	const Row row{ now(), threadId(), event, arg, frame };
	std::lock_guard<std::mutex> lock(traceMutex);
	traceRows.push_back(row);
	return row.qpc;
}

void measure_trace(const char *event, long long arg, int frame) {
	traceRow(event, arg, frame);
}

void measure_init()
{
	static bool done;
	if (done)
		return;
	done = true;
	const char *path = std::getenv("GDXSV_PERF_TRACE");
	if (path == nullptr || *path == '\0')
		return;
	// The boards of one cabinet inherit the variable: each gets its own file, <path>.<board>
	const int board = config::loadInt("naomi", "BoardId");
	traceFile = fopen(board == 0 ? path : (std::string(path) + "." + std::to_string(board)).c_str(), "w");
	if (traceFile == nullptr)
		return;
	traceRows.reserve(1 << 16);
	measure_trace_on = true;
	measure_trace("freq", ticksPerSecond());
	std::thread(writerLoop).detach();
}

u32 measure_end_frame()
{
	const u32 id = endFrameId.fetch_add(1, std::memory_order_relaxed) + 1;
	MEASURE_TRACE("end_frame", id);
	return id;
}

void measure_frame_queued(u32 id) {
	queuedId.store(id, std::memory_order_relaxed);
}

void measure_frame_drawn(u32 id) {
	drawnId.store(id, std::memory_order_relaxed);
}

static FILE *soundFile;
static u32 soundSamples;

void measure_sound_pushed() {
	MEASURE_TRACE("audion", soundSamples);
}

void measure_sound(s16 left, s16 right)
{
	static const bool opened = [] {
		const char *path = std::getenv("GDXSV_TEST_PCM");
		if (path != nullptr && *path != '\0')
			soundFile = fopen(path, "wb");
		return soundFile != nullptr;
	}();
	soundSamples++;
	if (!opened)
		return;
	static s16 buffer[4410 * 2];
	static size_t used;
	buffer[used++] = left;
	buffer[used++] = right;
	if (used == std::size(buffer)) {
		fwrite(buffer, sizeof(s16), used, soundFile);
		fflush(soundFile);
		used = 0;
	}
}

bool measure_timer_repeat(int timer)
{
	static const bool fix = std::getenv("GDXSV_TEST_TIMER_FIX") != nullptr;
	MEASURE_TRACE("trep", timer);
	return fix;
}

static std::atomic<u32> showSample[256];
static std::atomic<u32> stampedId{0};

bool measure_shows_at(u32 id, u32& sample)
{
	if (id > stampedId.load(std::memory_order_acquire))
		return false;
	sample = showSample[id % std::size(showSample)].load(std::memory_order_relaxed);
	return true;
}

// Before the wait for the next vblank. The test's presses come here too, so that the game always reads them in the next vblank.
// Their time in the trace is the end of the wait, as in the reference builds. The delay of the controller reads isn't in it:
// that is what the "poll" rows are for.
void measure_vblank()
{
	// The frames that ended since the last vblank show from this one on
	const u32 ended = endFrameId.load(std::memory_order_relaxed);
	for (u32 id = stampedId.load(std::memory_order_relaxed) + 1; id <= ended; id++)
		showSample[id % std::size(showSample)].store(soundSamples, std::memory_order_relaxed);
	stampedId.store(ended, std::memory_order_release);
	static u32 vblanks;
	MEASURE_TRACE("vblank", ++vblanks);
	MEASURE_TRACE("snd", soundSamples);
#ifdef USE_SDL
	joystickVblankTick();
#endif
}

void measure_vblank_waited()
{
#ifdef USE_SDL
	for (const auto& [value, index] : pressed)
		MEASURE_TRACE(value ? "tj_press" : "tj_release", index);
	pressed.clear();
#endif
}

static long long presentBegin;
static int presentNumber = -1;

void measure_present_begin()
{
	if (measure_trace_on)
		presentBegin = traceRow("present_b", drawnId.load(std::memory_order_relaxed), -1);
}

void measure_present_number(u32 number) {
	presentNumber = (int)number;
}

#ifndef HAVE_D3D11
void measure_video(u32 id) {}
#endif

void measure_presented()
{
	measure_video(drawnId.load(std::memory_order_relaxed));
	MEASURE_TRACE("present", drawnId.load(std::memory_order_relaxed));
	if (measure_trace_on && presentNumber >= 0)
		measure_trace("pnum", presentBegin, presentNumber);
	presentNumber = -1;
}

// A white and a black square, then 16 bits, low first, white for 1
void measure_draw_osd()
{
	const int px = markerPx();
	if (px <= 0)
		return;
	ImDrawList *dl = ImGui::GetForegroundDrawList();
	const u32 id = drawnId.load(std::memory_order_relaxed);
	for (int i = 0; i < 18; i++)
	{
		const bool white = i == 0 || (i >= 2 && ((id >> (i - 2)) & 1));
		const float x = (float)(i * px);
		dl->AddRectFilled(ImVec2(x, 0.f), ImVec2(x + px, (float)px), white ? IM_COL32_WHITE : IM_COL32_BLACK);
	}
}

void measure_attach_joystick()
{
	measure_init();
#ifdef USE_SDL
	const char *path = std::getenv("GDXSV_TEST_JOYSTICK");
	if (path == nullptr || joystick != nullptr)
		return;
	FILE *f = fopen(path, "r");
	if (f == nullptr) {
		WARN_LOG(INPUT, "measure joystick: cannot open %s", path);
		return;
	}
	unsigned long long vblank;
	char kind;
	int index, value;
	while (fscanf(f, "%llu %c %d %d", &vblank, &kind, &index, &value) == 4)
		steps.push_back({ vblank, kind, index, value });
	fclose(f);

	SDL_VirtualJoystickDesc desc{};
	desc.version = SDL_VIRTUAL_JOYSTICK_DESC_VERSION;
	desc.type = SDL_JOYSTICK_TYPE_GAMECONTROLLER;
	desc.naxes = SDL_CONTROLLER_AXIS_MAX;
	desc.nbuttons = SDL_CONTROLLER_BUTTON_MAX;
	desc.nhats = 1;
	desc.name = "measure test joystick";
	const int device = SDL_JoystickAttachVirtualEx(&desc);
	joystick = device < 0 ? nullptr : SDL_JoystickOpen(device);
	if (joystick == nullptr) {
		WARN_LOG(INPUT, "measure joystick: %s", SDL_GetError());
		return;
	}
	NOTICE_LOG(INPUT, "measure joystick: attached, %d steps from %s", (int)steps.size(), path);
#endif
}

// The main loop. GDXSV_TEST_SWITCHES="<s>:<name>[=<value>],...": switches settings while the game runs. Each one makes a "switch"
// row, and a "status" row every 0.25 s says what the frame pacing reports: method * 1000000 + screen Hz * 1000 + game fps.
void measure_switches()
{
	struct Step {
		double at;
		std::string name;
		int value;	// -1: the other one
	};
	static std::vector<Step> steps = [] {
		std::vector<Step> v;
		const char *script = std::getenv("GDXSV_TEST_SWITCHES");
		if (script == nullptr)
			return v;
		std::string text = script;
		for (size_t from = 0; from < text.size();)
		{
			size_t to = std::min(text.find(',', from), text.size());
			const std::string one = text.substr(from, to - from);
			const size_t colon = one.find(':'), equal = one.find('=');
			v.push_back({ std::atof(one.c_str()), one.substr(colon + 1, equal == one.npos ? equal : equal - colon - 1),
				equal == one.npos ? -1 : std::atoi(one.c_str() + equal + 1) });
			from = to + 1;
		}
		return v;
	}();
	if (steps.empty())
		return;
	static size_t next;
	static std::chrono::steady_clock::time_point start, lastStatus;
	const auto now = std::chrono::steady_clock::now();
	if (start.time_since_epoch().count() == 0)
	{
		if (gui_state != GuiState::Closed)
			return;
		start = now;
	}
	if (now - lastStatus > std::chrono::milliseconds(250))
	{
		lastStatus = now;
		const pacing::Status s = pacing::status();
		MEASURE_TRACE("status", (s.method * 1000 + s.screenHz) * 1000LL + s.gameFps);
	}
	const auto flip = [](auto& option, int value) { option.set(value < 0 ? !option : value != 0); };
	while (next < steps.size() && std::chrono::duration<double>(now - start).count() >= steps[next].at)
	{
		const Step& s = steps[next];
		MEASURE_TRACE("switch", (long long)next);
		NOTICE_LOG(COMMON, "measure switch %d: %s=%d", (int)next, s.name.c_str(), s.value);
		next++;
		if (s.name == "pacing")
			flip(config::NewFramePacing, s.value);
		else if (s.name == "lock")
			flip(config::RefreshLock, s.value);
		else if (s.name == "dot")
			flip(config::CompositorDot, s.value);
		else if (s.name == "promotion")
			flip(config::SteadyProMotion, s.value);
		else if (s.name == "vsync")
			flip(config::VSync, s.value);
		else if (s.name == "dupe")
			flip(config::DupeFrames, s.value);
		else if (s.name == "threaded")
			flip(config::ThreadedRendering, s.value);
		else if (s.name == "renderer")
			config::RendererType.set((RenderType)s.value);
		else if (s.name == "fast")
			settings.input.fastForwardMode = s.value < 0 ? !settings.input.fastForwardMode : s.value != 0;
		else if (s.name == "menu")
			gui_open_settings();
		else if (s.name == "savestate") {	// its value: the slot. The state holds a picture, too
			config::SavestateSlot.set(std::max(s.value, 0));
			gui_saveState();
		}
#ifdef USE_FRAME_PACING
		else if (s.name == "nvidia") {
			flip(config::NvidiaProfile, s.value);
			pacing::nvidia::update(false);
		}
		else if (s.name == "gsync") {
			config::NvidiaGSync.set(s.value);
			pacing::nvidia::update(false);
		}
		else if (s.name == "restart")
			NOTICE_LOG(COMMON, "measure: restart needed %d", (int)pacing::nvidia::restartNeeded());
#endif
		else if (s.name == "save")
		{
			NOTICE_LOG(COMMON, "measure: DelayFrameSwapping is %d", (int)config::DelayFrameSwapping);
			config::Settings::instance().save();
		}
#ifdef USE_SDL
		else if (s.name == "fullscreen")
		{
			SDL_Event event {};
			event.type = SDL_KEYDOWN;
			event.key.state = SDL_PRESSED;
			event.key.keysym.sym = SDLK_F11;
			SDL_PushEvent(&event);
		}
#endif
	}
}

bool measure_x(int bit)
{
	static const int bits = [] {
		const char *v = std::getenv("GDXSV_TEST_X");
		return v != nullptr ? std::atoi(v) : 0;
	}();
	return (bits & bit) != 0;
}
