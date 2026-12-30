#pragma once

#include "NVSE_PluginAPI.h"
#include "TrampolinePool.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>

#include <array>
#include <chrono>
#include <cstdarg>
#include <cstdio>
#include <ctime>
#include <string>
#include <vector>

class Profiler
{
public:
	static constexpr size_t MAX_CALLBACKS = TrampolinePool::MAX_SLOTS;  // 4096
	static constexpr size_t MAX_MESSAGE_TYPES = NVSEMessagingInterface::kMessage_Count;

	using EventCallback = NVSEMessagingInterface::EventCallback;

	struct CallbackSlot
	{
		EventCallback	originalCallback = nullptr;
		std::string		pluginName;
		std::string		sender;
		PluginHandle	pluginHandle = kPluginHandle_Invalid;
		std::array<double, MAX_MESSAGE_TYPES>	durations{};	// cumulative ms per message type
		std::array<int, MAX_MESSAGE_TYPES>		callCounts{};
		double	totalDuration = 0.0;
		int		totalCalls = 0;
	};

	struct DLLLoadEntry
	{
		std::string	dllName;
		double		loadTimeMs = 0.0;
		double		queryTimeMs = 0.0;
		std::string	dllPath;
		std::string	fileVersion;
		std::string	productVersion;
		std::string	companyName;
	};

	struct SystemInfoData
	{
		std::string osVersion;
		std::string cpuVendor;
		std::string cpuModel;
		std::vector<std::string> gpuList;
		std::string gameVersion;
		std::string gameExePath;
	};

	static Profiler& Get()
	{
		static Profiler instance;
		return instance;
	}

	void Initialize(HMODULE hModule);

	// Called from hooked RegisterListener - returns slot index
	size_t RegisterCallback(PluginHandle handle, const char* sender,
		EventCallback callback, const std::string& pluginName);

	// Returns the wrapper function pointer for a slot
	EventCallback GetWrapper(size_t index);

	// Called by trampoline stubs (via TrampolineTarget)
	void OnWrappedCallback(size_t index, NVSEMessagingInterface::Message* msg);

	// Generate all report files
	void GenerateReport();
	bool IsReportGenerated() const { return m_reportGenerated; }

	// Format milliseconds as "X.Xs (XXX ms)" — seconds with 1 decimal, integer ms
	static std::string FmtTime(double ms) {
		int msInt = (int)(ms + 0.5);
		char buf[64];
		snprintf(buf, sizeof(buf), "%.1fs (%d ms)", ms / 1000.0, msInt);
		return buf;
	}

	// Printf-style logging
	void Log(const char* fmt, ...);

	void AddDLLLoadEntry(const std::string& name, double loadMs, double queryMs,
		const std::string& dllPath = "",
		const std::string& fileVersion = "",
		const std::string& productVersion = "",
		const std::string& companyName = "");

	const std::vector<DLLLoadEntry>& GetDLLLoadEntries() const { return m_dllLoadEntries; }

	size_t GetSlotCount() const { return m_slotCount; }
	const CallbackSlot& GetSlot(size_t i) const { return m_slots[i]; }

	const SystemInfoData& GetSystemInfo() const { return m_systemInfo; }

	// Trampoline target - called by TrampolinePool stubs
	// Must be __cdecl on x86: void(uint32_t index, Message* msg)
	static void __cdecl TrampolineTarget(uint32_t index, NVSEMessagingInterface::Message* msg);

private:
	Profiler() = default;

	std::string GetOutputDir() const;
	std::string GetLogPath() const;
	std::string GetTimestampSuffix() const;
	static const char* GetMessageTypeName(UInt32 type);

	void ExportCSV(const std::string& dir);
	void ExportTXT(const std::string& dir);
	void ExportPerfettoJSON(const std::string& dir);
	void PruneExports(const std::string& dir, const char* extension, size_t maxKeep);

	static std::string EscapeJSON(const std::string& s);

	std::vector<CallbackSlot>	m_slots;
	size_t	m_slotCount = 0;

	HMODULE	m_hModule = NULL;
	FILE*	m_logFile = nullptr;

	std::chrono::high_resolution_clock::time_point m_startTime;

	std::time_t m_wallClockStart = 0;

	SystemInfoData m_systemInfo;

	struct TimingEvent
	{
		size_t	slotIndex;
		UInt32	messageType;
		double	startUs;	// microseconds from m_startTime
		double	durationUs;
	};
	std::vector<TimingEvent> m_events;
	std::vector<DLLLoadEntry> m_dllLoadEntries;

	bool m_reportGenerated = false;
};
