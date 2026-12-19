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

// client_resume_offer_test (docs/server/client-resume.md 2, 4.1 and 6, slice C5-3): resume offers on a real zone.
// A client without bit 3 is never armed and gets nothing; a placeholder gets no offer; at the zone-in a client with
// bit 3 gets one offer whose token verifies with the zone's resume.key and names its session, character, zone, entity
// and caps; its stream's keepalive becomes Network:ZoneKeepaliveMS (capped at half the silence); nothing more until the
// refresh, then one with a higher generation; a rotated resume.key signs the next offer with the new key; "#resync
// offer all" (a backup change) makes one due at once; World:HailstoneResume turned off stops the offers and keeps the
// short keepalive (the client still holds its offer); a client CompleteConnect has not armed gets no gm offer, and an
// accepted offer arms it.
//
//   zone tests:client-resume-offer
//
// Boots qrg as a shell zone (reads the content and player databases as every zone test does; writes nothing to them).
// The rules are set in memory only. The resume key is a file of its own under /tmp.

#include "zone/zone_cli.h"

#include "zone/client.h"
#include "zone/hailstone_resume_offer.h"
#include "zone/zone.h"
#include "zone/zone_thread.h"
#include "common/eqemu_logsys.h"
#include "common/hailstone/resume.h"
#include "common/hailstone/resume_offer.h"
#include "common/hailstone_protocol.h"
#include "common/hailstone_resume.h"
#include "common/rulesys.h"
#include "common/timer.h"

#include <cstring>
#include <ctime>
#include <filesystem>
#include <uv.h>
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

// The client's stream: keeps every packet that reaches it and the keepalive delay the zone gives it.
class KeepingStream : public EQStreamInterface {
public:
	std::vector<Sent> sent;
	uint32            keepalive = 0;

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
	void Close() override {}
	void ReleaseFromUse() override {}
	void RemoveData() override {}
	std::string GetRemoteAddr() const override { return "127.0.0.1"; }
	uint32 GetRemoteIP() const override { return 0x0100007f; }
	uint16 GetRemotePort() const override { return 0x581b; }
	bool CheckState(EQStreamState state) override { return state == ESTABLISHED; }
	std::string Describe() const override { return "keeping"; }
	EQStreamState GetState() override { return ESTABLISHED; }
	void SetOpcodeManager(OpcodeManager**) override {}
	OpcodeManager* GetOpcodeManager() const override { return nullptr; }
	const EQ::versions::ClientVersion ClientVersion() const override { return EQ::versions::ClientVersion::RoF2; }
	Stats GetStats() const override { return Stats{}; }
	void ResetStats() override {}
	EQStreamManagerInterface* GetManager() const override { return nullptr; }
	void SetKeepaliveDelay(uint32 ms) override { keepalive = ms; }
	uint32 GetKeepaliveDelay() const override { return keepalive; }
};

// The offers among the packets from `from` on.
std::vector<hs::resume::Offer> Offers(const std::vector<Sent>& sent, size_t from)
{
	std::vector<hs::resume::Offer> out;
	for (size_t i = from; i < sent.size(); ++i) {
		if (sent[i].op != OP_HailstoneResume) {
			continue;
		}
		if (auto o = hs::resume::DecodeOffer(sent[i].bytes.data(), sent[i].bytes.size())) {
			out.push_back(*o);
		}
	}
	return out;
}

int ResumePackets(const std::vector<Sent>& sent, size_t from)
{
	int n = 0;
	for (size_t i = from; i < sent.size(); ++i) {
		n += sent[i].op == OP_HailstoneResume ? 1 : 0;
	}
	return n;
}

} // namespace

