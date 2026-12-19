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

// spells[] over the content registry (docs/server/content-registry.md, section 7.3; declared in common/spdat.h).

#include "common/content_registry.h"
#include "common/spdat.h"


namespace hs::content {

namespace {

// The process table holds nothing that changes (slice H5-2): what it reads is Now(), or the calling thread's test
// source below, both per thread.
thread_local const Version* t_spell_source = nullptr;

// constinit, so `spells` below is usable from any static initializer
constinit SpellTable g_spell_table = SpellTable::ForProcess();

} // namespace

SpellTable& MutableSpells()
{
	return g_spell_table;
}

int32 SpellRecordCount()
{
	return Now().SpellCount();
}

void SpellTable::SetSource(const Version* v)
{
	if (m_process) {
		t_spell_source = v;
	}
	else {
		m_source = v;
	}
}

const Version* SpellTable::Source() const
{
	return m_process ? t_spell_source : m_source;
}

const SPDat_Spell_Struct& SpellTable::FromSource(int32 id) const
{
	const Version* source = Source();
	return (source ? *source : Now()).Spell(id);
}

int32 SpellTable::Count() const
{
	const Version* source = Source();
	return (source ? *source : Now()).SpellCount();
}

} // namespace hs::content

constinit const hs::content::SpellTable& spells = hs::content::g_spell_table;
