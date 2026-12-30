#pragma once

// OS, CPU, GPU, and game version detection utilities.
// Uses Windows APIs that work correctly on all supported Windows versions.

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>

#include <cstdint>
#include <cstring>
#include <intrin.h>
#include <string>
#include <vector>

#pragma comment(lib, "Version.lib")

namespace SystemInfo
{

// Get the real OS version using RtlGetVersion (GetVersionEx lies on Win10+).
inline std::string GetOSVersion()
{
	typedef LONG(WINAPI* RtlGetVersionFunc)(OSVERSIONINFOEXW*);
	HMODULE hNtdll = GetModuleHandleA("ntdll.dll");
	if (!hNtdll) return "Unknown";

	auto pRtlGetVersion = (RtlGetVersionFunc)GetProcAddress(hNtdll, "RtlGetVersion");
	if (!pRtlGetVersion) return "Unknown";

	OSVERSIONINFOEXW osvi = {};
	osvi.dwOSVersionInfoSize = sizeof(osvi);
	if (pRtlGetVersion(&osvi) != 0) return "Unknown";

	char buf[128];
	snprintf(buf, sizeof(buf), "Windows %lu.%lu.%lu",
		osvi.dwMajorVersion, osvi.dwMinorVersion, osvi.dwBuildNumber);
	return buf;
}

// Get CPU vendor string (12 characters) from CPUID leaf 0.
inline std::string GetCPUVendor()
{
	int cpuInfo[4] = {};
	__cpuid(cpuInfo, 0);

	char vendor[13] = {};
	memcpy(vendor + 0, &cpuInfo[1], 4); // EBX
	memcpy(vendor + 4, &cpuInfo[3], 4); // EDX
	memcpy(vendor + 8, &cpuInfo[2], 4); // ECX
	vendor[12] = '\0';
	return vendor;
}

// Get CPU brand string (up to 48 characters) from CPUID leaves 0x80000002-4.
inline std::string GetCPUModel()
{
	int cpuInfo[4] = {};
	__cpuid(cpuInfo, (int)0x80000000);
	unsigned maxExt = (unsigned)cpuInfo[0];

	if (maxExt < 0x80000004) return "Unknown CPU";

	char brand[49] = {};
	for (unsigned leaf = 0x80000002; leaf <= 0x80000004; ++leaf) {
		__cpuid(cpuInfo, (int)leaf);
		memcpy(brand + (leaf - 0x80000002) * 16, cpuInfo, 16);
	}
	brand[48] = '\0';

	// Trim leading/trailing whitespace
	std::string result(brand);
	size_t start = result.find_first_not_of(" \t");
	if (start == std::string::npos) return "Unknown CPU";
	size_t end = result.find_last_not_of(" \t");
	return result.substr(start, end - start + 1);
}

// Get list of display adapters via EnumDisplayDevicesA.
inline std::vector<std::string> GetGPUList()
{
	std::vector<std::string> gpus;
	DISPLAY_DEVICEA dd = {};
	dd.cb = sizeof(dd);

	for (DWORD i = 0; EnumDisplayDevicesA(NULL, i, &dd, 0); i++) {
		if (dd.StateFlags & DISPLAY_DEVICE_PRIMARY_DEVICE ||
			dd.StateFlags & DISPLAY_DEVICE_ACTIVE)
		{
			std::string name(dd.DeviceString);
			bool found = false;
			for (const auto& g : gpus) {
				if (g == name) { found = true; break; }
			}
			if (!found && !name.empty()) {
				gpus.push_back(name);
			}
		}
	}

	if (gpus.empty()) {
		for (DWORD i = 0; EnumDisplayDevicesA(NULL, i, &dd, 0); i++) {
			std::string name(dd.DeviceString);
			bool found = false;
			for (const auto& g : gpus) {
				if (g == name) { found = true; break; }
			}
			if (!found && !name.empty()) {
				gpus.push_back(name);
			}
		}
	}

	return gpus;
}

// Get file version from a PE file's version resource.
inline std::string GetGameVersion(const char* exePath)
{
	if (!exePath || !exePath[0]) return "Unknown";

	DWORD verHandle = 0;
	DWORD verSize = GetFileVersionInfoSizeA(exePath, &verHandle);
	if (verSize == 0) return "Unknown";

	std::vector<uint8_t> verData(verSize);
	if (!GetFileVersionInfoA(exePath, verHandle, verSize, verData.data())) {
		return "Unknown";
	}

	VS_FIXEDFILEINFO* fileInfo = nullptr;
	UINT fileInfoSize = 0;
	if (!VerQueryValueA(verData.data(), "\\", (void**)&fileInfo, &fileInfoSize)) {
		return "Unknown";
	}

	if (fileInfoSize == 0 || !fileInfo) return "Unknown";

	char buf[64];
	snprintf(buf, sizeof(buf), "%d.%d.%d.%d",
		(int)HIWORD(fileInfo->dwFileVersionMS),
		(int)LOWORD(fileInfo->dwFileVersionMS),
		(int)HIWORD(fileInfo->dwFileVersionLS),
		(int)LOWORD(fileInfo->dwFileVersionLS));
	return buf;
}

} // namespace SystemInfo
