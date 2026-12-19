#include "zone/hailstone_resume_offer.h"
#include "zone/zone_copy.h"

#include "common/eq_packet.h"
#include "common/eqemu_logsys.h"
#include "common/hailstone/resume.h"
#include "common/hailstone_protocol.h"
#include "common/hailstone_resume.h"
#include "common/rulesys.h"
#include "zone/client.h"
#include "zone/entity.h"
#include "zone/hailstone_resume_metrics.h"
#include "zone/zone.h"
#include "zone/zone_config.h"
#include "zone/zone_thread.h"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <ctime>
#include <memory>

#include "zone/zone_globals.h"

// Resume offers (docs/server/client-resume.md 2, 4.1, 5 and 6; slice C5-3). See zone/hailstone_resume_offer.h.

namespace {

namespace hr = hs::resume;

constexpr uint64 kKeyCheckMs   = 1000;  // resume.key is looked at (stat) at most this often per zone
constexpr uint64 kKeyLogMs     = 60000; // a missing or broken key is logged at most this often

uint64 NowMs()
{
	return static_cast<uint64>(
		std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count()
	);
}

// The zone's resume key ring: one per zone thread, read again when hs-control rotates the file.
struct Keys {
	std::unique_ptr<hr::KeyRingFile> file;
	uint64                           checked_ms = 0;
	bool                             checked    = false;
	bool                             usable     = false;
	uint64                           logged_ms  = 0;
	bool                             logged     = false;
	uint8                            key_id     = 0; // the current key last seen (a rotation is logged)
};
thread_local Keys        t_keys;
thread_local std::string t_key_override;
thread_local bool        t_addresses_set = false; // SetAddressesForTest
thread_local std::string t_local_address, t_world_address;
thread_local std::string t_settings_warned; // the warning last logged (each new one once)
thread_local bool        t_cap_warned = false;

const hr::KeyRing* Ring(uint64 now_ms)
{
	const std::string path = HsResumeOffer::KeyFile();
	if (!t_keys.file || t_keys.file->Path() != path) {
		t_keys      = Keys{};
		t_keys.file = std::make_unique<hr::KeyRingFile>(path);
	}
	if (!t_keys.checked || now_ms - t_keys.checked_ms >= kKeyCheckMs) {
		std::string error;
		t_keys.usable     = t_keys.file->Refresh(&error);
		t_keys.checked    = true;
		t_keys.checked_ms = now_ms;
		if (!t_keys.usable) {
			if (!t_keys.logged || now_ms - t_keys.logged_ms >= kKeyLogMs) {
				LogError(
					"Resume offers: no usable resume key in [{}]{}{}: no offers are sent (hs-control makes the file)",
					path, error.empty() ? "" : ": ", error
				);
				t_keys.logged    = true;
				t_keys.logged_ms = now_ms;
			}
		}
		else if (t_keys.file->Ring().current && t_keys.file->Ring().current->id != t_keys.key_id) {
			if (t_keys.key_id != 0) {
				LogInfo("Resume offers: resume key [{}] is current now (was [{}])", t_keys.file->Ring().current->id, t_keys.key_id);
			}
			t_keys.key_id = t_keys.file->Ring().current->id;
		}
	}
	return t_keys.usable ? &t_keys.file->Ring() : nullptr;
}

hr::OfferSettings Settings()
{
	auto s = hr::MakeOfferSettings(
		RuleI(Zone, ResumeSilenceMS), RuleI(Zone, ClientLinkdeadMS), RuleI(Zone, ResumeRefreshS),
		RuleI(Zone, ResumeTokenLifetimeS), RuleI(Network, ZoneKeepaliveMS)
	);
	const auto warning = hr::OfferSettingsWarning(s);
	if (!warning.empty() && warning != t_settings_warned) {
		LogWarning("Resume offers: {}", warning);
	}
	t_settings_warned = warning;
	if (s.keepalive_capped && !t_cap_warned) {
		LogWarning(
			"Resume offers: Network:ZoneKeepaliveMS {} is more than half of Zone:ResumeSilenceMS {}: clients with an "
			"offer get a keepalive every {} ms (Hailstorm sets 500)",
			RuleI(Network, ZoneKeepaliveMS), s.silence_ms, s.keepalive_ms
		);
	}
	t_cap_warned = s.keepalive_capped;
	return s;
}

void SendBytes(Client* c, const std::vector<uint8>& bytes)
{
	auto app = new EQApplicationPacket(OP_HailstoneResume, static_cast<uint32>(bytes.size()));
	memcpy(app->pBuffer, bytes.data(), bytes.size());
	c->FastQueuePacket(&app);
}

} // namespace

