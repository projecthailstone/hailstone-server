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
#include "common/hs_signals.h"

#ifndef _WIN32
#include <cerrno>
#include <csignal>
#include <ctime>
#include <pthread.h>
#endif

namespace hs::signals {

#ifndef _WIN32
namespace {

sigset_t ShutdownSet()
{
	sigset_t s;
	sigemptyset(&s);
	sigaddset(&s, SIGINT);
	sigaddset(&s, SIGTERM);
	sigaddset(&s, SIGHUP);
	return s;
}

} // namespace

bool BlockShutdownSignals()
{
	const sigset_t s = ShutdownSet();
	return pthread_sigmask(SIG_BLOCK, &s, nullptr) == 0;
}

bool BlockAbortHere()
{
	sigset_t s;
	sigemptyset(&s);
	sigaddset(&s, SIGABRT);
	return pthread_sigmask(SIG_BLOCK, &s, nullptr) == 0;
}

int TakePending()
{
	const sigset_t s = ShutdownSet();
	sigset_t       pending;
	sigemptyset(&pending);
	if (sigpending(&pending) != 0) {
		return 0;
	}
	if (!sigismember(&pending, SIGINT) && !sigismember(&pending, SIGTERM) && !sigismember(&pending, SIGHUP)) {
		return 0;
	}
	const timespec zero{0, 0};
	for (;;) {
		const int sig = sigtimedwait(&s, nullptr, &zero);
		if (sig > 0) {
			return sig;
		}
		if (errno != EINTR) {
			return 0;
		}
	}
}

bool Blocked(int sig)
{
	sigset_t cur;
	sigemptyset(&cur);
	if (pthread_sigmask(SIG_BLOCK, nullptr, &cur) != 0) {
		return false;
	}
	return sigismember(&cur, sig) == 1;
}
#else
bool BlockShutdownSignals() { return true; }
bool BlockAbortHere() { return true; }
int  TakePending() { return 0; }
bool Blocked(int) { return false; }
#endif

} // namespace hs::signals
