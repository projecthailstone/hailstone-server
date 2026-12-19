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
#pragma once

// Git for the content export (docs/server/content-registry.md section 12, slice R8): fork and execvp with an
// argument array, never a shell, and the commit message written to git's standard input (`commit -F -`). The note in
// a message is typed by a GM: nothing in it is ever parsed by anything but git's message reader.

#include <string>
#include <vector>

namespace hs::content {

// The commands of one commit, in order: add the whole folder (it is a repository of its own, so what earlier runs
// wrote and a failed commit left is staged too; the writer's ".*.tmp" files are left out), ask whether anything is
// staged, commit with the message on stdin. identity false adds -c user.name / user.email (a server with no git
// identity of its own).
struct GitCommitArgv {
	std::vector<std::string> add;
	std::vector<std::string> staged; // `diff --cached --quiet`: exit 0 means nothing to commit
	std::vector<std::string> commit;
};
GitCommitArgv CommitArgv(const std::string& dir, bool identity);

// Runs argv[0] from PATH with these arguments, `input` on its standard input, its standard output and error
// collected in `output`. The exit code; -1 (error says why) when it could not run or did not exit normally.
int RunArgv(const std::vector<std::string>& argv, const std::string& input, std::string& output, std::string& error);

struct GitCommitResult {
	bool        committed = false;
	bool        nothing   = false; // nothing staged: no commit
	std::string output;
};
// add, then commit when anything is staged. False, with git's output, when a step fails.
bool GitCommit(const std::string& dir, const std::string& message, GitCommitResult& result, std::string& error);

} // namespace hs::content
