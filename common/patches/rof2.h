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

#include "common/struct_strategy.h"
#include "common/patches/IBuff.h"
#include "common/patches/IMessage.h"

#include <array>
#include <memory>
#include <vector>

class EQStreamIdentifier;
namespace EQ { struct ItemData; }

namespace RoF2 {

extern void Register(EQStreamIdentifier& into);
// hailstorm (client-resume.md 7.1, C5-4a): the resume signature "RoF2_resume", a stream whose first packet is a
// 136-byte OP_HailstoneResumeRequest hello. Only a zone calls it (RegisterResumePatches): world never identifies one.
extern void RegisterResume(EQStreamIdentifier& into);
extern void Reload();

class Strategy : public StructStrategy
{
public:
	Strategy();

protected:
	virtual std::string Describe() const;
	virtual const EQ::versions::ClientVersion ClientVersion() const;

	//magic macro to declare our opcode processors
#include "ss_declare.h"
#include "rof2_ops.h"
};

// Builds the string message packets (OP_SimpleMessage, OP_FormattedMessage) and the spell interrupt packets.
class MessageComponent : public ClientPatch::IMessage
{
public:
	MessageComponent() = default;
	~MessageComponent() override = default;

	std::unique_ptr<EQApplicationPacket> Simple(uint32_t color, uint32_t id) const override;
	std::unique_ptr<EQApplicationPacket> Formatted(uint32_t color, uint32_t id,
		const FormattedArgs& args) const override;

	std::unique_ptr<EQApplicationPacket> InterruptSpell(uint32_t message, uint32_t spawn_id,
		const char* spell_link) const override;
	std::unique_ptr<EQApplicationPacket> InterruptSpellOther(Mob* sender, uint32_t message, uint32_t spawn_id,
		const char* name,
		const char* spell_link) const override;

private:
	void ResolveArguments(uint32_t id, std::array<const char*, 9>& args) const;
};

// Builds the buff packets (OP_BuffDefinition and the self, target and pet buff refreshes).
class BuffComponent : public ClientPatch::IBuff
{
public:
	BuffComponent(uint32_t maxLongBuffs, uint32_t maxShortBuffs) : IBuff(maxLongBuffs, maxShortBuffs) {}
	BuffComponent() = delete;
	~BuffComponent() override = default;

	std::unique_ptr<EQApplicationPacket> BuffDefinition(Mob* mob, const Buffs_Struct& buff, uint32_t slot,
		bool fade) const override;
	std::unique_ptr<EQApplicationPacket> RefreshBuffs(EmuOpcode opcode, Mob* mob, bool remove,
		bool buff_timers_suspended, const std::vector<uint32_t>& slots) const override;
	bool NeedsWearMessage() const override;
	void SetRefreshType(std::unique_ptr<EQApplicationPacket>& packet, uint8_t refresh_type) const override;
};

// The client's limits on an item record (docs/server/content-registry.md 6.2, slice R3b): each EQ::ItemData field
// SerializeItem writes, with the range of the RoF2 struct member it goes into (the narrowest, when it goes into
// several). The content registry refuses (strict rows) or warns about (legacy rows) a built record whose field does
// not survive that width. A unit test reads SerializeItem and fails when a field it writes has no entry here.
struct ItemWireLimit {
	const char* field;      // as SerializeItem names it after item->: "Weight", "Click.Effect", "AugSlotType"
	int         count;      // array length (1 for a scalar)
	int         field_bits; // the EQ::ItemData field's width; 0 for a string or a float
	bool        field_signed;
	int         wire_bits;  // the struct member's width; 0 for a string or a float (no limit)
	bool        wire_signed;
	long long (*get)(const EQ::ItemData& item, int index); // null for a string or a float
	void (*set)(EQ::ItemData& item, int index, long long value); // the tests'; null for a string or a float
};
const std::vector<ItemWireLimit>& ItemWireLimits();

}; /*RoF2*/
