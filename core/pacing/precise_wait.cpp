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
#include "precise_wait.h"
#include "pacing.h"

#ifdef USE_FRAME_PACING
#include "log/Log.h"

#ifdef _WIN32
#include <windows.h>
#else
#include <mach/mach_time.h>
#include <mach/thread_act.h>
#include <mach/thread_policy.h>
#include <pthread.h>
#include <time.h>
#include <cstdlib>
#endif

namespace pacing
{

// The system may wake a thread this much too late. The wait spins through it.
static constexpr int64_t KeepBack = 500'000;

#ifdef _WIN32

#ifndef CREATE_WAITABLE_TIMER_HIGH_RESOLUTION
#define CREATE_WAITABLE_TIMER_HIGH_RESOLUTION 0x00000002
#endif

// Windows 10 1803 and later. Earlier: handle is null
struct HighResTimer
{
	HANDLE handle = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
	~HighResTimer() {
		if (handle != nullptr)
			CloseHandle(handle);
	}
};

static bool timerSleep(int64_t ns)
{
	thread_local HighResTimer timer;
	LARGE_INTEGER due;
	due.QuadPart = -ns / 100;
	return timer.handle != nullptr
			&& SetWaitableTimerEx(timer.handle, &due, 0, nullptr, nullptr, nullptr, 0)
			&& WaitForSingleObject(timer.handle, INFINITE) == WAIT_OBJECT_0;
}

static void sleepNs(int64_t ns)
{
	// Sleep() may take up to 2 ms longer
	if (!timerSleep(ns) && ns >= 3'000'000)
		Sleep((DWORD)(ns / 1'000'000 - 2));
}

void shortSleep()
{
	if (!timerSleep(250'000))
		Sleep(1);
}

// Windows wakes the threads on time without it. With a higher priority, NVIDIA's DX11 driver starts some frames up to a
// refresh late.
void setRealtimeThread(bool on) {
}

#else

static void sleepNs(int64_t ns)
{
	timespec ts { (time_t)(ns / 1'000'000'000), (long)(ns % 1'000'000'000) };
	while (nanosleep(&ts, &ts) != 0)
		;
}

void setRealtimeThread(bool on)
{
	const thread_port_t thread = pthread_mach_thread_np(pthread_self());
	if (!on)
	{
		thread_standard_policy_data_t standard {};
		thread_policy_set(thread, THREAD_STANDARD_POLICY, (thread_policy_t)&standard, THREAD_STANDARD_POLICY_COUNT);
		return;
	}
	thread_extended_policy_data_t fixedPriority { 0 };
	thread_precedence_policy_data_t highPriority { 63 };
	mach_timebase_info_data_t timebase;
	mach_timebase_info(&timebase);
	const double usToTicks = 1000.0 * timebase.denom / timebase.numer;
	thread_time_constraint_policy_data_t realtime;
	realtime.period = 0;
	static const double us = std::getenv("GDXSV_TEST_RT_US") != nullptr ? std::atof(std::getenv("GDXSV_TEST_RT_US")) : 50;
	realtime.computation = us * usToTicks;
	realtime.constraint = 2 * us * usToTicks;
	realtime.preemptible = FALSE;
	if (thread_policy_set(thread, THREAD_EXTENDED_POLICY, (thread_policy_t)&fixedPriority, THREAD_EXTENDED_POLICY_COUNT) != KERN_SUCCESS
			|| thread_policy_set(thread, THREAD_PRECEDENCE_POLICY, (thread_policy_t)&highPriority, THREAD_PRECEDENCE_POLICY_COUNT) != KERN_SUCCESS
			|| thread_policy_set(thread, THREAD_TIME_CONSTRAINT_POLICY, (thread_policy_t)&realtime, THREAD_TIME_CONSTRAINT_POLICY_COUNT) != KERN_SUCCESS)
		WARN_LOG(COMMON, "Frame pacing: can't make the thread real-time");
}

#endif

void preciseWait(int64_t untilNs)
{
	const int64_t left = untilNs - steadyNow();
	if (left > KeepBack)
		sleepNs(left - KeepBack);
	while (steadyNow() < untilNs)
		;
}

}
#endif
