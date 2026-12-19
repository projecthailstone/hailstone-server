#include "zone/hailstone_zone_links.h"

#include "common/content/world_content_service.h"
#include "common/eqemu_logsys.h"
#include "common/hailstone/zone_links.h"
#include "common/hailstone_protocol.h"
#include "common/rulesys.h"
#include "common/strings.h"
#include "common/timer.h"
#include "zone/client.h"
#include "zone/entity.h"
#include "zone/zone_content_feed.h"
#include "zone/zonedb.h"

#include <optional>
#include <string>
#include <vector>

#include "zone/zone_globals.h"

namespace HsZoneLinks {

namespace {

thread_local hs::zonelinks::Cache g_cache;
thread_local int                  g_built_expansion = -2; // Expansion:CurrentExpansion the cache was built with
thread_local uint32               g_next_look_ms    = 0;     // a stale answer nobody here gets pushed: the client list is looked
                                                // at again from this time (once a second), not on every tick
thread_local bool                 g_unanswered      = false; // a request came before any good build (its queries failed)
constexpr uint32     kLookMs           = 1000;

ContentFlags ReadFlags(MySQLRequestRow& row, int at)
{
	ContentFlags f{-1, -1, "", ""};
	f.min_expansion          = static_cast<int16>(row[at] ? Strings::ToInt(row[at], -1) : -1);
	f.max_expansion          = static_cast<int16>(row[at + 1] ? Strings::ToInt(row[at + 1], -1) : -1);
	f.content_flags          = row[at + 2] ? row[at + 2] : "";
	f.content_flags_disabled = row[at + 3] ? row[at + 3] : "";
	return f;
}

// hailstone.lua's two queries (version-0 zones; version 0 or -1 zone points with a target), on the content
// database, and the pure filter with a local content service: this zone's flags (as its event scheduler may have
// set them in memory) and the expansion rule. The global content service is not touched. Nothing when a query
// failed: a partial list is not an answer.
std::optional<std::string> Build()
{
	std::vector<hs::zonelinks::ZoneRow> zones;
	auto zr = content_db.QueryDatabase(
		"SELECT `zoneidnumber`, `min_expansion`, `max_expansion`, `content_flags`, `content_flags_disabled` "
		"FROM `zone` WHERE `version` = 0 AND `zoneidnumber` > 0"
	);
	if (zr.Success()) {
		zones.reserve(zr.RowCount());
		for (auto row : zr) {
			hs::zonelinks::ZoneRow z;
			z.id     = row[0] ? Strings::ToUnsignedInt(row[0]) : 0;
			z.filter = ReadFlags(row, 1);
			zones.push_back(std::move(z));
		}
	}

	std::vector<hs::zonelinks::PointRow> points;
	auto pr = content_db.QueryDatabase(
		"SELECT s.`zoneidnumber`, p.`target_zone_id`, p.`min_expansion`, p.`max_expansion`, p.`content_flags`, "
		"p.`content_flags_disabled` FROM `zone_points` p "
		"JOIN `zone` s ON s.`short_name` = p.`zone` AND s.`version` = 0 "
		"WHERE (p.`version` = 0 OR p.`version` = -1) AND p.`target_zone_id` > 0"
	);
	if (pr.Success()) {
		points.reserve(pr.RowCount());
		for (auto row : pr) {
			hs::zonelinks::PointRow p;
			p.from_zone = row[0] ? Strings::ToUnsignedInt(row[0]) : 0;
			p.to_zone   = row[1] ? Strings::ToUnsignedInt(row[1]) : 0;
			p.filter    = ReadFlags(row, 2);
			points.push_back(std::move(p));
		}
	}

	if (!zr.Success() || !pr.Success()) {
		LogWarning(
			"Zone links: a query failed (zones [{}], zone points [{}]); the last answer is kept, tried again in [{}] s",
			zr.Success() ? "ok" : "failed",
			pr.Success() ? "ok" : "failed",
			hs::zonelinks::kRetryMs / 1000
		);
		return std::nullopt;
	}

	WorldContentService ctx;
	ctx.SetCurrentExpansion(RuleI(Expansion, CurrentExpansion));
	ctx.SetContentFlags(WorldContentService::Instance()->GetContentFlags());
	const auto links = hs::zonelinks::Filter(points, zones, ctx);
	g_built_expansion = RuleI(Expansion, CurrentExpansion);

	LogInfo(
		"Zone links: [{}] links, [{}] zones (of [{}] zone points, [{}] zones) for the map's zone finder",
		links.links.size(),
		links.zones.size(),
		points.size(),
		zones.size()
	);
	return hs::zonelinks::Encode(links);
}

void Send(Client *client, const std::string& bytes)
{
	EQApplicationPacket packet(OP_HsZoneLinks, static_cast<uint32>(bytes.size()));
	memcpy(packet.pBuffer, bytes.data(), bytes.size());
	client->QueuePacket(&packet);
}

} // namespace

void Register()
{
	thread_local static bool registered = false; // the hooks it registers are per zone thread (H5-3b)
	if (registered) {
		return;
	}
	registered = true;
	hs::content::zone::OnDomainChanged(HAILSTONE_CONTENT_DOMAIN_ZONES, [] { MarkStale(); });
}

void MarkStale()
{
	g_cache.MarkStale();
}

namespace {

// Builds a stale answer if the last failure is old enough: whether the cache now holds new bytes.
bool Rebuild(uint32 now)
{
	if (!g_cache.MayBuild(now)) {
		return false;
	}
	auto bytes = Build();
	if (!bytes) {
		g_cache.Failed(now);
		return false;
	}
	return g_cache.Set(std::move(*bytes));
}

std::vector<Client *> SignedUp()
{
	std::vector<Client *> out;
	for (const auto& [id, c] : entity_list.GetClientList()) {
		if (c && c->HsZoneLinksPushes()) {
			out.push_back(c);
		}
	}
	return out;
}

void Push(const std::vector<Client *>& clients)
{
	for (auto c : clients) {
		Send(c, g_cache.Bytes());
	}
	LogInfo("Zone links changed; sent to [{}] Hailstone clients", clients.size());
}

} // namespace

void Process()
{
	if (g_cache.Built() && !g_cache.Stale() && g_built_expansion != RuleI(Expansion, CurrentExpansion)) {
		g_cache.MarkStale(); // a rule set in memory (#rules, the event scheduler) without a reload
	}
	if (!g_cache.Stale() || !RuleB(Zone, HailstoneZoneLinks)) {
		return;
	}
	const uint32 now = Timer::GetCurrentTime();
	if (!g_cache.Built()) {
		// The zone's first answer, built soon after boot whoever is here: what later builds are compared with.
		// Not pushed (a Hailstone client here holds the links another zone gave it, or asks when it opens the map),
		// unless a request came while the queries failed and went unanswered.
		if (Rebuild(now) && g_unanswered) {
			g_unanswered = false;
			Push(SignedUp());
		}
		return;
	}
	if (static_cast<int32>(now - g_next_look_ms) < 0 || !g_cache.MayBuild(now)) {
		return;
	}
	const auto clients = SignedUp();
	if (clients.empty()) {
		g_next_look_ms = now + kLookMs;
		return; // rebuilt by the next request, or when a Hailstone client comes
	}
	if (Rebuild(now)) {
		Push(clients);
	}
}

void SignUp(Client *client)
{
	client->SetHsZoneLinksPushes();
	g_next_look_ms = Timer::GetCurrentTime(); // a stale answer is looked at on the next tick
}

void HandleRequest(Client *client, const EQApplicationPacket *app)
{
	// Counted before anything else, a bad request too: a flood is dropped, logged once a window.
	auto& window = client->HsZoneLinksWindow();
	if (!window.Allow(Timer::GetCurrentTime())) {
		if (window.FirstOver()) {
			LogInfo(
				"[{}] asks for the zone links too often; the rest of [{}] s are dropped",
				client->GetCleanName(),
				hs::zonelinks::kWindowSeconds
			);
		}
		return;
	}
	if (!hs::zonelinks::ValidRequest(app->pBuffer, app->size)) {
		LogInfo("[{}] sent a zone links request of size [{}] without the HSZL magic", client->GetCleanName(), app->size);
		return;
	}
	if (!RuleB(Zone, HailstoneZoneLinks)) {
		return; // off: no answer, as the script's zone_links = 0
	}
	if (g_cache.Stale()) {
		Rebuild(Timer::GetCurrentTime()); // a failure keeps the last good answer
	}
	SignUp(client);
	if (!g_cache.Built()) {
		g_unanswered = true; // no good answer yet (the queries failed): none rather than an empty map; pushed once built
		return;
	}
	Send(client, g_cache.Bytes());
}

} // namespace HsZoneLinks
