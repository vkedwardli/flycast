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
#include "settings.h"
#include "pacing/pacing.h"

#ifdef USE_FRAME_PACING
#include "pacing/nvidia_profile.h"

using pacing::Status;

// Like OptionCheckbox, but the hint also shows when the setting can't be used
template<bool PerGameOption>
static bool checkbox(const char *name, config::Option<bool, PerGameOption>& option, bool usable, const char *help)
{
	bool pressed;
	{
		DisabledScope scope(!usable);
		pressed = OptionCheckbox(name, option);
	}
	ImGui::SameLine();
	ShowHelpMarker(help);
	return pressed;
}

// Why a ticked setting isn't in use right now. Below the setting when there is no room beside it
static void note(const char *text)
{
	ImGui::SameLine();
	if (ImGui::GetContentRegionAvail().x < ImGui::CalcTextSize(text).x)
		ImGui::NewLine();
	ImguiStyleColor _(ImGuiCol_Text, ImGui::GetStyle().Colors[ImGuiCol_TextDisabled]);
	ImGui::TextWrapped("%s", text);
}

// For settings that aren't needed while the screen follows the game
static std::string takesOver(const Status& status)
{
	// macOS: the screen only follows a game in full screen
	if (status.canVary)
		return T("Not needed in full screen");
	return strprintf(T("Takes over when %s is off"), status.vrrName);
}

static std::string methodName(const Status& status)
{
	switch (status.method)
	{
	case Status::RefreshLock:
		return T("In use: Refresh lock");
	case Status::VariableRate:
		return strprintf(T("In use: %s"), status.vrrName);
	case Status::NewPacing:
		return T("In use: Only the new frame pacing");
	default:
		return T("In use: The old frame pacing");
	}
}

static void statusSection(const Status& status)
{
	if (status.method == Status::None)
	{
		ImGui::TextWrapped("%s", T("Start a game, then open this tab again to see which settings it uses."));
		return;
	}
	ImGui::Text("%s", methodName(status).c_str());
	ImGui::SameLine();
	ShowHelpMarker(T("With G-SYNC, FreeSync or Adaptive-Sync, the screen follows the game. With the Refresh lock, the game follows the screen.\n"
			"If you report a problem, please add a screenshot of this tab."));

	if (status.method == Status::VariableRate)
		ImGui::Text(T("Screen: up to %d Hz, follows the game"), status.screenHz);
	else if (status.canVary)
		ImGui::Text(status.screenSteady ? T("Screen: steady %d Hz (%s)") : T("Screen: up to %d Hz (%s)"), status.screenHz, status.vrrName);
	else if (!status.rateFits && status.method == Status::NewPacing && config::RefreshLock && config::VSync)
		ImGui::Text(T("Screen: steady %d Hz. %d fps doesn't fit it evenly"), status.screenHz, status.gameFps);
	else
		ImGui::Text(T("Screen: steady %d Hz"), status.screenHz);

	if (status.vrr == Status::Failed)
		ImGui::TextWrapped(T("%s is on, but your screen doesn't follow the game. Check that it is also on in the screen's own menu."), status.vrrName);
	else if (status.vrr == Status::NotOn)
		ImGui::TextWrapped(T("Your screen supports %s, but it isn't on. Turn it on in the settings of your graphics driver, then play in full screen."),
				status.vrrName);

	ImGui::Text(status.fullscreen ? T("Game: %d fps, full screen") : T("Game: %d fps, in a window"), status.gameFps);
}

