#pragma once

// DLL version resource extraction.
// Reads FileVersion, ProductVersion, and CompanyName from a DLL's
// embedded version resource using the Windows Version API.

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>

#include <cstdint>
#include <string>
#include <vector>

#pragma comment(lib, "Version.lib")

namespace ModuleInfo
{

struct DLLMeta
{
	std::string fileVersion;
	std::string productVersion;
	std::string companyName;
};

inline DLLMeta GetVersionInfo(const std::string& dllPath)
{
	DLLMeta meta;
	if (dllPath.empty()) return meta;

	DWORD verHandle = 0;
	DWORD verSize = GetFileVersionInfoSizeA(dllPath.c_str(), &verHandle);
	if (verSize == 0) return meta;

	std::vector<uint8_t> verData(verSize);
	if (!GetFileVersionInfoA(dllPath.c_str(), verHandle, verSize, verData.data())) {
		return meta;
	}

	// Get the translation table to build the correct StringFileInfo path
	struct LangAndCodePage {
		WORD language;
		WORD codePage;
	};

	LangAndCodePage* translations = nullptr;
	UINT transSize = 0;
	if (!VerQueryValueA(verData.data(), "\\VarFileInfo\\Translation",
		(void**)&translations, &transSize))
	{
		static const LangAndCodePage fallbacks[] = {
			{ 0x0409, 0x04B0 },
			{ 0x0409, 0x04E4 },
			{ 0x0000, 0x04B0 },
			{ 0x0000, 0x04E4 },
		};
		translations = const_cast<LangAndCodePage*>(fallbacks);
		transSize = sizeof(fallbacks);
	}

	UINT numTranslations = transSize / sizeof(LangAndCodePage);
	if (numTranslations == 0) return meta;

	for (UINT i = 0; i < numTranslations && meta.fileVersion.empty(); i++) {
		char subBlock[128];

		auto queryString = [&](const char* name) -> std::string {
			snprintf(subBlock, sizeof(subBlock),
				"\\StringFileInfo\\%04x%04x\\%s",
				translations[i].language, translations[i].codePage, name);

			char* value = nullptr;
			UINT valueLen = 0;
			if (VerQueryValueA(verData.data(), subBlock, (void**)&value, &valueLen)) {
				if (value && valueLen > 0) {
					return std::string(value);
				}
			}
			return {};
		};

		meta.fileVersion = queryString("FileVersion");
		meta.productVersion = queryString("ProductVersion");
		meta.companyName = queryString("CompanyName");
	}

	// If StringFileInfo failed, try the fixed version info
	if (meta.fileVersion.empty()) {
		VS_FIXEDFILEINFO* fixedInfo = nullptr;
		UINT fixedSize = 0;
		if (VerQueryValueA(verData.data(), "\\", (void**)&fixedInfo, &fixedSize)) {
			if (fixedInfo && fixedSize > 0) {
				char buf[64];
				snprintf(buf, sizeof(buf), "%d.%d.%d.%d",
					HIWORD(fixedInfo->dwFileVersionMS),
					LOWORD(fixedInfo->dwFileVersionMS),
					HIWORD(fixedInfo->dwFileVersionLS),
					LOWORD(fixedInfo->dwFileVersionLS));
				meta.fileVersion = buf;

				snprintf(buf, sizeof(buf), "%d.%d.%d.%d",
					HIWORD(fixedInfo->dwProductVersionMS),
					LOWORD(fixedInfo->dwProductVersionMS),
					HIWORD(fixedInfo->dwProductVersionLS),
					LOWORD(fixedInfo->dwProductVersionLS));
				meta.productVersion = buf;
			}
		}
	}

	return meta;
}

} // namespace ModuleInfo
