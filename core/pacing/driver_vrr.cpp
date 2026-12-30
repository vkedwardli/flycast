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
#include "driver_vrr.h"

#ifdef USE_FRAME_PACING
#include "nvidia_profile.h"
#include "log/Log.h"

#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <optional>
#include <vector>

namespace pacing
{

namespace
{

// Each askX() returns nothing when that driver isn't there or doesn't drive the screen.
// The structures are the parts of the vendors' interfaces that are needed here.

class Library
{
public:
	Library(const wchar_t *name) : dll(LoadLibraryExW(name, nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32)) {}
	~Library()
	{
		if (dll != nullptr)
			FreeLibrary(dll);
	}
	Library(const Library&) = delete;
	Library& operator=(const Library&) = delete;

	template<typename F>
	bool get(F& function, const char *name) const
	{
		function = dll != nullptr ? (F)(void *)GetProcAddress(dll, name) : nullptr;
		return function != nullptr;
	}

private:
	HMODULE dll;
};

// NVAPI

std::optional<DriverVrr> askNvidia(const char *screenName)
{
	struct VrrInfo		// NV_GET_VRR_INFO_V1
	{
		u32 version;
		u32 flags;		// bit 0: it runs
		u32 reserved[4];
	};
	static_assert(sizeof(VrrInfo) == 24);
	struct MonitorCaps	// NV_MONITOR_CAPABILITIES_V1
	{
		u32 version;
		u16 size;
		u32 type;
		u32 connector;
		u8 valid;		// bit 0
		u8 caps;		// bit 0: variable refresh rate
		u8 reserved[50];
	};
	static_assert(sizeof(MonitorCaps) == 68);
	const auto getDisplayId = (int (*)(const char *, u32 *))nvidia::function(0xae457190);
	const auto getVrrInfo = (int (*)(u32, VrrInfo *))nvidia::function(0xdf8fda57);
	const auto getMonitorCaps = (int (*)(u32, MonitorCaps *))nvidia::function(0x3b05c7e1);
	u32 id = 0;
	if (getDisplayId == nullptr || getVrrInfo == nullptr || getDisplayId(screenName, &id) != 0)
		return {};
	VrrInfo info {};
	info.version = sizeof(VrrInfo) | (1 << 16);
	DriverVrr answer { Driver::Nvidia };
	answer.on = getVrrInfo(id, &info) == 0 && (info.flags & 1) != 0;
	MonitorCaps caps {};
	caps.version = sizeof(MonitorCaps) | (1 << 16);
	caps.size = sizeof(MonitorCaps);
	caps.type = 0x1002;	// the general ones
	answer.capable = getMonitorCaps != nullptr && getMonitorCaps(id, &caps) == 0 && (caps.valid & 1) != 0 && (caps.caps & 1) != 0;
	return answer;
}

// AMD Display Library (ADL)

struct AdlAdapter		// AdapterInfo
{
	int size;
	int index;
	char udid[256];
	int bus, device, function, vendor;
	char name[256];
	char screenName[256];
	int present, exist;
	char driverPath[256], driverPathExt[256], pnp[256];
	int osDisplay;
};
static_assert(sizeof(AdlAdapter) == 1572);

struct AdlDisplay		// ADLDisplayInfo
{
	int index;
	int physicalIndex;
	int adapter;
	int physicalAdapter;
	int controller;
	char name[256], manufacturer[256];
	int type, outputType, connector;
	int infoMask, infoValue;
};
static_assert(sizeof(AdlDisplay) == 552);

struct AdlFreeSyncCap	// ADLFreeSyncCap
{
	int caps;			// bit 0: the screen and the card can do it
	int minRate, maxRate;
	u8 label;
	u8 reserved[19];
};
static_assert(sizeof(AdlFreeSyncCap) == 32);

void *__stdcall adlAlloc(int size) {
	return std::malloc(size);
}

std::optional<DriverVrr> askAmd(const char *screenName)
{
	constexpr int Ok = 0;
	constexpr int InUse = 3;	// connected, and part of the desktop
	using Context = void *;
	int (*create)(void *(__stdcall *)(int), int, Context *);
	int (*destroy)(Context);
	int (*countAdapters)(Context, int *);
	int (*getAdapters)(Context, AdlAdapter *, int);
	int (*getDisplays)(Context, int, int *, AdlDisplay **, int);
	int (*getFreeSync)(Context, int, int, int *, int *, int *, int *);
	int (*getFreeSyncCap)(Context, int, int, AdlFreeSyncCap *);

#ifdef _WIN64
	const Library adl(L"atiadlxx.dll");
#else
	const Library adl(L"atiadlxy.dll");
#endif
	Context context = nullptr;
	if (!adl.get(create, "ADL2_Main_Control_Create")
			|| !adl.get(destroy, "ADL2_Main_Control_Destroy")
			|| !adl.get(countAdapters, "ADL2_Adapter_NumberOfAdapters_Get")
			|| !adl.get(getAdapters, "ADL2_Adapter_AdapterInfo_Get")
			|| !adl.get(getDisplays, "ADL2_Display_DisplayInfo_Get")
			|| !adl.get(getFreeSync, "ADL2_Display_FreeSyncState_Get")
			|| !adl.get(getFreeSyncCap, "ADL2_Display_FreeSync_Cap")
			|| create(adlAlloc, 1, &context) != Ok)
		return {};

	std::optional<DriverVrr> result;
	int count = 0;
	if (countAdapters(context, &count) == Ok && count > 0)
	{
		std::vector<AdlAdapter> adapters(count);
		for (AdlAdapter& adapter : adapters)
			adapter.size = sizeof(AdlAdapter);
		if (getAdapters(context, adapters.data(), (int)(count * sizeof(AdlAdapter))) != Ok)
			adapters.clear();
		for (const AdlAdapter& adapter : adapters)
		{
			if (adapter.present == 0 || _stricmp(adapter.screenName, screenName) != 0)
				continue;
			int displayCount = 0;
			AdlDisplay *displays = nullptr;
			if (getDisplays(context, adapter.index, &displayCount, &displays, 0) == Ok && displays != nullptr)
				for (int i = 0; i < displayCount; i++)
				{
					const AdlDisplay& display = displays[i];
					if (display.adapter != adapter.index || (display.infoValue & InUse) != InUse)
						continue;
					int current = 0, standard = 0, minRate = 0, maxRate = 0;
					const bool on = getFreeSync(context, adapter.index, display.index, &current, &standard, &minRate, &maxRate) == Ok
							&& current != 0;
					AdlFreeSyncCap cap {};
					const bool capable = getFreeSyncCap(context, adapter.index, display.index, &cap) == Ok && (cap.caps & 1) != 0;
					// Screens that show the same picture: all must have it
					if (!result)
						result = { Driver::Amd, true, true };
					result->on &= on;
					result->capable &= capable;
				}
			std::free(displays);
		}
	}
	destroy(context);
	return result;
}

// Intel Graphics Control Library

struct IntelInit		// ctl_init_args_t
{
	u32 size;
	u8 version;
	u32 appVersion;
	u32 flags;
	u32 supportedVersion;
	u8 appId[16];
};
static_assert(sizeof(IntelInit) == 36);

struct IntelDisplay		// ctl_display_properties_t
{
	u32 size;
	u8 version;
	union {
		u32 target;		// Windows' id for the output
		struct {
			void *data;
			u32 size;
		} other;
	} id;
	u32 type;
	u32 muxType;
	u32 converterOutput;
	u8 spec[3];
	u32 bpc;
	u32 converterType;
	u32 config;			// bit 0: active
	u32 enabled;		// bit 3: variable refresh rate
	u32 supported;
	u32 intelEnabled;
	u32 intelSupported;
	struct {
		u32 size;
		u8 version;
		u64 pixelClock;
		u32 sizes[8];
		float refreshRate;
		u32 standard;
		u8 vic;
	} timing;
	u32 reserved[16];
};
#ifdef _WIN64
static_assert(sizeof(IntelDisplay) == 200 && offsetof(IntelDisplay, enabled) == 52);
#endif

// Windows' id for the output that shows this screen
std::optional<u32> findTarget(const wchar_t *screenName)
{
	UINT32 pathCount, modeCount;
	std::vector<DISPLAYCONFIG_PATH_INFO> paths;
	std::vector<DISPLAYCONFIG_MODE_INFO> modes;
	LONG rc;
	do {
		if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &pathCount, &modeCount) != ERROR_SUCCESS)
			return {};
		paths.resize(pathCount);
		modes.resize(modeCount);
		rc = QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &pathCount, paths.data(), &modeCount, modes.data(), nullptr);
	} while (rc == ERROR_INSUFFICIENT_BUFFER);	// a screen was added in between
	if (rc != ERROR_SUCCESS)
		return {};
	paths.resize(pathCount);
	for (const DISPLAYCONFIG_PATH_INFO& path : paths)
	{
		DISPLAYCONFIG_SOURCE_DEVICE_NAME source {};
		source.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME;
		source.header.size = sizeof(source);
		source.header.adapterId = path.sourceInfo.adapterId;
		source.header.id = path.sourceInfo.id;
		if (DisplayConfigGetDeviceInfo(&source.header) == ERROR_SUCCESS
				&& wcscmp(source.viewGdiDeviceName, screenName) == 0)
			return path.targetInfo.id;
	}
	return {};
}

