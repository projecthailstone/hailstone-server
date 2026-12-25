#include "zone/zone_leases.h"

#include "common/database.h"
#include "common/eqemu_config.h"
#include "common/eqemu_logsys.h"
#include "common/hs_build_id.h"
#include "common/hs_crash_record.h"
#include "common/hs_audit.h"
#include "common/hs_counters.h"
#include "common/hs_currency.h"
#include "common/path_manager.h"
#include "common/rulesys.h"
#include "zone/client.h"
#include "zone/entity.h"
#include "zone/zone.h"

#include "fmt/format.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <deque>
#include <filesystem>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>
#include <vector>

#ifndef _WIN32
#include <fcntl.h>
#include <unistd.h>
#endif

#include "zone/zone_globals.h"

namespace ZoneLeases {

namespace {

using Clock = std::chrono::steady_clock;

constexpr uint32_t kStartRetryMs  = 30000; // a worker that could not start tries again this often
constexpr uint64_t kNoLeaseLogMs  = 30000; // "entered without a lease" is logged at most this often per zone
constexpr uint64_t kAuditRetryMs  = 1000;   // a poison audit row that could not be written is tried again this often
constexpr uint64_t kAuditGiveUpMs = 600000; // ... for at most 10 minutes (the row's text is in the zone log anyway)

uint64_t NowMs()
{
	return static_cast<uint64_t>(
		std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now().time_since_epoch()).count()
	);
}

struct Job {
	enum class Kind : uint8_t { Acquire, Release, Transit, Reconcile, Audit } kind = Kind::Acquire;
	uint32_t                  zone = 0; // Acquire: the zone the answer goes to
	hs::lease::AcquireRequest request;
	std::optional<std::map<uint32_t, uint32_t>> currencies;
	uint32_t                  character_id = 0;
	uint64_t                  token        = 0;
	uint32_t                  zone_id      = 0;
	uint32_t                  instance_id  = 0;
	hs::lease::Pairs          keep;
	hs::audit::Entry          audit; // Audit: a poisoned unit's row (W5-5d, world-ha.md 6.5)
};

struct Answer {
	uint64_t                  token = 0;
	hs::lease::AcquireOutcome outcome;
};

// The lease connection: an acquire waits at most 2 s on a row lock (innodb_lock_wait_timeout), a query whose answer
// does not come in 5 s fails, and a lost connection is not silently retried (the next query reconnects).
DBcoreOptions LeaseConnection()
{
	auto o              = DBcoreOptions::ZoneUnits();
	o.connect_timeout_s = 3;
	o.read_timeout_s    = 5;
	o.write_timeout_s   = 5;
	o.retry_once        = false;
	return o;
}

// The heartbeat connection: well inside holder_dead_s (15 s) even when the DB stalls.
DBcoreOptions BeatConnection()
{
	DBcoreOptions o;
	o.connect_timeout_s = 3;
	o.read_timeout_s    = 2;
	o.write_timeout_s   = 2;
	o.retry_once        = false;
	return o;
}

std::unique_ptr<Database> Connect(const DBcoreOptions& options, const char* name)
{
	const auto c  = EQEmuConfig::get();
	auto       db = std::make_unique<Database>();
	db->SetOptions(options);
	if (!db->Connect(c->DatabaseHost, c->DatabaseUsername, c->DatabasePassword, c->DatabaseDB, c->DatabasePort, name)) {
		return nullptr;
	}
	return db;
}

// The lease worker of this holder: shared by every zone of it; all members below are under m_mutex unless noted.
class Worker {
public:
	enum class State : uint8_t { Starting, Ready, Failed };

	void Launch()
	{
		m_settings = EQEmuConfig::get()->ClusterLease;
		m_rounds   = hs::lease::ReconcileRounds(m_settings.lease_reconcile_ms);
		m_thread   = std::thread([this] { Run(); });
	}

	State GetState() const { return m_state.load(std::memory_order_acquire); }

	// Ready only: m_row and m_holder are set before m_state becomes Ready and never change after.
	hs::lease::Holder GetHolder() const
	{
		return GetState() == State::Ready ? m_holder : hs::lease::Holder{};
	}
	const hs::lease::HolderRow& Row() const { return m_row; }
	const hs::lease::Settings&  GetSettings() const { return m_settings; }
	bool                        Superseded() const { return m_superseded.load(); }
	// The last heartbeat failed (the DB did not answer or could not be reached): W5-5d's busy refusal.
	bool                        BeatFailed() const { return m_beat_failed.load(std::memory_order_acquire); }

