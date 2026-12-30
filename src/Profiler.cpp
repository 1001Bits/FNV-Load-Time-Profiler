#include "Profiler.h"
#include "ESPProfiler.h"
#include "Config.h"
#include "SystemInfo.h"
#include "ModuleInfo.h"

#include <ShlObj.h>
#include <algorithm>
#include <filesystem>

namespace fs = std::filesystem;

// ---------------------------------------------------------------------------
// Trampoline target — called by TrampolinePool stubs (__cdecl on x86)
// ---------------------------------------------------------------------------

void __cdecl Profiler::TrampolineTarget(uint32_t index, NVSEMessagingInterface::Message* msg)
{
	Profiler::Get().OnWrappedCallback(index, msg);
}

// ---------------------------------------------------------------------------
// Initialization
// ---------------------------------------------------------------------------

void Profiler::Initialize(HMODULE hModule)
{
	m_hModule = hModule;
	m_startTime = std::chrono::high_resolution_clock::now();
	m_wallClockStart = std::time(nullptr);

	// Pre-allocate callback slots
	m_slots.resize(MAX_CALLBACKS);

	// Initialize trampoline pool
	TrampolinePool::Get().Initialize((void*)&TrampolineTarget);

	// Gather system information
	m_systemInfo.osVersion = SystemInfo::GetOSVersion();
	m_systemInfo.cpuVendor = SystemInfo::GetCPUVendor();
	m_systemInfo.cpuModel = SystemInfo::GetCPUModel();
	m_systemInfo.gpuList = SystemInfo::GetGPUList();

	char exePath[MAX_PATH] = {};
	GetModuleFileNameA(NULL, exePath, MAX_PATH);
	m_systemInfo.gameExePath = exePath;
	m_systemInfo.gameVersion = SystemInfo::GetGameVersion(exePath);

	// Open log file
	std::string logPath = GetLogPath();

	// Ensure parent directory exists
	fs::path logDir = fs::path(logPath).parent_path();
	fs::create_directories(logDir);

	m_logFile = fopen(logPath.c_str(), "w");
}

// ---------------------------------------------------------------------------
// Callback registration
// ---------------------------------------------------------------------------

size_t Profiler::RegisterCallback(PluginHandle handle, const char* sender,
	EventCallback callback, const std::string& pluginName)
{
	if (m_slotCount >= MAX_CALLBACKS) {
		Log("WARNING: Callback slot limit (%zu) reached, cannot profile %s",
			MAX_CALLBACKS, pluginName.c_str());
		return MAX_CALLBACKS;
	}

	size_t index = m_slotCount++;
	auto& slot = m_slots[index];
	slot.originalCallback = callback;
	slot.pluginName = pluginName;
	slot.sender = sender ? sender : "";
	slot.pluginHandle = handle;

	return index;
}

void Profiler::AddDLLLoadEntry(const std::string& name, double loadMs, double queryMs,
	const std::string& dllPath,
	const std::string& fileVersion,
	const std::string& productVersion,
	const std::string& companyName)
{
	DLLLoadEntry entry;
	entry.dllName = name;
	entry.loadTimeMs = loadMs;
	entry.queryTimeMs = queryMs;
	entry.dllPath = dllPath;
	entry.fileVersion = fileVersion;
	entry.productVersion = productVersion;
	entry.companyName = companyName;
	m_dllLoadEntries.push_back(std::move(entry));
}

NVSEMessagingInterface::EventCallback Profiler::GetWrapper(size_t index)
{
	if (index >= MAX_CALLBACKS) return nullptr;
	return TrampolinePool::Get().GetTrampoline(index);
}

// ---------------------------------------------------------------------------
// Timing
// ---------------------------------------------------------------------------

void Profiler::OnWrappedCallback(size_t index, NVSEMessagingInterface::Message* msg)
{
	if (index >= m_slotCount || !m_slots[index].originalCallback) return;

	auto& slot = m_slots[index];
	UInt32 msgType = msg ? msg->type : 0;

	auto start = std::chrono::high_resolution_clock::now();
	slot.originalCallback(msg);
	auto end = std::chrono::high_resolution_clock::now();

	double durationMs = std::chrono::duration<double, std::milli>(end - start).count();
	double durationUs = durationMs * 1000.0;

	slot.totalDuration += durationMs;
	slot.totalCalls++;

	if (msgType < MAX_MESSAGE_TYPES) {
		slot.durations[msgType] += durationMs;
		slot.callCounts[msgType]++;
	}

	// Record event for Perfetto trace
	double startUs = std::chrono::duration<double, std::micro>(start - m_startTime).count();
	m_events.push_back({ index, msgType, startUs, durationUs });
}

