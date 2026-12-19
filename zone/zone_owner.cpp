#include "zone/zone_owner.h"

#include "common/database.h"
#include "common/eqemu_config.h"
#include "common/eqemu_logsys.h"
#include "common/hs_tick_page.h"
#include "common/hs_zone_owner.h"
#include "common/hs_zone_routing.h"
#include "common/hs_zone_watch.h"
#include "common/rulesys.h"
#include "common/zone_store.h"
#include "zone/worldserver.h"
#include "zone/zone_thread_runner.h"
#include "zone/zonedb.h"

#include "fmt/format.h"

#include <memory>
#include <mutex>

#include "zone/zone_globals.h"

namespace ZoneOwner {

namespace zo = hs::zone_owner;

namespace {

constexpr uint64 kWouldStopRepeatMs = 60000; // "would stop" again this often while the episode lasts

uint64 NowMs() { return hs::tickpage::MonotonicMs(); } // the zone watch's clock: tick ends compare with it

// The renewer's connection: a renewal that waits on a row lock gives up after 1 s (the fence's shared lock is held
// only for a commit), an answer that does not come in 2 s fails, and a lost connection is made again next round.
DBcoreOptions RenewConnection()
{
	DBcoreOptions o;
	o.init_command      = "SET SESSION innodb_lock_wait_timeout = 1";
	o.connect_timeout_s = 2;
	o.read_timeout_s    = 2;
	o.write_timeout_s   = 2;
	o.retry_once        = false;
	return o;
}

class OwnedConnection final : public zo::DbConnection {
public:
	explicit OwnedConnection(std::unique_ptr<Database> db) : zo::DbConnection(*db), m_db(std::move(db)) {}

private:
	std::unique_ptr<Database> m_db;
};

std::unique_ptr<hs::db::FenceConnection> Connect()
{
	const auto c  = EQEmuConfig::get();
	auto       db = std::make_unique<Database>();
	db->SetOptions(RenewConnection());
	if (!db->Connect(c->DatabaseHost, c->DatabaseUsername, c->DatabasePassword, c->DatabaseDB, c->DatabasePort,
	                 "zone-owner")) {
		return nullptr;
	}
	return std::make_unique<OwnedConnection>(std::move(db));
}

// Process-wide (class H): made once, never destroyed (a process that leaves through std::exit must not terminate on
// a joinable thread; the lease then lapses on its own after OwnerLeaseMS).
std::mutex      g_renewer_mutex;
zo::Renewer    *g_renewer = nullptr;
const std::string &Host()
{
	static const std::string host = zo::HostId();
	return host;
}

zo::Renewer &Renewer(const zo::Settings &s)
{
	std::lock_guard lock(g_renewer_mutex);
	if (!g_renewer) {
		g_renewer = new zo::Renewer();
	}
	if (!g_renewer->Started()) {
		g_renewer->Start(&Connect, &NowMs, s.renew_ms);
		LogInfo("ZoneOwner: renewer started for host [{}]: every [{}] ms", Host(), s.renew_ms);
	}
	else {
		g_renewer->SetPeriod(s.renew_ms);
	}
	return *g_renewer;
}

zo::Renewer *RenewerIfAny()
{
	std::lock_guard lock(g_renewer_mutex);
	return g_renewer;
}

// One zone's side (class Z: per zone thread).
struct ZoneSide {
	uint32      zone_id     = 0;
	uint32      instance_id = 0;
	uint64      epoch       = 0;
	uint64      renewer_id  = 0;
	zo::Verdict last        = zo::Verdict::Held;
	uint32      errors_seen = 0;     // the renewer's error count last logged
	uint64      next_would_stop_ms = 0;
	uint64      last_process_ms    = 0; // the previous running tick's check: the gap since is the tick's length
	uint64      retakes            = 0; // lapsed leases taken again (S5-13b)
	bool        owner_check_set    = false;
	bool        fence_on_resume    = false; // S5-17: a move's source fences at a pause's deadline (FenceOnResume)
};
thread_local ZoneSide g_side;

std::string Key()
{
	return fmt::format("[{}] ({}) instance [{}]", ::ZoneName(g_side.zone_id, true), g_side.zone_id, g_side.instance_id);
}

std::string Why(const zo::Lease &l, zo::Verdict v, uint64 now)
{
	if (v == zo::Verdict::Moved) {
		return fmt::format("its epoch moved: {}", l.last_error);
	}
	return fmt::format(
		"its lease expired: no renewal for [{}] ms (lease [{}] ms){}", now - l.last_ok_ms, l.lease_ms,
		l.last_error.empty() ? std::string() : ": " + l.last_error
	);
}

} // namespace

namespace {
// The zone holds `epoch` from now: the renewer renews its lease, the runner knows the epoch and reads the owner at a
// pause's deadline (TakeAtBoot; TakeForMove, S5-17).
bool FenceAtDeadline(uint64_t &owner);

void Adopt(uint32 zone_id, uint32 instance_id, uint64 epoch, const zo::Settings &s, uint64 now)
{
	const bool check   = g_side.owner_check_set; // the runner's check stays (it may be the caller: FenceAtDeadline)
	g_side             = ZoneSide{};
	g_side.owner_check_set = check;
	g_side.zone_id     = zone_id;
	g_side.instance_id = instance_id;
	g_side.epoch       = epoch;
	auto *watch        = hs::watchdog::Bound();
	g_side.renewer_id  = Renewer(s).Add(
		zone_id, instance_id, epoch, Host(), s.lease_ms, now,
		// the last tick end, moved on by the DB time since it (a zone waiting on a statement is not hung); called
		// only under the renewer's mutex, and Release removes the zone before the host frees the watch
		watch ? zo::Renewer::TickFn([watch](uint64 now_ms) {
			hs::watchdog::ZoneWatch::Snapshot snap;
			if (!watch->Read(snap)) {
				return watch->TickEnd(); // the zone thread is writing it: the tick end alone
			}
			return zo::LastActivity(snap.tick_end, snap.DbMs(now_ms), now_ms);
		}) : zo::Renewer::TickFn{}
	);
	zo::SetThreadZone(zone_id, instance_id);
	if (auto *self = hs::zone_thread::Self()) {
		self->SetEpoch(epoch);
		if (!g_side.owner_check_set) {
			// a pause's deadline (H5-4b): the row's epoch; a higher one turns the pause into a hold
			self->SetOwnerCheck([](uint64_t &owner) {
				if (!g_side.epoch) {
					owner = 0; // no epoch held: the zone is its own owner
					return true;
				}
				if (g_side.fence_on_resume) {
					return FenceAtDeadline(owner); // S5-17: a move's source resumes only past the fence
				}
				zo::DbConnection c(database);
				zo::Row          row;
				std::string      error;
				if (!zo::ReadRow(c, g_side.zone_id, g_side.instance_id, row, error) || !row.found) {
					return false;
				}
				owner = row.epoch;
				return true;
			});
			g_side.owner_check_set = true;
		}
	}
}

// The owner check of a move's source at a pause's deadline (FenceOnResume). True with `owner`: the zone's own new
// epoch (it resumes: the runner's epoch was set to it) or the epoch the target took (it holds). False: nothing known.
bool FenceAtDeadline(uint64_t &owner)
{
	const auto          s = zo::MakeSettings(RuleI(ZoneState, OwnerLeaseMS), RuleI(ZoneState, OwnerRenewMS));
	hs::db::OutsideUnit outside;
	zo::DbConnection    c(database);
	const uint64        now = NowMs(); // before the statement: the lease runs from no later than NOW(3)
	const uint64        old = g_side.epoch;
	const auto          f   = zo::Fence(c, g_side.zone_id, g_side.instance_id, old, Host(), s.lease_ms);
	if (f.error) {
		LogWarning("ZoneOwner: zone {} could not fence its resume at epoch [{}]: {} (still frozen)", Key(), old, f.why);
		return false;
	}
	if (f.ok) {
		if (auto *r = RenewerIfAny(); r && g_side.renewer_id) {
			r->Remove(g_side.renewer_id);
		}
		Adopt(g_side.zone_id, g_side.instance_id, f.epoch, s, now); // the runner's epoch too; the fence flag ends
		Booted();
		SendClaim();
		LogInfo("ZoneOwner: zone {} resumed past the move's fence: epoch [{}] -> [{}] (a target's step 5 at [{}] "
			"fails now)", Key(), old, f.epoch, old);
		owner = f.epoch;
		return true;
	}
	if (f.row.found && f.row.epoch > old) {
		g_side.fence_on_resume = false;
		LogInfo("ZoneOwner: zone {} did not resume: {} (the move committed: the zone holds)", Key(), f.why);
		owner = f.row.epoch;
		return true;
	}
	LogWarning("ZoneOwner: zone {} could not fence its resume at epoch [{}]: {} (still frozen)", Key(), old, f.why);
	return false;
}
} // namespace

bool TakeAtBoot(uint32 zone_id, uint32 instance_id, uint32 &uid_era)
{
	uid_era = 0;
	if (g_side.epoch) {
		Release(); // a zone thread that boots a zone again (it never shut the last one down cleanly)
	}
	const auto s    = zo::MakeSettings(RuleI(ZoneState, OwnerLeaseMS), RuleI(ZoneState, OwnerRenewMS));
	const int  mode = RuleI(Hailstorm, UnitMode);

	hs::db::OutsideUnit outside; // commits at once: a row lock held to the end of a world message would stall renewals
	zo::DbConnection    conn(database);
	const uint64        now = NowMs(); // before the take is sent: the lease runs from no later than the DB's NOW(3)
	const auto          t   = zo::Take(conn, zone_id, instance_id, Host(), s.lease_ms);
	if (!t.ok) {
		if (mode >= 2) {
			LogError(
				"ZoneOwner: zone [{}] ({}) instance [{}] could not take its ownership: {}. It does not boot "
				"(Hailstorm:UnitMode [{}]: a zone that cannot take its epoch never runs)",
				ZoneName(zone_id, true), zone_id, instance_id, t.error, mode
			);
			return false;
		}
		LogWarning(
			"ZoneOwner: zone [{}] ({}) instance [{}] could not take its ownership: {}. It boots without an epoch "
			"(unfenced, registered with world unclaimed) because Hailstorm:UnitMode is [{}]",
			ZoneName(zone_id, true), zone_id, instance_id, t.error, mode
		);
		return true;
	}

	Adopt(zone_id, instance_id, t.epoch, s, now);
	uid_era = t.uid_era;
	LogInfo(
		"ZoneOwner: took zone {} at epoch [{}] (uid era [{}], host [{}], lease [{}] ms, renewed every [{}] ms)",
		Key(), t.epoch, t.uid_era, Host(), s.lease_ms, s.renew_ms
	);
	if (t.before.live && t.before.host != Host() && !t.before.host.empty()) {
		LogWarning(
			"ZoneOwner: zone {} was taken from a live owner: host [{}] at epoch [{}] (it finds the epoch moved at its "
			"next renewal)", Key(), t.before.host, t.before.epoch
		);
	}
	return true;
}

void Booted()
{
	if (auto *r = RenewerIfAny(); r && g_side.renewer_id) {
		r->Running(g_side.renewer_id, NowMs());
	}
}

void SendClaim()
{
	if (g_side.epoch) {
		worldserver.SendZoneOwner(g_side.epoch, hs::zone_routing::Role::Owner);
	}
}

void BootAsShadow()
{
	if (auto *self = hs::zone_thread::Self()) {
		// a shadow (S5-17) never resumes by itself: its pause's deadline finds no owner it could read and waits on
		self->SetOwnerCheck([](uint64_t &) { return false; });
		g_side.owner_check_set = false; // a later take (TakeForMove) sets the real check
	}
}

void FenceOnResume(bool on)
{
	g_side.fence_on_resume = on && g_side.epoch != 0;
}

bool FencingOnResume()
{
	return g_side.fence_on_resume;
}

bool TakeForMove(uint32 zone_id, uint32 instance_id, uint64 expected_epoch, uint64 &epoch, uint32 &uid_era,
	std::string &why)
{
	epoch   = 0;
	uid_era = 0;
	const auto          s = zo::MakeSettings(RuleI(ZoneState, OwnerLeaseMS), RuleI(ZoneState, OwnerRenewMS));
	hs::db::OutsideUnit outside;
	zo::DbConnection    conn(database);
	const uint64        now = NowMs();
	const auto          t   = zo::TakeExact(conn, zone_id, instance_id, expected_epoch, Host(), s.lease_ms);
	if (!t.ok) {
		why = t.error;
		return false;
	}
	Adopt(zone_id, instance_id, t.epoch, s, now);
	Booted(); // a move's target is running: renewed while its ticks end
	epoch   = t.epoch;
	uid_era = t.uid_era;
	LogInfo("ZoneOwner: a move took zone {} at epoch [{}] from [{}] (uid era [{}], host [{}])", Key(), t.epoch,
		t.before.host, t.uid_era, Host());
	return true;
}

bool TakeForTakeover(uint32 zone_id, uint32 instance_id, uint64 expected_epoch, bool require_expired, uint64 &epoch,
	uint32 &uid_era, std::string &why)
{
	epoch   = 0;
	uid_era = 0;
	const auto          s = zo::MakeSettings(RuleI(ZoneState, OwnerLeaseMS), RuleI(ZoneState, OwnerRenewMS));
	hs::db::OutsideUnit outside;
	zo::DbConnection    conn(database);
	const uint64        now = NowMs();
	const auto          t   = zo::TakeOver(conn, zone_id, instance_id, expected_epoch, require_expired, Host(),
		s.lease_ms);
	if (!t.ok) {
		why = t.error;
		return false;
	}
	Adopt(zone_id, instance_id, t.epoch, s, now);
	Booted(); // the takeover's zone runs from now: renewed while its ticks end
	epoch   = t.epoch;
	uid_era = t.uid_era;
	LogInfo("ZoneOwner: a crash takeover took zone {} at epoch [{}] from [{}] (uid era [{}], host [{}]{})", Key(),
		t.epoch, t.before.host, t.uid_era, Host(), require_expired ? ", its lease had expired" : "");
	return true;
}

bool Process()
{
	if (!g_side.renewer_id) {
		return false;
	}
	auto *r = RenewerIfAny();
	if (!r) {
		return false;
	}
	const auto l = r->Get(g_side.renewer_id);
	if (!l) {
		return false;
	}
	const uint64 now       = NowMs();
	const uint64 tick_ms   = g_side.last_process_ms && now > g_side.last_process_ms ? now - g_side.last_process_ms : 0;
	g_side.last_process_ms = now;

	// the renewer's failures, once each time they start (and again when they end)
	if (l->errors > 0 && g_side.errors_seen == 0) {
		LogWarning("ZoneOwner: the lease of zone {} at epoch [{}] was not renewed: {}", Key(), g_side.epoch,
		           l->last_error);
	}
	else if (l->errors == 0 && g_side.errors_seen > 0 && !l->moved) {
		LogInfo("ZoneOwner: the lease of zone {} at epoch [{}] is renewed again", Key(), g_side.epoch);
	}
	g_side.errors_seen = l->errors;

	const auto verdict = zo::Judge(*l, now);
	if (verdict == zo::Verdict::Held) {
		if (g_side.last != zo::Verdict::Held) {
			LogInfo("ZoneOwner: zone {} holds its lease at epoch [{}] again (it was {})", Key(), g_side.epoch,
			        zo::VerdictName(g_side.last));
		}
		g_side.last = verdict;
		return false;
	}

	const int  mode   = RuleI(Hailstorm, UnitMode);
	const auto action = zo::Decide(verdict, mode);
	if (action == zo::Action::Stop) {
		std::string reason = Why(*l, verdict, now);
		auto        final  = verdict;
		if (verdict == zo::Verdict::Expired) {
			// S5-13b (owner answer 2026-12-15): a lapsed lease alone does not stop the zone. It reads its row again
			// and, when nobody took the zone (epoch and host unchanged), takes the lease again and runs on; a moved
			// row stops it, and so does a re-take that cannot be confirmed (the DB does not answer: a takeover may
			// follow). Its writes stay fenced at its epoch throughout. Only a lapse of long-tick skips alone is tried,
			// on a connection of its own with the renewer's short timeouts (2 s, no retry): the zone thread's own
			// connection waits 10 s and retries, which would keep a zone cut from the DB running long after its lease.
			std::string  why;
			const uint64 sent = NowMs(); // before the statement: the lease runs from no later than NOW(3)
			final = zo::Reclaim(*r, g_side.renewer_id, &Connect, sent, why);
			if (final == zo::Verdict::Held) {
				++g_side.retakes;
				LogWarning(
					"ZoneOwner: zone {} let its lease lapse in a long tick (the tick took about [{}] ms; no renewal "
					"for [{}] ms, lease [{}] ms). Nobody took the zone, so it took its lease again at epoch [{}] and "
					"runs on (re-take [{}] of this zone; Hailstorm:UnitMode [{}]). Raise ZoneState:OwnerLeaseMS if "
					"such ticks are common", Key(), tick_ms, now - l->last_ok_ms, l->lease_ms, g_side.epoch,
					g_side.retakes, mode
				);
				g_side.errors_seen = 0;
				g_side.last        = zo::Verdict::Held;
				return false;
			}
			reason = final == zo::Verdict::Moved ?
				fmt::format("its epoch moved while its lease had lapsed (the tick took about [{}] ms): {}", tick_ms, why) :
				fmt::format("{}; it could not take the lease again: {}", reason, why);
		}
		LogError(
			"ZoneOwner: zone {} lost its ownership at epoch [{}]: {}. Stopping the zone: no save, no kick "
			"(Hailstorm:UnitMode [{}])", Key(), g_side.epoch, reason, mode
		);
		g_side.last = final;
		return true;
	}
	if (g_side.last != verdict || now >= g_side.next_would_stop_ms) {
		LogWarning(
			"ZoneOwner: would stop zone {} (epoch [{}]): {}. It runs on because Hailstorm:UnitMode is [{}] (the "
			"self-stop acts at 2 or more{})", Key(), g_side.epoch, Why(*l, verdict, now), mode,
			verdict == zo::Verdict::Expired ? "; there an expired lease is first taken again when nobody took the zone" : ""
		);
		g_side.next_would_stop_ms = now + kWouldStopRepeatMs;
	}
	g_side.last = verdict;
	return false;
}

void Release()
{
	if (!g_side.epoch) {
		return;
	}
	if (auto *r = RenewerIfAny(); r && g_side.renewer_id) {
		r->Remove(g_side.renewer_id);
	}
	{
		hs::db::OutsideUnit outside;
		zo::DbConnection    conn(database);
		std::string         error;
		if (zo::Release(conn, g_side.zone_id, g_side.instance_id, g_side.epoch, Host(), error)) {
			LogInfo("ZoneOwner: released zone {} at epoch [{}]", Key(), g_side.epoch);
		}
		else {
			LogInfo("ZoneOwner: zone {} at epoch [{}] not released: {}", Key(), g_side.epoch, error);
		}
	}
	zo::SetThreadZone(0, 0);
	const bool check = g_side.owner_check_set;
	g_side           = ZoneSide{};
	g_side.owner_check_set = check; // the check stays set on the runner and reads g_side at each call
	if (auto *self = hs::zone_thread::Self()) {
		self->SetEpoch(0);
	}
}

uint64 Epoch() { return g_side.epoch; }

bool CheckZone(hs::db::FenceConnection &conn, uint32 zone_id, uint32 instance_id, std::string &why)
{
	if (!g_side.epoch || zone_id != g_side.zone_id || instance_id != g_side.instance_id) {
		return true; // not this zone's (a corpse of another zone), or no epoch held (UnitMode below 2 only)
	}
	return zo::CheckZone(conn, zone_id, instance_id, g_side.epoch, why);
}

void NewEra(uint32 era)
{
	if (auto *r = RenewerIfAny(); r && g_side.renewer_id) {
		r->PostEra(g_side.renewer_id, era);
	}
}

bool HoldRenewals(uint32 seconds)
{
	auto *r = RenewerIfAny();
	if (!r || !g_side.renewer_id) {
		return false;
	}
	r->HoldRenewals(g_side.renewer_id, NowMs() + static_cast<uint64>(seconds) * 1000);
	LogWarning("ZoneOwner: renewals of zone {} held for [{}] s (#zonestate owner hold)", Key(), seconds);
	return true;
}

std::string Describe()
{
	if (!g_side.epoch) {
		return "no epoch held (the take failed, or no zone)";
	}
	auto *r = RenewerIfAny();
	const auto l = r ? r->Get(g_side.renewer_id) : std::nullopt;
	if (!l) {
		return fmt::format("epoch {} on host {}, not in the renewer", g_side.epoch, Host());
	}
	const uint64 now = NowMs();
	return fmt::format(
		"epoch {} on host {}: {} (last renewal {} ms ago, {} renewals, lease {} ms{}{})", g_side.epoch, Host(),
		zo::VerdictName(zo::Judge(*l, now)), now - l->last_ok_ms, l->renewals, l->lease_ms,
		l->booting ? ", booting" : "", l->last_error.empty() ? std::string() : "; " + l->last_error
	);
}

} // namespace ZoneOwner
