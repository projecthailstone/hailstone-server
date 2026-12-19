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

// client_placeholder_test (docs/server/zone-state.md slice S5-15): a group update and a buff fade sent to a
// placeholder do not crash and are kept; attach then send works; the buffered packets reach the new stream after the
// before-flush packet and in order; a placeholder whose wait runs out reports a dead stream (link dead as today); a
// live client held on a buffer (client-resume.md case A2) keeps what it is sent for the next attach.
//
//   zone tests:client-placeholder
//
// Boots qrg as a shell zone (reads the content and player databases as every zone test does; writes nothing).

#include "zone/zone_cli.h"

#include "zone/client.h"
#include "zone/groups.h"
#include "zone/zone.h"
#include "common/eqemu_logsys.h"
#include "common/net/buffered_stream.h"
#include "common/rulesys.h"
#include "common/spdat.h"
#include "common/timer.h"

#include <chrono>
#include <thread>
#include <vector>

#include "zone/zone_globals.h"

void RunTest(const std::string& test_name, const std::string& expected, const std::string& actual);
void RunTest(const std::string& test_name, bool expected, bool actual);
void RunTest(const std::string& test_name, int expected, int actual);
void SetupZone(std::string zone_short_name, uint32 instance_id);

namespace {

// The client's new stream as the resume acceptor would give it: records what reaches it.
class RecordingStream : public EQStreamInterface {
public:
	std::vector<EmuOpcode> opcodes;
	bool                   closed = false;

	void QueuePacket(const EQApplicationPacket* p, bool ack_req = true) override
	{
		EQApplicationPacket* c = p->Copy();
		FastQueuePacket(&c, ack_req);
	}
	void FastQueuePacket(EQApplicationPacket** p, bool) override
	{
		opcodes.push_back((*p)->GetOpcode());
		delete *p;
		*p = nullptr;
	}
	EQApplicationPacket* PopPacket() override { return nullptr; }
	void Close() override { closed = true; }
	void ReleaseFromUse() override {}
	void RemoveData() override {}
	std::string GetRemoteAddr() const override { return "127.0.0.1"; }
	uint32 GetRemoteIP() const override { return 0x0100007f; }
	uint16 GetRemotePort() const override { return 0x581b; } // 7000, network order
	bool CheckState(EQStreamState state) override { return state == (closed ? CLOSED : ESTABLISHED); }
	std::string Describe() const override { return "recording"; }
	EQStreamState GetState() override { return closed ? CLOSED : ESTABLISHED; }
	void SetOpcodeManager(OpcodeManager**) override {}
	OpcodeManager* GetOpcodeManager() const override { return nullptr; }
	const EQ::versions::ClientVersion ClientVersion() const override { return EQ::versions::ClientVersion::RoF2; }
	Stats GetStats() const override { return Stats{}; }
	void ResetStats() override {}
	EQStreamManagerInterface* GetManager() const override { return nullptr; }
};

int FindBuffSpell()
{
	if (IsValidSpell(6824) && spells[6824].buff_duration > 0) {
		return 6824; // what the zone-state test casts
	}
	for (int id = 2; id < SPDAT_RECORDS; id++) {
		if (IsValidSpell(id) && spells[id].buff_duration > 0 && IsBeneficialSpell(id)) {
			return id;
		}
	}
	return 0;
}

size_t Count(const std::vector<EmuOpcode>& v, EmuOpcode op)
{
	size_t n = 0;
	for (auto o : v) {
		n += o == op ? 1 : 0;
	}
	return n;
}

} // namespace

