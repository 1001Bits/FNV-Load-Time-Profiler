#include "NVSE_PluginAPI.h"
#include "Profiler.h"
#include "ESPProfiler.h"
#include "Config.h"
#include "ModuleInfo.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#include <chrono>

#define PLUGIN_NAME		"NVLoadTimeProfiler"
#define PLUGIN_VERSION	1

static HMODULE	g_hModule = NULL;
static PluginHandle	g_pluginHandle = kPluginHandle_Invalid;
static NVSEMessagingInterface*	g_messaging = nullptr;

// Original RegisterListener function pointer (before our hook)
static bool (* g_originalRegisterListener)(PluginHandle, const char*, NVSEMessagingInterface::EventCallback) = nullptr;

// ---------------------------------------------------------------------------
// GetProcAddress IAT hook — intercepts NVSEPlugin_Query/Load resolution
// so we can time each plugin's initialization.
//
// NVSE resolves all plugin exports during the "checking" phase (before any
// Load is called), so per-plugin stubs are needed to identify which plugin
// is being Query'd or Load'd when the shared wrapper runs.
// ---------------------------------------------------------------------------

static FARPROC (WINAPI *g_originalGetProcAddress)(HMODULE, LPCSTR) = nullptr;

static constexpr int MAX_TRACKED_PLUGINS = 256;

struct TrackedPlugin {
	HMODULE		hModule = NULL;
	FARPROC		originalQuery = nullptr;
	FARPROC		originalLoad = nullptr;
	double		queryTimeMs = 0.0;
	char		dllName[MAX_PATH] = {};
	char		dllPath[MAX_PATH] = {};
	uint8_t*	queryStub = nullptr;
	uint8_t*	loadStub = nullptr;
};

static TrackedPlugin g_tracked[MAX_TRACKED_PLUGINS];
static int g_trackedCount = 0;

// Set by per-plugin stubs before calling the shared wrapper
static TrackedPlugin* volatile g_currentPlugin = nullptr;

// Shared wrapper: NVSEPlugin_Query
static bool WrappedNVSEPluginQuery(const NVSEInterface* nvse, PluginInfo* info)
{
	auto* plugin = g_currentPlugin;
	if (!plugin || !plugin->originalQuery) return false;

	auto start = std::chrono::high_resolution_clock::now();
	bool result = ((bool(*)(const NVSEInterface*, PluginInfo*))plugin->originalQuery)(nvse, info);
	auto end = std::chrono::high_resolution_clock::now();
	plugin->queryTimeMs = std::chrono::duration<double, std::milli>(end - start).count();
	return result;
}

// Shared wrapper: NVSEPlugin_Load
static bool WrappedNVSEPluginLoad(NVSEInterface* nvse)
{
	auto* plugin = g_currentPlugin;
	if (!plugin || !plugin->originalLoad) return false;

	auto start = std::chrono::high_resolution_clock::now();
	bool result = ((bool(*)(NVSEInterface*))plugin->originalLoad)(nvse);
	auto end = std::chrono::high_resolution_clock::now();
	double loadMs = std::chrono::duration<double, std::milli>(end - start).count();

	ModuleInfo::DLLMeta meta = ModuleInfo::GetVersionInfo(plugin->dllPath);

	Profiler::Get().AddDLLLoadEntry(
		plugin->dllName, loadMs, plugin->queryTimeMs,
		plugin->dllPath,
		meta.fileVersion, meta.productVersion, meta.companyName);

	return result;
}

