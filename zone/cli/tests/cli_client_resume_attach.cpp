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

// client_resume_attach_test (docs/server/client-resume.md 7.3 cases A1 and A2, 7.4 and 7.5; slice C5-4b), on a real
// zone:
//   - the held lost-link branch: a client with bit 3, an offer and a play session whose stream dies is held (not
//     disconnected: still CLIENT_CONNECTED, link dead to others, the LD AI on, the link-dead timer for the window, on a
//     buffer that keeps what the zone sends it); without the rule, the bit or an offer it is not (the stock branch
//     runs; zoning and logging out are hs::resume::DecideHold's unit test);
//   - case A2: the hello's stream attaches; the burst is `accepted` (same host, the entity id, the resync id that
//     follows), the buffered packets, the resync bracket with that id (reason same-host reconnect, every scope), a
//     fresh offer; the hold is undone (not link dead, the LD AI off, the timer cancelled);
//   - case A1: a live client's stream is replaced and the old one closed, with the same burst;
//   - an attach whose case no longer holds is refused and leaves the stream to the caller;
//   - `#resync hold`'s park: the live stream is kept open while held, and closed at the attach;
//   - a hold not yet run out is left alone by ProcessResumeHold;
//   - the new stream keeps the offered client's short keepalive even when no fresh offer follows the attach
//     (World:HailstoneResume off), A2 and A1;
//   - a fear on the held player keeps its AI at the attach (its fade hands control back), and a fear that fades while
//     held does not end the hold (the LD AI stays, no Save and Disconnect);
//   - a hold that runs out: ProcessResumeHold runs once, ends the hold, closes a parked stream and triggers the
//     link-dead timer (the stock logout follows in Process). OnDisconnect(true) writes the character's ingame flag, so
//     a test seam stands in for it here; the group part runs for real (no group). Process() itself (its save, the
//     stock logout) is reconnect.sh's.
//
//   zone tests:client-resume-attach
//
// Boots qrg as a shell zone (reads the content and player databases as every zone test does; writes nothing to them).
// The rules are set in memory only. The resume key is a file of its own under /tmp.

#include "zone/zone_cli.h"

#include "zone/client.h"
#include "zone/hailstone_resume_metrics.h"
#include "zone/hailstone_resume_offer.h"
#include "zone/zone.h"
#include "zone/zone_thread.h"
#include "common/eqemu_logsys.h"
#include "common/hailstone/resume.h"
#include "common/hailstone/resume_attach.h"
#include "common/hailstone/resume_hello.h"
#include "common/hailstone/resume_offer.h"
#include "common/hailstone/resync.h"
#include "common/hailstone_protocol.h"
#include "common/hailstone_resume.h"
#include "common/net/buffered_stream.h"
#include "common/rulesys.h"
#include "common/spdat.h"
#include "common/timer.h"

#include <cstring>
#include <ctime>
#include <filesystem>
#include <memory>
#include <thread>
#include <uv.h>
#include <vector>

#include "zone/zone_globals.h"

void RunTest(const std::string& test_name, const std::string& expected, const std::string& actual);
void RunTest(const std::string& test_name, bool expected, bool actual);
void RunTest(const std::string& test_name, int expected, int actual);
void SetupZone(std::string zone_short_name, uint32 instance_id);

namespace {

namespace hr = hs::resume;

struct Sent {
	EmuOpcode          op;
	std::vector<uint8> bytes;
};

// What happened to a stream, kept after the stream itself is deleted.
struct Fate {
	bool closed  = false;
	bool deleted = false;
};

// A client's stream: keeps every packet that reaches it; `up` false makes it report a dead link.
class TestStream : public EQStreamInterface {
public:
	std::vector<Sent>     sent;
	bool                  up        = true;
	uint32                keepalive = 0;
	std::shared_ptr<Fate> fate      = std::make_shared<Fate>();

