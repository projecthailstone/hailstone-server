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

// The web GUI's files, served from `control.web_root` (docs/server/management.md, "Web GUI").
//
// The GUI build writes `manifest.json`: {"build": "<build id>", "files": {"index.html": "<sha256 hex>", ...}}.
// hs-control serves the GUI only when the manifest's build equals its own, and only the files the manifest lists,
// each read once at start, checked against its hash, and kept in memory. A request path is then a lookup, never a
// file system path: traversal, encoded slashes and symlinks out of the folder have nothing to reach. A GUI that is
// missing, of another build, or damaged gets a plain page saying so; the API and hsctl work either way.

#include "hs-control/http/router.h"

#include <map>
#include <string>

namespace hs::control::http {

class StaticFiles {
public:
	enum class State {
		NotBuilt,     // no web_root or no manifest.json
		WrongVersion, // the manifest's build is not ours
		Damaged,      // a bad manifest, a listed file missing, outside the folder, or with another hash
		Ok,
	};

	// Reads the manifest and every file it lists. Never throws.
	void Load(const std::string& web_root, const std::string& build);

	State              GetState() const { return m_state; }
	const std::string& Detail() const { return m_detail; } // why not Ok (for the log)
	size_t             FileCount() const { return m_files.size(); }

	// Answers a GET for a path outside /api/ ("/" is index.html). 404 for anything not in the manifest; when the
	// GUI isn't servable, 503 with a page that says why.
	Response Serve(const std::string& raw_path) const;

	// "assets/app.js" from "/assets/app.js": percent-decoded and checked (no "..", ".", empty segments,
	// backslashes, encoded slashes or NULs). nullopt when the path is refused.
	static std::optional<std::string> NormalisePath(const std::string& raw_path);

	static std::string ContentType(const std::string& path);

	static constexpr size_t kMaxTotalBytes = 64u * 1024u * 1024u;

private:
	struct File {
		std::string content_type;
		std::string body;
	};

	State                       m_state = State::NotBuilt;
	std::string                 m_detail;
	std::string                 m_build;
	std::string                 m_gui_build;
	std::map<std::string, File> m_files;
};

// Lower-case hex SHA-256 (libsodium).
std::string Sha256Hex(const std::string& data);

} // namespace hs::control::http
