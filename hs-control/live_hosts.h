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

#include <algorithm>
#include <cctype>
#include <set>
#include <string>

namespace hs::control {

// control.live_position_hosts names the configured zone hosts. A rolling restart renames a host to
// <base>-<sha7> (HostRoll::THostName: base lower-cased, cut to fit 24 characters), and that
// successor keeps its base name's live access.
inline bool LiveHostAllowed(const std::set<std::string>& allowed, const std::string& host)
{
	if (allowed.count(host)) return true;
	const auto size = host.size();
	if (size < 9 || host[size - 8] != '-' ||
	    !std::all_of(host.end() - 7, host.end(), [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); }))
		return false;
	const auto stem = host.substr(0, size - 8);
	return std::any_of(allowed.begin(), allowed.end(), [&stem](std::string name) {
		std::transform(name.begin(), name.end(), name.begin(),
			[](unsigned char c) { return static_cast<char>(std::tolower(c)); });
		if (name.size() > 16) name.resize(16);
		return name == stem;
	});
}

} // namespace hs::control