// ---------------------------------------------------------------------------
// Report generation
// ---------------------------------------------------------------------------

void Profiler::GenerateReport()
{
	if (m_reportGenerated) return;
	m_reportGenerated = true;

	std::string dir = GetOutputDir();
	fs::create_directories(dir);

	Log("Generating reports in: %s", dir.c_str());
	Log("Profiled %zu DLL callbacks, %zu ESP/ESM files",
		m_slotCount, ESPProfiler::Get().GetEntries().size());

	ExportTXT(dir);
	ExportCSV(dir);
	ExportPerfettoJSON(dir);

	// Prune old exports (keep max 20 of each type)
	PruneExports(dir, ".txt", 20);
	PruneExports(dir, ".csv", 20);
	PruneExports(dir, ".json", 20);

	Log("Reports generated successfully.");
}

void Profiler::Log(const char* fmt, ...)
{
	if (!m_logFile) return;

	SYSTEMTIME st;
	GetLocalTime(&st);
	fprintf(m_logFile, "[%04d-%02d-%02d %02d:%02d:%02d.%03d] ",
		st.wYear, st.wMonth, st.wDay,
		st.wHour, st.wMinute, st.wSecond, st.wMilliseconds);

	va_list args;
	va_start(args, fmt);
	vfprintf(m_logFile, fmt, args);
	va_end(args);

	fprintf(m_logFile, "\n");
	fflush(m_logFile);
}

// ---------------------------------------------------------------------------
// Paths — FNV uses Documents\My Games\FalloutNV\NVSE\
// ---------------------------------------------------------------------------

std::string Profiler::GetLogPath() const
{
	char docPath[MAX_PATH] = {};
	SHGetFolderPathA(NULL, CSIDL_MYDOCUMENTS, NULL, 0, docPath);

	return std::string(docPath) + "\\My Games\\FalloutNV\\NVSE\\NVLoadTimeProfiler.log";
}

std::string Profiler::GetOutputDir() const
{
	char docPath[MAX_PATH] = {};
	SHGetFolderPathA(NULL, CSIDL_MYDOCUMENTS, NULL, 0, docPath);

	return std::string(docPath) + "\\My Games\\FalloutNV\\NVSE\\NVLoadTimeProfiler";
}

std::string Profiler::GetTimestampSuffix() const
{
	struct tm tmBuf = {};
	localtime_s(&tmBuf, &m_wallClockStart);

	char buf[32];
	snprintf(buf, sizeof(buf), "%04d%02d%02d_%02d%02d%02d",
		tmBuf.tm_year + 1900, tmBuf.tm_mon + 1, tmBuf.tm_mday,
		tmBuf.tm_hour, tmBuf.tm_min, tmBuf.tm_sec);
	return buf;
}

const char* Profiler::GetMessageTypeName(UInt32 type)
{
	switch (type) {
	case NVSEMessagingInterface::kMessage_PostLoad:				return "PostLoad";
	case NVSEMessagingInterface::kMessage_ExitGame:				return "ExitGame";
	case NVSEMessagingInterface::kMessage_ExitToMainMenu:		return "ExitToMainMenu";
	case NVSEMessagingInterface::kMessage_LoadGame:				return "LoadGame";
	case NVSEMessagingInterface::kMessage_SaveGame:				return "SaveGame";
	case NVSEMessagingInterface::kMessage_Precompile:			return "Precompile";
	case NVSEMessagingInterface::kMessage_PreLoadGame:			return "PreLoadGame";
	case NVSEMessagingInterface::kMessage_ExitGame_Console:		return "ExitGame_Console";
	case NVSEMessagingInterface::kMessage_PostLoadGame:			return "PostLoadGame";
	case NVSEMessagingInterface::kMessage_PostPostLoad:			return "PostPostLoad";
	case NVSEMessagingInterface::kMessage_RuntimeScriptError:	return "RuntimeScriptError";
	case NVSEMessagingInterface::kMessage_DeleteGame:			return "DeleteGame";
	case NVSEMessagingInterface::kMessage_RenameGame:			return "RenameGame";
	case NVSEMessagingInterface::kMessage_RenameNewGame:		return "RenameNewGame";
	case NVSEMessagingInterface::kMessage_NewGame:				return "NewGame";
	case NVSEMessagingInterface::kMessage_DeleteGameName:		return "DeleteGameName";
	case NVSEMessagingInterface::kMessage_RenameGameName:		return "RenameGameName";
	case NVSEMessagingInterface::kMessage_RenameNewGameName:	return "RenameNewGameName";
	case NVSEMessagingInterface::kMessage_DeferredInit:			return "DeferredInit";
	case NVSEMessagingInterface::kMessage_ClearScriptDataCache:	return "ClearScriptDataCache";
	case NVSEMessagingInterface::kMessage_MainGameLoop:			return "MainGameLoop";
	default:													return "Unknown";
	}
}