	uint32_t Register()
	{
		std::lock_guard lock(m_mutex);
		const uint32_t  id = ++m_last_zone;
		m_rounds.Register(id, NowMs());
		return id;
	}

	void Unregister(uint32_t zone)
	{
		{
			std::lock_guard lock(m_mutex);
			m_answers.erase(zone);
			if (auto keep = m_rounds.Unregister(zone)) {
				PushReconcile(std::move(*keep));
			}
		}
		m_cv.notify_one();
	}

	void Post(Job job)
	{
		{
			std::lock_guard lock(m_mutex);
			m_jobs.push_back(std::move(job));
		}
		m_cv.notify_one();
	}

	std::deque<Answer> TakeAnswers(uint32_t zone)
	{
		std::deque<Answer> out;
		std::lock_guard    lock(m_mutex);
		auto               it = m_answers.find(zone);
		if (it != m_answers.end()) {
			out.swap(it->second);
		}
		return out;
	}

	std::optional<uint64_t> ReconcileDue(uint32_t zone)
	{
		std::lock_guard lock(m_mutex);
		const auto      dropped = m_rounds.Dropped();
		auto            round   = m_rounds.Due(zone, NowMs());
		if (m_rounds.Dropped() != dropped) {
			LogWarning("Leases: a reconcile round was dropped: a zone of this holder did not answer within 2 s");
		}
		return round;
	}

	void SubmitKeep(uint32_t zone, uint64_t round, const hs::lease::Pairs& keep)
	{
		{
			std::lock_guard lock(m_mutex);
			auto            merged = m_rounds.Submit(zone, round, keep);
			if (!merged) {
				return;
			}
			PushReconcile(std::move(*merged));
		}
		m_cv.notify_one();
	}

	void ReconcileSoon()
	{
		std::lock_guard lock(m_mutex);
		m_rounds.Soon();
	}

	void Stop()
	{
		{
			std::lock_guard lock(m_mutex);
			m_stop = true;
		}
		m_cv.notify_all();
		m_beat_cv.notify_all();
		if (m_thread.joinable()) {
			m_thread.join();
		}
		if (m_beat_thread.joinable()) {
			m_beat_thread.join();
		}
		// on a clean exit every lease of this process is released above; the row goes so it is not left to prune
		if (GetState() == State::Ready && m_store && m_store->DeleteHolder(m_holder)) {
			LogInfo("Leases: holder [{}] epoch [{}] removed at exit", m_holder.holder_id, m_holder.epoch);
		}
	}

private:
	// worker thread
	bool TryStart()
	{
		m_db = Connect(LeaseConnection(), "leases");
		if (!m_db) {
			LogError("Leases: the lease worker could not connect to the database; tries again in [{}] s", kStartRetryMs / 1000);
			return false;
		}
		hs::counters::DbStore counters(*m_db);
		const auto            epoch = hs::counters::NextEpoch(counters, hs::counters::kHolderEpoch);
		if (!epoch) {
			LogError("Leases: no holder epoch from hs_counters; tries again in [{}] s", kStartRetryMs / 1000);
			return false;
		}
		hs::lease::HolderRow row;
		row.machine    = hs::lease::MachineName();
#ifndef _WIN32
		row.pid        = static_cast<uint32_t>(getpid());
#endif
		row.holder_id  = hs::lease::ZoneHolderId(row.machine, row.pid, hs::lease::NewNonce());
		row.kind       = hs::lease::kKindZoneHost;
		row.epoch      = *epoch;
		row.proc_start = hs::lease::ProcStart();
		row.build      = hs::BuildId();
		auto store     = std::make_unique<hs::lease::DbStore>(*m_db);
		if (!store->WriteHolder(row)) {
			LogError("Leases: could not write the hs_holders row [{}]; tries again in [{}] s", row.holder_id, kStartRetryMs / 1000);
			return false;
		}
		store->PruneHolders();
		m_row    = row;
		m_holder = {row.holder_id, row.epoch};
		m_store  = std::move(store);
		LogInfo(
			"Leases: holder [{}] epoch [{}] (pid [{}], proc_start [{}], build [{}]); heartbeat [{}] ms, dead after [{}] s, "
			"zone-in wait [{}] ms, reconcile [{}] ms, transit [{}] s",
			m_row.holder_id, m_row.epoch, m_row.pid, m_row.proc_start, m_row.build, m_settings.holder_heartbeat_ms,
			m_settings.holder_dead_s, m_settings.zone_in_wait_ms, m_settings.lease_reconcile_ms, m_settings.transit_s
		);
		return true;
	}

