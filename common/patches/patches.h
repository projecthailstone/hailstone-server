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

class EQStreamIdentifier;

#include <string_view>

void RegisterAllPatches(EQStreamIdentifier &into);
// hailstorm (client-resume.md 7.1, C5-4a): the resume signatures (RoF2_resume). A zone calls it after
// RegisterAllPatches; world never does, and closes any stream whose patch IsResumePatch names (a second guard).
void RegisterResumePatches(EQStreamIdentifier &into);
bool IsResumePatch(std::string_view patch_name);
void ReloadAllPatches();
