#include "ESPProfiler.h"
#include "Profiler.h"

#include <algorithm>
#include <cctype>
#include <cstring>

// ---------------------------------------------------------------------------
// FalloutNV 1.4.0.525 — Game function addresses (from Ghidra analysis)
// ---------------------------------------------------------------------------
//
// TESDataHandler::DoLoadFiles (FUN_00463070)
//   __thiscall(TESDataHandler*, char loadMode)
//   Source: "TESDataHandler.cpp" line 0x13BA
//   Master function that iterates all active plugins and loads them.
//   File array at this+0x21C, count at this+0x218.
//   Calls LoadModFile per-file, then runs InitForms loops inline.
//   Prologue: PUSH EBP / MOV EBP,ESP / PUSH -1  (55 8B EC 6A FF)
//
// TESDataHandler::LoadModFile (FUN_00467780)
//   __thiscall(TESDataHandler*, TESFile*, char isFirst) -> char (bool in AL)
//   Per-file record loading. Iterates all records in a single file.
//   Shows "Loading Files %d%% (%s)" progress message.
//   Calls ConstructObject (FUN_00467bd0) per record.
//   Prologue: PUSH EBP / MOV EBP,ESP / SUB ESP,0x150  (55 8B EC 81 EC 50 01 00 00)
//
// TESFile filename: inline char buffer at offset +0x20
//   Confirmed via FUN_00891170 which returns (this + 0x20)
//
// TESDataHandler singleton pointer: 0x011C3F2C

struct FuncAddr { uintptr_t addr; size_t stolen; };

struct FNVAddresses {
	uint8_t     doLoadFilesPrologue[5];		// bytes to verify at DoLoadFiles
	FuncAddr    doLoadFiles;
	uint8_t     loadModFilePrologue[9];		// bytes to verify at LoadModFile
	FuncAddr    loadModFile;
};

static const FNVAddresses g_fnvAddrs = {
	// DoLoadFiles: PUSH EBP / MOV EBP,ESP / PUSH -1
	{ 0x55, 0x8B, 0xEC, 0x6A, 0xFF },
	{ 0x00463070,  5 },

	// LoadModFile: PUSH EBP / MOV EBP,ESP / SUB ESP,0x150
	{ 0x55, 0x8B, 0xEC, 0x81, 0xEC, 0x50, 0x01, 0x00, 0x00 },
	{ 0x00467780,  9 },
};

// TESFile filename: inline char buffer at TESFile+0x20
// Confirmed: FUN_00891170 (GetFilename) returns param_1 + 0x20
static constexpr int TESFILE_FILENAME_OFFSET = 0x20;

// ---------------------------------------------------------------------------
// Address resolution
// ---------------------------------------------------------------------------

ESPProfiler::GameAddresses ESPProfiler::ResolveAddresses()
{
	GameAddresses addrs;

	HMODULE hGame = GetModuleHandleA("FalloutNV.exe");
	if (!hGame) {
		Profiler::Get().Log("ESP: Could not find FalloutNV.exe module");
		return addrs;
	}

	uintptr_t base = (uintptr_t)hGame;
	Profiler::Get().Log("ESP: Game base: 0x%08X", (unsigned)base);

	// Verify DoLoadFiles prologue
	if (memcmp((void*)g_fnvAddrs.doLoadFiles.addr, g_fnvAddrs.doLoadFilesPrologue, 5) != 0) {
		Profiler::Get().Log("ESP: Prologue mismatch at DoLoadFiles 0x%08X — wrong game version?",
			(unsigned)g_fnvAddrs.doLoadFiles.addr);
		uint8_t* p = (uint8_t*)g_fnvAddrs.doLoadFiles.addr;
		Profiler::Get().Log("ESP:   Expected: %02X %02X %02X %02X %02X",
			g_fnvAddrs.doLoadFilesPrologue[0], g_fnvAddrs.doLoadFilesPrologue[1],
			g_fnvAddrs.doLoadFilesPrologue[2], g_fnvAddrs.doLoadFilesPrologue[3],
			g_fnvAddrs.doLoadFilesPrologue[4]);
		Profiler::Get().Log("ESP:   Found:    %02X %02X %02X %02X %02X",
			p[0], p[1], p[2], p[3], p[4]);
		return addrs;
	}

	// Verify LoadModFile prologue
	if (memcmp((void*)g_fnvAddrs.loadModFile.addr, g_fnvAddrs.loadModFilePrologue, 9) != 0) {
		Profiler::Get().Log("ESP: Prologue mismatch at LoadModFile 0x%08X — wrong game version?",
			(unsigned)g_fnvAddrs.loadModFile.addr);
		uint8_t* p = (uint8_t*)g_fnvAddrs.loadModFile.addr;
		Profiler::Get().Log("ESP:   Found: %02X %02X %02X %02X %02X %02X %02X %02X %02X",
			p[0], p[1], p[2], p[3], p[4], p[5], p[6], p[7], p[8]);
		return addrs;
	}

	Profiler::Get().Log("ESP: FNV 1.4.0.525 detected (prologue match)");

	addrs.doLoadFiles = g_fnvAddrs.doLoadFiles.addr;
	addrs.doLoadFilesPatch = g_fnvAddrs.doLoadFiles.stolen;
	addrs.loadModFile = g_fnvAddrs.loadModFile.addr;
	addrs.loadModFilePatch = g_fnvAddrs.loadModFile.stolen;

	Profiler::Get().Log("ESP: DoLoadFiles at 0x%08X (steal %zu)",
		(unsigned)addrs.doLoadFiles, addrs.doLoadFilesPatch);
	Profiler::Get().Log("ESP: LoadModFile at 0x%08X (steal %zu)",
		(unsigned)addrs.loadModFile, addrs.loadModFilePatch);

	return addrs;
}