std::string Profiler::EscapeJSON(const std::string& s)
{
	std::string escaped;
	escaped.reserve(s.size());
	for (char c : s) {
		if (c == '"') escaped += "\\\"";
		else if (c == '\\') escaped += "\\\\";
		else if (c == '\n') escaped += "\\n";
		else if (c == '\r') escaped += "\\r";
		else if (c == '\t') escaped += "\\t";
		else escaped += c;
	}
	return escaped;
}

// ---------------------------------------------------------------------------
// Export pruning
// ---------------------------------------------------------------------------

void Profiler::PruneExports(const std::string& dir, const char* extension, size_t maxKeep)
{
	std::vector<fs::path> files;
	try {
		for (const auto& entry : fs::directory_iterator(dir)) {
			if (entry.is_regular_file()) {
				std::string fname = entry.path().filename().string();
				if (fname.rfind("LTP_", 0) == 0 &&
					entry.path().extension().string() == extension)
				{
					files.push_back(entry.path());
				}
			}
		}
	}
	catch (...) { return; }

	if (files.size() <= maxKeep) return;

	std::sort(files.begin(), files.end());

	size_t toDelete = files.size() - maxKeep;
	for (size_t i = 0; i < toDelete; i++) {
		try { fs::remove(files[i]); }
		catch (...) {}
	}

	Log("Pruned %zu old %s exports (kept %zu)", toDelete, extension, maxKeep);
}

// ---------------------------------------------------------------------------
// CSV export
// ---------------------------------------------------------------------------

