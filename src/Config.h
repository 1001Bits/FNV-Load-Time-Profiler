#pragma once

// Simple JSON config file for NVLoadTimeProfiler.
// Hand-rolled minimal parser — no external dependencies.
// Format: flat {"key": value} where value is a number or bool.

#include <cstdio>
#include <cstring>
#include <string>

struct Config
{
	double profilerWarnMs  = 800.0;
	double profilerCritMs  = 2000.0;
	bool   showDllEntries  = true;
	bool   showEspEntries  = true;
	bool   autoExport      = true;

	static Config& Get()
	{
		static Config instance;
		return instance;
	}

	void Load(const std::string& path)
	{
		FILE* f = fopen(path.c_str(), "r");
		if (!f) return;

		fseek(f, 0, SEEK_END);
		long sz = ftell(f);
		fseek(f, 0, SEEK_SET);
		if (sz <= 0 || sz > 64 * 1024) { fclose(f); return; }

		std::string content((size_t)sz, '\0');
		fread(&content[0], 1, (size_t)sz, f);
		fclose(f);

		ParseJSON(content);
	}

	void Save(const std::string& path) const
	{
		FILE* f = fopen(path.c_str(), "w");
		if (!f) return;

		fprintf(f, "{\n");
		fprintf(f, "  \"profilerWarnMs\": %.1f,\n", profilerWarnMs);
		fprintf(f, "  \"profilerCritMs\": %.1f,\n", profilerCritMs);
		fprintf(f, "  \"showDllEntries\": %s,\n", showDllEntries ? "true" : "false");
		fprintf(f, "  \"showEspEntries\": %s,\n", showEspEntries ? "true" : "false");
		fprintf(f, "  \"autoExport\": %s\n", autoExport ? "true" : "false");
		fprintf(f, "}\n");

		fclose(f);
	}

private:
	void ParseJSON(const std::string& content)
	{
		size_t pos = 0;
		auto skipWS = [&]() {
			while (pos < content.size() && (content[pos] == ' ' || content[pos] == '\t' ||
				content[pos] == '\n' || content[pos] == '\r'))
				pos++;
		};

		skipWS();
		if (pos >= content.size() || content[pos] != '{') return;
		pos++;

		while (pos < content.size()) {
			skipWS();
			if (pos >= content.size() || content[pos] == '}') break;

			if (content[pos] != '"') { pos++; continue; }
			pos++;
			size_t keyStart = pos;
			while (pos < content.size() && content[pos] != '"') pos++;
			std::string key = content.substr(keyStart, pos - keyStart);
			if (pos < content.size()) pos++;

			skipWS();
			if (pos >= content.size() || content[pos] != ':') continue;
			pos++;
			skipWS();

			if (pos >= content.size()) break;

			if (content[pos] == 't' || content[pos] == 'f') {
				bool val = (content[pos] == 't');
				while (pos < content.size() && content[pos] != ',' && content[pos] != '}' &&
					content[pos] != ' ' && content[pos] != '\n' && content[pos] != '\r')
					pos++;
				SetBool(key, val);
			}
			else {
				size_t numStart = pos;
				while (pos < content.size() && content[pos] != ',' && content[pos] != '}' &&
					content[pos] != ' ' && content[pos] != '\n' && content[pos] != '\r')
					pos++;
				std::string numStr = content.substr(numStart, pos - numStart);
				double val = 0.0;
				try { val = std::stod(numStr); } catch (...) { continue; }
				SetDouble(key, val);
			}

			skipWS();
			if (pos < content.size() && content[pos] == ',') pos++;
		}
	}

	void SetBool(const std::string& key, bool val)
	{
		if (key == "showDllEntries")  showDllEntries = val;
		else if (key == "showEspEntries")  showEspEntries = val;
		else if (key == "autoExport")      autoExport = val;
	}

	void SetDouble(const std::string& key, double val)
	{
		if (key == "profilerWarnMs")  profilerWarnMs = val;
		else if (key == "profilerCritMs")  profilerCritMs = val;
	}
};
