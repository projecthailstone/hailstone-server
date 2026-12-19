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

#include "client_version.h"

#include "common/emu_constants.h"

#include "common/patches/rof2.h"
#include "common/patches/rof2_limits.h"

using Version = EQ::versions::ClientVersion;

namespace {

// RoF2 (Hailstone) is the only client, so every version gets its components.
const std::unique_ptr<ClientPatch::IBuff> s_buff_component =
	std::make_unique<RoF2::BuffComponent>(RoF2::spells::LONG_BUFFS, RoF2::spells::SHORT_BUFFS);
const std::unique_ptr<ClientPatch::IMessage> s_message_component = std::make_unique<RoF2::MessageComponent>();

} // namespace

template<>
const std::unique_ptr<ClientPatch::IBuff>& GetComponent(Version)
{
	return s_buff_component;
}

template<>
const std::unique_ptr<ClientPatch::IMessage>& GetComponent(Version)
{
	return s_message_component;
}

uint32_t ClientPatch::IBuff::ServerToPatchBuffSlot(uint32_t slot) const
{
	// we're a disc
	if (slot >= EQ::spells::LONG_BUFFS + EQ::spells::SHORT_BUFFS)
		return slot - EQ::spells::LONG_BUFFS - EQ::spells::SHORT_BUFFS +
			m_maxLongBuffs + m_maxShortBuffs;
	// we're a song
	if (slot >= EQ::spells::LONG_BUFFS)
		return slot - EQ::spells::LONG_BUFFS + m_maxLongBuffs;
	// we're a normal buff
	return slot; // as long as we guard against bad slots server side, we should be fine
}