void Profiler::ExportCSV(const std::string& dir)
{
	std::string timestamp = GetTimestampSuffix();
	const auto& config = Config::Get();

	// DLL callback CSV
	std::string path = dir + "\\LTP_" + timestamp + "_callbacks.csv";
	FILE* f = fopen(path.c_str(), "w");
	if (!f) {
		Log("ERROR: Failed to create %s", path.c_str());
		return;
	}

	fprintf(f, "# NV Load Time Profiler Report\n");
	fprintf(f, "# OS: %s\n", m_systemInfo.osVersion.c_str());
	fprintf(f, "# CPU: %s (%s)\n", m_systemInfo.cpuModel.c_str(), m_systemInfo.cpuVendor.c_str());
	for (const auto& gpu : m_systemInfo.gpuList) {
		fprintf(f, "# GPU: %s\n", gpu.c_str());
	}
	fprintf(f, "# Game: %s (%s)\n", m_systemInfo.gameVersion.c_str(), m_systemInfo.gameExePath.c_str());
	fprintf(f, "#\n");

	// DLL Load Times section
	if (config.showDllEntries && !m_dllLoadEntries.empty()) {
		fprintf(f, "# === DLL Load Times ===\n");
		fprintf(f, "Plugin,LoadMs,QueryMs,FileVersion,ProductVersion,CompanyName\n");

		std::vector<size_t> dllIdx(m_dllLoadEntries.size());
		for (size_t i = 0; i < m_dllLoadEntries.size(); i++) dllIdx[i] = i;
		std::sort(dllIdx.begin(), dllIdx.end(), [this](size_t a, size_t b) {
			return m_dllLoadEntries[a].loadTimeMs > m_dllLoadEntries[b].loadTimeMs;
		});

		for (size_t idx : dllIdx) {
			const auto& e = m_dllLoadEntries[idx];
			fprintf(f, "\"%s\",%.3f,%.3f,\"%s\",\"%s\",\"%s\"\n",
				e.dllName.c_str(), e.loadTimeMs, e.queryTimeMs,
				e.fileVersion.c_str(), e.productVersion.c_str(), e.companyName.c_str());
		}
		fprintf(f, "\n");
	}

	// Callback timing header
	fprintf(f, "# === Message Callback Times ===\n");
	fprintf(f, "Plugin,Handle,Sender,TotalMs,TotalCalls");
	for (UInt32 t = 0; t < MAX_MESSAGE_TYPES; t++) {
		fprintf(f, ",%s_ms,%s_calls", GetMessageTypeName(t), GetMessageTypeName(t));
	}
	fprintf(f, "\n");

	// Sort by total duration (descending)
	std::vector<size_t> indices(m_slotCount);
	for (size_t i = 0; i < m_slotCount; i++) indices[i] = i;
	std::sort(indices.begin(), indices.end(), [this](size_t a, size_t b) {
		return m_slots[a].totalDuration > m_slots[b].totalDuration;
	});

	for (size_t idx : indices) {
		const auto& slot = m_slots[idx];
		fprintf(f, "\"%s\",%u,\"%s\",%.3f,%d",
			slot.pluginName.c_str(), slot.pluginHandle,
			slot.sender.c_str(), slot.totalDuration, slot.totalCalls);

		for (UInt32 t = 0; t < MAX_MESSAGE_TYPES; t++) {
			fprintf(f, ",%.3f,%d", slot.durations[t], slot.callCounts[t]);
		}
		fprintf(f, "\n");
	}

	fclose(f);
	Log("CSV exported: %s", path.c_str());

	// ESP/ESM CSV
	const auto& espEntries = ESPProfiler::Get().GetEntries();
	if (config.showEspEntries && !espEntries.empty()) {
		std::string espPath = dir + "\\LTP_" + timestamp + "_esp.csv";
		FILE* ef = fopen(espPath.c_str(), "w");
		if (ef) {
			fprintf(ef, "# NV Load Time Profiler - ESP/ESM Load Times\n");
			fprintf(ef, "LoadOrder,Filename,LoadTimeMs,OpenMs,LoadMs,CloseMs\n");
			for (const auto& entry : espEntries) {
				fprintf(ef, "%d,\"%s\",%.3f,%.3f,%.3f,%.3f\n",
					entry.index, entry.filename.c_str(), entry.loadTimeMs,
					entry.openMs, entry.loadMs, entry.closeMs);
			}
			fclose(ef);
			Log("ESP CSV exported: %s", espPath.c_str());
		}
	}
}

// ---------------------------------------------------------------------------
// TXT export
// ---------------------------------------------------------------------------