std::optional<DriverVrr> askIntel(const wchar_t *screenName)
{
	constexpr int Ok = 0;
	constexpr u32 Active = 1 << 0, Vrr = 1 << 3;
	using Handle = void *;
	int (__cdecl *init)(IntelInit *, Handle *);
	int (__cdecl *close)(Handle);
	int (__cdecl *getDevices)(Handle, u32 *, Handle *);
	int (__cdecl *getOutputs)(Handle, u32 *, Handle *);
	int (__cdecl *getDisplay)(Handle, IntelDisplay *);

#ifdef _WIN64
	const Library igcl(L"ControlLib.dll");
#else
	const Library igcl(L"ControlLib32.dll");
#endif
	if (!igcl.get(init, "ctlInit")
			|| !igcl.get(close, "ctlClose")
			|| !igcl.get(getDevices, "ctlEnumerateDevices")
			|| !igcl.get(getOutputs, "ctlEnumerateDisplayOutputs")
			|| !igcl.get(getDisplay, "ctlGetDisplayProperties"))
		return {};
	const std::optional<u32> target = findTarget(screenName);
	IntelInit args {};
	args.size = sizeof(args);
	args.appVersion = 0x10001;
	Handle api = nullptr;
	if (!target || init(&args, &api) != Ok)
		return {};

	const auto list = [](auto function, Handle from) {
		u32 count = 0;
		std::vector<Handle> handles;
		if (function(from, &count, nullptr) == Ok && count > 0)
		{
			handles.resize(count);
			if (function(from, &count, handles.data()) != Ok)
				count = 0;
			handles.resize(count);
		}
		return handles;
	};
	std::optional<DriverVrr> result;
	for (Handle device : list(getDevices, api))
		for (Handle output : list(getOutputs, device))
		{
			IntelDisplay display {};
			display.size = sizeof(display);
			if (output != nullptr && getDisplay(output, &display) == Ok
					&& (display.config & Active) != 0 && display.id.target == *target)
				result = { Driver::Intel, (display.enabled & Vrr) != 0, (display.supported & Vrr) != 0 };
		}
	close(api);
	return result;
}

}