// ---------------------------------------------------------------------------
// Filename extraction from TESFile struct
// ---------------------------------------------------------------------------

static bool LooksLikePluginFilename(const char* str)
{
	size_t len = strnlen_s(str, 260);
	if (len < 5 || len >= 260) return false;

	for (size_t i = 0; i < len; i++) {
		unsigned char c = (unsigned char)str[i];
		if (c < 0x20 || c > 0x7E) return false;
	}

	const char* ext = str + len - 4;
	return (_stricmp(ext, ".esp") == 0 ||
			_stricmp(ext, ".esm") == 0);
}

static const char* SafeReadString(const void* addr)
{
	__try {
		const char* str = (const char*)addr;
		if (LooksLikePluginFilename(str))
			return str;
	}
	__except (EXCEPTION_EXECUTE_HANDLER) {}
	return nullptr;
}

const char* ESPProfiler::ExtractFilename(void* tesFile)
{
	if (!tesFile) return nullptr;

	// Primary: known offset +0x20 (confirmed via Ghidra)
	const char* result = SafeReadString((const char*)((uintptr_t)tesFile + TESFILE_FILENAME_OFFSET));
	if (result) return result;

	// Fallback: scan nearby offsets
	static const int fallbacks[] = {
		0x24, 0x28, 0x18, 0x1C, 0x30, 0x34, 0x38, 0x40,
		0x48, 0x50, 0x58, 0x60, 0x68, 0x70
	};
	for (int offset : fallbacks) {
		result = SafeReadString((const char*)((uintptr_t)tesFile + offset));
		if (result) {
			Profiler::Get().Log("ESP: Filename found at unexpected offset 0x%X (expected 0x%X)",
				offset, TESFILE_FILENAME_OFFSET);
			return result;
		}
	}

	return nullptr;
}

// ---------------------------------------------------------------------------
// Hook: DoLoadFiles — wraps the entire loading process
// ---------------------------------------------------------------------------

void __fastcall ESPProfiler::HookedDoLoadFiles(void* thisPtr, void* /*edx*/, char loadMode)
{
	auto& esp = ESPProfiler::Get();

	Profiler::Get().Log("ESP: ===== DoLoadFiles started (mode=%d) =====", (int)loadMode);
	esp.m_fileIndex = 0;
	esp.m_compileDone = false;
	esp.m_hasLastLoadEnd = false;
	esp.m_compileStartTime = std::chrono::high_resolution_clock::now();

	auto startTime = std::chrono::high_resolution_clock::now();

	auto original = esp.m_hookDoLoadFiles.GetOriginal<DoLoadFiles_t>();
	original(thisPtr, loadMode);

	auto endTime = std::chrono::high_resolution_clock::now();
	esp.m_totalCompileTimeMs =
		std::chrono::duration<double, std::milli>(endTime - startTime).count();
	esp.m_compileDone = true;

	double espSum = 0.0;
	for (const auto& e : esp.m_entries) espSum += e.loadTimeMs;

	Profiler::Get().Log("ESP: ===== DoLoadFiles completed =====");
	Profiler::Get().Log("ESP:   Total: %.1f ms (%.2f s)", esp.m_totalCompileTimeMs, esp.m_totalCompileTimeMs / 1000.0);
	Profiler::Get().Log("ESP:   Files: %zu", esp.m_entries.size());
	Profiler::Get().Log("ESP:   Per-file loading sum: %.1f ms", espSum);
	Profiler::Get().Log("ESP:   Overhead (init/deps): %.1f ms",
		esp.m_totalCompileTimeMs - espSum);
}

