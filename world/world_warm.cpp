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
#include "world/world_warm.h"

#include "common/eqemu_config.h"
#include "common/eqemu_logsys.h"
#include "common/hs_world_warm.h"
#include "common/rulesys.h"
#include "common/strings.h"
#include "common/timer.h"
#include "world/clientlist.h"
#include "world/worlddb.h"

#include "fmt/format.h"

#include <cstdlib>
#include <optional>
#include <string>

namespace WorldWarm {

namespace {

namespace warm = hs::warm;

bool                 g_cold_arg = false;
bool                 g_warm     = false;
bool                 g_clear_merchant_temp = false;
warm::ClearsSchedule g_clears;
warm::DbWatch        g_watch;
uint64_t             g_next_probe        = 0;
uint64_t             g_next_housekeeping = 0;

constexpr uint64_t kProbeMs = 5000;

bool LeasesOff()
{
	return hs::lease::ModeFromRule(RuleI(Hailstorm, LeaseMode)) == hs::lease::Mode::Off;
}

uint64_t NowMs()
{
	return Timer::GetCurrentTime();
}

const hs::lease::Settings& Cluster()
{
	return EQEmuConfig::get()->ClusterLease;
}

std::optional<uint64_t> Count(const std::string& sql)
{
	auto r = database.QueryDatabase(sql);
	if (!r.Success() || r.RowCount() != 1) {
		return std::nullopt;
	}
	auto row = r.begin();
	return row[0] ? std::strtoull(row[0], nullptr, 10) : 0;
}

// The statements in one strict transaction; each one's rows affected. False (rolled back) when any failed.
bool RunInTransaction(const std::vector<std::string>& sql, std::vector<uint64_t>& affected)
{
	affected.clear();
	if (!database.TransactionBeginStrict().Success()) {
		return false;
	}
	for (const auto& s : sql) {
		auto r = database.QueryDatabase(s);
		if (!r.Success()) {
			database.TransactionRollbackStrict();
			return false;
		}
		affected.push_back(r.RowsAffected());
	}
	return database.TransactionCommitStrict().Success();
}

void RunClears(uint64_t now, const std::map<uint32, hs::cluster::ZoneResync>& by_zone)
{
	std::vector<hs::cluster::ZoneResync> resyncs;
	for (const auto& [id, r] : by_zone) {
		resyncs.push_back(r);
	}
	// the zones' reports and world's own client list: a character in game without a lease (LeaseMode lowered since the
	// boot, or a lease the zone could not take in shadow mode) keeps its rows
	const auto reported = warm::ReportedCharIds(resyncs, ClientList::Instance()->InZoneCharacterIds());
	const auto sql      = warm::PreciseClearsSql(Cluster().holder_dead_s, reported);
	const auto labels   = warm::PreciseClearsLabels(reported.size());
	std::vector<uint64_t> affected;
	if (!RunInTransaction(sql, affected)) {
		g_clears.Failed(now);
		LogError("WarmBoot: the precise clears failed (rolled back); trying again in [{}] s", warm::ClearsSchedule::kRetryMs / 1000);
		return;
	}
	g_clears.Done();
	std::string summary;
	for (size_t i = 0; i < affected.size() && i < labels.size(); ++i) {
		if (!labels[i].empty()) {
			summary += fmt::format("{}{} [{}]", summary.empty() ? "" : ", ", labels[i], affected[i]);
		}
	}
	// the line the live test reads (utils/world_ha/smoke/w5_4b_warm.sh)
	LogInfo("WarmBoot: precise clears done ([{}] characters reported by the zones): {}", reported.size(), summary);
}

void Housekeeping(uint64_t now)
{
	// dead holders' leases only when the DB link has been fine for holder_dead_s: after an outage every heartbeat is
	// old until the hosts beat again
	const bool dead_holders = g_watch.Quiet(now, uint64_t{Cluster().holder_dead_s} * 1000);
	auto r = database.QueryDatabase(warm::HousekeepingSelectSql(dead_holders));
	if (!r.Success()) {
		g_watch.Record(false, now);
		LogWarning("WarmBoot: housekeeping could not read the leases");
		return;
	}
	std::vector<warm::ExpiredLease> expired;
	for (auto row : r) {
		warm::ExpiredLease e;
		e.character_id = row[0] ? static_cast<uint32_t>(std::strtoul(row[0], nullptr, 10)) : 0;
		e.lease_token  = row[1] ? std::strtoull(row[1], nullptr, 10) : 0;
		e.state        = row[2] ? static_cast<uint8_t>(std::strtoul(row[2], nullptr, 10)) : 0;
		e.holder_id    = row[3] ? row[3] : "";
		e.holder_epoch = row[4] ? std::strtoull(row[4], nullptr, 10) : 0;
		expired.push_back(std::move(e));
	}
	if (expired.empty()) {
		return;
	}
	if (!database.TransactionBeginStrict().Success()) {
		LogWarning("WarmBoot: housekeeping could not start its transaction");
		return;
	}
	std::vector<uint32_t> gone;
	size_t held = 0, transit = 0;
	for (const auto& e : expired) {
		auto d = database.QueryDatabase(warm::HousekeepingDeleteSql(e, Strings::Escape(e.holder_id)));
		if (!d.Success()) {
			database.TransactionRollbackStrict();
			LogWarning("WarmBoot: housekeeping failed (rolled back)");
			return;
		}
		if (d.RowsAffected() > 0) {
			gone.push_back(e.character_id);
			(e.state == hs::lease::kStateHeld ? held : transit)++;
		}
	}
	// the clean-up treats "no lease" as "offline": only while leases are on, and never for a character world shows in a
	// zone (LeaseMode 0 or 1 lets one in without a lease)
	std::vector<uint32_t> cleanup;
	if (!LeasesOff()) {
		cleanup = warm::Without(gone, ClientList::Instance()->InZoneCharacterIds());
	}
	for (const auto& s : warm::HousekeepingCleanupSql(cleanup)) {
		if (!database.QueryDatabase(s).Success()) {
			database.TransactionRollbackStrict();
			LogWarning("WarmBoot: housekeeping's clean-up failed (rolled back)");
			return;
		}
	}
	if (!database.TransactionCommitStrict().Success()) {
		LogWarning("WarmBoot: housekeeping's commit failed");
		return;
	}
	LogInfo(
		"WarmBoot: housekeeping removed [{}] leases of holders dead for [{}] s and [{}] expired transit rows{}",
		held, warm::kHolderGoneS, transit, dead_holders ? "" : " (dead holders skipped: the DB link was not quiet yet)"
	);
}

} // namespace

void SetColdStartArg(bool cold)
{
	g_cold_arg = cold;
}

bool Enabled()
{
	return Cluster().warm_boot;
}

bool DecideAtBoot()
{
	warm::BootFacts f;
	f.warm_boot_flag = Enabled();
	f.cold_arg       = g_cold_arg;
	if (f.warm_boot_flag) {
		// a request hs-control made in the last 10 minutes is taken; an older one is dropped (logged), never honoured
		auto take = database.QueryDatabase(warm::ColdRequestTakeSql());
		f.cold_requested = take.Success() && take.RowsAffected() > 0;
		if (!f.cold_requested) {
			auto drop = database.QueryDatabase(warm::ColdRequestDropSql());
			if (drop.Success() && drop.RowsAffected() > 0) {
				LogWarning("WarmBoot: a cold-start request older than [{}] s was dropped", warm::kColdRequestMaxAgeS);
			}
		}
		f.lease_rows          = Count(warm::LeaseRowsSql());
		f.recent_zone_holders = Count(warm::RecentZoneHoldersSql());
		f.leases_off          = LeasesOff();
		if (f.leases_off) {
			LogWarning("WarmBoot: cluster.warm_boot is true but Hailstorm:LeaseMode is 0; this boot is cold");
		}
	}
	else if (g_cold_arg) {
		LogInfo("WarmBoot: --cold-start given; cluster.warm_boot is false, so this boot is cold anyway");
	}
	const auto d = warm::DecideBoot(f);
	g_warm       = d.warm;
	g_clear_merchant_temp = d.warm && d.clear_merchant_temp;
	// the line the live test reads (utils/world_ha/smoke/w5_4b_warm.sh)
	LogInfo("WarmBoot: this boot is [{}]: {}", d.warm ? "warm" : "cold", d.reason);
	return d.warm;
}

bool Warm()
{
	return g_warm;
}

bool ClearMerchantTemp()
{
	return !g_warm || g_clear_merchant_temp;
}

bool BazaarRule()
{
	return Enabled() && !LeasesOff();
}

void Process(bool wait_over, const std::map<uint32, hs::cluster::ZoneResync>& resyncs)
{
	const auto now = NowMs();
	if (!g_clears.Started()) {
		// the grace period counts from the leader's first main-loop pass: later than its first DB contact, so longer
		g_clears.Start(now, Cluster().holder_dead_s);
		g_next_housekeeping = g_clears.GraceEnd();
		if (g_warm) {
			LogInfo("WarmBoot: the precise clears run at the end of the resync wait, not before [{}] s from now",
				Cluster().holder_dead_s);
		}
		else {
			g_clears.Done(); // a cold boot cleared at boot
		}
	}
	if (now >= g_next_probe) {
		g_next_probe = now + kProbeMs;
		g_watch.Record(database.QueryDatabase("SELECT 1").Success(), now);
	}
	if (g_clears.Due(now, wait_over)) {
		RunClears(now, resyncs);
	}
	if (now >= g_next_housekeeping && g_clears.GraceOver(now)) {
		g_next_housekeeping = now + warm::kHousekeepingMs;
		Housekeeping(now);
	}
}

void BazaarLinkLoss(uint32 zone_id, uint32 instance_id)
{
	std::vector<uint64_t> affected;
	if (!RunInTransaction(warm::BazaarLinkLossSql(zone_id, instance_id), affected) || affected.size() < 4) {
		LogError("WarmBoot: the bazaar rows of zone [{}] instance [{}] could not be cleared (rolled back)", zone_id, instance_id);
		return;
	}
	LogInfo(
		"WarmBoot: zone [{}] instance [{}] link lost: [{}] trader and [{}] buyer rows of characters with no lease removed; "
		"the rest kept (their leases move or expire)",
		zone_id, instance_id, affected[0], affected[3]
	);
}

} // namespace WorldWarm
