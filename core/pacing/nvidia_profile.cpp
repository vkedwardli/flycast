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
// Function ids and structures from NVIDIA's NVAPI (github.com/NVIDIA/nvapi: nvapi_interface.h, nvapi.h)
#include "nvidia_profile.h"

#if defined(USE_FRAME_PACING) && defined(_WIN32)
#include "refresh_lock.h"
#include "cfg/option.h"
#include "log/Log.h"

#include <windows.h>

#include <algorithm>
#include <array>
#include <cstdlib>
#include <cwctype>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

namespace pacing::nvidia
{

namespace
{

using UnicodeString = u16[2048];

struct Profile		// NVDRS_PROFILE_V1
{
	u32 version;
	UnicodeString name;
	u32 gpuSupport;	// bit 0: GeForce, bit 1: Quadro
	u32 isPredefined;
	u32 numOfApps;
	u32 numOfSettings;
};

struct Application	// NVDRS_APPLICATION_V4
{
	u32 version;
	u32 isPredefined;
	UnicodeString name;
	UnicodeString friendlyName;
	UnicodeString launcher;
	UnicodeString fileInFolder;
	u32 flags;
	UnicodeString commandLine;
};

#pragma pack(push, 4)
struct Setting		// NVDRS_SETTING_V1
{
	u32 version;
	UnicodeString name;
	u32 id;
	u32 type;		// 0: u32
	u32 location;	// 0: this profile
	u32 isCurrentPredefined;
	u32 isPredefinedValid;
	union {
		u32 predefined;
		u8 predefinedData[4100];
	};
	union {
		u32 current;
		u8 currentData[4100];
	};
};
#pragma pack(pop)
static_assert(sizeof(Setting) == 12320);

constexpr u32 version(size_t size, u32 version) {
	return (u32)size | (version << 16);
}

constexpr int Ok = 0;
constexpr int ProfileNameInUse = -164;
constexpr int ExecutableNotFound = -166;

constexpr u32 PowerManagement = 0x1057eb71;		// 1: prefer maximum performance
constexpr u32 GSyncMode = 0x1194f158;			// 1: full screen, 2: full screen and windows
constexpr u32 GSyncOverride = 0x10a879cf;		// 1: G-SYNC off for this program
constexpr u32 GSyncOverrideRequest = 0x10a879ac;
constexpr u32 PresentMethod = 0x20d690f8;		// Vulkan and OpenGL, 1: through DXGI, so that frames can go straight to the screen

struct NvApi
{
	void *(*query)(u32);
	int (*initialize)();
	int (*createSession)(void **session);
	int (*destroySession)(void *session);
	int (*loadSettings)(void *session);
	int (*saveSettings)(void *session);
	int (*findApplication)(void *session, const u16 *name, void **profile, Application *application);
	int (*findProfile)(void *session, const u16 *name, void **profile);
	int (*createProfile)(void *session, Profile *info, void **profile);
	int (*deleteProfile)(void *session, void *profile);
	int (*getProfileInfo)(void *session, void *profile, Profile *info);
	int (*createApplication)(void *session, void *profile, Application *application);
	int (*getSetting)(void *session, void *profile, u32 id, Setting *setting);
	int (*setSetting)(void *session, void *profile, Setting *setting);
	int (*deleteSetting)(void *session, void *profile, u32 id);