	// worker thread: the queued acquires get "no holder" (the zones let those players in, logged); the rest is
	// dropped, as this process holds no lease row
	void FailQueued()
	{
		std::lock_guard lock(m_mutex);
		for (auto& job : m_jobs) {
			if (job.kind == Job::Kind::Acquire) {
				Answer a;
				a.token             = job.request.token;
				a.outcome.no_holder = true;
				m_answers[job.zone].push_back(std::move(a));
			}
		}
		m_jobs.clear();
	}

	void Run()
	{
		// its log lines go to the console and the file only, never the GM say or Discord hooks of the main loop
		EQEmuLogSys::MarkWorkerThread();
		hs::crash::SetThreadKind(hs::crash::ThreadKind::Db); // the crash record's thread kind (H5-4c)
		while (GetState() != State::Ready) {
			if (TryStart()) {
				m_state.store(State::Ready, std::memory_order_release);
				m_beat_thread = std::thread([this] { Beats(); });
				break;
			}
			m_db.reset();
			m_state.store(State::Failed, std::memory_order_release);
			FailQueued();
			std::unique_lock lock(m_mutex);
			if (m_cv.wait_for(lock, std::chrono::milliseconds(kStartRetryMs), [this] { return m_stop; })) {
				return;
			}
			m_state.store(State::Starting, std::memory_order_release);
		}
		for (;;) {
			std::deque<Job> batch;
			bool            stopping = false;
			{
				std::unique_lock lock(m_mutex);
				const auto ready = [this] { return m_stop || !m_jobs.empty(); };
				if (m_audit_retry.empty()) {
					m_cv.wait(lock, ready);
				}
				else {
					m_cv.wait_for(lock, std::chrono::milliseconds(kAuditRetryMs), ready);
				}
				batch.swap(m_jobs);
				stopping = m_stop;
			}
			for (auto& job : batch) {
				RunJob(job);
			}
			RetryAudits(stopping);
			if (stopping) {
				std::lock_guard lock(m_mutex);
				if (m_jobs.empty()) {
					return;
				}
			}
		}
	}

	// worker thread
	void RunJob(Job& job)
	{
		switch (job.kind) {
			case Job::Kind::Acquire: {
				Answer a;
				a.token   = job.request.token;
				a.outcome = m_store->Acquire(m_holder, job.request, m_settings.holder_dead_s);
				// Deliver before the zone can load the balance. A duplicate
				// answer must never edit a session that has already loaded it.
				if (job.currencies && !a.outcome.error && !a.outcome.no_holder && hs::lease::Takes(a.outcome.decision) &&
				    a.outcome.decision != hs::lease::Decision::TakeOwn &&
				    (!a.outcome.before || a.outcome.before->lease_token != job.request.token) &&
				    !hs::currency::Deliver(*m_db, m_holder, job.request, *job.currencies, m_settings.holder_dead_s)) {
					LogWarning("Leases: currency adjustment delivery could not be confirmed for character [{}]",
						job.request.character_id);
				}
				std::lock_guard lock(m_mutex);
				m_answers[job.zone].push_back(std::move(a));
				break;
			}
			case Job::Kind::Release: {
				const auto n = m_store->Release(m_holder, job.character_id, job.token);
				if (!n) {
					LogWarning("Leases: release of character [{}] failed; reconcile frees it", job.character_id);
				}
				else {
					LogDebug("Leases: released character [{}] token [{:016x}] ([{}] row)", job.character_id, job.token, *n);
				}
				break;
			}
			case Job::Kind::Transit: {
				const auto n = m_store->Transit(
					m_holder, job.character_id, job.token, job.zone_id, job.instance_id, m_settings.transit_s
				);
				if (!n) {
					LogWarning("Leases: transit of character [{}] failed; reconcile frees it", job.character_id);
				}
				else {
					LogDebug(
						"Leases: character [{}] in transit to zone [{}] instance [{}] ([{}] row)",
						job.character_id, job.zone_id, job.instance_id, *n
					);
				}
				break;
			}
			case Job::Kind::Reconcile: {
				const auto n = m_store->Reconcile(m_holder, job.keep);
				if (!n) {
					LogWarning("Leases: reconcile failed");
				}
				else if (*n > 0) {
					LogInfo("Leases: reconcile removed [{}] lease rows no loaded client has", *n);
				}
				break;
			}
			case Job::Kind::Audit: {
				// W5-5d (world-ha.md 6.5): after the unit's rollback, on this connection, outside any unit
				std::string error;
				if (hs::audit::Write(*m_db, job.audit, &error)) {
					LogInfo("Leases: poison audit row written for characters [{}]", job.audit.target_key);
				}
				else {
					LogWarning("Leases: poison audit row for characters [{}] not written ([{}]); tried again every [{}] ms",
						job.audit.target_key, error, kAuditRetryMs);
					m_audit_retry.push_back({std::move(job.audit), NowMs(), NowMs() + kAuditRetryMs});
				}
				break;
			}
		}
	}

