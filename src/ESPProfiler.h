#pragma once

// ESP/ESM load time profiling via game function hooks (FNV x86 version).
//
// Hooks into FalloutNV 1.4.0.525 loading pipeline:
//   - TESDataHandler::DoLoadFiles (0x00463070) — wraps entire compilation pass
//   - TESDataHandler::LoadModFile (0x00467780) — per-file record loading
//
// Addresses discovered via Ghidra analysis of FalloutNV.exe:
//   - DoLoadFiles: __thiscall(TESDataHandler*, char loadMode)
//   - LoadModFile: __thiscall(TESDataHandler*, TESFile*, char isFirst) -> char
//   - TESFile filename at offset +0x20 (confirmed via FUN_00891170)
//
// FNV is 32-bit only (x86). Hooks use __fastcall (ECX=this, EDX=unused).

#include "Hook.h"
#include <chrono>
#include <string>
#include <vector>

class ESPProfiler
{
public:
	struct ESPEntry
	{
		std::string	filename;
		double		loadTimeMs = 0.0;	// Per-file loading time
		int			index = 0;			// Load order index

		// Phase timing
		double		openMs    = 0.0;	// Reserved for future TESFile::Open hook
		double		loadMs    = 0.0;	// Record loading (same as loadTimeMs)
		double		closeMs   = 0.0;	// Gap between consecutive files

		// Trace timestamps (microseconds relative to profiler start)
		double		traceStartUs    = 0.0;
		double		traceDurationUs = 0.0;
	};

	static ESPProfiler& Get()
	{
		static ESPProfiler instance;
		return instance;
	}

	bool Install();

	bool IsInstalled() const { return m_installed; }

	const std::vector<ESPEntry>& GetEntries() const { return m_entries; }

	double GetTotalCompileTimeMs() const
	{
		auto endPoint = m_compileStartTime;

		if (m_totalCompileTimeMs > 0.0) {
			auto cfEnd = m_compileStartTime + std::chrono::duration_cast<
				std::chrono::high_resolution_clock::duration>(
				std::chrono::duration<double, std::milli>(m_totalCompileTimeMs));
			if (cfEnd > endPoint) endPoint = cfEnd;
		}

		if (m_hasLastLoadEnd && m_lastLoadEnd > endPoint)
			endPoint = m_lastLoadEnd;

		double total = std::chrono::duration<double, std::milli>(
			endPoint - m_compileStartTime).count();
		return total > 0.0 ? total : m_totalCompileTimeMs;
	}

	double GetInitAllFormsTimeMs() const { return 0.0; }  // InitForms is inline in DoLoadFiles
	bool IsCompileDone() const { return m_compileDone || !m_entries.empty(); }

	std::chrono::high_resolution_clock::time_point GetCompileStartTime() const { return m_compileStartTime; }

private:
	ESPProfiler() = default;

	struct GameAddresses
	{
		uintptr_t doLoadFiles = 0;
		size_t    doLoadFilesPatch = 5;
		uintptr_t loadModFile = 0;
		size_t    loadModFilePatch = 5;
	};
	GameAddresses ResolveAddresses();

	static const char* ExtractFilename(void* tesFile);

	// --- Hook callbacks (x86: __fastcall for __thiscall interception) ---

	// DoLoadFiles: void __thiscall(TESDataHandler*, char loadMode)
	static void __fastcall HookedDoLoadFiles(void* thisPtr, void* edx, char loadMode);
	using DoLoadFiles_t = void(__thiscall*)(void*, char);

	// LoadModFile: char __thiscall(TESDataHandler*, TESFile*, char isFirst)
	static char __fastcall HookedLoadModFile(void* thisPtr, void* edx, void* tesFile, char isFirst);
	using LoadModFile_t = char(__thiscall*)(void*, void*, char);

	InlineHook	m_hookDoLoadFiles;
	InlineHook	m_hookLoadModFile;

	bool InstallInlineHooks(const GameAddresses& addrs);

	std::vector<ESPEntry>	m_entries;
	double	m_totalCompileTimeMs = 0.0;
	bool	m_installed = false;
	bool	m_compileDone = false;
	int		m_fileIndex = 0;

	std::chrono::high_resolution_clock::time_point m_compileStartTime;

	std::chrono::high_resolution_clock::time_point m_lastLoadEnd;
	bool m_hasLastLoadEnd = false;
};