	bool load()
	{
#ifdef _WIN64
		const HMODULE dll = LoadLibraryExW(L"nvapi64.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
#else
		const HMODULE dll = LoadLibraryExW(L"nvapi.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
#endif
		if (dll == nullptr)
			return false;
		query = (void *(*)(u32))(void *)GetProcAddress(dll, "nvapi_QueryInterface");
		const auto get = [this](auto& function, u32 id) {
			*(void **)&function = query(id);
			return function != nullptr;
		};
		return query != nullptr
				&& get(initialize, 0x0150e828)
				&& get(createSession, 0x0694d52e)
				&& get(destroySession, 0xdad9cff8)
				&& get(loadSettings, 0x375dbd6b)
				&& get(saveSettings, 0xfcbc7e14)
				&& get(findApplication, 0xeee566b2)
				&& get(findProfile, 0x7e4a9a0b)
				&& get(createProfile, 0xcc176068)
				&& get(deleteProfile, 0x17093206)
				&& get(getProfileInfo, 0x61cd6fd6)
				&& get(createApplication, 0x4347a9de)
				&& get(getSetting, 0x73bf8338)
				&& get(setSetting, 0x577dd202)
				&& get(deleteSetting, 0xe4a26362)
				&& initialize() == Ok;
	}
};

NvApi *nvapi()
{
	static NvApi api;
	static const bool loaded = api.load();
	return loaded ? &api : nullptr;
}

void copy(UnicodeString& to, const std::wstring& from)
{
	const size_t length = std::min(from.size(), std::size(to) - 1);
	std::copy_n(from.begin(), length, to);
	to[length] = 0;
}

std::wstring exePath()
{
	std::wstring path(MAX_PATH, L'\0');
	while (true)
	{
		const DWORD length = GetModuleFileNameW(nullptr, path.data(), (DWORD)path.size());
		if (length < path.size())
		{
			path.resize(length);
			return path;
		}
		path.resize(path.size() * 2);
	}
}

std::wstring exeName()
{
	const std::wstring path = exePath();
	std::wstring name = path.substr(path.find_last_of(L"\\/") + 1);
	for (wchar_t& c : name)
		c = std::towlower(c);
	return name;
}

// The name of Flycast's own profile. A renamed Flycast has its own, so that two of them don't share their settings
std::wstring profileName()
{
	const std::wstring exe = exeName();
	return exe == L"flycast.exe" ? L"Flycast" : L"Flycast (" + exe + L")";
}

// The settings as the driver has them on disk
class Session
{
public:
	Session(NvApi& api) : api(api)
	{
		if (api.createSession(&handle) != Ok)
			handle = nullptr;
		else if (api.loadSettings(handle) != Ok)
		{
			api.destroySession(handle);
			handle = nullptr;
		}
	}
	~Session() {
		if (handle != nullptr)
			api.destroySession(handle);
	}

	// The profile that has this program in it: NVIDIA's, the user's, or Flycast's own, which is made here
	void *findProfile(bool make)
	{
		if (handle == nullptr)
			return nullptr;
		auto app = std::make_unique<Application>();
		app->version = version(sizeof(Application), 4);
		UnicodeString name;
		copy(name, exePath());
		void *profile;
		int rc = api.findApplication(handle, name, &profile, app.get());
		if (rc == Ok)
			return profile;
		if (rc != ExecutableNotFound || !make)
			return nullptr;

		auto info = std::make_unique<Profile>();
		info->version = version(sizeof(Profile), 1);
		copy(info->name, profileName());
		info->gpuSupport = 3;
		rc = api.createProfile(handle, info.get(), &profile);
		if (rc == ProfileNameInUse)
			rc = api.findProfile(handle, info->name, &profile);
		if (rc == Ok)
		{
			*app = {};
			app->version = version(sizeof(Application), 4);
			copy(app->name, exeName());
			copy(app->friendlyName, L"Flycast");
			rc = api.createApplication(handle, profile, app.get());
		}
		if (rc == Ok)
		{
			added = true;
			return profile;
		}
		WARN_LOG(RENDERER, "NVIDIA profile: can't make one (%d)", rc);
		return nullptr;
	}

	// The profile's own value. -1: none
	int get(void *profile, u32 id)
	{
		auto setting = std::make_unique<Setting>();
		setting->version = version(sizeof(Setting), 1);
		const bool own = api.getSetting(handle, profile, id, setting.get()) == Ok && setting->location == 0
				&& setting->isCurrentPredefined == 0;
		return own ? (int)setting->current : -1;
	}

	void set(void *profile, u32 id, int value)
	{
		int rc;
		if (value == -1)
			rc = api.deleteSetting(handle, profile, id);
		else
		{
			auto setting = std::make_unique<Setting>();
			setting->version = version(sizeof(Setting), 1);
			setting->id = id;
			setting->current = value;
			rc = api.setSetting(handle, profile, setting.get());
		}
		if (rc != Ok)
			WARN_LOG(RENDERER, "NVIDIA profile: can't change setting %x (%d)", id, rc);
	}

	// Flycast's own profile without settings. An empty one still changes what the driver does.
	bool removeEmpty(void *profile)
	{
		auto info = std::make_unique<Profile>();
		info->version = version(sizeof(Profile), 1);
		return api.getProfileInfo(handle, profile, info.get()) == Ok
				&& info->isPredefined == 0 && info->numOfSettings == 0 && info->numOfApps <= 1
				&& profileName() == (const wchar_t *)info->name
				&& api.deleteProfile(handle, profile) == Ok;
	}

	bool save()
	{
		const int rc = api.saveSettings(handle);
		if (rc != Ok)
			WARN_LOG(RENDERER, "NVIDIA profile: can't save (%d)", rc);
		return rc == Ok;
	}

	bool added = false;	// this program is new in the profile

private:
	NvApi& api;
	void *handle = nullptr;
};

struct Value
{
	u32 id;
	int value;	// -1: no own value
};
using Values = std::array<Value, 5>;

std::atomic<bool> changed { false };
std::atomic<bool> notSaved { false };

void write(const Values& values, bool makeProfile, bool atStart)
{
	static std::mutex mutex;
	static std::array<int, std::tuple_size<Values>::value> inUse { -1, -1, -1, -1, -1 };	// the values that the driver read
	const std::lock_guard<std::mutex> _(mutex);
	Session session(*nvapi());
	void *profile = session.findProfile(makeProfile);
	bool differs = session.added, differsFromUse = false;
	for (size_t i = 0; i < values.size(); i++)
	{
		if (atStart)
			inUse[i] = values[i].value;
		differsFromUse |= values[i].value != inUse[i];
		if (profile != nullptr && values[i].value != session.get(profile, values[i].id))
		{
			session.set(profile, values[i].id, values[i].value);
			differs = true;
		}
	}
	if (!makeProfile && profile != nullptr)
		differs |= session.removeEmpty(profile);
	const bool saved = !differs || session.save();
	notSaved = makeProfile && (profile == nullptr || !saved);
	if (!saved)
		return;
	changed = profile != nullptr && differsFromUse;
}

}

void *function(u32 id)
{
	const NvApi *api = nvapi();
	return api != nullptr ? api->query(id) : nullptr;
}

bool available() {
	return nvapi() != nullptr;
}

bool restartNeeded() {
	return changed;
}

bool refused() {
	static const bool test = std::getenv("GDXSV_TEST_REFUSED") != nullptr;
	return notSaved || test;
}

void update(bool wait)
{
	// The old frame pacing leaves the driver alone
	const bool on = config::NvidiaProfile && config::NewFramePacing && config::ThreadedRendering;
	bool gsyncOff = config::NvidiaGSync == Off;
	int gsyncMode = config::NvidiaGSync == Always ? 2 : 1;
	if (const int64_t refresh = lock.refresh; config::NvidiaGSync == Automatic && refresh > 0)
	{
		const double hz = 1e9 / refresh;
		// A screen shows each frame of a 30 fps game twice. At 60 Hz it only just has the time, and G-SYNC often misses it.
		gsyncOff = hz < 61;
		// In windows the Refresh lock is smoother, but it needs a screen that 60 fps fits evenly
		if (std::abs(wrap(hz, 60)) >= 1)
			gsyncMode = 2;
	}
	gsyncOff &= on;
	const Values values {{
		{ PowerManagement, on && config::NvidiaMaxPerformance ? 1 : -1 },
		{ GSyncMode, on && !gsyncOff ? gsyncMode : -1 },
		{ GSyncOverride, gsyncOff ? 1 : -1 },
		{ GSyncOverrideRequest, gsyncOff ? 1 : -1 },
		{ PresentMethod, on ? 1 : -1 },
	}};
	const auto apply = [values, on, wait] {
		if (available())
			write(values, on, wait);
	};
	if (wait)
		apply();
	else
		std::thread(apply).detach();
}

}
#endif
