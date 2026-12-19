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

// client_resync_test (docs/server/client-resume.md 10.1, slice C5-2): Client::SendResync on a real zone. The
// bracket comes first and last; every spawn record is inside it; the own spawn is never sent; records go nearest
// first; a far spawn (> 600 units) is its own OP_NewSpawn record and still inside the bracket; end's count and id
// hash match the records plus the own spawn. Refused without bit 3, for a placeholder and for a client not connected.
// The client-asked limit; the idle exit's scope. Inventory (4) leaves a trade-slot item where it is; group (7) sends no
// OP_GroupUpdate (that window would lose members in other zones). C5-7: a client asking while idle gets the NPCs'
// movement inside the bracket; reasons 1 and 2 end idle, 3 and unknown ones keep it; an unknown ask reason is
// answered; the AFK return hook.
//
//   zone tests:client-resync
//
// Boots qrg as a shell zone (reads the content and player databases as every zone test does; writes nothing).

#include "zone/zone_cli.h"

#include "zone/client.h"
#include "zone/groups.h"
#include "zone/hailstone_resync.h"
#include "zone/npc.h"
#include "zone/zone.h"
#include "zone/zonedb.h"
#include "common/eqemu_logsys.h"
#include "common/hailstone/resume.h"
#include "common/hailstone/resync.h"
#include "common/hailstone_protocol.h"
#include "common/hailstone_resume.h"
#include "common/rulesys.h"
#include "common/timer.h"

#include <algorithm>
#include <cstring>
#include <vector>

#include "zone/zone_globals.h"

void RunTest(const std::string& test_name, const std::string& expected, const std::string& actual);
void RunTest(const std::string& test_name, bool expected, bool actual);
void RunTest(const std::string& test_name, int expected, int actual);
void SetupZone(std::string zone_short_name, uint32 instance_id);

namespace {

struct Sent {
	EmuOpcode          op;
	std::vector<uint8> bytes;
};

// The client's stream: keeps every packet (opcode and the emu bytes) that reaches it.
class KeepingStream : public EQStreamInterface {
public:
	std::vector<Sent> sent;
	bool              closed = false;

	void QueuePacket(const EQApplicationPacket* p, bool ack_req = true) override
	{
		EQApplicationPacket* c = p->Copy();
		FastQueuePacket(&c, ack_req);
	}
	void FastQueuePacket(EQApplicationPacket** p, bool) override
	{
		sent.push_back({(*p)->GetOpcode(), std::vector<uint8>((*p)->pBuffer, (*p)->pBuffer + (*p)->size)});
		delete *p;
		*p = nullptr;
	}
	EQApplicationPacket* PopPacket() override { return nullptr; }
	void Close() override { closed = true; }
	void ReleaseFromUse() override {}
	void RemoveData() override {}
	std::string GetRemoteAddr() const override { return "127.0.0.1"; }
	uint32 GetRemoteIP() const override { return 0x0100007f; }
	uint16 GetRemotePort() const override { return 0x581b; }
	bool CheckState(EQStreamState state) override { return state == (closed ? CLOSED : ESTABLISHED); }
	std::string Describe() const override { return "keeping"; }
	EQStreamState GetState() override { return closed ? CLOSED : ESTABLISHED; }
	void SetOpcodeManager(OpcodeManager**) override {}
	OpcodeManager* GetOpcodeManager() const override { return nullptr; }
	const EQ::versions::ClientVersion ClientVersion() const override { return EQ::versions::ClientVersion::RoF2; }
	Stats GetStats() const override { return Stats{}; }
	void ResetStats() override {}
	EQStreamManagerInterface* GetManager() const override { return nullptr; }
};

// What the stream saw of one resync.
struct Seen {
	int                  begin_at = -1, end_at = -1, last_record_at = -1;
	HailstoneResumeResyncBegin begin{};
	HailstoneResumeResyncEnd   end{};
	std::vector<uint32>  record_ids;     // in order
	std::vector<bool>    record_alone;   // OP_NewSpawn (its own record) rather than OP_ZoneSpawns
	int                  resume_packets = 0;
};

Seen Read(const std::vector<Sent>& sent, size_t from)
{
	Seen s;
	for (size_t i = from; i < sent.size(); ++i) {
		const auto& p = sent[i];
		if (p.op == OP_HailstoneResume) {
			++s.resume_packets;
			if (auto b = hs::resume::DecodeResyncBegin(p.bytes.data(), p.bytes.size())) {
				s.begin    = *b;
				s.begin_at = static_cast<int>(i);
			}
			else if (auto e = hs::resume::DecodeResyncEnd(p.bytes.data(), p.bytes.size())) {
				s.end    = *e;
				s.end_at = static_cast<int>(i);
			}
		}
		else if (p.op == OP_ZoneSpawns || p.op == OP_NewSpawn) {
			const size_t n = p.bytes.size() / sizeof(NewSpawn_Struct);
			for (size_t k = 0; k < n; ++k) {
				NewSpawn_Struct ns;
				memcpy(&ns, p.bytes.data() + k * sizeof(NewSpawn_Struct), sizeof(ns));
				s.record_ids.push_back(ns.spawn.spawnId);
				s.record_alone.push_back(p.op == OP_NewSpawn);
			}
			s.last_record_at = static_cast<int>(i);
		}
	}
	return s;
}

int IndexOf(const std::vector<uint32>& v, uint32 id)
{
	auto it = std::find(v.begin(), v.end(), id);
	return it == v.end() ? -1 : static_cast<int>(it - v.begin());
}

} // namespace