void Profiler::ExportTXT(const std::string& dir)
{
	std::string timestamp = GetTimestampSuffix();
	const auto& config = Config::Get();

	std::string path = dir + "\\LTP_" + timestamp + ".txt";
	FILE* f = fopen(path.c_str(), "w");
	if (!f) {
		Log("ERROR: Failed to create %s", path.c_str());
		return;
	}

	fprintf(f, "==========================================================\n");
	fprintf(f, " NV Load Time Profiler - Report\n");
	fprintf(f, "==========================================================\n\n");

	// --- System Information ---
	fprintf(f, " System Information\n");
	fprintf(f, "----------------------------------------------------------\n");
	fprintf(f, " OS:      %s\n", m_systemInfo.osVersion.c_str());
	fprintf(f, " CPU:     %s\n", m_systemInfo.cpuModel.c_str());
	fprintf(f, " Vendor:  %s\n", m_systemInfo.cpuVendor.c_str());
	for (const auto& gpu : m_systemInfo.gpuList) {
		fprintf(f, " GPU:     %s\n", gpu.c_str());
	}
	fprintf(f, " Game:    %s\n", m_systemInfo.gameVersion.c_str());
	fprintf(f, " Exe:     %s\n", m_systemInfo.gameExePath.c_str());

	{
		struct tm tmBuf = {};
		localtime_s(&tmBuf, &m_wallClockStart);
		char timeBuf[64];
		strftime(timeBuf, sizeof(timeBuf), "%Y-%m-%d %H:%M:%S", &tmBuf);
		fprintf(f, " Started: %s\n", timeBuf);
	}
	fprintf(f, "\n");

	// --- DLL Load Times ---
	if (config.showDllEntries && !m_dllLoadEntries.empty()) {
		fprintf(f, " NVSE Plugin Load Times (NVSEPlugin_Load)\n");
		fprintf(f, "----------------------------------------------------------\n");
		fprintf(f, " %-40s %10s %10s  %-20s %s\n",
			"Plugin DLL", "Load", "Query", "Version", "Company");
		fprintf(f, "----------------------------------------------------------\n");

		std::vector<size_t> dllIdx(m_dllLoadEntries.size());
		for (size_t i = 0; i < m_dllLoadEntries.size(); i++) dllIdx[i] = i;
		std::sort(dllIdx.begin(), dllIdx.end(), [this](size_t a, size_t b) {
			return m_dllLoadEntries[a].loadTimeMs > m_dllLoadEntries[b].loadTimeMs;
		});

		double dllTotal = 0.0;
		for (const auto& e : m_dllLoadEntries) dllTotal += e.loadTimeMs;

		for (size_t idx : dllIdx) {
			const auto& e = m_dllLoadEntries[idx];
			const char* marker = "";
			if (e.loadTimeMs >= config.profilerCritMs) marker = " [!!!]";
			else if (e.loadTimeMs >= config.profilerWarnMs) marker = " [!]";

			fprintf(f, " %-40s %10s %10s  %-20s %s%s\n",
				e.dllName.c_str(),
				FmtTime(e.loadTimeMs).c_str(),
				FmtTime(e.queryTimeMs).c_str(),
				e.fileVersion.c_str(), e.companyName.c_str(), marker);
		}
		fprintf(f, " %-40s %10s\n\n", "TOTAL", FmtTime(dllTotal).c_str());
	}

	// --- Message Callback Times ---
	fprintf(f, "\n==========================================================\n");
	fprintf(f, " Message Callback Times\n");
	fprintf(f, "==========================================================\n\n");
	fprintf(f, " Profiled %zu plugin callbacks\n\n", m_slotCount);

	double grandTotal = 0.0;
	for (size_t i = 0; i < m_slotCount; i++) {
		grandTotal += m_slots[i].totalDuration;
	}
	fprintf(f, " Total measured time: %s\n\n", FmtTime(grandTotal).c_str());

	// Sort by total duration (descending)
	std::vector<size_t> indices(m_slotCount);
	for (size_t i = 0; i < m_slotCount; i++) indices[i] = i;
	std::sort(indices.begin(), indices.end(), [this](size_t a, size_t b) {
		return m_slots[a].totalDuration > m_slots[b].totalDuration;
	});

	fprintf(f, "----------------------------------------------------------\n");
	fprintf(f, " %-50s %s\n", "Plugin", "Total");
	fprintf(f, "----------------------------------------------------------\n");

	for (size_t idx : indices) {
		const auto& slot = m_slots[idx];
		if (slot.totalDuration < 0.001) continue;

		const char* marker = "";
		if (slot.totalDuration >= config.profilerCritMs) marker = " [!!!]";
		else if (slot.totalDuration >= config.profilerWarnMs) marker = " [!]";

		fprintf(f, " %-50s %s%s\n", slot.pluginName.c_str(), FmtTime(slot.totalDuration).c_str(), marker);
	}

	// Per message type breakdown
	fprintf(f, "\n\n==========================================================\n");
	fprintf(f, " Breakdown by message type\n");
	fprintf(f, "==========================================================\n");

	for (UInt32 t = 0; t < MAX_MESSAGE_TYPES; t++) {
		bool hasData = false;
		for (size_t i = 0; i < m_slotCount; i++) {
			if (m_slots[i].callCounts[t] > 0) { hasData = true; break; }
		}
		if (!hasData) continue;

		fprintf(f, "\n--- %s ---\n", GetMessageTypeName(t));
		fprintf(f, " %-50s %s\n", "Plugin", "Duration");

		std::vector<size_t> sorted(m_slotCount);
		for (size_t i = 0; i < m_slotCount; i++) sorted[i] = i;
		std::sort(sorted.begin(), sorted.end(), [this, t](size_t a, size_t b) {
			return m_slots[a].durations[t] > m_slots[b].durations[t];
		});

		for (size_t idx : sorted) {
			const auto& slot = m_slots[idx];
			if (slot.callCounts[t] == 0) continue;
			fprintf(f, " %-50s %s\n", slot.pluginName.c_str(), FmtTime(slot.durations[t]).c_str());
		}
	}

	// --- ESP/ESM section ---
	const auto& espEntries = ESPProfiler::Get().GetEntries();
	if (config.showEspEntries && !espEntries.empty()) {
		fprintf(f, "\n\n==========================================================\n");
		fprintf(f, " ESP/ESM Load Times\n");
		fprintf(f, "==========================================================\n\n");

		if (ESPProfiler::Get().IsCompileDone()) {
			double total = ESPProfiler::Get().GetTotalCompileTimeMs();
			double initForms = ESPProfiler::Get().GetInitAllFormsTimeMs();
			double espSum = 0.0;
			for (const auto& e : espEntries) espSum += e.loadTimeMs;

			fprintf(f, " Total compilation time: %s\n", FmtTime(total).c_str());
			fprintf(f, " Per-file loading (sum): %s\n", FmtTime(espSum).c_str());
			fprintf(f, " InitAllForms: %s\n", FmtTime(initForms).c_str());
			fprintf(f, " Overhead (deps/ordering/open): %s\n", FmtTime(total - espSum - initForms).c_str());
		}
		fprintf(f, " Files loaded: %zu\n\n", espEntries.size());

		// Sort by load time (descending)
		std::vector<size_t> espIndices(espEntries.size());
		for (size_t i = 0; i < espEntries.size(); i++) espIndices[i] = i;
		std::sort(espIndices.begin(), espIndices.end(), [&](size_t a, size_t b) {
			return espEntries[a].loadTimeMs > espEntries[b].loadTimeMs;
		});

		fprintf(f, " %-6s %-40s %-18s %-18s %-18s %-18s\n",
			"Order", "File", "Load", "Open", "Build", "Close");
		fprintf(f, "--------------------------------------------"
			"------------------------------------------------------------\n");

		for (size_t idx : espIndices) {
			const auto& entry = espEntries[idx];
			if (entry.loadTimeMs < 0.001) continue;

			const char* marker = "";
			if (entry.loadTimeMs >= config.profilerCritMs) marker = " [!!!]";
			else if (entry.loadTimeMs >= config.profilerWarnMs) marker = " [!]";

			fprintf(f, " [%3d]  %-40s %-18s %-18s %-18s %-18s%s\n",
				entry.index, entry.filename.c_str(),
				FmtTime(entry.loadTimeMs).c_str(),
				FmtTime(entry.openMs).c_str(),
				FmtTime(entry.loadMs).c_str(),
				FmtTime(entry.closeMs).c_str(), marker);
		}
	}

	fclose(f);
	Log("TXT exported: %s", path.c_str());
}