namespace HsResumeOffer {

const hr::KeyRing* KeyRingNow()
{
	return Ring(NowMs());
}

std::string KeyFile()
{
	if (!t_key_override.empty()) {
		return t_key_override;
	}
	return hr::KeyFileBeside(ZoneConfig::get()->ControlSecretKeyFile);
}

void SetAddressesForTest(bool set, const std::string& local_address, const std::string& world_address)
{
	t_addresses_set = set;
	t_local_address = local_address;
	t_world_address = world_address;
}

void SetKeyFileForTest(const std::string& path)
{
	t_key_override = path;
	t_keys         = Keys{};
}

Result Send(Client* c, hr::OfferWhy why, uint64 now_ms)
{
	Result r;
	auto&  schedule = c->ResumeOffers();
	// A refusal leaves the stream's keepalive as it is. Once a stream has been sent an offer it keeps the short
	// keepalive for the rest of its life, even when World:HailstoneResume is turned off: the client arms silence
	// detection from its newest offer (6, CR3) and nothing tells it to disarm, so with the stock 9 s keepalive an idle
	// client would start resuming after silence_ms. A stream never offered never had it changed.
	const auto not_now = [&](std::string why_not) {
		schedule.Failed(now_ms);
		r.why_not      = std::move(why_not);
		r.keepalive_ms = c->StreamKeepalive();
		return r;
	};

	if (!c->HasHailstoneCap(HAILSTONE_CAP_RESUME)) {
		return not_now("no resume capability (bit 3)");
	}
	if (!RuleB(World, HailstoneResume)) {
		return not_now("World:HailstoneResume is off");
	}
	if (!c->Connected() || c->IsPlaceholder()) {
		return not_now(c->IsPlaceholder() ? "a placeholder (no client attached)" : "not connected");
	}
	if (!schedule.Armed()) {
		if (why != hr::OfferWhy::Accepted) {
			// Only CompleteConnect arms (OnConnected): an offer to a client it has not armed would never be refreshed.
			r.why_not      = "offers not armed (CompleteConnect has not run)";
			r.keepalive_ms = c->StreamKeepalive();
			return r;
		}
		schedule.Arm(); // an accepted resume (C5-4b) puts the client on the refresh cycle from this offer
	}
	const hr::KeyRing* ring = Ring(now_ms);
	if (!ring) {
		return not_now("no resume key");
	}

	const auto settings = Settings();
	auto*              config        = ZoneConfig::get();
	const std::string& local_address = t_addresses_set ? t_local_address : config->LocalAddress;
	const std::string& world_address = t_addresses_set ? t_world_address : config->WorldAddress;
	const auto target = hr::OwnerTarget(c->HailstoneLocal(), local_address, world_address, hs::zone_thread::Port());
	std::vector<hr::Target> targets;
	if (target) {
		targets.push_back(*target);
		if (auto ch = hs::zone_copy_z::Active()) {
			if (auto backup = hr::OwnerTarget(c->HailstoneLocal(), ch->client_local_address,
			                                ch->client_address, ch->client_port)) {
				backup->role = HAILSTONE_RESUME_ROLE_BACKUP;
				targets.push_back(*backup);
			}
		}
	}

	hr::OfferIdentity who;
	who.session      = c->HailstoneSession();
	who.character_id = c->CharacterID();
	who.account_id   = c->AccountID();
	who.zone_id      = zone ? zone->GetZoneID() : 0;
	who.instance_id  = zone ? static_cast<uint16>(zone->GetInstanceID()) : 0;
	who.entity_id    = c->GetID();
	who.caps         = c->HailstoneCaps();
	who.protocol     = c->GetHailstoneProtocol();
	who.issuer       = hs::zone_thread::Port();

	const uint32         now_s = static_cast<uint32>(std::time(nullptr));
	std::vector<uint8>   bytes;
	HailstoneResumeToken token{};
	const uint32         generation = schedule.TakeGeneration(now_s);
	const auto           built      = hr::BuildOffer(who, generation, settings, *ring, now_s, targets, bytes, &token);
	if (built != hr::OfferBuild::Ok) {
		LogError(
			"Resume offer to [{}] ({}) not sent: {} (session [{}], local [{}], local address [{}], address [{}], port [{}])",
			c->GetCleanName(), hr::OfferWhyName(why), hr::OfferBuildName(built), who.session, c->HailstoneLocal() ? 1 : 0,
			local_address, world_address, hs::zone_thread::Port()
		);
		return not_now(hr::OfferBuildName(built));
	}

	SendBytes(c, bytes);
	c->SetStreamKeepalive(settings.keepalive_ms);
	schedule.Sent(now_ms);
	HsResumeMetrics::Get().CountOffer(static_cast<uint8>(why));

	r.sent         = true;
	r.generation   = token.generation;
	r.key_id       = token.key_id;
	r.keepalive_ms = c->StreamKeepalive();
	r.bytes        = bytes.size();
	// Each offer is one line (about one a client every Zone:ResumeRefreshS); the live test reads the cadence from them.
	LogInfo(
		"Resume offer to [{}] ({}): generation [{}] key [{}] expires [{}] target [{}:{}] silence [{}] window [{}] "
		"refresh [{}] keepalive [{}] bytes [{}]",
		c->GetCleanName(), hr::OfferWhyName(why), token.generation, token.key_id, token.expires_at, targets[0].host,
		targets[0].port, settings.silence_ms, settings.window_s, settings.refresh_s, r.keepalive_ms, r.bytes
	);
	return r;
}

Result Send(Client* c, hr::OfferWhy why)
{
	return Send(c, why, NowMs());
}

void OnConnected(Client* c)
{
	if (!c->HasHailstoneCap(HAILSTONE_CAP_RESUME)) {
		return; // stock clients and Hailstone clients without the bit: nothing armed, nothing new
	}
	c->ResumeOffers().Arm();
	Tick(c);
}

void Tick(Client* c, uint64 now_ms)
{
	auto& schedule = c->ResumeOffers();
	if (!schedule.Armed()) {
		return;
	}
	const auto refresh_s = static_cast<uint32>(
		std::clamp<int>(RuleI(Zone, ResumeRefreshS), hr::kRefreshMinS, hr::kRefreshMaxS)
	);
	if (const auto why = schedule.Due(now_ms, refresh_s)) {
		Send(c, *why, now_ms);
	}
}

void Tick(Client* c)
{
	Tick(c, NowMs());
}

int ReofferAll(hr::OfferWhy why)
{
	int asked = 0;
	for (const auto& [id, c] : entity_list.GetClientList()) {
		if (c && c->ResumeOffers().Armed()) {
			c->ResumeOffers().Request(why);
			++asked;
		}
	}
	return asked;
}

} // namespace HsResumeOffer

void Client::SetStreamKeepalive(uint32 ms)
{
	m_stream_keepalive_ms = ms; // AttachStream gives it to the stream a resume attaches (C5-4b)
	if (eqs) {
		eqs->SetKeepaliveDelay(ms);
	}
}

uint32 Client::StreamKeepalive() const
{
	return eqs ? eqs->GetKeepaliveDelay() : 0;
}