void ZoneCLI::TestClientPlaceholder(int argc, char** argv, argh::parser& cmd, std::string& description)
{
	if (cmd[{"-h", "--help"}]) {
		return;
	}

	SetupZone("qrg", 0);
	// The Timer clock is per thread (H5-2) and only the zone's main loop ticks it: start it on this thread now, so the
	// later SetCurrentTime calls move it forward (the first call on a thread sets it to 0 and moves nothing).
	Timer::SetCurrentTime();

	std::cout << "===========================================\n";
	std::cout << "> Running Client Placeholder Tests (S5-15)...\n";
	std::cout << "===========================================\n\n";

	// --- a placeholder: connected, buffered, waiting ---
	auto p = Client::MakePlaceholder(EQ::versions::ClientVersion::RoF2, 0x0100007f, 0x581b, 60000);
	entity_list.AddClient(p); // an entity id; the zone-state loader (S5-16) keeps the old one instead
	RunTest("Placeholder > is CLIENT_CONNECTED", true, p->Connected());
	RunTest("Placeholder > is a placeholder", true, p->IsPlaceholder());
	RunTest("Placeholder > stream reports ESTABLISHED", true, p->Connection()->CheckState(ESTABLISHED));
	RunTest("Placeholder > stream yields no input", true, p->Connection()->PopPacket() == nullptr);
	RunTest("Placeholder > client version", true, p->ClientVersion() == EQ::versions::ClientVersion::RoF2);
	RunTest("Placeholder > address kept", "127.0.0.1", p->Connection()->GetRemoteAddr());

	// --- a group update to the placeholder ---
	auto leader = new Client(); // a mock member, never processed
	Group group(static_cast<uint32>(0));
	group.members[0] = leader;
	group.members[1] = p;
	strn0cpy(group.membername[0], leader->GetName(), 64);
	strn0cpy(group.membername[1], p->GetName(), 64);
	const size_t before_group = p->GetBufferedStream()->BufferedPackets();
	group.SendUpdate(groupActUpdate, p);
	RunTest(
		"Placeholder > group update kept",
		true,
		p->GetBufferedStream()->BufferedPackets() == before_group + 1
	);
	group.members[0] = nullptr; // the Group is a stack object: no disband
	group.members[1] = nullptr;

	// --- a buff fade on the placeholder ---
	const int spell_id = FindBuffSpell();
	if (spell_id == 0) {
		std::cerr << "[❌] Placeholder > buff fade: no buff spell in the spell data\n";
		std::exit(1);
	}
	const int slot = p->AddBuff(p, spell_id, 10);
	RunTest("Placeholder > buff added", true, slot >= 0);
	const size_t before_fade = p->GetBufferedStream()->BufferedPackets();
	p->BuffFadeBySlot(slot, false);
	RunTest("Placeholder > buff fade kept", true, p->GetBufferedStream()->BufferedPackets() > before_fade);
	RunTest("Placeholder > buff gone", false, p->FindBuff(spell_id));

	// --- attach: before_flush first, then the buffer in order, then sending goes to the new stream ---
	const size_t buffered = p->GetBufferedStream()->BufferedPackets();
	auto         fresh    = new RecordingStream(); // the Client owns it from the attach on
	auto         r        = p->AttachStream(
		fresh,
		[](Client* c) {
			EQApplicationPacket accepted(OP_HailstoneResume, 4); // stands for the resume answer's `accepted`
			c->QueuePacket(&accepted);
		}
	);
	RunTest("Attach > attached", true, r.attached);
	RunTest("Attach > from a buffer", true, r.from_buffer);
	RunTest("Attach > not overflowed", false, r.overflowed);
	RunTest("Attach > every buffered packet delivered", (int) buffered, (int) r.flushed_packets);
	RunTest("Attach > before_flush packet first", true, !fresh->opcodes.empty() && fresh->opcodes[0] == OP_HailstoneResume);
	RunTest("Attach > group update delivered", true, Count(fresh->opcodes, OP_GroupUpdate) == 1);
	RunTest("Attach > no longer a placeholder", false, p->IsPlaceholder());
	RunTest("Attach > the new stream is the connection", true, p->Connection() == fresh);
	RunTest("Attach > still connected", true, p->Connected());
	const size_t after_attach = fresh->opcodes.size();
	EQApplicationPacket tell(OP_ChannelMessage, 8);
	p->QueuePacket(&tell);
	RunTest("Attach > then send reaches the new stream", true, fresh->opcodes.size() == after_attach + 1);

	// --- a second attach (case A1: a live stream replaced) closes the old one ---
	auto again = new RecordingStream();
	auto r2    = p->AttachStream(again);
	RunTest("Re-attach > not from a buffer", false, r2.from_buffer);
	RunTest("Re-attach > the new stream is the connection", true, p->Connection() == again);
	p->QueuePacket(&tell);
	RunTest("Re-attach > send reaches the new stream", true, again->opcodes.size() == 1);

	// --- held on a buffer (case A2), then attached ---
	p->HoldOnBuffer();
	RunTest("Hold > buffered again", true, p->IsPlaceholder());
	RunTest("Hold > still connected", true, p->Connected());
	group.members[0] = leader;
	group.members[1] = p;
	group.SendUpdate(groupActUpdate, p);
	group.members[0] = nullptr;
	group.members[1] = nullptr;
	auto back = new RecordingStream();
	auto r3   = p->AttachStream(back);
	RunTest("Hold > attach delivers what was sent meanwhile", true, Count(back->opcodes, OP_GroupUpdate) == 1);
	RunTest("Hold > attach from a buffer", true, r3.from_buffer);

	// --- the wait runs out: link dead as today ---
	auto w = Client::MakePlaceholder(EQ::versions::ClientVersion::RoF2, 0x0100007f, 0x581b, 1);
	entity_list.AddClient(w);
	EQApplicationPacket queued(OP_GroupUpdate, 8);
	w->QueuePacket(&queued);
	std::this_thread::sleep_for(std::chrono::milliseconds(20));
	Timer::SetCurrentTime();
	w->ProcessPlaceholderWait();
	RunTest("Wait > expired placeholder is not waiting", false, w->IsPlaceholder());
	RunTest("Wait > its stream is dead (stock lost-link branch)", false, w->Connection()->CheckState(ESTABLISHED));
	RunTest("Wait > the buffer was dropped", 0, (int) w->GetBufferedStream()->BufferedPackets());

	// --- attaching after the wait ran out is refused: the caller answers reason 5 ---
	auto late     = new RecordingStream(); // still the caller's on a refusal
	bool ran      = false;
	auto r_late   = w->AttachStream(late, [&ran](Client*) { ran = true; });
	RunTest("Late attach > refused", false, r_late.attached);
	RunTest("Late attach > not from a buffer", false, r_late.from_buffer);
	RunTest("Late attach > before_flush not run", false, ran);
	RunTest("Late attach > stream not taken", true, w->Connection() != late && !late->closed);
	delete late;

	// --- and so is attaching to a client the stock lost-link branch has disconnected (OnDisconnect ends in
	// Disconnect(): the buffer closed, DISCONNECTED) ---
	auto ld = Client::MakePlaceholder(EQ::versions::ClientVersion::RoF2, 0x0100007f, 0x581b, 0);
	entity_list.AddClient(ld);
	auto ld_buffer = ld->Connection();
	ld->Disconnect();
	RunTest("Disconnected > no longer a placeholder", false, ld->IsPlaceholder());
	auto ld_stream = new RecordingStream();
	auto r_ld      = ld->AttachStream(ld_stream);
	RunTest("Disconnected attach > refused", false, r_ld.attached);
	RunTest("Disconnected attach > stream not taken", true, ld->Connection() == ld_buffer && !ld_stream->closed);
	delete ld_stream;

	auto n = Client::MakePlaceholder(EQ::versions::ClientVersion::RoF2, 0x0100007f, 0x581b, 0); // no limit
	entity_list.AddClient(n);
	std::this_thread::sleep_for(std::chrono::milliseconds(20));
	Timer::SetCurrentTime();
	n->ProcessPlaceholderWait();
	RunTest("Wait > a wait of 0 never expires", true, n->IsPlaceholder());
	RunTest("Wait > ZoneState:ResumeWaitSeconds in ms", RuleI(ZoneState, ResumeWaitSeconds) * 1000, (int) Client::PlaceholderWaitMs());

	std::cout << "\n===========================================\n";
	std::cout << "All Client Placeholder Tests Completed!\n";
	std::cout << "===========================================\n";
	std::exit(0); // the clients are not processed or saved: none has character data
}
