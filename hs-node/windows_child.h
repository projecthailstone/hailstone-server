#pragma once

// Windows owns descendants through a job per process table entry. Handles are inherited by explicit list only.
// The stop and pulse events are unnamed. A new process never inherits its predecessor's pending notifications.
#ifdef _WIN32
#include <windows.h>
#include <psapi.h>
#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace hs::node::win {

struct HandleCloser {
	void operator()(HANDLE h) const { if (h != INVALID_HANDLE_VALUE) ::CloseHandle(h); }
};
using Handle = std::unique_ptr<void, HandleCloser>;

inline std::wstring Quote(const std::wstring& value)
{
	// Escape backslashes before a quote and before the closing delimiter (MS CRT argv).
	std::wstring result(1, L'"');
	size_t pending = 0;
	for (const auto c : value) {
		if (c == L'\\') {
			++pending;
			continue;
		}
		result.append(c == L'"' ? 2 * pending + 1 : pending, L'\\');
		result += c;
		pending = 0;
	}
	result.append(pending * 2, L'\\');
	result += L'"';
	return result;
}

struct EnvironmentOrder {
	bool operator()(const std::wstring& a, const std::wstring& b) const
	{
		return CompareStringOrdinal(a.c_str(), -1, b.c_str(), -1, TRUE) == CSTR_LESS_THAN;
	}
};

class Child {
	Handle job, process, stop, pulse;

public:
	bool Start(const std::vector<std::string>& args, const std::map<std::string, std::string>& overrides,
		const std::filesystem::path& cwd, const std::filesystem::path& log, bool watchdog, std::string& error)
	{
		auto fail = [&](const char* step) {
			const auto code = GetLastError();
			error = std::string(step) + " failed with Windows error " + std::to_string(code);
			return false;
		};
		SECURITY_ATTRIBUTES attr{sizeof(attr), nullptr, TRUE};
		Handle input(CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &attr, OPEN_EXISTING, 0, nullptr));
		Handle output(CreateFileW(log.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
			&attr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr));
		if (input.get() == INVALID_HANDLE_VALUE || output.get() == INVALID_HANDLE_VALUE) {
			return fail("open child streams");
		}
		stop.reset(CreateEventW(&attr, FALSE, FALSE, nullptr));
		pulse.reset(watchdog ? CreateEventW(&attr, FALSE, FALSE, nullptr) : nullptr);
		if (!stop || (watchdog && !pulse)) {
			return fail("create worker events");
		}
		job.reset(CreateJobObjectW(nullptr, nullptr));
		JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
		limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
		if (!job || !SetInformationJobObject(job.get(), JobObjectExtendedLimitInformation, &limits, sizeof(limits))) {
			return fail("configure worker job");
		}

		std::map<std::wstring, std::wstring, EnvironmentOrder> env;
		auto block = GetEnvironmentStringsW();
		if (!block) {
			return fail("read environment");
		}
		for (auto entry = block; *entry; entry += std::wcslen(entry) + 1) {
			const std::wstring kv(entry);
			const auto eq = kv.find(L'=', 1);
			if (eq != std::wstring::npos && _wcsnicmp(entry, L"HS_NODE_", 8) != 0) {
				env.emplace(kv.substr(0, eq), kv.substr(eq + 1));
			}
		}
		FreeEnvironmentStringsW(block);
		for (const auto& [name, value] : overrides) {
			if (name.empty() || name.find('=') != std::string::npos || name.find('\0') != std::string::npos ||
				value.find('\0') != std::string::npos) {
				error = "invalid environment entry";
				return false;
			}
			env[std::filesystem::path(name).wstring()] = std::filesystem::path(value).wstring();
		}
		env.erase(L"HS_NODE_WATCHDOG_FD");
		env.erase(L"HS_NODE_PULSE_HANDLE");
		env[L"HS_NODE_STOP_HANDLE"] = std::to_wstring(reinterpret_cast<uintptr_t>(stop.get()));
		if (pulse) env[L"HS_NODE_PULSE_HANDLE"] = std::to_wstring(reinterpret_cast<uintptr_t>(pulse.get()));
		std::wstring variables;
		for (const auto& [key, val] : env) {
			variables += key + L"=" + val;
			variables.push_back(L'\0');
		}
		std::wstring command;
		for (const auto& a : args) {
			if (!command.empty()) command += L' ';
			command += Quote(std::filesystem::path(a).wstring());
		}
		STARTUPINFOEXW start{};
		start.StartupInfo.cb = sizeof(start);
		start.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
		start.StartupInfo.hStdInput = input.get();
		start.StartupInfo.hStdOutput = start.StartupInfo.hStdError = output.get();
		SIZE_T bytes = 0;
		InitializeProcThreadAttributeList(nullptr, 1, 0, &bytes);
		std::vector<unsigned char> storage(bytes);
		start.lpAttributeList = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(storage.data());
		if (!InitializeProcThreadAttributeList(start.lpAttributeList, 1, 0, &bytes)) return fail("initialize handles");
		HANDLE handles[]{input.get(), output.get(), stop.get(), pulse.get()};
		PROCESS_INFORMATION info{};
		const bool created = UpdateProcThreadAttribute(start.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
			handles, sizeof(HANDLE) * (watchdog ? 4 : 3), nullptr, nullptr) &&
			CreateProcessW(std::filesystem::path(args.at(0)).c_str(), command.data(), nullptr, nullptr, TRUE,
				CREATE_SUSPENDED | CREATE_NEW_PROCESS_GROUP | EXTENDED_STARTUPINFO_PRESENT | CREATE_UNICODE_ENVIRONMENT,
				variables.data(), cwd.c_str(), &start.StartupInfo, &info);
		const DWORD code = GetLastError();
		DeleteProcThreadAttributeList(start.lpAttributeList);
		if (!created) {
			SetLastError(code);
			return fail("launch worker");
		}
		process.reset(info.hProcess);
		Handle thread(info.hThread);
		if (!AssignProcessToJobObject(job.get(), process.get()) || ResumeThread(thread.get()) == DWORD(-1)) {
			fail("attach worker to job");
			TerminateProcess(process.get(), 1);
			WaitForSingleObject(process.get(), 5000);
			return false;
		}
		return true;
	}

	DWORD Pid() const { return GetProcessId(process.get()); }
	bool Pulse() const { return pulse && WaitForSingleObject(pulse.get(), 0) == WAIT_OBJECT_0; }
	void Stop() const { SetEvent(stop.get()); }
	void Kill() const { TerminateJobObject(job.get(), 137); }
	bool Exited(int& status) const
	{
		if (!process || WaitForSingleObject(process.get(), 0) != WAIT_OBJECT_0) return false;
		DWORD code = 1;
		GetExitCodeProcess(process.get(), &code);
		status = static_cast<int>(code);
		return true;
	}
	void Metrics(uint64_t& ticks, uint64_t& resident, uint64_t& committed) const
	{
		FILETIME start{}, end{}, kernel{}, user{};
		if (GetProcessTimes(process.get(), &start, &end, &kernel, &user)) {
			auto time = [](FILETIME f) { return (uint64_t(f.dwHighDateTime) << 32) | f.dwLowDateTime; };
			ticks = time(kernel) + time(user);
		}
		PROCESS_MEMORY_COUNTERS_EX memory{};
		if (GetProcessMemoryInfo(process.get(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&memory), sizeof(memory))) {
			resident = memory.WorkingSetSize / 1024;
			committed = memory.PrivateUsage / 1024;
		}
	}
};

} // namespace hs::node::win
#endif
