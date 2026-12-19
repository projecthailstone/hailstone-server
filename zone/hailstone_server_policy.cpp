#include "zone/hailstone_server_policy.h"

#include "common/content_feed.h"
#include "common/eqemu_logsys.h"
#include "common/hailstone/client_policy_store.h"
#include "zone/zone_content_feed.h"
#include "zone/zonedb.h"

namespace HsServerPolicy {

namespace {

thread_local hs::policy::ServerPolicy g_policy;
thread_local bool                     g_clean          = false; // matches the journal: nothing to read again
thread_local bool                     g_ever_clean     = false; // a clean read was taken once: a mismatch keeps it from now on
thread_local bool                     g_read_in_notice = false; // the domain-24 hook read during this notice

void Read()
{
	const auto mode = g_ever_clean ? hs::policy::ZonePolicyMode::AfterApply : hs::policy::ZonePolicyMode::Boot;
	auto       r    = hs::policy::LoadZoneServerPolicy(content_db, ZoneContentFeed::Version(), mode);
	if (r.took) {
		g_policy = r.policy;
	}
	g_clean      = r.clean;
	g_ever_clean = g_ever_clean || r.clean;
	if (r.clean) {
		LogInfo("Zone {}", r.message);
	}
	else {
		LogWarning("Zone {}", r.message);
	}
}

} // namespace

void Register()
{
	hs::content::zone::OnDomainChanged(hs::content::kDomainPolicyServer, [] {
		Read();
		g_read_in_notice = true;
	});
	// the first notice (world's boot apply may have committed after this zone read), or one after a mismatch
	hs::content::zone::OnVersion([] {
		const bool read_now = g_read_in_notice;
		g_read_in_notice    = false;
		if (!read_now && !g_clean) {
			Read();
		}
	});
	Read();
}

const hs::policy::ServerPolicy& Get()
{
	return g_policy;
}

} // namespace HsServerPolicy
