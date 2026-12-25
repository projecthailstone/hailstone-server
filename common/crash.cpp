/*	EQEmu: EQEmulator

	Copyright (C) 2001-2026 EQEmu Development Team

	This program is free software; you can redistribute it and/or modify
	it under the terms of the GNU General Public License as published by
	the Free Software Foundation; either version 3 of the License, or
	(at your option) any later version.

	This program is distributed in the hope that it will be useful,
	but WITHOUT ANY WARRANTY; without even the implied warranty of
	MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
	GNU General Public License for more details.

	You should have received a copy of the GNU General Public License
	along with this program. If not, see <http://www.gnu.org/licenses/>.
*/
#include "crash.h"

#include "common/eqemu_logsys.h"
#include "common/hs_crash_record.h"
#include "common/hs_stack_key.h"
#include <cstdlib>
#include "common/process/process.h"
#include "common/strings.h"

#include <cstdio>
#include <vector>

#if defined(_WINDOWS) && defined(CRASH_LOGGING)
#include "StackWalker.h"

class EQEmuStackWalker : public StackWalker
{
public:
	EQEmuStackWalker() : StackWalker() { }
	EQEmuStackWalker(DWORD dwProcessId, HANDLE hProcess) : StackWalker(dwProcessId, hProcess) { }
	virtual void OnOutput(LPCSTR szText) {
		char buffer[4096];
		size_t i = 0;
		for (; i < sizeof(buffer) - 1 && szText[i]; ++i) {
			buffer[i] = (szText[i] == '\n' || szText[i] == '\r') ? ' ' : szText[i];
		}
		buffer[i] = '\0';
		_lines.emplace_back(buffer);
		Log(Logs::General, Logs::Crash, buffer);
		StackWalker::OnOutput(szText);
	}

	const std::vector<std::string>& GetLines() { return _lines; }
private:
	std::vector<std::string> _lines;
};

LONG WINAPI windows_exception_handler(EXCEPTION_POINTERS *ExceptionInfo)
{
	switch(ExceptionInfo->ExceptionRecord->ExceptionCode)
	{
		case EXCEPTION_ACCESS_VIOLATION:
			Log(Logs::General, Logs::Crash, "EXCEPTION_ACCESS_VIOLATION");
			break;
		case EXCEPTION_ARRAY_BOUNDS_EXCEEDED:
			Log(Logs::General, Logs::Crash, "EXCEPTION_ARRAY_BOUNDS_EXCEEDED");
			break;
		case EXCEPTION_BREAKPOINT:
			Log(Logs::General, Logs::Crash, "EXCEPTION_BREAKPOINT");
			break;
		case EXCEPTION_DATATYPE_MISALIGNMENT:
			Log(Logs::General, Logs::Crash, "EXCEPTION_DATATYPE_MISALIGNMENT");
			break;
		case EXCEPTION_FLT_DENORMAL_OPERAND:
			Log(Logs::General, Logs::Crash, "EXCEPTION_FLT_DENORMAL_OPERAND");
			break;
		case EXCEPTION_FLT_DIVIDE_BY_ZERO:
			Log(Logs::General, Logs::Crash, "EXCEPTION_FLT_DIVIDE_BY_ZERO");
			break;
		case EXCEPTION_FLT_INEXACT_RESULT:
			Log(Logs::General, Logs::Crash, "EXCEPTION_FLT_INEXACT_RESULT");
			break;
		case EXCEPTION_FLT_INVALID_OPERATION:
			Log(Logs::General, Logs::Crash, "EXCEPTION_FLT_INVALID_OPERATION");
			break;
		case EXCEPTION_FLT_OVERFLOW:
			Log(Logs::General, Logs::Crash, "EXCEPTION_FLT_OVERFLOW");
			break;
		case EXCEPTION_FLT_STACK_CHECK:
			Log(Logs::General, Logs::Crash, "EXCEPTION_FLT_STACK_CHECK");
			break;
		case EXCEPTION_FLT_UNDERFLOW:
			Log(Logs::General, Logs::Crash, "EXCEPTION_FLT_UNDERFLOW");
			break;
		case EXCEPTION_ILLEGAL_INSTRUCTION:
			Log(Logs::General, Logs::Crash, "EXCEPTION_ILLEGAL_INSTRUCTION");
			break;
		case EXCEPTION_IN_PAGE_ERROR:
			Log(Logs::General, Logs::Crash, "EXCEPTION_IN_PAGE_ERROR");
			break;
		case EXCEPTION_INT_DIVIDE_BY_ZERO:
			Log(Logs::General, Logs::Crash, "EXCEPTION_INT_DIVIDE_BY_ZERO");
			break;
		case EXCEPTION_INT_OVERFLOW:
			Log(Logs::General, Logs::Crash, "EXCEPTION_INT_OVERFLOW");
			break;
		case EXCEPTION_INVALID_DISPOSITION:
			Log(Logs::General, Logs::Crash, "EXCEPTION_INVALID_DISPOSITION");
			break;
		case EXCEPTION_NONCONTINUABLE_EXCEPTION:
			Log(Logs::General, Logs::Crash, "EXCEPTION_NONCONTINUABLE_EXCEPTION");
			break;
		case EXCEPTION_PRIV_INSTRUCTION:
			Log(Logs::General, Logs::Crash, "EXCEPTION_PRIV_INSTRUCTION");
			break;
		case EXCEPTION_SINGLE_STEP:
			Log(Logs::General, Logs::Crash, "EXCEPTION_SINGLE_STEP");
			break;
		case EXCEPTION_STACK_OVERFLOW:
			Log(Logs::General, Logs::Crash, "EXCEPTION_STACK_OVERFLOW");
			break;
		default:
			Log(Logs::General, Logs::Crash, "Unknown Exception");
			break;
	}

	if(EXCEPTION_STACK_OVERFLOW != ExceptionInfo->ExceptionRecord->ExceptionCode)
	{
		EQEmuStackWalker sw;
		sw.ShowCallstack(GetCurrentThread(), ExceptionInfo->ContextRecord);
		auto& lines = sw.GetLines();

		constexpr size_t kMaxStackBytes = 1024 * 1024;
		try {
		    std::string stack;
		    bool complete = true;
		    for (const auto& line : lines) {
		        if (line.size() >= kMaxStackBytes - stack.size()) {
		            complete = false;
		            break;
		        }
		        stack += line;
		        stack += '\n';
		    }
		    if (complete) hs::crash::SaveStackKey(stack);
		} catch (...) {}

	}

	return EXCEPTION_EXECUTE_HANDLER;
}

