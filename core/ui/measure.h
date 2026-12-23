// Test only: measuring hooks for the frame pacing benchmark, all off unless their environment variable is set.
// The names match the gdxsv test builds, so the same rigs drive both.
// GDXSV_PERF_TRACE=<csv>: event rows qpc,tid,frame,event,arg (the first row "freq" gives ticks per second;
//   Windows: QueryPerformanceCounter, the clock PresentMon reports in).
// GDXSV_TEST_FRAME_MARKER=<px>: the drawn frame's id at the top left, for a screen capture to read.
// GDXSV_TEST_JOYSTICK=<script>: an SDL virtual pad playing "<vblank> b|a|h <index> <value>" lines.
#pragma once
#include "types.h"

extern bool measure_trace_on;
void measure_trace(const char *event, long long arg, int frame = -1);
#define MEASURE_TRACE(event, arg) do { if (measure_trace_on) measure_trace((event), (arg)); } while (0)

void measure_init();
// The emulation thread: a frame for the screen ended; returns its id
u32 measure_end_frame();
void measure_frame_queued(u32 id);
// The render thread: the frame it draws now
void measure_frame_drawn(u32 id);
void measure_vblank();
void measure_vblank_waited();
void measure_present_begin();
void measure_presented();
// The number the renderer gave the frame it presents. "pnum" rows: frame: that number, arg: the time of its present_b row.
// "pshown" rows: frame: the number, arg: when the screen showed it.
void measure_present_number(u32 number);
// In an ImGui frame: the frame marker
void measure_draw_osd();
// The main loop, to open the settings by itself
void measure_open_tab();
void measure_switches();
// After SDL's joystick init
void measure_attach_joystick();
// GDXSV_TEST_PCM=<path>: the emulated sound, as the sound chip makes it: 16 bit stereo, 44100 Hz, before volume and speed.
// "snd" rows: how many samples there were at each vblank.
void measure_sound(s16 left, s16 right);
// "audion" row: how many emulated samples went into the queue so far. It follows each "audio" row
void measure_sound_pushed();
// A repeated timer reload in the sound chip ("trep" rows, arg: the timer). True: ignore it, as pull request 2582 does
// (GDXSV_TEST_TIMER_FIX=1)
bool measure_timer_repeat(int timer);
// GDXSV_TEST_VIDEO=<path.mp4>: every game picture, from the graphics card's video encoder (rend/dx11/measure_video.cpp, DX11 only).
// The first one is at time 0. "vid" rows: the frame id of each picture in the file
void measure_video(u32 id);
void measure_video_end();
// The emulated sample at which a frame shows: at the first vblank after its end. False: that vblank isn't over yet
bool measure_shows_at(u32 id, u32& sample);
// GDXSV_TEST_X=<bits>: which experiments are on
bool measure_x(int bit);