// Build a per-plugin executable stub that sets g_currentPlugin then jumps to sharedWrapper.
// Layout (15 bytes):
//   mov dword ptr [g_currentPlugin], <plugin_ptr>   ; C7 05 [addr4] [val4] = 10 bytes
//   jmp <sharedWrapper>                              ; E9 [rel4]            = 5 bytes
static uint8_t* BuildPluginStub(TrackedPlugin* plugin, void* sharedWrapper)
{
	uint8_t* stub = (uint8_t*)VirtualAlloc(NULL, 32, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
	if (!stub) return nullptr;

	stub[0] = 0xC7;
	stub[1] = 0x05;
	uint32_t globalAddr = (uint32_t)(uintptr_t)&g_currentPlugin;
	memcpy(stub + 2, &globalAddr, 4);
	uint32_t pluginAddr = (uint32_t)(uintptr_t)plugin;
	memcpy(stub + 6, &pluginAddr, 4);

	stub[10] = 0xE9;
	uint32_t rel = (uint32_t)((uintptr_t)sharedWrapper - (uintptr_t)(stub + 15));
	memcpy(stub + 11, &rel, 4);

	FlushInstructionCache(GetCurrentProcess(), stub, 15);
	return stub;
}

static TrackedPlugin* FindOrCreateTracked(HMODULE hModule)
{
	for (int i = 0; i < g_trackedCount; i++) {
		if (g_tracked[i].hModule == hModule) return &g_tracked[i];
	}
	if (g_trackedCount >= MAX_TRACKED_PLUGINS) return nullptr;
	auto* entry = &g_tracked[g_trackedCount++];
	entry->hModule = hModule;
	GetModuleFileNameA(hModule, entry->dllPath, MAX_PATH);
	const char* fname = strrchr(entry->dllPath, '\\');
	if (fname) fname++;
	else fname = entry->dllPath;
	strncpy_s(entry->dllName, fname, MAX_PATH - 1);
	return entry;
}

// Hooked GetProcAddress — creates per-plugin stubs for Query/Load
static FARPROC WINAPI HookedGetProcAddress(HMODULE hModule, LPCSTR lpProcName)
{
	FARPROC result = g_originalGetProcAddress(hModule, lpProcName);

	if (result && lpProcName && !IS_INTRESOURCE(lpProcName)) {
		if (strcmp(lpProcName, "NVSEPlugin_Query") == 0) {
			auto* plugin = FindOrCreateTracked(hModule);
			if (plugin) {
				plugin->originalQuery = result;
				plugin->queryTimeMs = 0.0;
				if (!plugin->queryStub)
					plugin->queryStub = BuildPluginStub(plugin, (void*)&WrappedNVSEPluginQuery);
				if (plugin->queryStub)
					return (FARPROC)plugin->queryStub;
			}
		}
		else if (strcmp(lpProcName, "NVSEPlugin_Load") == 0) {
			auto* plugin = FindOrCreateTracked(hModule);
			if (plugin) {
				plugin->originalLoad = result;
				if (!plugin->loadStub)
					plugin->loadStub = BuildPluginStub(plugin, (void*)&WrappedNVSEPluginLoad);
				if (plugin->loadStub)
					return (FARPROC)plugin->loadStub;
			}
		}
	}

	return result;
}

// ---------------------------------------------------------------------------
// IAT hook installer — patches GetProcAddress in a module's import table.
// Safe to call from DllMain (pure memory writes, no CRT dependencies).
// ---------------------------------------------------------------------------

static bool HookGetProcAddressIAT(HMODULE hModule)
{
	auto dosHeader = (IMAGE_DOS_HEADER*)hModule;
	if (dosHeader->e_magic != IMAGE_DOS_SIGNATURE) return false;

	auto ntHeaders = (IMAGE_NT_HEADERS32*)((uint8_t*)hModule + dosHeader->e_lfanew);
	if (ntHeaders->Signature != IMAGE_NT_SIGNATURE) return false;

	auto& importDir = ntHeaders->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
	if (importDir.VirtualAddress == 0) return false;

	auto importDesc = (IMAGE_IMPORT_DESCRIPTOR*)((uint8_t*)hModule + importDir.VirtualAddress);

	for (; importDesc->Name; importDesc++) {
		auto origThunk = (IMAGE_THUNK_DATA32*)((uint8_t*)hModule + importDesc->OriginalFirstThunk);
		auto thunk = (IMAGE_THUNK_DATA32*)((uint8_t*)hModule + importDesc->FirstThunk);

		for (; origThunk->u1.AddressOfData; origThunk++, thunk++) {
			if (origThunk->u1.Ordinal & IMAGE_ORDINAL_FLAG32) continue;

			auto importByName = (IMAGE_IMPORT_BY_NAME*)((uint8_t*)hModule + origThunk->u1.AddressOfData);
			if (strcmp(importByName->Name, "GetProcAddress") == 0) {
				g_originalGetProcAddress = (decltype(g_originalGetProcAddress))thunk->u1.Function;

				DWORD oldProtect = 0;
				VirtualProtect(&thunk->u1.Function, sizeof(DWORD), PAGE_READWRITE, &oldProtect);
				thunk->u1.Function = (DWORD)&HookedGetProcAddress;
				VirtualProtect(&thunk->u1.Function, sizeof(DWORD), oldProtect, &oldProtect);
				return true;
			}
		}
	}
	return false;
}

static bool g_iatHookInstalled = false;
static void EarlyHookGetProcAddress()
{
	static const char* nvseNames[] = { "nvse_1_4.dll", "nvse_1_4ng.dll", nullptr };
	for (int i = 0; nvseNames[i]; i++) {
		HMODULE hNVSE = GetModuleHandleA(nvseNames[i]);
		if (hNVSE && HookGetProcAddressIAT(hNVSE)) {
			g_iatHookInstalled = true;
			return;
		}
	}
}

// ---------------------------------------------------------------------------
// Resolve which DLL a callback function pointer belongs to
// ---------------------------------------------------------------------------

static std::string GetDllNameFromAddress(void* address)
{
	HMODULE hMod = nullptr;
	if (!GetModuleHandleExA(
			GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
			GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
			(LPCSTR)address, &hMod))
	{
		return "Unknown";
	}

	char path[MAX_PATH] = {};
	if (!GetModuleFileNameA(hMod, path, MAX_PATH)) {
		return "Unknown";
	}

	const char* filename = strrchr(path, '\\');
	return filename ? (filename + 1) : path;
}

// ---------------------------------------------------------------------------
// Hooked RegisterListener - intercepts all plugin callback registrations
// ---------------------------------------------------------------------------

static bool HookedRegisterListener(PluginHandle listener, const char* sender,
	NVSEMessagingInterface::EventCallback handler)
{
	std::string dllName = GetDllNameFromAddress((void*)handler);

	size_t slotIndex = Profiler::Get().RegisterCallback(listener, sender, handler, dllName);

	if (slotIndex < Profiler::MAX_CALLBACKS) {
		auto wrapper = Profiler::Get().GetWrapper(slotIndex);
		Profiler::Get().Log("Hooked listener: '%s' from %s (slot %zu, handle %u)",
			sender ? sender : "(null)", dllName.c_str(), slotIndex, listener);
		return g_originalRegisterListener(listener, sender, wrapper);
	}

	Profiler::Get().Log("WARNING: Slot limit reached, unwrapped: %s", dllName.c_str());
	return g_originalRegisterListener(listener, sender, handler);
}

// ---------------------------------------------------------------------------
// Our own message handler - triggers report generation
// ---------------------------------------------------------------------------

static void OurMessageHandler(NVSEMessagingInterface::Message* msg)
{
	if (!msg) return;

	if (msg->type == NVSEMessagingInterface::kMessage_DeferredInit) {
		if (!Profiler::Get().IsReportGenerated()) {
			Profiler::Get().Log("DeferredInit received — generating reports");
			Profiler::Get().GenerateReport();
		}
	}
}

// ---------------------------------------------------------------------------
// NVSE plugin entry points
// ---------------------------------------------------------------------------

extern "C"
{

__declspec(dllexport) bool NVSEPlugin_Query(const NVSEInterface* nvse, PluginInfo* info)
{
	info->infoVersion = PluginInfo::kInfoVersion;
	info->name = PLUGIN_NAME;
	info->version = PLUGIN_VERSION;

	if (nvse->isEditor) {
		return false;
	}

	// Require xNVSE 6.2.0+ for DeferredInit message support
	if (nvse->nvseVersion < MAKE_NVSE_VERSION(6, 2, 0)) {
		return false;
	}

	return true;
}

__declspec(dllexport) bool NVSEPlugin_Load(NVSEInterface* nvse)
{
	g_pluginHandle = nvse->GetPluginHandle();
	if (g_pluginHandle == kPluginHandle_Invalid) {
		return false;
	}

	Profiler::Get().Initialize(g_hModule);
	Profiler::Get().Log("========================================");
	Profiler::Get().Log(PLUGIN_NAME " v%d loaded (handle=%u)", PLUGIN_VERSION, g_pluginHandle);

	const auto& sysInfo = Profiler::Get().GetSystemInfo();
	Profiler::Get().Log("System: %s | %s | %s",
		sysInfo.osVersion.c_str(), sysInfo.cpuModel.c_str(), sysInfo.gameVersion.c_str());

	// Load config
	{
		char dllDir[MAX_PATH] = {};
		GetModuleFileNameA(g_hModule, dllDir, MAX_PATH);
		char* lastSlash = strrchr(dllDir, '\\');
		if (lastSlash) *(lastSlash + 1) = '\0';
		std::string configPath = std::string(dllDir) + "NVLoadTimeProfiler.json";
		Config::Get().Load(configPath);
		Profiler::Get().Log("Config: warn=%.0fms crit=%.0fms dll=%s esp=%s",
			Config::Get().profilerWarnMs, Config::Get().profilerCritMs,
			Config::Get().showDllEntries ? "on" : "off",
			Config::Get().showEspEntries ? "on" : "off");
	}

	// Log IAT hook status
	if (g_iatHookInstalled) {
		Profiler::Get().Log("DLL: GetProcAddress IAT hook active (installed in DllMain)");
		Profiler::Get().Log("DLL: Captured %zu plugin load entries",
			Profiler::Get().GetDLLLoadEntries().size());
	} else {
		Profiler::Get().Log("DLL: WARNING - IAT hook not installed (NVSE module not found in DllMain)");
	}

	// Get the messaging interface
	g_messaging = (NVSEMessagingInterface*)nvse->QueryInterface(kInterface_Messaging);
	if (!g_messaging) {
		Profiler::Get().Log("FATAL: Failed to get NVSE messaging interface");
		return false;
	}

	// Register our own listener
	if (!g_messaging->RegisterListener(g_pluginHandle, "NVSE", OurMessageHandler)) {
		Profiler::Get().Log("FATAL: Failed to register own message listener");
		return false;
	}

	// Hook RegisterListener so subsequent plugins get wrapped
	g_originalRegisterListener = g_messaging->RegisterListener;

	DWORD oldProtect = 0;
	VirtualProtect(&g_messaging->RegisterListener, sizeof(void*), PAGE_READWRITE, &oldProtect);
	g_messaging->RegisterListener = &HookedRegisterListener;
	VirtualProtect(&g_messaging->RegisterListener, sizeof(void*), oldProtect, &oldProtect);

	Profiler::Get().Log("RegisterListener hooked");

	// Install ESP/ESM load time hooks
	if (ESPProfiler::Get().Install()) {
		Profiler::Get().Log("ESP/ESM profiling hooks installed");
	}
	else {
		Profiler::Get().Log("WARNING: ESP/ESM profiling unavailable");
	}

	return true;
}

} // extern "C"

// ---------------------------------------------------------------------------
// DllMain — capture module handle and install IAT hook early.
// NVSE resolves all plugin exports during the "checking" phase before calling
// any Load, so the GetProcAddress hook must be in place before that happens.
// ---------------------------------------------------------------------------

BOOL APIENTRY DllMain(HMODULE hModule, DWORD reason, LPVOID /*reserved*/)
{
	if (reason == DLL_PROCESS_ATTACH) {
		g_hModule = hModule;
		EarlyHookGetProcAddress();
	}
	return TRUE;
}