static void pacingSection(const Status& status)
{
	checkbox(T("Prevent screen tearing (VSync)"), config::VSync, true,
			T("Shows a new frame only when your screen starts a new refresh, so you never see parts of two frames at once.\n"
			"This is the same setting as VSync in the Video tab."));
	checkbox(T("New frame pacing"), config::NewFramePacing, config::ThreadedRendering, config::ThreadedRendering ?
			T("Starts every frame on an exact clock. Motion is smoother, and the game reacts to your buttons sooner.\n"
			"When this is off, the sound decides when a frame starts, as in older versions.")
			: T("Needs Multi-threaded emulation, in the Advanced tab."));
	ImGui::Indent();
	const bool lockUsable = config::NewFramePacing && config::ThreadedRendering && config::VSync;
	const std::string lockHelp = std::string(T("Judder is when some frames stay on screen longer than others. VSync can't stop it, "
			"because the game and your screen run at slightly different speeds. This matches the game's speed to your screen. The "
			"change is 0.5% at most, and the sound follows.")) + "\n"
#ifdef _WIN32
			+ T("Needs VSync. Not used while G-SYNC or FreeSync is on.");
#else
			+ T("Needs VSync. Also needed on ProMotion screens, and in window mode on Adaptive-Sync screens.");
#endif
	checkbox(T("Prevent judder (Refresh lock)"), config::RefreshLock, lockUsable, lockHelp.c_str());
	const bool lockOn = lockUsable && config::RefreshLock;
	const bool played = status.method != Status::None;
	if (lockOn && played)
	{
		if (!status.rateFits)
			note(strprintf(T("Not used at %d Hz"), status.screenHz).c_str());
		else if (status.method == Status::VariableRate)
			note(takesOver(status).c_str());
	}
	ImGui::Indent();
#ifdef _WIN32
	checkbox(T("Prevent late frames in window mode"), config::CompositorDot, lockOn,
			T("In window mode, Windows can show a frame too late when the game has fewer frames than your screen shows, like a "
			"30 fps game. This keeps Windows on time by changing one invisible dot at every refresh.\n"
			"Can add a few milliseconds of input lag. Not used while G-SYNC or FreeSync is on."));
	if (lockOn && config::CompositorDot && played && !status.dot)
	{
		if (status.fullscreen)
			note(T("Not needed in full screen"));
		else if (status.method == Status::VariableRate)
			note(takesOver(status).c_str());
	}
#else
	if (status.canHold)
	{
		checkbox(strprintf(T("Keep %s at 120 Hz"), status.vrrName).c_str(), config::SteadyProMotion, lockOn,
				T("Keeps your screen at a steady 120 Hz. Flycast sends it a picture at every refresh, even when the game has no "
				"new one.\n"
				"Without this, macOS shows some frames for too long."));
		if (lockOn && config::SteadyProMotion && status.method == Status::VariableRate)
			note(takesOver(status).c_str());
	}
#endif
	ImGui::Unindent();
	ImGui::Unindent();
}

static void nvidiaSection()
{
	using namespace pacing::nvidia;
	const bool usable = config::NewFramePacing && config::ThreadedRendering;
	bool changed = checkbox(T("Let Flycast control G-SYNC and GPU speed (NVIDIA profile)"), config::NvidiaProfile, usable,
			T("Flycast saves the two settings below in the NVIDIA driver. It does this by itself, from the first start on. Other "
			"programs keep their settings.\n"
			"Turn this off to use the settings from the NVIDIA app instead.\n"
			"Only used with the new frame pacing."));
	if (usable && config::NvidiaProfile && refused())
		note(T("Not used: the NVIDIA driver refused it"));
	ImGui::Indent();
	const auto gsync = [&changed, usable](const char *name, GSync value, const char *help)
	{
		{
			DisabledScope scope(!usable || !config::NvidiaProfile);
			changed |= OptionRadioButton(name, config::NvidiaGSync, (int)value);
		}
		ImGui::SameLine();
		ShowHelpMarker(help);
	};
	ImGui::AlignTextToFramePadding();
	ImGui::Text("%s", T("G-SYNC:"));
	ImGui::SameLine();
	gsync(T("Automatic"), Automatic,
			T("G-SYNC in full screen, the Refresh lock in window mode.\n"
			"On 60 Hz screens, the Refresh lock is used in full screen too.\n"
			"On 144 Hz and 165 Hz screens, G-SYNC is used in window mode too, because 60 fps doesn't fit them evenly."));
	ImGui::SameLine();
	gsync(T("Always"), Always, T("G-SYNC in window mode too. Less input lag there, but motion is a little less smooth."));
	ImGui::SameLine();
	gsync(T("Off"), Off, T("No G-SYNC for Flycast. The Refresh lock is used instead."));
	changed |= checkbox(T("Keep the GPU at full speed (Prefer maximum performance)"), config::NvidiaMaxPerformance, usable && config::NvidiaProfile,
			T("Stops the GPU from slowing down to save power. Flycast is light work for a GPU, so it can slow down so much that some "
			"frames come late.\n"
			"Uses more power."));
	ImGui::Unindent();
	if (changed)
		update(false);
	if (restartNeeded())
		ImGui::TextWrapped("%s", T("Restart Flycast to use the new NVIDIA settings."));
}

void gui_settings_pacing()
{
	const Status status = pacing::status();
	header(T("Status"));
	statusSection(status);
	ImGui::Spacing();
	header(T("Pacing"));
	pacingSection(status);
	if (pacing::nvidia::available())
	{
		ImGui::Spacing();
		header(T("NVIDIA"));
		nvidiaSection();
	}
}
#endif