	// worker thread: poison audit rows the DB refused (it was down: the reason the unit failed) are tried again
	void RetryAudits(bool stopping)
	{
		const uint64_t now = NowMs();
		for (auto it = m_audit_retry.begin(); it != m_audit_retry.end();) {
			if (!stopping && now < it->next_ms) {
				++it;
				continue;
			}
			std::string error;
			if (hs::audit::Write(*m_db, it->entry, &error)) {
				LogInfo("Leases: poison audit row written for characters [{}] after a retry", it->entry.target_key);
				it = m_audit_retry.erase(it);
				continue;
			}
			if (stopping || now - it->first_ms >= kAuditGiveUpMs) {
				LogError("Leases: poison audit row for characters [{}] given up ([{}]): {} {}", it->entry.target_key,
					error, it->entry.message, it->entry.before.value_or(""));
				it = m_audit_retry.erase(it);
				continue;
			}
			it->next_ms = now + kAuditRetryMs;
			++it;
		}
	}

	// heartbeat thread: its own connection, so a queue of slow acquires never delays it past holder_dead_s
	void Beats()
	{
		EQEmuLogSys::MarkWorkerThread();
		hs::crash::SetThreadKind(hs::crash::ThreadKind::Db); // the crash record's thread kind (H5-4c)
		std::unique_ptr<Database>           db;
		std::unique_ptr<hs::lease::DbStore> store;
		hs::lease::Heartbeat                last = hs::lease::Heartbeat::Ok;
		for (;;) {
			{
				std::unique_lock lock(m_mutex);
				if (m_beat_cv.wait_for(lock, std::chrono::milliseconds(m_settings.holder_heartbeat_ms), [this] { return m_stop; })) {
					return;
				}
			}
			if (!db) {
				db = Connect(BeatConnection(), "lease-heartbeat");
				if (!db) {
					m_beat_failed.store(true, std::memory_order_release);
					if (last != hs::lease::Heartbeat::Error) {
						LogWarning("Leases: holder [{}] heartbeat could not connect (DB)", m_row.holder_id);
					}
					last = hs::lease::Heartbeat::Error;
					continue;
				}
				store = std::make_unique<hs::lease::DbStore>(*db);
			}
			const auto h = store->HeartbeatHolder(m_row);
			m_beat_failed.store(h == hs::lease::Heartbeat::Error, std::memory_order_release);
			if (h != last || h != hs::lease::Heartbeat::Ok) {
				switch (h) {
					case hs::lease::Heartbeat::Ok:
						LogInfo("Leases: holder [{}] heartbeat ok again", m_row.holder_id);
						break;
					case hs::lease::Heartbeat::Missing:
						LogWarning("Leases: holder row [{}] was missing; written again with epoch [{}]", m_row.holder_id, m_row.epoch);
						break;
					case hs::lease::Heartbeat::Superseded:
						LogError(
							"Leases: holder row [{}] has another epoch: another process wrote this holder id",
							m_row.holder_id
						);
						m_superseded = true;
						break;
					case hs::lease::Heartbeat::Error:
						if (last != hs::lease::Heartbeat::Error) {
							LogWarning("Leases: holder [{}] heartbeat failed (DB)", m_row.holder_id);
						}
						break;
				}
			}
			last = h;
		}
	}

