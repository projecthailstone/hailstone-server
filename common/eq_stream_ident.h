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

#include "common/eq_stream_intf.h"
#include "common/timer.h"

#include <memory>
#include <queue>
#include <string>
#include <utility>
#include <vector>

#define STREAM_IDENT_WAIT_MS 30000

class OpcodeManager;
class StructStrategy;
class EQStreamInterface;

class EQStreamIdentifier {
public:
	~EQStreamIdentifier();

	//registration interface.
	void RegisterPatch(EQStreamInterface::Signature sig, const char *name, OpcodeManager ** opcodes, const StructStrategy *structs);

	//main processing interface
	void Process();
	void AddStream(std::shared_ptr<EQStreamInterface> eqs);
	EQStreamInterface *PopIdentified();
	// hailstorm (client-resume.md 7.1, C5-4a): also says which registered patch the stream matched ("RoF2_zone",
	// "RoF2_resume", ...), so a zone can hand a resume hello's stream to its acceptor and world can refuse one.
	EQStreamInterface *PopIdentified(std::string *patch_name);

	// The registered patches' names and signatures, in the order they are tried (tests).
	std::vector<std::pair<std::string, EQStreamInterface::Signature>> Signatures() const;

protected:

	//registered patches..
	class Patch {
	public:
		std::string				name;
		EQStreamInterface::Signature		signature;
		OpcodeManager **		opcodes;
		const StructStrategy *structs;
	};
	std::vector<Patch *> m_patches;	//we own these objects.

	//pending streams..
	class Record {
	public:
		Record(std::shared_ptr<EQStreamInterface> s);
		std::shared_ptr<EQStreamInterface> stream;		//we own this
		Timer expire;
	};
	std::vector<Record> m_streams;	//we own these objects, and the streams contained in them.
	std::queue<std::pair<EQStreamInterface *, std::string>> m_identified;	//we own these objects (with the patch name)
};
