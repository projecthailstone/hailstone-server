#include "zone/hailstone_session.h"

#include "common/content_feed.h"
#include "common/data_bucket.h"
#include "common/eqemu_logsys.h"
#include "common/hailstone/client_policy_store.h"
#include "common/hailstone/server_management.h"
#include "common/hailstone/settings.h"
#include "common/hailstone_protocol.h"
#include "common/rulesys.h"
#include "common/timer.h"
#include "zone/client.h"
#include "zone/entity.h"
#include "zone/zone_content_feed.h"
#include "zone/zonedb.h"

#include "zone/zone_globals.h"

namespace HsSession {

namespace {

thread_local std::optional<int> g_min_status      = hs::management::kDefaultMinStatus;
thread_local bool               g_read_ok         = false; // the last read worked: a failed one is tried again at the next notice
thread_local bool               g_version_seen    = false; // the first version notice came (world's boot apply is in)
thread_local bool               g_read_in_notice  = false; // the domain-6 hook read during this notice

// Reads [management] min_status again; true when it changed.
bool Read()
{
	std::vector<hs::policy::Entry> entries;
	std::string                    error;
	bool                           missing = false;
	const auto                     before  = g_min_status;
	if (!hs::policy::ReadTable(content_db, entries, error, &missing)) {
		if (g_read_ok || before) {
			LogWarning("Hailstone session: hs_client_policy could not be read ({}); Server Management is offered to nobody", error);
		}
		g_read_ok = false;
		g_min_status.reset();
		return before != g_min_status;
	}
	g_read_ok    = true;
	g_min_status = hs::management::MinStatus(entries);
	if (g_min_status != before) {
		if (g_min_status) {
			LogInfo("Hailstone session: Server Management is offered from account status [{}]", *g_min_status);
		}
		else {
			LogWarning("Hailstone session: [management] min_status is not a status from 1 to 32767; Server Management is offered to nobody");
		}
	}
	return g_min_status != before;
}

} // namespace

void Register()
{
	hs::content::zone::OnDomainChanged(hs::content::kDomainPolicy, [] {
		Read();
		g_read_in_notice = true;
		SendAll();
	});
	// As HsServerPolicy: world's boot apply may commit after this zone's boot read, and the first version notice names
	// no domain, so it is read again then (and after a failed read); the bit is sent again only when it moved.
	hs::content::zone::OnVersion([] {
		const bool read_now = g_read_in_notice;
		const bool first    = !g_version_seen;
		g_read_in_notice    = false;
		g_version_seen      = true;
		if (!read_now && (first || !g_read_ok) && Read()) {
			SendAll();
		}
	});
	Read();
}

bool Answers()
{
	// per zone thread (H5-3b)
	thread_local static double enabled   = hs::settings::kEnabledDefault;
	thread_local static bool   read_once = false;
	thread_local static uint32 read_at   = 0;
	const uint32  now       = Timer::GetCurrentTime();
	if (!read_once || now - read_at >= hs::settings::kSwitchesRefreshSeconds * 1000) {
		enabled   = hs::settings::BucketNumber(DataBucket::GetData(&database, "hailstone:enabled"), hs::settings::kEnabledDefault);
		read_once = true;
		read_at   = now;
	}
	return hs::settings::Answers(enabled);
}

std::optional<int> MinStatus()
{
	return g_min_status;
}

uint32 FlagsFor(Client *client)
{
	return hs::settings::Flags(
		RuleB(World, HailstoneGroupVitals),
		client && hs::settings::OffersManagement(client->Admin(), g_min_status)
	);
}

bool Send(Client *client)
{
	if (!client || !client->HasHailstoneCap(HAILSTONE_CAP_POLICY) || !Answers()) {
		return false;
	}
	const auto bytes = hs::settings::EncodeSession(FlagsFor(client), hs::settings::ClampStatus(client->Admin()));
	EQApplicationPacket packet(OP_HailstoneSession, static_cast<uint32>(bytes.size()));
	memcpy(packet.pBuffer, bytes.data(), bytes.size());
	client->QueuePacket(&packet);
	return true;
}

void SendAll()
{
	size_t sent = 0;
	for (auto &[id, client] : entity_list.GetClientList()) {
		sent += Send(client) ? 1 : 0;
	}
	if (sent) {
		LogInfo("Hailstone session: sent to [{}] clients", sent);
	}
}

} // namespace HsSession