void ZoneCLI::TestClientResync(int argc, char** argv, argh::parser& cmd, std::string& description)
{
	if (cmd[{"-h", "--help"}]) {
		return;
	}

	SetupZone("qrg", 0);
	Timer::SetCurrentTime();

	std::cout << "===========================================\n";
	std::cout << "> Running Client Resync Tests (C5-2)...\n";
	std::cout << "===========================================\n\n";

	// --- a player with resume at (1000, 1000, 0), its client's stream attached ---
	auto p = Client::MakePlaceholder(EQ::versions::ClientVersion::RoF2, 0x0100007f, 0x581b, 0);
	entity_list.AddClient(p);
	p->SetPosition(1000.0f, 1000.0f, 0.0f);
	p->SetHailstoneCapsForTest(HAILSTONE_CAP_RESUME);

	auto r0 = p->SendResync(HAILSTONE_RESYNC_REASON_GM, HAILSTONE_RESYNC_SCOPE_SPAWNS);
	RunTest("Refused > a placeholder (no stream yet)", true, r0.refusal == hs::resume::ResyncRefusal::NoStream);
	RunTest("Refused > nothing sent", false, r0.Sent());

	auto stream = new KeepingStream();
	auto a      = p->AttachStream(stream);
	RunTest("Attach > attached", true, a.attached);

	// --- three NPCs: near (10), mid (300), far (800) ---
	const NPC* any = nullptr;
	for (const auto& [id, n] : entity_list.GetNPCList()) {
		any = n;
		break;
	}
	if (!any) {
		std::cerr << "[❌] Resync > qrg booted with no NPC to copy\n";
		std::exit(1);
	}
	const auto npc_type = content_db.LoadNPCTypesData(any->GetNPCTypeID());
	auto make = [&](float dx) {
		auto n = new NPC(npc_type, nullptr, glm::vec4(1000.0f + dx, 1000.0f, 0.0f, 0.0f), GravityBehavior::Water);
		entity_list.AddNPC(n);
		return n;
	};
	NPC* far_npc  = make(800.0f);
	NPC* mid_npc  = make(300.0f);
	NPC* near_npc = make(10.0f);

	// --- a GM resync of the spawns ---
	size_t from = stream->sent.size();
	auto   r    = p->SendResync(HAILSTONE_RESYNC_REASON_GM, HAILSTONE_RESYNC_SCOPE_SPAWNS);
	Seen   s    = Read(stream->sent, from);
	RunTest("Spawns > sent", true, r.Sent());
	RunTest("Spawns > begin is the first packet", (int) from, s.begin_at);
	RunTest("Spawns > end is the last packet", (int) stream->sent.size() - 1, s.end_at);
	RunTest("Spawns > two resume packets", 2, s.resume_packets);
	RunTest("Spawns > begin and end name one resync", true, s.begin.resync_id == s.end.resync_id && s.begin.resync_id == r.resync_id);
	RunTest("Spawns > begin's reason GM", (int) HAILSTONE_RESYNC_REASON_GM, (int) s.begin.reason);
	RunTest("Spawns > begin's scope", (int) HAILSTONE_RESYNC_SCOPE_SPAWNS, (int) s.begin.scope);
	RunTest("Spawns > every record before end", true, s.last_record_at >= 0 && s.last_record_at < s.end_at);
	RunTest("Spawns > own spawn not sent", -1, IndexOf(s.record_ids, p->GetID()));
	RunTest("Spawns > end counts the records", (int) s.record_ids.size(), (int) s.end.spawns_sent);
	RunTest("Spawns > begin's count is the records'", (int) s.record_ids.size(), (int) s.begin.spawn_count);
	std::vector<uint32> ids = s.record_ids;
	ids.push_back(p->GetID());
	RunTest("Spawns > id hash: records plus own spawn", (int) hs::resume::SpawnIdHash(ids), (int) s.end.id_hash);
	const int i_near = IndexOf(s.record_ids, near_npc->GetID());
	const int i_mid  = IndexOf(s.record_ids, mid_npc->GetID());
	const int i_far  = IndexOf(s.record_ids, far_npc->GetID());
	RunTest("Order > near, mid and far all sent", true, i_near >= 0 && i_mid >= 0 && i_far >= 0);
	RunTest("Order > nearest first", true, i_near < i_mid && i_mid < i_far);
	RunTest("Order > the near one is the first record", 0, i_near);
	RunTest("Far > its own record", true, i_far >= 0 && s.record_alone[i_far]);
	RunTest("Far > counted as alone", true, r.alone >= 1);
	RunTest("Near > in a bulk packet", true, i_near >= 0 && !s.record_alone[i_near]);

	// --- a despawned NPC is not in the next one ---
	const uint32 gone_id = mid_npc->GetID();
	entity_list.RemoveMob(gone_id); // deletes it, as the depop path does
	mid_npc = nullptr;
	from = stream->sent.size();
	p->SendResync(HAILSTONE_RESYNC_REASON_GM, HAILSTONE_RESYNC_SCOPE_SPAWNS);
	s = Read(stream->sent, from);
	RunTest("Despawn > not sent again", -1, IndexOf(s.record_ids, gone_id));
	RunTest("Despawn > the far one still sent", true, IndexOf(s.record_ids, far_npc->GetID()) >= 0);
	RunTest("Resync ids > count up", true, s.begin.resync_id == r.resync_id + 1);

	// --- every scope: still one bracket around everything ---
	from = stream->sent.size();
	auto all = p->SendResync(HAILSTONE_RESYNC_REASON_GM, HAILSTONE_RESYNC_SCOPE_ALL);
	s = Read(stream->sent, from);
	RunTest("All > sent", true, all.Sent());
	RunTest("All > begin first", (int) from, s.begin_at);
	RunTest("All > end last", (int) stream->sent.size() - 1, s.end_at);

	// --- inventory (4) only sends: an item in a trade slot stays there (a trade in progress keeps it) ---
	const EQ::ItemData* item_data = nullptr;
	for (uint32 id = 1001; id < 200000 && !item_data; ++id) {
		item_data = database.GetItem(id);
	}
	if (!item_data) {
		std::cerr << "[❌] Resync > no item in the content database to put in a trade slot\n";
		std::exit(1);
	}
	EQ::ItemInstance* traded = database.CreateItem(item_data);
	p->GetInv().PutItem(EQ::invslot::TRADE_BEGIN, *traded);
	safe_delete(traded);
	from = stream->sent.size();
	p->SendResync(HAILSTONE_RESYNC_REASON_GM, HAILSTONE_RESYNC_SCOPE_ALL);
	const auto* in_trade = p->GetInv().GetItem(EQ::invslot::TRADE_BEGIN);
	RunTest("Inventory > the trade-slot item stays in the trade slot", true, in_trade && in_trade->GetID() == item_data->ID);
	bool char_inventory = false;
	for (size_t i = from; i < stream->sent.size(); ++i) {
		char_inventory = char_inventory || stream->sent[i].op == OP_CharInventory;
	}
	RunTest("Inventory > OP_CharInventory sent", true, char_inventory);
	EQ::ItemInstance* popped = p->GetInv().PopItem(EQ::invslot::TRADE_BEGIN);
	safe_delete(popped);

	// --- group (7): the vitals only, never a full window built from the in-zone members ---
	auto group = new Group(p);
	strn0cpy(group->membername[1], "Elsewhere", sizeof(group->membername[1])); // a member in another zone
	const uint32 test_group_id = 0x7ffffff0;
	entity_list.AddGroup(group, test_group_id);
	RunTest("Group > the client is in it", true, p->GetGroup() == group);
	from = stream->sent.size();
	auto grouped = p->SendResync(HAILSTONE_RESYNC_REASON_GM, HAILSTONE_RESYNC_SCOPE_GROUP);
	bool group_update = false;
	for (size_t i = from; i < stream->sent.size(); ++i) {
		group_update = group_update || stream->sent[i].op == OP_GroupUpdate;
	}
	RunTest("Group > sent", true, grouped.Sent());
	RunTest("Group > no OP_GroupUpdate (the window keeps out-of-zone members)", false, group_update);
	entity_list.RemoveGroup(test_group_id);
	p->SetGrouped(false);
	RunTest("Group > removed again", true, p->GetGroup() == nullptr);

	// --- the client's request: one per Zone:ResumeRequestMinIntervalS ---
	from = stream->sent.size();
	Client::ResyncResult asked;
	RunTest("Ask > the first is sent", true, p->AskResync(HAILSTONE_RESUME_ASK_STALLED, &asked) == Client::ResyncAsk::Sent);
	s = Read(stream->sent, from);
	RunTest("Ask > reason client asked", (int) HAILSTONE_RESYNC_REASON_CLIENT, (int) s.begin.reason);
	RunTest("Ask > the same-session scope", (int) hs::resume::ResyncScopeFor(HAILSTONE_RESYNC_REASON_CLIENT), (int) s.begin.scope);
	from = stream->sent.size();
	uint32 left = 0;
	RunTest("Ask > a second at once is dropped", true, p->AskResync(HAILSTONE_RESUME_ASK_STALLED, nullptr, &left) == Client::ResyncAsk::RateLimited);
	RunTest("Ask > nothing sent for it", (int) from, (int) stream->sent.size());
	RunTest("Ask > the wait left is reported", true, left > 0);

	// --- the request packet takes the same path ---
	HailstoneResumeResyncRequest req{};
	req.reason = HAILSTONE_RESUME_ASK_MINIMIZED;
	const auto bytes = hs::resume::EncodeResyncRequest(req);
	EQApplicationPacket packet(OP_HailstoneResumeRequest, static_cast<uint32>(bytes.size()));
	memcpy(packet.pBuffer, bytes.data(), bytes.size());
	from = stream->sent.size();
	HsResync::HandleRequest(p, &packet);
	RunTest("Request > dropped inside the interval", (int) from, (int) stream->sent.size());

	// --- an unknown kind is refused with reason 8 ---
	HailstoneResumeHeader unknown{HAILSTONE_RESUME_REQUEST_MAGIC, HAILSTONE_RESUME_FORMAT, 9};
	EQApplicationPacket   odd(OP_HailstoneResumeRequest, sizeof(unknown));
	memcpy(odd.pBuffer, &unknown, sizeof(unknown));
	from = stream->sent.size();
	HsResync::HandleRequest(p, &odd);
	bool refused8 = false;
	if (stream->sent.size() == from + 1 && stream->sent[from].op == OP_HailstoneResume) {
		auto ref = hs::resume::DecodeRefused(stream->sent[from].bytes.data(), stream->sent[from].bytes.size());
		refused8 = ref && ref->fields.reason == HAILSTONE_RESUME_REFUSED_UNKNOWN_FORMAT;
	}
	RunTest("Request > unknown kind refused with reason 8", true, refused8);

	// --- the idle exit: AFK return's scope ---
	from = stream->sent.size();
	RunTest("Idle exit > resync sent", true, HsResync::IdleExit(p));
	s = Read(stream->sent, from);
	RunTest("Idle exit > reason AFK return", (int) HAILSTONE_RESYNC_REASON_AFK, (int) s.begin.reason);
	RunTest("Idle exit > spawns, objects, xtarget", (int) (HAILSTONE_RESYNC_SCOPE_SPAWNS | HAILSTONE_RESYNC_SCOPE_OBJECTS | HAILSTONE_RESYNC_SCOPE_XTARGET), (int) s.begin.scope);

	// --- C5-7: asking while idle ---
	// The near NPC moves; an idle client is sent no movement (MobMovementManager skips it), so a bracket sent to a
	// still-idle client must lift the filter or its position walk carries nothing for it. Reason 1 (the player is back)
	// ends idle before the bracket; reason 3 keeps the client idle and lifts the filter for the bracket only. The
	// interval is set to 0 so the asks are not rate limited.
	{
		const int interval_was = RuleI(Zone, ResumeRequestMinIntervalS);
		RuleManager::Instance()->SetRule("Zone:ResumeRequestMinIntervalS", "0");
		const auto moves_inside = [&](const auto& sum) {
			int n = 0;
			for (int i = sum.begin_at + 1; sum.begin_at >= 0 && i < sum.end_at; ++i) {
				if (stream->sent[i].op == OP_ClientUpdate) {
					PlayerPositionUpdateServer_Struct pu;
					memcpy(&pu, stream->sent[i].bytes.data(), std::min(sizeof(pu), stream->sent[i].bytes.size()));
					n += pu.spawn_id == near_npc->GetID() ? 1 : 0;
				}
			}
			return n;
		};
		const auto said = [&](size_t since, const std::string& text) {
			for (size_t i = since; i < stream->sent.size(); ++i) {
				const auto& b = stream->sent[i].bytes;
				if (std::search(b.begin(), b.end(), text.begin(), text.end()) != b.end()) {
					return true;
				}
			}
			return false;
		};
		// Reason 1: the player is back.
		p->SetIdleForTest(true); // first, so the move's own update is held back as it would be for an idle player
		near_npc->GMMove(near_npc->GetX() + 25.0f, near_npc->GetY() + 5.0f, near_npc->GetZ(), near_npc->GetHeading());
		from = stream->sent.size();
		Client::ResyncResult idle_ask;
		RunTest("Idle ask (1) > sent", true, p->AskResync(HAILSTONE_RESUME_ASK_MINIMIZED, &idle_ask) == Client::ResyncAsk::Sent);
		s = Read(stream->sent, from);
		RunTest("Idle ask (1) > the moved NPC's position is inside the bracket", true, moves_inside(s) >= 1);
		RunTest("Idle ask (1) > idle ended (NPC movement flows again)", false, p->IsIdle());
		RunTest("Idle ask (1) > told \"You are no longer idle.\"", true, said(from, "You are no longer idle."));
		// Reason 2 too.
		p->SetIdleForTest(true);
		RunTest("Idle ask (2) > sent", true, p->AskResync(HAILSTONE_RESUME_ASK_STALLED) == Client::ResyncAsk::Sent);
		RunTest("Idle ask (2) > idle ended", false, p->IsIdle());
		// Reason 3: not a sign the player is back; the bracket alone lifts the filter.
		p->SetIdleForTest(true);
		near_npc->GMMove(near_npc->GetX() - 25.0f, near_npc->GetY() - 5.0f, near_npc->GetZ(), near_npc->GetHeading());
		from = stream->sent.size();
		RunTest("Idle ask (3) > sent", true, p->AskResync(HAILSTONE_RESUME_ASK_INCONSISTENT) == Client::ResyncAsk::Sent);
		s = Read(stream->sent, from);
		RunTest("Idle ask (3) > the moved NPC's position is inside the bracket (filter lifted)", true, moves_inside(s) >= 1);
		RunTest("Idle ask (3) > still idle afterwards", true, p->IsIdle());
		RunTest("Idle ask (3) > no \"no longer idle\" message", false, said(from, "You are no longer idle."));
		// An unknown reason is answered all the same (a newer client may add one), and leaves idle alone.
		from = stream->sent.size();
		RunTest("Unknown reason > answered", true, p->AskResync(77) == Client::ResyncAsk::Sent);
		s = Read(stream->sent, from);
		RunTest("Unknown reason > reason client asked", (int) HAILSTONE_RESYNC_REASON_CLIENT, (int) s.begin.reason);
		RunTest("Unknown reason > still idle", true, p->IsIdle());
		p->SetIdleForTest(false);
		RuleManager::Instance()->SetRule("Zone:ResumeRequestMinIntervalS", std::to_string(interval_was));
	}

	// --- C5-7: the AFK return hook for the performance work's interest filter ---
	from = stream->sent.size();
	RunTest("AFK return (interest filter) > resync sent", true, HsResync::AfkReturn(p, HsResync::AfkReturnFrom::InterestFilter));
	s = Read(stream->sent, from);
	RunTest("AFK return > reason AFK return", (int) HAILSTONE_RESYNC_REASON_AFK, (int) s.begin.reason);
	RunTest("AFK return > the same-session scope", 0x45, (int) s.begin.scope);
	RunTest("AFK return > null client", false, HsResync::AfkReturn(nullptr, HsResync::AfkReturnFrom::InterestFilter));

	// --- without bit 3: nothing, and the idle exit leaves it to the stock position sync ---
	p->SetHailstoneCapsForTest(0);
	from = stream->sent.size();
	auto none = p->SendResync(HAILSTONE_RESYNC_REASON_GM, HAILSTONE_RESYNC_SCOPE_ALL);
	RunTest("No bit 3 > refused", true, none.refusal == hs::resume::ResyncRefusal::NoCapability);
	RunTest("No bit 3 > idle exit sends no resync", false, HsResync::IdleExit(p));
	RunTest("No bit 3 > AFK return sends no resync", false, HsResync::AfkReturn(p, HsResync::AfkReturnFrom::InterestFilter));
	RunTest("No bit 3 > ask dropped", true, p->AskResync(1) == Client::ResyncAsk::NoCapability);
	HsResync::HandleRequest(p, &packet);
	RunTest("No bit 3 > nothing sent at all", (int) from, (int) stream->sent.size());

	// --- a client that is not connected ---
	auto loose = new Client(); // a mock, never processed: not CLIENT_CONNECTED, no stream
	loose->SetHailstoneCapsForTest(HAILSTONE_CAP_RESUME);
	auto r_loose = loose->SendResync(HAILSTONE_RESYNC_REASON_GM, HAILSTONE_RESYNC_SCOPE_SPAWNS);
	RunTest("Not connected > refused", true, r_loose.refusal == hs::resume::ResyncRefusal::NotConnected);

	std::cout << "\n===========================================\n";
	std::cout << "All Client Resync Tests Completed!\n";
	std::cout << "===========================================\n";
	std::exit(0); // the clients are not processed or saved: none has character data
}