void set_exception_handler() {
	SetUnhandledExceptionFilter(windows_exception_handler);
}
#else

#include <cstdio>
#include <cstdlib>
#include <sys/wait.h>
#include <unistd.h>
#include <sys/fcntl.h>

#include <pthread.h>
#include <signal.h>
#ifdef __FreeBSD__
#include <sys/stat.h>
#endif

static volatile sig_atomic_t crash_in_progress = 0;

static void finish_crash_report()
{
	LogCrash("[HS] Crash report complete");
	EQEmuLogSys::Instance()->CloseFileLogs();
}

void print_trace(int sig)
{
	// The dump below is not async-signal-safe (popen, malloc, logging). If the crash came from heap
	// corruption inside malloc, it can deadlock on the allocator lock and the process never exits, holding
	// its launcher slot. So: a second fault while dumping exits at once, and an alarm kills the process
	// if the dump has not finished in time.
	if (crash_in_progress) {
		_exit(1);
	}
	crash_in_progress = 1;
	// the crash record first, with plain write(2): which thread and zone crashed, or the zone the watchdog aborted for
	// (common/hs_crash_record.h, zone-hosts.md 4.7, slice H5-4c). Only a process that opened one (the zone) writes it.
	hs::crash::WriteFromHandler(sig);
	signal(SIGALRM, SIG_DFL);
	// a zone process blocks the shutdown signals in every thread (zone-hosts.md 4.7): the alarm must still end it
	{
		sigset_t alarm_set;
		sigemptyset(&alarm_set);
		sigaddset(&alarm_set, SIGALRM);
		pthread_sigmask(SIG_UNBLOCK, &alarm_set, nullptr);
	}
	alarm(60);
	// the crash log (logs/crashes/crash_<zone or program>_<pid>.log) always gets this line, even when the dump below
	// gets nothing (no gdb, no sudo, ptrace refused in a container)
	LogCrash("Crash: signal [{}] pid [{}] zone [{}]", sig, getpid(), hs::crash::CrashZoneName());

	bool does_gdb_exist = Strings::Contains(Process::execute("gdb -v"), "GNU");
	if (!does_gdb_exist) {
		LogCrash(
			"[Error] GDB is not installed, if you want crash dumps on Linux to work properly you will need GDB installed"
		);
		finish_crash_report();
		std::exit(1);
	}

	auto        uid              = geteuid();
	std::string temp_output_file = fmt::format("/tmp/dump-output-{}", Strings::Random(10));

	// check for passwordless sudo if not root
	if (uid != 0) {
		bool sudo_password_required = Strings::Contains(Process::execute("sudo -n true"), "a password is required");
		if (sudo_password_required) {
			LogCrash(
				"[Error] Current user does not have passwordless sudo installed. It is required to automatically process crash dumps with GDB as non-root."
			);
			finish_crash_report();
			std::exit(1);
		}
	}

	char pid_buf[30];
	sprintf(pid_buf, "%d", getpid());
	char name_buf[512];
	const auto name_size = readlink("/proc/self/exe", name_buf, sizeof(name_buf) - 1);
	name_buf[name_size < 0 ? 0 : name_size] = '\0';
	int child_pid = fork();
	if (!child_pid) {
		// gdb (or sudo) starts with no signal blocked, whatever this thread blocked
		sigset_t none;
		sigemptyset(&none);
		sigprocmask(SIG_SETMASK, &none, nullptr);
		int fd = open(temp_output_file.c_str(), O_RDWR | O_CREAT, S_IRUSR | S_IWUSR);
		dup2(fd, 1); // redirect output to stderr
		fprintf(stdout, "stack trace for %s pid=%s\n", name_buf, pid_buf);
		if (uid == 0) {
			execlp("gdb", "gdb", "--batch", "-n", "-ex", "thread", "-ex", "thread apply all bt", name_buf, pid_buf, NULL);
		}
		else {
			execlp("sudo", "gdb", "gdb", "--batch", "-n", "-ex", "thread", "-ex", "thread apply all bt", name_buf, pid_buf, NULL);
		}

		close(fd);

		abort(); /* If gdb failed to start */
	}
	else {
		waitpid(child_pid, nullptr, 0);
	}

	std::ifstream    input(temp_output_file);
	std::string      crash_report;
	for (std::string line; getline(input, line);) {
		LogCrash("{}", line);
		crash_report += fmt::format("{}\n", line);
	}

	std::remove(temp_output_file.c_str());
	if (crash_report.empty()) {
		LogCrash(
			"[Error] No stack trace: gdb did not run or could not attach (it needs root or passwordless sudo, and "
			"ptrace allowed)"
		);
	}

	hs::crash::SaveStackKey(crash_report);
	finish_crash_report();

	exit(1);
}

// crash is off or an unhandled platform
void set_exception_handler()
{
	signal(SIGABRT, print_trace);
	signal(SIGFPE, print_trace);
	signal(SIGSEGV, print_trace);
}
#endif