void ZoneCLI::TestClientResumeOffer(int argc, char** argv, argh::parser& cmd, std::string& description)
{
	if (cmd[{"-h", "--help"}]) {
		return;
	}

	SetupZone("qrg", 0);
	Timer::SetCurrentTime();
	namespace hr = hs::resume;
	using hr::OfferWhy;

	std::cout << "===========================================\n";
	std::cout << "> Running Client Resume Offer Tests (C5-3)...\n";
	std::cout << "===========================================\n\n";

	// --- the zone's resume key, its port and addresses, the rules ---
	const auto dir = std::filesystem::temp_directory_path() / ("hs_resume_offer_test_" + std::to_string(uv_os_getpid()));
	std::filesystem::create_directories(dir);
	const std::string key_path = (dir / "resume.key").string();
	const uint32      now_s    = static_cast<uint32>(std::time(nullptr));
	hr::KeyRing       ring;
	std::string       error;
	RunTest("Setup > resume.key made", true, hr::LoadOrCreateKeyRing(key_path, now_s - 100, ring, error));
	HsResumeOffer::SetKeyFileForTest(key_path);
	HsResumeOffer::SetAddressesForTest(true, "192.0.2.10", "203.0.113.7");
	hs::zone_thread::SetPort(7031);

	auto* rules = RuleManager::Instance();
	rules->SetRule("World:HailstoneResume", "true");
	rules->SetRule("Network:ZoneKeepaliveMS", "500");
	rules->SetRule("Zone:ResumeSilenceMS", "2000");
	rules->SetRule("Zone:ResumeRefreshS", "30");
	rules->SetRule("Zone:ResumeTokenLifetimeS", "120");
	rules->SetRule("Zone:ClientLinkdeadMS", "90000");

	// --- a client without bit 3: never armed, nothing sent, the stock keepalive ---
	auto plain        = Client::MakePlaceholder(EQ::versions::ClientVersion::RoF2, 0x0100007f, 0x581c, 0);
	auto plain_stream = new KeepingStream();
	RunTest("Setup > plain client attached", true, plain->AttachStream(plain_stream).attached);
	plain->SetHailstoneSessionForTest(0x1111222233334444ULL, true, 901);
	HsResumeOffer::OnConnected(plain);
	HsResumeOffer::Tick(plain, 1000000);
	RunTest("No bit 3 > not armed", false, plain->ResumeOffers().Armed());
	RunTest("No bit 3 > no OP_HailstoneResume", 0, ResumePackets(plain_stream->sent, 0));
	RunTest("No bit 3 > the stream manager's keepalive", 0, (int) plain_stream->keepalive);

	// --- a placeholder with bit 3: no offer before its client attaches ---
	auto p = Client::MakePlaceholder(EQ::versions::ClientVersion::RoF2, 0x0100007f, 0x581b, 0);
	entity_list.AddClient(p);
	p->SetHailstoneCapsForTest(HAILSTONE_CAP_RESUME | HAILSTONE_CAP_POLICY);
	p->SetHailstoneSessionForTest(0x0123456789abcdefULL, true, 4242);
	const auto r_ph = HsResumeOffer::Send(p, OfferWhy::Gm, 1000);
	RunTest("Placeholder > no offer", false, r_ph.sent);
	RunTest("Placeholder > why", std::string("a placeholder (no client attached)"), r_ph.why_not);

	auto stream = new KeepingStream();
	RunTest("Setup > attached", true, p->AttachStream(stream).attached);

	// --- not armed (CompleteConnect has not run): no gm offer, the stock keepalive ---
	const auto r_na = HsResumeOffer::Send(p, OfferWhy::Gm, 2000);
	RunTest("Not armed > no gm offer", false, r_na.sent);
	RunTest("Not armed > why", std::string("offers not armed (CompleteConnect has not run)"), r_na.why_not);
	RunTest("Not armed > nothing sent", 0, ResumePackets(stream->sent, 0));
	RunTest("Not armed > the stream manager's keepalive", 0, (int) stream->keepalive);
	RunTest("Not armed > still not armed", false, p->ResumeOffers().Armed());

	// --- zone-in: one offer, a token that verifies, the keepalive ---
	uint64 t = 10000000;
	size_t from = stream->sent.size();
	p->ResumeOffers().Arm();
	HsResumeOffer::Tick(p, t);
	auto offers = Offers(stream->sent, from);
	RunTest("Zone-in > one offer", 1, (int) offers.size());
	if (offers.size() != 1) {
		std::exit(1);
	}
	const auto& o = offers[0];
	RunTest("Zone-in > silence", 2000, (int) o.fields.silence_ms);
	RunTest("Zone-in > window", 90, (int) o.fields.window_s);
	RunTest("Zone-in > refresh", 30, (int) o.fields.refresh_s);
	RunTest("Zone-in > one target", 1, (int) o.targets.size());
	RunTest("Zone-in > owner, the local address (local client)", std::string("192.0.2.10"), o.targets[0].host);
	RunTest("Zone-in > the zone's port", 7031, (int) o.targets[0].port);
	RunTest("Zone-in > role owner", (int) HAILSTONE_RESUME_ROLE_OWNER, (int) o.targets[0].role);

	HailstoneResumeToken tok{};
	const auto st = hr::VerifyToken(o.fields.token, sizeof(o.fields.token), ring, static_cast<uint32>(std::time(nullptr)), &tok);
	RunTest("Token > verifies with resume.key", std::string("ok"), std::string(hr::TokenStatusName(st)));
	RunTest("Token > session", true, tok.session == 0x0123456789abcdefULL);
	RunTest("Token > character", 4242, (int) tok.character_id);
	RunTest("Token > zone", (int) zone->GetZoneID(), (int) tok.zone_id);
	RunTest("Token > entity", (int) p->GetID(), (int) tok.entity_id);
	RunTest("Token > caps", (int) (HAILSTONE_CAP_RESUME | HAILSTONE_CAP_POLICY), (int) tok.caps);
	RunTest("Token > lifetime 120 s", 120, (int) (tok.expires_at - tok.issued_at));
	RunTest("Token > generation seeded from the clock", true, tok.generation >= now_s);
	RunTest("Token > issuer is the zone's port", 7031, (int) tok.issuer);
	RunTest("Keepalive > Network:ZoneKeepaliveMS", 500, (int) stream->keepalive);
	RunTest("Keepalive > the client reads it back", 500, (int) p->StreamKeepalive());

	// --- nothing more until the refresh; then a higher generation ---
	from = stream->sent.size();
	HsResumeOffer::Tick(p, t + 29999);
	RunTest("Refresh > nothing at 29.999 s", 0, ResumePackets(stream->sent, from));
	HsResumeOffer::Tick(p, t + 30000);
	auto refreshed = Offers(stream->sent, from);
	RunTest("Refresh > one offer at 30 s", 1, (int) refreshed.size());
	HailstoneResumeToken tok2{};
	if (!refreshed.empty()) {
		hr::VerifyToken(refreshed[0].fields.token, 96, ring, static_cast<uint32>(std::time(nullptr)), &tok2);
	}
	RunTest("Refresh > generation rises", true, tok2.generation > tok.generation);

	// --- a rotated resume.key: the next offer is signed with the new key ---
	auto rotated = hr::Rotated(ring, now_s);
	RunTest("Key reload > rotated file saved", true, hr::SaveKeyRing(key_path, rotated, error));
	from = stream->sent.size();
	const auto r_gm = HsResumeOffer::Send(p, OfferWhy::Gm, t + 32000);
	RunTest("Key reload > sent", true, r_gm.sent);
	RunTest("Key reload > the new key's id", (int) rotated.current->id, (int) r_gm.key_id);
	auto gm = Offers(stream->sent, from);
	HailstoneResumeToken tok3{};
	const auto st3 = gm.empty() ? hr::TokenStatus::BadSize
		: hr::VerifyToken(gm[0].fields.token, 96, rotated, static_cast<uint32>(std::time(nullptr)), &tok3);
	RunTest("Key reload > verifies with the new ring", std::string("ok"), std::string(hr::TokenStatusName(st3)));

	// --- a backup change: due at once, for every armed client ---
	from = stream->sent.size();
	RunTest("Backup change > one armed client asked", 1, HsResumeOffer::ReofferAll(OfferWhy::BackupChanged));
	HsResumeOffer::Tick(p, t + 32001);
	RunTest("Backup change > an offer at once", 1, (int) Offers(stream->sent, from).size());

	// --- a public client gets the public address ---
	p->SetHailstoneSessionForTest(0x0123456789abcdefULL, false, 4242);
	from = stream->sent.size();
	HsResumeOffer::Send(p, OfferWhy::Gm, t + 33000);
	auto pub = Offers(stream->sent, from);
	RunTest("Public client > the public address", std::string("203.0.113.7"), pub.empty() ? std::string() : pub[0].targets[0].host);

	// --- the keepalive is capped at half the silence ---
	rules->SetRule("Network:ZoneKeepaliveMS", "9000");
	HsResumeOffer::Send(p, OfferWhy::Gm, t + 34000);
	RunTest("Keepalive > 9000 capped at half of 2000", 1000, (int) stream->keepalive);
	rules->SetRule("Network:ZoneKeepaliveMS", "500");
	HsResumeOffer::Send(p, OfferWhy::Gm, t + 34500);
	RunTest("Keepalive > 500 again with the next offer", 500, (int) stream->keepalive);

	// --- no session: no offer (a client world did not name) ---
	p->SetHailstoneSessionForTest(0, true, 4242);
	const auto r_ns = HsResumeOffer::Send(p, OfferWhy::Gm, t + 35000);
	RunTest("No session > not sent", false, r_ns.sent);
	p->SetHailstoneSessionForTest(0x0123456789abcdefULL, true, 4242);

	// --- World:HailstoneResume off: no offers, the keepalive goes back ---
	rules->SetRule("World:HailstoneResume", "false");
	from = stream->sent.size();
	HsResumeOffer::Tick(p, t + 100000);
	RunTest("Rule off > no offer", 0, ResumePackets(stream->sent, from));
	RunTest("Rule off > the short keepalive stays (the client holds an offer)", 500, (int) stream->keepalive);
	HsResumeOffer::Tick(p, t + 100000 + hr::kOfferRetryMs);
	RunTest("Rule off > still no offer at the retry", 0, ResumePackets(stream->sent, from));
	RunTest("Rule off > the short keepalive still stays", 500, (int) stream->keepalive);
	rules->SetRule("World:HailstoneResume", "true");
	HsResumeOffer::Tick(p, t + 100000 + 2 * hr::kOfferRetryMs);
	RunTest("Rule on again > offers again", 1, (int) Offers(stream->sent, from).size());
	RunTest("Rule on again > keepalive again", 500, (int) stream->keepalive);

	// --- an accepted resume (C5-4b) on a client not armed: the offer arms it ---
	auto q        = Client::MakePlaceholder(EQ::versions::ClientVersion::RoF2, 0x0100007f, 0x581d, 0);
	auto q_stream = new KeepingStream();
	RunTest("Setup > accepted client attached", true, q->AttachStream(q_stream).attached);
	q->SetHailstoneCapsForTest(HAILSTONE_CAP_RESUME);
	q->SetHailstoneSessionForTest(0x5555666677778888ULL, true, 4343);
	const auto r_acc = HsResumeOffer::Send(q, OfferWhy::Accepted, t + 200000);
	RunTest("Accepted > sent", true, r_acc.sent);
	RunTest("Accepted > armed", true, q->ResumeOffers().Armed());
	RunTest("Accepted > the short keepalive", 500, (int) q_stream->keepalive);
	RunTest("Accepted > no second offer at once", false, q->ResumeOffers().Due(t + 200001, 30).has_value());
	RunTest("Accepted > refresh due 30 s later", true, q->ResumeOffers().Due(t + 230000, 30).has_value());

	HsResumeOffer::SetKeyFileForTest("");
	HsResumeOffer::SetAddressesForTest(false);
	std::filesystem::remove_all(dir);

	std::cout << "\n===========================================\n";
	std::cout << "All Client Resume Offer Tests Completed!\n";
	std::cout << "===========================================\n";
	std::exit(0); // the clients are not processed or saved: none has character data
}
