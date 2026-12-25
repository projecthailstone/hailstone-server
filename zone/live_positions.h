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

#include <cstdint>
#include <optional>
#include "zone/position.h"
#include <string>
#include "zone/position.h"

namespace hs::live_positions {

// Must run on the owning zone thread. Legacy callers receive rows; cursor callers receive a full baseline or delta.
std::string Capture(bool include_combat, bool include_health, std::optional<uint32_t> since);
std::string CaptureMapGeometry(uint32_t first_triangle, uint32_t triangle_count);
std::string PickMapPoint(const glm::vec3 &from, const glm::vec3 &to);
std::string Inspect(uint32_t id, uint8_t kind, uint32_t token, const std::string &name);
std::string Act(uint32_t id, uint8_t kind, uint32_t token, const std::string &name, const std::string &action, const glm::vec3 &position = glm::vec3(0.0f));
std::string EditLoot(uint32_t id, uint8_t kind, uint32_t token, const std::string &name, const std::string &edit_json);
void Reset();

} // namespace hs::live_positions