	~TestStream() override { fate->deleted = true; }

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
	void Close() override { fate->closed = true; up = false; }
	void ReleaseFromUse() override {}
	void RemoveData() override {}
	std::string GetRemoteAddr() const override { return "127.0.0.1"; }
	uint32 GetRemoteIP() const override { return 0x0100007f; }
	uint16 GetRemotePort() const override { return 0x581b; }
	bool CheckState(EQStreamState state) override { return state == (up ? ESTABLISHED : CLOSED); }
	std::string Describe() const override { return "test"; }
	EQStreamState GetState() override { return up ? ESTABLISHED : CLOSED; }
	void SetOpcodeManager(OpcodeManager**) override {}
	OpcodeManager* GetOpcodeManager() const override { return nullptr; }
	const EQ::versions::ClientVersion ClientVersion() const override { return EQ::versions::ClientVersion::RoF2; }
	Stats GetStats() const override { return Stats{}; }
	void ResetStats() override {}
	EQStreamManagerInterface* GetManager() const override { return nullptr; }
	void SetKeepaliveDelay(uint32 ms) override { keepalive = ms; }
	uint32 GetKeepaliveDelay() const override { return keepalive; }
	int64 MsSinceLastRecv() const override { return -1; }
};

// The OP_HailstoneResume packets' kinds, in order.
std::vector<uint16> Kinds(const std::vector<Sent>& sent)
{
	std::vector<uint16> out;
	for (const auto& s : sent) {
		if (s.op == OP_HailstoneResume && s.bytes.size() >= 8) {
			uint16 kind = 0;
			std::memcpy(&kind, s.bytes.data() + 6, 2);
			out.push_back(kind);
		}
	}
	return out;
}

size_t IndexOfKind(const std::vector<Sent>& sent, uint16 kind)
{
	for (size_t i = 0; i < sent.size(); ++i) {
		if (sent[i].op == OP_HailstoneResume && sent[i].bytes.size() >= 8) {
			uint16 k = 0;
			std::memcpy(&k, sent[i].bytes.data() + 6, 2);
			if (k == kind) {
				return i;
			}
		}
	}
	return sent.size();
}

hr::HelloDecision ReadyFor(Client* c, hr::HelloCase kase)
{
	hr::HelloDecision d;
	d.verdict   = hr::HelloVerdict::Ready;
	d.kase      = kase;
	d.entity_id = c->GetID();
	return d;
}

// Checks the burst of 7.5 on a new stream: accepted first (same host, the entity id, `resync_id`), the bracket with
// that id after it, an offer after the bracket's end.
void CheckBurst(const std::string& name, Client* c, const TestStream* s, const Client::ResumeAttachResult& a)
{
	RunTest(name + " > attached", true, a.attached);
	RunTest(name + " > accepted first", true, !s->sent.empty() && Kinds(s->sent).size() >= 1 &&
		IndexOfKind(s->sent, HAILSTONE_RESUME_KIND_ACCEPTED) == 0);
	const auto& first = s->sent.empty() ? Sent{} : s->sent[0];
	auto acc = hr::DecodeAccepted(first.bytes.data(), first.bytes.size());
	RunTest(name + " > accepted decodes", true, acc.has_value());
	if (acc) {
		RunTest(name + " > accepted: same host", (int) HAILSTONE_RESUME_ACCEPTED_SAME_HOST, (int) acc->flags);
		RunTest(name + " > accepted: the entity id", (int) c->GetID(), (int) acc->player_id);
		RunTest(name + " > accepted: the resync id that follows", (int) a.resync.resync_id, (int) acc->resync_id);
	}
	RunTest(name + " > the bracket used the id", true, a.resync_id_matched && a.resync.Sent());
	RunTest(name + " > reason same-host reconnect, every scope", (int) HAILSTONE_RESYNC_SCOPE_ALL, (int) a.resync.scope);
	const size_t begin = IndexOfKind(s->sent, HAILSTONE_RESUME_KIND_RESYNC_BEGIN);
	const size_t end   = IndexOfKind(s->sent, HAILSTONE_RESUME_KIND_RESYNC_END);
	RunTest(name + " > begin after accepted", true, begin > 0 && begin < s->sent.size());
	RunTest(name + " > end after begin", true, end > begin && end < s->sent.size());
	size_t offer = s->sent.size();
	for (size_t i = end; i < s->sent.size(); ++i) {
		if (s->sent[i].op == OP_HailstoneResume && hr::DecodeOffer(s->sent[i].bytes.data(), s->sent[i].bytes.size())) {
			offer = i;
			break;
		}
	}
	RunTest(name + " > a fresh offer after the bracket", true, a.offer_sent && offer < s->sent.size());
}

} // namespace