const char *vrrName(Driver driver)
{
	switch (driver)
	{
	case Driver::Nvidia:
		return "G-SYNC";
	case Driver::Intel:
		return "VRR";
	default:
		return "FreeSync";
	}
}

DriverVrr askDriver(HMONITOR screen)
{
	MONITORINFOEXW info {};
	info.cbSize = sizeof(info);
	if (!GetMonitorInfoW(screen, &info))
		return {};
	// Such as \\.\DISPLAY1
	char name[CCHDEVICENAME * 4];
	if (WideCharToMultiByte(CP_ACP, 0, info.szDevice, -1, name, sizeof(name), nullptr, nullptr) == 0)
		return {};

	std::optional<DriverVrr> found = askNvidia(name);
	if (!found)
		found = askAmd(name);
	if (!found)
		found = askIntel(info.szDevice);
	DriverVrr answer = found.value_or(DriverVrr());
	// Measuring: "<driver 1-3>,<on>,<capable>"
	if (const char *test = std::getenv("GDXSV_TEST_DRIVER_VRR"))
		answer = { (Driver)(test[0] - '0'), test[2] == '1', test[4] == '1' };
	static constexpr const char *names[] = { "unknown", "NVIDIA", "AMD", "Intel" };
	NOTICE_LOG(RENDERER, "Frame pacing: %s, driver: %s, variable rate: %s, %s", name, names[(int)answer.driver],
			answer.capable ? "possible" : "not possible", answer.on ? "on" : "off");
	return answer;
}

}
#endif
