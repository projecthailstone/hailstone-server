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
#include "patches.h"

#include "common/emu_versions.h"
#include "common/eqemu_logsys.h"
#include "common/patches/rof2.h"

// The server speaks only to Hailstone, which is RoF2: no other client's stream signature is registered, so a
// stream from any other client is never identified.
void RegisterAllPatches(EQStreamIdentifier &into)
{
	RoF2::Register(into);
	LogInfo("Accepting [{}] client connections", EQ::versions::ClientVersionName(EQ::versions::ClientVersion::RoF2));
}

void RegisterResumePatches(EQStreamIdentifier &into)
{
	RoF2::RegisterResume(into);
}

bool IsResumePatch(std::string_view patch_name)
{
	constexpr std::string_view suffix = "_resume";
	return patch_name.size() >= suffix.size() && patch_name.substr(patch_name.size() - suffix.size()) == suffix;
}

void ReloadAllPatches()
{
	RoF2::Reload();
}