// ---------------------------------------------------------------------------
// Perfetto JSON export (Chrome trace format)
// ---------------------------------------------------------------------------

void Profiler::ExportPerfettoJSON(const std::string& dir)
{
	std::string timestamp = GetTimestampSuffix();

	std::string path = dir + "\\LTP_" + timestamp + ".json";
	FILE* f = fopen(path.c_str(), "w");
	if (!f) {
		Log("ERROR: Failed to create %s", path.c_str());
		return;
	}

	fprintf(f, "{\"traceEvents\":[\n");

	bool first = true;

	auto writeMetadata = [&](const char* name, const char* value) {
		if (!first) fprintf(f, ",\n");
		first = false;
		fprintf(f,
			"{\"name\":\"%s\",\"ph\":\"M\",\"pid\":0,\"tid\":0,"
			"\"args\":{\"name\":\"%s\"}}",
			name, EscapeJSON(value).c_str());
	};

	writeMetadata("process_name", "Fallout New Vegas");

	// System info as metadata
	{
		if (!first) fprintf(f, ",\n");
		first = false;
		fprintf(f,
			"{\"name\":\"system_info\",\"ph\":\"M\",\"pid\":0,\"tid\":0,"
			"\"args\":{\"os\":\"%s\",\"cpu\":\"%s\",\"gpu\":\"%s\",\"game\":\"%s\"}}",
			EscapeJSON(m_systemInfo.osVersion).c_str(),
			EscapeJSON(m_systemInfo.cpuModel).c_str(),
			EscapeJSON(m_systemInfo.gpuList.empty() ? "Unknown" : m_systemInfo.gpuList[0]).c_str(),
			EscapeJSON(m_systemInfo.gameVersion).c_str());
	}

	auto writeThreadName = [&](UInt32 tid, const char* name) {
		if (!first) fprintf(f, ",\n");
		first = false;
		fprintf(f,
			"{\"name\":\"thread_name\",\"ph\":\"M\",\"pid\":0,\"tid\":%u,"
			"\"args\":{\"name\":\"%s\"}}",
			tid, name);
	};

	// Name the threads by message type
	for (UInt32 t = 0; t < MAX_MESSAGE_TYPES; t++) {
		bool hasData = false;
		for (const auto& ev : m_events) {
			if (ev.messageType == t) { hasData = true; break; }
		}
		if (hasData) {
			writeThreadName(t, GetMessageTypeName(t));
		}
	}

	// DLL loading thread
	if (!m_dllLoadEntries.empty()) {
		writeThreadName(50, "DLL Loading");
	}

	// ESP loading thread
	const auto& espEntries = ESPProfiler::Get().GetEntries();
	if (!espEntries.empty()) {
		writeThreadName(100, "ESP/ESM Loading");
		writeThreadName(101, "ESP Open Phase");
		writeThreadName(102, "ESP Close Phase");
	}

	// DLL load events
	{
		double runningUs = 0.0;
		for (const auto& e : m_dllLoadEntries) {
			double durUs = e.loadTimeMs * 1000.0;

			if (!first) fprintf(f, ",\n");
			first = false;

			fprintf(f,
				"{\"name\":\"%s\",\"cat\":\"DLL\",\"ph\":\"X\","
				"\"ts\":%.1f,\"dur\":%.1f,\"pid\":0,\"tid\":50,"
				"\"args\":{\"query_ms\":%.3f,\"version\":\"%s\",\"company\":\"%s\"}}",
				EscapeJSON(e.dllName).c_str(),
				runningUs, durUs,
				e.queryTimeMs,
				EscapeJSON(e.fileVersion).c_str(),
				EscapeJSON(e.companyName).c_str());

			runningUs += durUs;
		}
	}

	// Message callback events
	for (const auto& ev : m_events) {
		if (ev.slotIndex >= m_slotCount) continue;
		const auto& slot = m_slots[ev.slotIndex];

		if (!first) fprintf(f, ",\n");
		first = false;

		fprintf(f,
			"{\"name\":\"%s\",\"cat\":\"%s\",\"ph\":\"X\","
			"\"ts\":%.1f,\"dur\":%.1f,\"pid\":0,\"tid\":%u}",
			EscapeJSON(slot.pluginName).c_str(),
			GetMessageTypeName(ev.messageType),
			ev.startUs,
			ev.durationUs,
			ev.messageType
		);
	}

	// ESP/ESM events with real timestamps and 3-phase sub-events
	if (!espEntries.empty()) {
		for (const auto& entry : espEntries) {
			if (!first) fprintf(f, ",\n");
			first = false;

			fprintf(f,
				"{\"name\":\"%s\",\"cat\":\"ESP\",\"ph\":\"X\","
				"\"ts\":%.1f,\"dur\":%.1f,\"pid\":0,\"tid\":100,"
				"\"args\":{\"index\":%d,\"open_ms\":%.3f,\"load_ms\":%.3f,\"close_ms\":%.3f}}",
				EscapeJSON(entry.filename).c_str(),
				entry.traceStartUs,
				entry.traceDurationUs,
				entry.index,
				entry.openMs, entry.loadMs, entry.closeMs);

			if (entry.openMs > 0.001) {
				fprintf(f, ",\n");
				double openDurUs = entry.openMs * 1000.0;
				double openStartUs = entry.traceStartUs - openDurUs;
				if (openStartUs < 0) openStartUs = 0;

				fprintf(f,
					"{\"name\":\"%s (open)\",\"cat\":\"ESP_Open\",\"ph\":\"X\","
					"\"ts\":%.1f,\"dur\":%.1f,\"pid\":0,\"tid\":101}",
					EscapeJSON(entry.filename).c_str(),
					openStartUs, openDurUs);
			}

			if (entry.closeMs > 0.001) {
				fprintf(f, ",\n");
				double closeDurUs = entry.closeMs * 1000.0;
				double closeStartUs = entry.traceStartUs + entry.traceDurationUs;

				fprintf(f,
					"{\"name\":\"%s (close)\",\"cat\":\"ESP_Close\",\"ph\":\"X\","
					"\"ts\":%.1f,\"dur\":%.1f,\"pid\":0,\"tid\":102}",
					EscapeJSON(entry.filename).c_str(),
					closeStartUs, closeDurUs);
			}
		}
	}

	fprintf(f, "\n]}\n");
	fclose(f);
	Log("Perfetto JSON exported: %s", path.c_str());
}