void ZoneCLI::TestClientResumeAttach(int argc, char** argv, argh::parser& cmd, std::string& description)
{
	if (cmd[{"-h", "--help"}]) {
		return;
	}

	SetupZone("qrg", 0);
	Timer::SetCurrentTime();

	std::cout << "===========================================\n";
	std::cout << "> Running Client Resume Attach Tests (C5-4b)...\n";
	std::cout << "===========================================\n\n";

	// --- the zone's resume key, its port and addresses, the rules ---
	const auto dir = std::filesystem::temp_directory_path() / ("hs_resume_attach_test_" + std::to_string(uv_os_getpid()));
	std::filesystem::create_directories(dir);
	const std::string key_path = (dir / "resume.key").string();
	hr::KeyRing       ring;
	std::string       error;
	RunTest("Setup > resume.key made", true, hr::LoadOrCreateKeyRing(key_path, static_cast<uint32>(std::time(nullptr)) - 100, ring, error));
	HsResumeOffer::SetKeyFileForTest(key_path);
	HsResumeOffer::SetAddressesForTest(true, "192.0.2.10", "203.0.113.7");
	hs::zone_thread::SetPort(7031);

	auto* rules = RuleManager::Instance();
	rules->SetRule("World:HailstoneResume", "true");
	rules->SetRule("Zone:ResumeHoldLinkDead", "true");
	rules->SetRule("Zone:ClientLinkdeadMS", "90000");
	rules->SetRule("Network:ZoneKeepaliveMS", "500");

	// a connected client with resume, armed and offered, on a live stream
	auto make = [](uint32 character, uint64 session, uint16 port, TestStream*& live) {
		auto c = Client::MakePlaceholder(EQ::versions::ClientVersion::RoF2, 0x0100007f, port, 0);
		entity_list.AddClient(c);
		live = new TestStream();
		c->AttachStream(live);
		c->SetHailstoneCapsForTest(HAILSTONE_CAP_RESUME);
		c->SetHailstoneSessionForTest(session, true, character);
		c->ResumeOffers().Arm();
		HsResumeOffer::Send(c, hr::OfferWhy::ZoneIn);
		return c;
	};

	TestStream* live = nullptr;
	Client*     c    = make(5151, 0x0aaabbbbccccddddULL, 0x581b, live);
	RunTest("Setup > offered", true, c->ResumeOffers().SentCount() > 0);
	RunTest("Setup > connected on its stream", true, c->Connected() && !c->IsPlaceholder() && !c->IsLD());

	// --- the hold's refusals: the stock branch runs instead ---
	std::string why;
	rules->SetRule("Zone:ResumeHoldLinkDead", "false");
	live->up = false;
	RunTest("Rule off > not held", false, c->HoldLinkDeadForResume(Client::ResumeHoldWhy::StreamDead, &why));
	RunTest("Rule off > why", std::string(hr::HoldRefusalName(hr::HoldRefusal::RuleOff)), why);
	RunTest("Rule off > the stream untouched", true, c->Connection() == live && !live->fate->closed);
	rules->SetRule("Zone:ResumeHoldLinkDead", "true");
	c->SetHailstoneCapsForTest(0);
	RunTest("No bit 3 > not held", false, c->HoldLinkDeadForResume(Client::ResumeHoldWhy::StreamDead, &why));
	RunTest("No bit 3 > why", std::string(hr::HoldRefusalName(hr::HoldRefusal::NoCapability)), why);
	c->SetHailstoneCapsForTest(HAILSTONE_CAP_RESUME);

	// --- held: still connected, link dead to the others, on a buffer ---
	const auto dead_fate = live->fate;
	const auto m0        = HsResumeMetrics::Get(); // C5-8: the counters before the hold
	RunTest("Hold > held", true, c->HoldLinkDeadForResume(Client::ResumeHoldWhy::StreamDead, &why));
	RunTest("Metrics > the hold counted", (int) m0.holds + 1, (int) HsResumeMetrics::Get().holds);
	RunTest("Hold > ResumeHeld", true, c->ResumeHeld());
	RunTest("Hold > still CLIENT_CONNECTED (no OnDisconnect)", true, c->Connected());
	RunTest("Hold > link dead as others see it", true, c->IsLD());
	RunTest("Hold > the LD AI", true, c->IsAIControlled());
	RunTest("Hold > on a buffer", true, c->GetBufferedStream() != nullptr && c->Connection()->CheckState(ESTABLISHED));
	RunTest("Hold > the dead stream closed and deleted", true, dead_fate->closed && dead_fate->deleted);
	RunTest("Hold > the link-dead timer runs", true, c->ProcessResumeHold() == false && c->ResumeHeld());
	RunTest("Hold > a second hold is refused (already buffered)", false, c->HoldLinkDeadForResume(Client::ResumeHoldWhy::StreamDead, &why));

	// what the zone sends meanwhile is kept
	c->Message(Chat::White, "c54b kept for the attach");
	const size_t kept = c->GetBufferedStream()->BufferedPackets();
	RunTest("Hold > a message is buffered", true, kept >= 1);

	// --- A1 is not the case of a held client: refused, the stream stays the caller's ---
	auto wrong = new TestStream();
	auto r_wrong = c->AttachResume(wrong, hr::HelloCase::A1Connected, {});
	RunTest("Wrong case > refused", false, r_wrong.attached);
	RunTest("Wrong case > stream not taken", true, c->Connection() != wrong && !wrong->fate->closed);
	delete wrong;

	// --- case A2: attach, the burst, the hold undone ---
	auto a2 = new TestStream();
	auto d2 = ReadyFor(c, hr::HelloCase::A2Held);
	auto r2 = c->AttachResume(a2, hr::HelloCase::A2Held, [&d2](uint32 id) { return hr::EncodeHelloAnswer(d2, id); });
	CheckBurst("A2", c, a2, r2);
	RunTest("A2 > the buffered packets delivered", true, r2.stream.from_buffer && r2.stream.flushed_packets == kept);
	RunTest("A2 > not held", false, c->ResumeHeld());
	RunTest("A2 > not link dead", false, c->IsLD());
	RunTest("A2 > the LD AI stopped", false, c->IsAIControlled());
	RunTest("A2 > connected on the new stream", true, c->Connected() && c->Connection() == a2 && !c->IsPlaceholder());
	RunTest("A2 > one attach", 1, (int) c->ResumeAttaches());
	{
		// C5-8: the bracket counted with its reason, records and bytes; the silence timed; the accepted offer counted
		const auto& m = HsResumeMetrics::Get();
		RunTest("Metrics > A2's resync counted (reconnect)", (int) m0.resyncs[HAILSTONE_RESYNC_REASON_RECONNECT] + 1,
			(int) m.resyncs[HAILSTONE_RESYNC_REASON_RECONNECT]);
		RunTest("Metrics > A2's resync bytes", true, r2.resync.bytes > 0 && m.resync_bytes == m0.resync_bytes + r2.resync.bytes);
		RunTest("Metrics > A2's records", (int) (m0.resync_records + r2.resync.spawns), (int) m.resync_records);
		RunTest("Metrics > A2's silence timed", (int) m0.silence_to_resync_end.Count() + 1, (int) m.silence_to_resync_end.Count());
		RunTest("Metrics > the accepted offer counted",
			(int) m0.offers[static_cast<uint8>(hr::OfferWhy::Accepted)] + (r2.offer_sent ? 1 : 0),
			(int) m.offers[static_cast<uint8>(hr::OfferWhy::Accepted)]);
		RunTest("Metrics > no hold ran out", (int) m0.holds_ran_out, (int) m.holds_ran_out);
	}

	// --- case A1: a live stream replaced, the old one closed ---
	auto a1 = new TestStream();
	const auto a2_fate = a2->fate;
	auto d1 = ReadyFor(c, hr::HelloCase::A1Connected);
	auto r1 = c->AttachResume(a1, hr::HelloCase::A1Connected, [&d1](uint32 id) { return hr::EncodeHelloAnswer(d1, id); });
	CheckBurst("A1", c, a1, r1);
	RunTest("A1 > not from a buffer", false, r1.stream.from_buffer);
	RunTest("A1 > the old stream closed and deleted", true, a2_fate->closed && a2_fate->deleted);
	RunTest("A1 > the resync id rose", true, r1.resync.resync_id == hr::NextResyncId(r2.resync.resync_id));
	RunTest("A1 > two attaches", 2, (int) c->ResumeAttaches());

	// --- A2 asked of a client that is not held: refused ---
	auto not_held = new TestStream();
	auto r_nh     = c->AttachResume(not_held, hr::HelloCase::A2Held, {});
	RunTest("Not held > refused", false, r_nh.attached);
	RunTest("Not held > stream not taken", true, c->Connection() == a1 && !not_held->fate->closed);
	delete not_held;

	// --- #resync hold: the live stream is parked (kept open), closed at the attach ---
	const auto a1_fate = a1->fate;
	RunTest("Park > held", true, c->HoldLinkDeadForResume(Client::ResumeHoldWhy::Gm, &why));
	RunTest("Park > the live stream kept open", true, !a1_fate->closed && !a1_fate->deleted);
	auto a3 = new TestStream();
	auto d3 = ReadyFor(c, hr::HelloCase::A2Held);
	auto r3 = c->AttachResume(a3, hr::HelloCase::A2Held, [&d3](uint32 id) { return hr::EncodeHelloAnswer(d3, id); });
	CheckBurst("Park attach", c, a3, r3);
	RunTest("Park attach > the parked stream closed and deleted", true, a1_fate->closed && a1_fate->deleted);

	// --- the keepalive follows the client, not the offer: World:HailstoneResume off at the attach ---
	RunTest("Keepalive > the offered stream's", 500, (int) c->StreamKeepalive());
	rules->SetRule("World:HailstoneResume", "false");
	RunTest("Keepalive > held (rule off)", true, c->HoldLinkDeadForResume(Client::ResumeHoldWhy::Gm, &why));
	auto k2 = new TestStream();
	auto dk2 = ReadyFor(c, hr::HelloCase::A2Held);
	auto rk2 = c->AttachResume(k2, hr::HelloCase::A2Held, [&dk2](uint32 id) { return hr::EncodeHelloAnswer(dk2, id); });
	RunTest("Keepalive > A2 attached", true, rk2.attached);
	RunTest("Keepalive > A2: no fresh offer (rule off)", false, rk2.offer_sent);
	RunTest("Keepalive > A2: the new stream has the short keepalive", 500, (int) k2->keepalive);
	auto k1 = new TestStream();
	auto dk1 = ReadyFor(c, hr::HelloCase::A1Connected);
	auto rk1 = c->AttachResume(k1, hr::HelloCase::A1Connected, [&dk1](uint32 id) { return hr::EncodeHelloAnswer(dk1, id); });
	RunTest("Keepalive > A1 attached", true, rk1.attached);
	RunTest("Keepalive > A1: no fresh offer (rule off)", false, rk1.offer_sent);
	RunTest("Keepalive > A1: the new stream has the short keepalive", 500, (int) k1->keepalive);
	rules->SetRule("World:HailstoneResume", "true");

	// --- fear: the attach keeps a fear's AI; a fear that fades while held keeps the hold ---
	int32 fear_spell = -1;
	for (int32 id = 1; id < SPDAT_RECORDS; ++id) {
		if (IsValidSpell(id) && IsEffectInSpell(id, SpellEffect::Fear) && !IsEffectInSpell(id, SpellEffect::Charm) &&
			spells[id].buff_duration > 0) {
			fear_spell = id;
			break;
		}
	}
	RunTest("Fear > a fear spell in the content", true, fear_spell > 0);
	if (fear_spell > 0) {
		rules->SetRule("Combat:EnableFearPathing", "true");
		// feared, then held: the hold's AI_Start finds the fear's AI on
		c->AI_Start(0);
		c->AddBuff(c, fear_spell, 10);
		RunTest("Fear > feared", true, c->FindType(SpellEffect::Fear));
		RunTest("Fear > held", true, c->HoldLinkDeadForResume(Client::ResumeHoldWhy::Gm, &why));
		auto f2 = new TestStream();
		auto df = ReadyFor(c, hr::HelloCase::A2Held);
		auto rf = c->AttachResume(f2, hr::HelloCase::A2Held, [&df](uint32 id) { return hr::EncodeHelloAnswer(df, id); });
		RunTest("Fear > attached", true, rf.attached);
		RunTest("Fear > not held, not link dead", false, c->ResumeHeld() || c->IsLD());
		RunTest("Fear > the fear's AI stays on", true, c->IsAIControlled());
		c->BuffFadeByEffect(SpellEffect::Fear);
		RunTest("Fear > its fade hands control back", false, c->IsAIControlled());
		RunTest("Fear > still connected", true, c->Connected() && c->Connection() == f2);

		// held, then feared, then the fear fades: the hold and its LD AI stay
		RunTest("Fear fade > held", true, c->HoldLinkDeadForResume(Client::ResumeHoldWhy::Gm, &why));
		c->AddBuff(c, fear_spell, 10);
		c->BuffFadeByEffect(SpellEffect::Fear);
		RunTest("Fear fade > still held", true, c->ResumeHeld());
		RunTest("Fear fade > still CLIENT_CONNECTED (no Disconnect)", true, c->Connected());
		RunTest("Fear fade > the LD AI stays on", true, c->IsAIControlled());
		auto f3 = new TestStream();
		auto df3 = ReadyFor(c, hr::HelloCase::A2Held);
		auto rf3 = c->AttachResume(f3, hr::HelloCase::A2Held, [&df3](uint32 id) { return hr::EncodeHelloAnswer(df3, id); });
		RunTest("Fear fade > attached after", true, rf3.attached && !c->IsAIControlled() && !c->IsLD());
	}

	// --- a hold that runs out: the held steps once, the parked stream closed, the stock logout's timer due ---
	rules->SetRule("Zone:ClientLinkdeadMS", "1500");
	TestStream* live4 = nullptr;
	Client*     e     = make(5154, 0x0ddddeeeeffff0000ULL, 0x581e, live4);
	int disconnects = 0;
	e->SetResumeHoldDisconnectForTest([&disconnects]() { ++disconnects; });
	const auto live4_fate = live4->fate;
	RunTest("Run out > held (parked)", true, e->HoldLinkDeadForResume(Client::ResumeHoldWhy::Gm, &why));
	RunTest("Run out > not before the window", false, e->ProcessResumeHold());
	RunTest("Run out > OnDisconnect not yet", 0, disconnects);
	std::this_thread::sleep_for(std::chrono::milliseconds(1700));
	Timer::SetCurrentTime();
	const auto ran_out0 = HsResumeMetrics::Get().holds_ran_out;
	RunTest("Run out > ran", true, e->ProcessResumeHold());
	RunTest("Metrics > the run-out counted", (int) ran_out0 + 1, (int) HsResumeMetrics::Get().holds_ran_out);
	RunTest("Run out > OnDisconnect(true) once", 1, disconnects);
	RunTest("Run out > not held", false, e->ResumeHeld());
	RunTest("Run out > the parked stream closed and deleted", true, live4_fate->closed && live4_fate->deleted);
	RunTest("Run out > the link-dead timer due (the stock logout follows)", true, e->LinkDeadTimerDueForTest());
	RunTest("Run out > runs once", false, e->ProcessResumeHold());
	RunTest("Run out > OnDisconnect(true) still once", 1, disconnects);
	auto late = new TestStream();
	auto r_late = e->AttachResume(late, hr::HelloCase::A2Held, {});
	RunTest("Run out > a late A2 is refused", false, r_late.attached);
	delete late;
	rules->SetRule("Zone:ClientLinkdeadMS", "90000");

	// --- no hold for a client that never had an offer (its client is not armed: the stock branch) ---
	TestStream* live3 = nullptr;
	Client*     n     = Client::MakePlaceholder(EQ::versions::ClientVersion::RoF2, 0x0100007f, 0x581d, 0);
	entity_list.AddClient(n);
	live3 = new TestStream();
	n->AttachStream(live3);
	n->SetHailstoneCapsForTest(HAILSTONE_CAP_RESUME);
	n->SetHailstoneSessionForTest(0x0cccddddeeeeffffULL, true, 5153);
	live3->up = false;
	RunTest("Not offered > not held", false, n->HoldLinkDeadForResume(Client::ResumeHoldWhy::StreamDead, &why));
	RunTest("Not offered > why", std::string(hr::HoldRefusalName(hr::HoldRefusal::NotOffered)), why);

	HsResumeOffer::SetKeyFileForTest("");
	HsResumeOffer::SetAddressesForTest(false);
	std::filesystem::remove_all(dir);

	std::cout << "\n===========================================\n";
	std::cout << "All Client Resume Attach Tests Completed!\n";
	std::cout << "===========================================\n";
	std::exit(0); // the clients are not processed or saved: none has character data
}