	void PushReconcile(hs::lease::Pairs keep) // under m_mutex
	{
		Job job;
		job.kind = Job::Kind::Reconcile;
		job.keep = std::move(keep);
		m_jobs.push_back(std::move(job));
	}

	hs::lease::Settings                          m_settings;   // set before the threads start
	std::unique_ptr<Database>                    m_db;         // worker thread (Stop after the join)
	std::unique_ptr<hs::lease::DbStore>          m_store;      // worker thread (Stop after the join)
	hs::lease::HolderRow                         m_row;        // set before Ready
	hs::lease::Holder                            m_holder;     // set before Ready
	std::atomic<State>                           m_state{State::Starting};
	std::thread                                  m_thread;
	std::thread                                  m_beat_thread;
	std::mutex                                   m_mutex;
	// the job queue's: only the worker thread waits on it, so Post's notify_one always reaches the worker. The
	// heartbeat thread waits on its own (a shared one let a notify_one wake the heartbeat instead, and an acquire
	// sat in the queue until the next post: the zone-in refused "no answer from the DB" after zone_in_wait_ms)
	std::condition_variable                      m_cv;
	std::condition_variable                      m_beat_cv;    // the heartbeat's wait; Stop wakes it
	std::deque<Job>                              m_jobs;
	std::map<uint32_t, std::deque<Answer>>       m_answers;    // by zone
	hs::lease::ReconcileRounds                   m_rounds;     // set in Launch
	uint32_t                                     m_last_zone = 0;
	bool                                         m_stop      = false;
	std::atomic<bool>                            m_superseded{false};
	std::atomic<bool>                            m_beat_failed{false}; // W5-5d's busy refusal
	struct AuditRetry {
		hs::audit::Entry entry;
		uint64_t         first_ms = 0;
		uint64_t         next_ms  = 0;
	};
	std::deque<AuditRetry>                       m_audit_retry; // worker thread only
};

// One zone's side (class Z: per zone, thread_local from H5-3a; zone thread only).
struct ZoneSide {
	uint32_t            id = 0; // the worker's id for this zone (0: not registered yet)
	hs::lease::ZoneGate gate;
	bool                superseded_logged = false;
	uint64_t            next_no_lease_log = 0;
	uint32_t            no_lease_count    = 0;
};
thread_local ZoneSide g_zone;

// Process-wide (class H): the worker is made once, under g_worker_mutex, and never destroyed before Stop. A plain
// pointer, never destroyed at static destruction: a process that leaves through std::exit (not Stop) must not
// std::terminate on a joinable thread; the threads end with the process and the holder row with the heartbeat timeout.
std::mutex           g_worker_mutex;
std::atomic<Worker*> g_worker{nullptr};

void WriteFencedMarker(const hs::lease::HolderRow& row)
{
	// world-ha.md 2.5: run/<name>.fenced, one line, plain write(2), no DB
	std::error_code ec;
	const auto      dir = std::filesystem::path(PathManager::Instance()->GetServerPath()) / "run";
	std::filesystem::create_directories(dir, ec);
	const auto line = fmt::format("{} {} 76 holder row superseded\n", row.pid, row.proc_start);
#ifndef _WIN32
	const auto path = (dir / (row.holder_id + ".fenced")).string();
	const int  fd   = open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
	if (fd >= 0) {
		(void) !write(fd, line.data(), line.size());
		close(fd);
	}
#endif
}

// This zone's id at the worker, registering it at first use.
uint32_t ZoneId(Worker* w)
{
	if (g_zone.id == 0) {
		g_zone.id = w->Register();
		g_zone.gate.SetWait(w->GetSettings().zone_in_wait_ms);
	}
	return g_zone.id;
}

void PostAcquire(Worker* w, const hs::lease::AcquireRequest& r)
{
	Job job;
	job.kind    = Job::Kind::Acquire;
	job.zone    = ZoneId(w);
	job.request = r;
	// The worker must never access a zone or its mutable definition list.
	if (CurrencyDelivery() && zone && !r.force && RuleI(Hailstorm, LeaseMode) == 2 && RuleI(Hailstorm, UnitMode) == 3) {
		auto& currencies = job.currencies.emplace();
		for (const auto& definition : zone->AlternateCurrencies) {
			currencies.emplace(definition.id, definition.item_id);
		}
	}
	w->Post(std::move(job));
}

// Is this client still at the loading screen waiting on `token`?
bool Waiting(uint32_t entity_id, uint64_t token)
{
	Client* c = entity_list.GetClientByID(static_cast<uint16>(entity_id));
	return c && c->LeaseWaiting(token);
}

void Apply(Worker* w, const std::vector<hs::lease::ZoneGate::Step>& steps)
{
	using Kind = hs::lease::ZoneGate::Step::Kind;
	for (const auto& s : steps) {
		switch (s.kind) {
			case Kind::Post:
				PostAcquire(w, s.request);
				break;
			case Kind::Release:
				PostRelease(s.request.character_id, s.request.token);
				break;
			case Kind::Grant:
			case Kind::Refuse: {
				if (!zone || !is_zone_loaded) {
					break; // no zone to load into (ZoneShutdown cleared the gate; this is the belt to it)
				}
				Client* c = entity_list.GetClientByID(static_cast<uint16>(s.entity_id));
				if (!c || !c->LeaseWaiting(s.request.token)) {
					break;
				}
				if (s.kind == Kind::Grant) {
					c->OnLeaseGranted(s);
				}
				else {
					c->OnLeaseRefused(s);
				}
				break;
			}
		}
	}
}

} // namespace