// ---------------------------------------------------------------------------
// Hook: LoadModFile — called per-file, returns bool (success in AL)
// ---------------------------------------------------------------------------

char __fastcall ESPProfiler::HookedLoadModFile(void* thisPtr, void* /*edx*/, void* tesFile, char isFirst)
{
	auto& esp = ESPProfiler::Get();

	const char* filename = ExtractFilename(tesFile);
	std::string name = filename ? filename : "(unknown)";

	// Initialize compile start time if DoLoadFiles hook didn't fire
	if (esp.m_fileIndex == 0 && !esp.m_compileDone) {
		if (!esp.m_hookDoLoadFiles.IsInstalled() ||
			esp.m_compileStartTime.time_since_epoch().count() == 0) {
			esp.m_compileStartTime = std::chrono::high_resolution_clock::now();
		}
	}

	// Calculate close-phase time (gap since last file finished loading)
	if (esp.m_hasLastLoadEnd && !esp.m_entries.empty()) {
		auto now = std::chrono::high_resolution_clock::now();
		double closeMs = std::chrono::duration<double, std::milli>(now - esp.m_lastLoadEnd).count();
		esp.m_entries.back().closeMs = closeMs;
	}

	// Record trace start time
	auto startTime = std::chrono::high_resolution_clock::now();
	double traceStartUs = std::chrono::duration<double, std::micro>(
		startTime - esp.m_compileStartTime).count();

	auto original = esp.m_hookLoadModFile.GetOriginal<LoadModFile_t>();
	char result = original(thisPtr, tesFile, isFirst);

	auto endTime = std::chrono::high_resolution_clock::now();
	double durationMs = std::chrono::duration<double, std::milli>(endTime - startTime).count();
	double traceDurationUs = std::chrono::duration<double, std::micro>(endTime - startTime).count();

	ESPEntry entry;
	entry.filename = std::move(name);
	entry.loadTimeMs = durationMs;
	entry.loadMs = durationMs;
	entry.index = esp.m_fileIndex;
	entry.traceStartUs = traceStartUs;
	entry.traceDurationUs = traceDurationUs;

	esp.m_entries.push_back(std::move(entry));

	esp.m_lastLoadEnd = endTime;
	esp.m_hasLastLoadEnd = true;

	// Log: always first few, then only slow ones
	if (esp.m_fileIndex < 5 || durationMs > 100.0) {
		Profiler::Get().Log("ESP: [%d] %-40s %8.1f ms",
			esp.m_fileIndex, esp.m_entries.back().filename.c_str(), durationMs);
	}

	esp.m_fileIndex++;
	return result;
}

// ---------------------------------------------------------------------------
// Hook installation
// ---------------------------------------------------------------------------

bool ESPProfiler::InstallInlineHooks(const GameAddresses& addrs)
{
	auto logBytes = [](const char* name, uintptr_t addr) {
		uint8_t* p = (uint8_t*)addr;
		Profiler::Get().Log("ESP: %s bytes: %02X %02X %02X %02X %02X %02X %02X %02X %02X",
			name, p[0], p[1], p[2], p[3], p[4], p[5], p[6], p[7], p[8]);
	};

	// Hook 1: DoLoadFiles (wraps everything including InitForms)
	logBytes("DoLoadFiles", addrs.doLoadFiles);
	if (!m_hookDoLoadFiles.Install(addrs.doLoadFiles, (void*)&HookedDoLoadFiles, addrs.doLoadFilesPatch)) {
		Profiler::Get().Log("ESP: Failed to hook DoLoadFiles");
		return false;
	}
	Profiler::Get().Log("ESP: DoLoadFiles hooked");

	// Hook 2: LoadModFile (per-file loading)
	if (addrs.loadModFile) {
		logBytes("LoadModFile", addrs.loadModFile);
		if (m_hookLoadModFile.Install(addrs.loadModFile, (void*)&HookedLoadModFile, addrs.loadModFilePatch)) {
			Profiler::Get().Log("ESP: LoadModFile hooked (per-file timing active)");
		}
		else {
			Profiler::Get().Log("ESP: WARNING - Failed to hook LoadModFile");
		}
	}

	return true;
}

// ---------------------------------------------------------------------------
// Installation
// ---------------------------------------------------------------------------

bool ESPProfiler::Install()
{
	GameAddresses addrs = ResolveAddresses();

	if (!addrs.doLoadFiles) {
		Profiler::Get().Log("ESP: Address resolution failed — ESP profiling disabled");
		return false;
	}

	bool success = InstallInlineHooks(addrs);

	if (success) {
		m_installed = true;
		Profiler::Get().Log("ESP: All hooks installed — ESP profiling active");
	}

	return success;
}
