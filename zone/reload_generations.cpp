#include "zone/reload_generations.h"

#include "common/eqemu_config.h"
#include "common/eqemu_logsys.h"
#include "common/hs_reload_generation.h"
#include "common/strings.h"
#include "zone/host_shared.h"
#include "zone/worldserver.h"
#include "zone/zone.h"
#include "zone/zone_globals.h"
#include "zone/zone_move.h"
#include "zone/zone_thread_runner.h"
#include "zone/zonedb.h"

#include "fmt/format.h"

#include <chrono>

namespace hs::reload_gen_z {

namespace rg = hs::reload_gen;

namespace {

constexpr uint64 kRetryMs  = 5000; // a catch-up whose read failed tries again after this
constexpr int    kPageRows = 1024; // rows per read; a longer history is read over several ticks

thread_local rg::Tracker t;
thread_local uint64      next_try_ms = 0;

uint64 NowMs()
{
	return static_cast<uint64>(std::chrono::duration_cast<std::chrono::milliseconds>(
		std::chrono::steady_clock::now().time_since_epoch()).count());
}

bool ReadMax(uint64 &out)
{
	auto r = database.QueryDatabase(rg::kSelectMaxSql);
	if (!r.Success() || r.RowCount() != 1) {
		return false;
	}
	auto row = r.begin();
	out      = row[0] ? Strings::ToUnsignedBigInt(row[0]) : 0;
	return true;
}

} // namespace

void OnBoot()
{
	uint64 newest = 0;
	next_try_ms   = 0;
	if (ReadMax(newest)) {
		// An idle host had no zone link when world fanned out the reload.
		// The per-zone tracker treats generations up to newest as applied.
		if (newest) hs::host_shared::CatchUpLogSettings();
		t.Boot(newest);
		LogInfo("ReloadGen: boot at reload generation [{}]", newest);
	}
	else {
		t.BootUnknown();
		LogWarning("ReloadGen: hs_reload_generations could not be read at boot; the first catch-up learns the "
			"generation (reloads sent meanwhile run as they come)");
	}
}

bool OnNumbered(const void *data, size_t size, ServerReload::Request &out,
                std::optional<hs::content::invalidate::Invalidate> &invalidate)
{
	rg::Numbered n;
	std::string  error;
	invalidate.reset();
	if (!rg::Decode(data, size, n, error)) {
		LogWarning("ReloadGen: a numbered reload from world was dropped: {}", error);
		return false;
	}
	std::optional<hs::content::invalidate::Invalidate> decoded;
	if (n.kind == rg::kContentInvalidate) {
		decoded.emplace();
		if (!hs::content::invalidate::Decode(n.invalidate.data(), n.invalidate.size(), *decoded, error)) {
			LogWarning("ReloadGen: numbered content invalidation [{}] from world dropped: {}", n.generation, error);
			return false;
		}
	}
	bool accepted = t.Accept(n.generation, n.kind);
	if (!accepted) {
		// a duplicate, or the table went back (a runtime schema restored): world numbers below this zone again
		uint64 newest = 0;
		if (ReadMax(newest) && t.Regressed(newest)) {
			LogWarning("ReloadGen: hs_reload_generations went back to [{}] below this zone ({}): the zone starts over "
				"at generation [{}]", newest, t.Describe(), n.generation - 1);
			t.Rebase(n.generation - 1);
			accepted = t.Accept(n.generation, n.kind);
		}
	}
	if (!accepted) {
		LogInfo("ReloadGen: reload [{}] generation [{}] already in this zone (floor [{}]): dropped",
			rg::KindName(n.kind), n.generation, t.Floor());
		return false;
	}
	LogInfo("ReloadGen: reload [{}] generation [{}] queued ({}){}", rg::KindName(n.kind), n.generation,
		t.Describe(), t.CatchUpDue() ? "; a gap: catch-up due" : "");
	out        = n.request;
	invalidate = std::move(decoded);
	return true;
}

std::vector<uint64> OnProcessed(int kind, bool succeeded)
{
	return t.Processed(kind, succeeded);
}

void OnStateLoaded(const std::optional<uint64> &generation, const std::vector<uint64> &done)
{
	if (!generation) {
		LogInfo("ReloadGen: the state carries no reload generation (an older build's): the zone keeps its own ({})",
			t.Describe());
		t.RequestCatchUp();
		return;
	}
	t.Landed(*generation, std::vector<uint64_t>(done.begin(), done.end()));
	next_try_ms = 0;
	LogInfo("ReloadGen: a state at reload generation [{}] loaded: catch-up due ({})", *generation, t.Describe());
}

void OnWorldHello()
{
	t.RequestCatchUp();
	next_try_ms = 0;
}

void Tick()
{
	if (!t.CatchUpDue() || !is_zone_loaded || !zone || hs::zone_thread::Frozen() || hs::zone_move_z::IsShadow()) {
		return;
	}
	const uint64 now = NowMs();
	if (now < next_try_ms) {
		return;
	}
	uint64 newest = 0;
	if (!ReadMax(newest)) {
		next_try_ms = now + kRetryMs;
		LogWarning("ReloadGen: catch-up: hs_reload_generations could not be read; trying again in [{}] s",
			kRetryMs / 1000);
		return;
	}
	if (t.Regressed(newest)) {
		const std::string before = t.Describe();
		t.Rebase(newest);
		LogWarning("ReloadGen: catch-up in [{}]: hs_reload_generations went back to [{}] below this zone ({}): the "
			"zone starts over there (nothing caught up)", zone->GetShortName(), newest, before);
		return;
	}
	std::vector<rg::Row> rows;
	bool                 more = false;
	if (t.Known()) {
		const uint64 from = t.CatchUpFrom();
		auto r = database.QueryDatabase(rg::SelectSinceSql(from, kPageRows));
		if (!r.Success()) {
			next_try_ms = now + kRetryMs;
			LogWarning("ReloadGen: catch-up: the rows above [{}] could not be read; trying again in [{}] s", from,
				kRetryMs / 1000);
			return;
		}
		for (auto row = r.begin(); row != r.end(); ++row) {
			rg::Row x;
			x.generation  = Strings::ToUnsignedBigInt(row[0] ? row[0] : "0");
			x.type        = Strings::ToInt(row[1] ? row[1] : "0");
			x.opt_param   = Strings::ToInt(row[2] ? row[2] : "0");
			x.by          = row[3] ? row[3] : "";
			x.zone        = row[4] ? row[4] : "";
			x.instance    = Strings::ToUnsignedInt(row[5] ? row[5] : "0");
			x.repop_zones = row[6] ? row[6] : "";
			if (row[7] && !rg::FromHex(row[7], x.payload)) {
				LogWarning("ReloadGen: catch-up: generation [{}] has a payload that is not hex", x.generation);
			}
			rows.push_back(std::move(x));
		}
		if (rows.size() >= static_cast<size_t>(kPageRows)) {
			more   = true;
			newest = rows.back().generation; // the rest on the next tick
		}
	}
	const std::string before = t.Describe();
	const auto        c      = t.Plan(rows, newest, zone->GetShortName(), zone->GetInstanceID());
	if (more) {
		t.RequestCatchUp();
	}
	if (c.learned) {
		LogInfo("ReloadGen: catch-up: the zone learned reload generation [{}] (nothing applied; {})", c.newest,
			t.Describe());
		return;
	}
	std::string applied;
	for (const auto &a : c.apply) {
		ServerReload::Request r;
		r.type                 = a.type;
		r.opt_param            = a.opt_param;
		r.requires_zone_booted = true;
		r.reload_at_unix       = 0;
		worldserver.QueueReload(r);
		applied += fmt::format("{}{} ({})", applied.empty() ? "" : ", ", ServerReload::GetName(a.type), a.generation);
	}
	for (size_t i = 0; i < c.invalidate.size(); ++i) {
		const auto &row  = c.invalidate[i];
		const bool  held = c.invalidate_held[i];
		hs::content::invalidate::Invalidate in;
		std::string                         error;
		if (!rg::InvalidateForCatchUp(row.payload, held, rg::Lists(row.repop_zones, zone->GetShortName()), in, error)) {
			LogWarning("ReloadGen: catch-up: content invalidation [{}] could not be read ({}): not run here",
				row.generation, error);
			continue;
		}
		if (!held || !in.Empty()) {
			worldserver.QueueInvalidate(in);
		}
		applied += fmt::format("{}Content Invalidation{} ({})", applied.empty() ? "" : ", ", held ? " data" : "",
			row.generation);
	}
	if (c.missing) {
		LogWarning("ReloadGen: catch-up: [{}] generation(s) up to [{}] have no row (pruned: reload.history is "
			"shorter than the time this zone was away); they are not run here", c.missing, c.newest);
	}
	if (!applied.empty() || c.rows) {
		LogInfo("ReloadGen: catch-up in [{}] to generation [{}]: [{}] row(s), [{}] skipped, [{}] for other zones, "
			"queued: {} (was: {}; now: {})", zone->GetShortName(), c.newest, c.rows, c.skipped, c.others,
			applied.empty() ? "nothing" : applied, before, t.Describe());
	}
	else {
		LogInfo("ReloadGen: catch-up in [{}]: nothing missed (generation [{}])", zone->GetShortName(), c.newest);
	}
}

std::optional<uint64> StateGeneration()
{
	return t.StateGeneration();
}

std::vector<uint64> StateDone()
{
	const auto d = t.StateDone();
	return {d.begin(), d.end()};
}

std::string Describe()
{
	return t.Describe();
}

} // namespace hs::reload_gen_z