bool CurrencyDelivery()
{
	const auto& settings = EQEmuConfig::get()->HailstormZoneHostDefaults;
	return settings.isObject() && settings["currency_delivery"].isBool() && settings["currency_delivery"].asBool();
}

hs::lease::Mode Mode()
{
	return hs::lease::ModeFromRule(RuleI(Hailstorm, LeaseMode));
}

const hs::lease::Settings& Settings()
{
	return EQEmuConfig::get()->ClusterLease;
}

void Ensure()
{
	if (g_worker.load(std::memory_order_acquire) || Mode() == hs::lease::Mode::Off) {
		return;
	}
	std::lock_guard lock(g_worker_mutex);
	if (g_worker.load(std::memory_order_acquire)) {
		return;
	}
	auto* w = new Worker();
	w->Launch();
	g_worker.store(w, std::memory_order_release);
}

hs::lease::Holder Holder()
{
	Worker* w = g_worker.load(std::memory_order_acquire);
	return w ? w->GetHolder() : hs::lease::Holder{};
}

bool BeginAcquire(Client* client, const hs::lease::AcquireRequest& request)
{
	if (!client || Mode() == hs::lease::Mode::Off) {
		return false;
	}
	Ensure();
	Worker* w = g_worker.load(std::memory_order_acquire);
	if (!w || w->GetState() == Worker::State::Failed) {
		if (CurrencyDelivery()) return false; // caller refuses unleased entry
		// the gate fails open: no lease worker must not lock every player out. Logged once per 30 s per zone.
		++g_zone.no_lease_count;
		const uint64_t now = NowMs();
		if (now >= g_zone.next_no_lease_log) {
			LogError(
				"Leases: the lease worker has no holder row (it tries again every [{}] s); [{}] zone-in(s) entered "
				"without a lease (Hailstorm:LeaseMode [{}]), the last [{}] character [{}]",
				kStartRetryMs / 1000, g_zone.no_lease_count, hs::lease::ModeName(Mode()), client->GetName(),
				client->CharacterID()
			);
			g_zone.no_lease_count    = 0;
			g_zone.next_no_lease_log = now + kNoLeaseLogMs;
		}
		return false;
	}
	ZoneId(w);
	const auto step = g_zone.gate.Begin(client->GetID(), request, NowMs());
	PostAcquire(w, step.request);
	return true;
}

void Forget(uint64 token)
{
	g_zone.gate.Forget(token);
}

void PostRelease(uint32 character_id, uint64 token)
{
	Worker* w = g_worker.load(std::memory_order_acquire);
	if (!w || token == 0) {
		return;
	}
	Job job;
	job.kind         = Job::Kind::Release;
	job.character_id = character_id;
	job.token        = token;
	w->Post(std::move(job));
}

void PostTransit(uint32 character_id, uint64 token, uint32 zone_id, uint32 instance_id)
{
	Worker* w = g_worker.load(std::memory_order_acquire);
	if (!w || token == 0) {
		return;
	}
	Job job;
	job.kind         = Job::Kind::Transit;
	job.character_id = character_id;
	job.token        = token;
	job.zone_id      = zone_id;
	job.instance_id  = instance_id;
	w->Post(std::move(job));
}

bool PostAudit(const hs::audit::Entry& entry)
{
	Worker* w = g_worker.load(std::memory_order_acquire);
	if (!w || w->GetState() != Worker::State::Ready) {
		return false;
	}
	Job job;
	job.kind  = Job::Kind::Audit;
	job.audit = entry;
	w->Post(std::move(job));
	return true;
}

bool DbUnhealthy()
{
	Worker* w = g_worker.load(std::memory_order_acquire);
	if (!w) {
		return false;
	}
	const auto state = w->GetState();
	return state == Worker::State::Failed || (state == Worker::State::Ready && w->BeatFailed());
}

void ReconcileSoon()
{
	if (Worker* w = g_worker.load(std::memory_order_acquire)) {
		w->ReconcileSoon();
	}
}

void Process()
{
	// A hot rule change must not grant a delayed adjustment job early.
	const auto mode = CurrencyDelivery() ? hs::lease::Mode::Enforce : Mode();
	if (mode != hs::lease::Mode::Off) {
		Ensure(); // the mode turned on at run time: the holder row comes now, not at the first zone-in
	}
	Worker* w = g_worker.load(std::memory_order_acquire);
	if (!w) {
		return;
	}
	const uint32_t id     = ZoneId(w);
	const uint64_t now    = NowMs();
	const bool     loaded = zone && is_zone_loaded;
	if (!loaded) {
		g_zone.gate.Clear(); // nobody can be loaded into a zone that is not there
	}

	for (auto& a : w->TakeAnswers(id)) {
		Apply(w, g_zone.gate.OnAnswer(a.token, a.outcome, mode, now, Waiting));
	}
	Apply(w, g_zone.gate.Tick(mode, now, Waiting));

	// this zone's part of the holder's reconcile round: the (character, token) of every client here, pending ones
	// included. A zone that is not loaded has nobody in game (Zone::Shutdown saved and kicked everyone).
	if (const auto round = w->ReconcileDue(id)) {
		hs::lease::Pairs keep;
		if (loaded) {
			for (const auto& [eid, c] : entity_list.GetClientList()) {
				if (c && c->LeaseToken() != 0) {
					keep.emplace_back(c->CharacterID(), c->LeaseToken());
				}
			}
		}
		w->SubmitKeep(id, *round, keep);
	}

	if (w->Superseded()) {
		if (mode == hs::lease::Mode::Enforce) {
			LogError("Leases: holder [{}] superseded: fenced, exiting with 76 (world-ha.md 2.5)", w->Row().holder_id);
			WriteFencedMarker(w->Row());
			EQEmuLogSys::Instance()->CloseFileLogs();
			std::_Exit(76);
		}
		if (!g_zone.superseded_logged) {
			g_zone.superseded_logged = true;
			LogError("Leases: holder [{}] superseded: would fence and exit 76 (Hailstorm:LeaseMode is not 2)",
				w->Row().holder_id);
		}
	}
}

void ZoneShutdown()
{
	g_zone.gate.Clear();
}

void ZoneEnd()
{
	g_zone.gate.Clear();
	Worker* w = g_worker.load(std::memory_order_acquire);
	if (w && g_zone.id != 0) {
		w->Unregister(g_zone.id);
	}
	g_zone.id = 0;
}

void Stop()
{
	ZoneEnd(); // the calling thread's zone, if it has one (the host thread has none)
	Worker* w = g_worker.load(std::memory_order_acquire);
	if (!w) {
		return;
	}
	w->Stop();
	{
		std::lock_guard lock(g_worker_mutex);
		g_worker.store(nullptr, std::memory_order_release);
	}
	delete w;
}

} // namespace ZoneLeases
