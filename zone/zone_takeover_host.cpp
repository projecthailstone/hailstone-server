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
#include "zone/zone_takeover_host.h"
#include "common/eqemu_logsys.h"
#include "common/hs_tick_page.h"
#include "common/zone_state/delta.h"
#include "zone/zone_copy_host.h"
#include "zone/zone_takeover.h"
#include "zone/zone_thread_runner.h"

#include "fmt/format.h"

#include <algorithm>
#include <mutex>
#include <filesystem>
#include <fstream>
#include "common/hs_crash_ladder.h"
#include "common/hailstone/resume_host.h"
#include "common/hs_zone_copy.h"
#include <ctime>
#include "common/rulesys.h"

namespace hs::zonehost {

namespace zt  = hs::zone_thread;
namespace zto = hs::zone_takeover;

struct TakeoverHost::Queue {
	std::mutex                         mutex;
	std::vector<std::function<void()>> fns;
	std::function<void()>              wake;

	void Post(std::function<void()> fn)
	{
		{
			std::lock_guard<std::mutex> lock(mutex);
			fns.push_back(std::move(fn));
		}
		if (wake) {
			wake();
		}
	}
	std::vector<std::function<void()>> Take()
	{
		std::lock_guard<std::mutex>        lock(mutex);
		std::vector<std::function<void()>> out;
		out.swap(fns);
		return out;
	}
};

struct TakeoverHost::Job {
	std::string load;
	std::shared_ptr<std::string> recent;
	uint32_t                     id = 0;
	zto::Request                 req;
	ZoneSpec                     spec;
	Reply                        reply;
	std::shared_ptr<std::string> blob;
	uint64_t                     seq        = 0;
	uint64_t                     started_ms = 0;
	uint64_t                     booted_ms  = 0;
	bool                         started_zone = false;
	bool                         running    = false; // the zone-thread step was handed over
	bool                         done       = false;
	zto::Result                  result;
};

namespace {
uint64_t NowMs() { return hs::tickpage::MonotonicMs(); }

namespace fs = std::filesystem;
namespace cl = hs::crash_ladder;
namespace zs = hs::zone_state;

// The isolation process is on this same supervisor. Pass immutable bytes via a
// private file, with a name bound to this takeover and the fenced owner epoch.
fs::path StagePath(const zto::Request& r)
{
	return fs::path(hs::tickpage::StateDir()) / fmt::format("take-{}-{}-{}-{}", r.zone_id, r.instance_id,
		r.epoch, r.takeover_id);
}

std::string ReadBytes(const fs::path& path)
{
	std::ifstream input(path, std::ios::binary);
	return {std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
}

void Stage(const fs::path& path, const std::string& bytes)
{
	const auto temp = path.string() + ".tmp";
	std::ofstream output;
	output.exceptions(std::ios::failbit | std::ios::badbit);
	output.open(temp, std::ios::binary | std::ios::trunc);
	output.write(bytes.data(), bytes.size());
	output.close();
	fs::permissions(temp, fs::perms::owner_read | fs::perms::owner_write);
	fs::rename(temp, path);
}

nlohmann::json Prepare(const zto::Request& req, const nlohmann::json& history, const std::string& latest, uint64_t seq)
{
	const cl::Zone key{req.zone_id, req.instance_id};
	std::vector<cl::Incident> incidents;
	for (const auto& i : history) {
		const auto k = i.value("kind", "");
		auto kind = k == "crash" ? cl::Kind::Crash : k == "stuck" ? cl::Kind::Stuck :
			k == "load-failed" ? cl::Kind::LoadFailed : k == "rollback" ? cl::Kind::Rollback :
			k == "takeover" ? cl::Kind::Takeover : cl::Kind::Isolated;
		incidents.push_back({key, i.value("at_ms", 0ULL), kind, i.value("seq", 0ULL), i.value("host", "")});
	}
	const auto dir = fs::path(hs::tickpage::StateDir()) / fmt::format("{}-{}", req.zone, req.instance_id);
	std::vector<zs::KeptFull> fulls;
	if (fs::is_directory(dir)) {
		for (const auto& e : fs::directory_iterator(dir)) {
			if (e.path().extension() != ".hszs" || e.is_symlink() || !e.is_regular_file()) {
				continue;
			}
			zs::Header h;
			std::string error;
			if (zs::PeekHeader(ReadBytes(e.path()), h, error) && h.zone_id == key.id && h.instance_id == key.instance) {
				fulls.push_back({h.seq, h.wall_ms, e.path().filename().string()});
			}
		}
	}
	const auto now = uint64_t(std::time(nullptr)) * 1000;
	const auto d = cl::Decide(key, incidents, fulls, now, std::max(1, RuleI(ZoneState, CrashWindowMinutes)) * 60000ULL,
		std::max(0, RuleI(ZoneState, CrashRollbackSeconds)) * 1000ULL, seq);
	const auto stage = StagePath(req);
	std::string mode = "takeover";
	if (d.load == cl::Load::Rollback) {
		mode = "rollback";
		for (const auto& f : fulls) {
			if (f.seq == d.rollback_seq) {
				Stage(stage.string() + ".old", ReadBytes(dir / f.name));
				break;
			}
		}
	} else if (d.load == cl::Load::Fresh) {
		mode = "fresh";
	} else if (d.load == cl::Load::Down) {
		mode = "down";
	}
	if (d.quarantine != cl::Quarantine::None) {
		auto root = dir.parent_path() / "quarantine";
		auto quarantine = root / fmt::format("{}-{}-{}-{}", req.zone, req.instance_id, now, req.epoch);
		fs::create_directories(quarantine);
		Stage(quarantine / "incident.txt", nlohmann::json{{"seq", seq}, {"load", mode}, {"history", history}}.dump(2));
		Stage(quarantine / "latest.hszs", latest);
		// Only prune directories created here, never follow links or
		// discard another tool's files in the shared state directory.
		for (const auto& entry : fs::directory_iterator(root)) {
			std::error_code ec;
			if (entry.is_symlink() || !entry.is_directory() ||
			    !fs::is_regular_file(entry.path() / "incident.txt", ec)) {
				continue;
			}
			auto modified = entry.last_write_time(ec);
			if (!ec && modified + std::chrono::hours(24 * 7) < fs::file_time_type::clock::now()) {
				fs::remove_all(entry.path(), ec);
			}
		}
		for (const auto& f : fulls) {
			if (d.quarantine == cl::Quarantine::All || f.seq == seq) {
				fs::rename(dir / f.name, quarantine / f.name);
			}
		}
	}
	if (d.load != cl::Load::Down) {
		Stage(stage, latest);
	}
	return {{"op", zto::op::kZoneTakeover}, {"load", mode}, {"seq", d.rollback_seq ? d.rollback_seq : seq},
		{"note", d.skipped_rollback ? "rollback skipped: no eligible older full" : mode}};
}
} // namespace

TakeoverHost::TakeoverHost(Driver &driver, CopyHost &copier, std::string host)
	: m_driver(driver), m_copier(copier), m_host(std::move(host)), m_queue(std::make_shared<Queue>())
{
	m_queue->wake = [&driver] { driver.Notify(); };
}

TakeoverHost::~TakeoverHost() = default;

TakeoverHost::Job *TakeoverHost::JobById(uint32_t id)
{
	for (auto &j : m_jobs) {
		if (j->id == id) {
			return j.get();
		}
	}
	return nullptr;
}

void TakeoverHost::OnRequest(const nlohmann::json &body, Reply reply)
{
	zto::Request req;
	std::string  why;
	const auto refuse = [&](const std::string &reason, hs::hosts::Status status) {
		LogWarning("[host] Takeover of [{}@{}] refused: {}", req.zone, req.instance_id, reason);
		zto::Result r;
		r.reason = reason;
		reply(zto::ResultJson(r), status);
	};
	if (!zto::ParseRequest(body, req, why)) {
		refuse(why, hs::hosts::Status::Refused);
		return;
	}
	if (body.contains("redirect")) {
		const auto port = hs::zone_copy::JsonU64(body, "redirect_port");
		hs::resume::Target owner{HAILSTONE_RESUME_ROLE_OWNER, static_cast<uint16_t>(port),
			hs::zone_copy::JsonStr(body, "redirect")};
		if (port > 65535 || !hs::resume::ValidTarget(owner) || !m_copier.LastCopy(req)) {
			refuse("invalid isolated owner or stale source", hs::hosts::Status::Refused);
			return;
		}
		hs::resume::ZoneRegistry::Host().BackupBeat(req.zone_id, req.instance_id, owner, NowMs(), 60000);
		reply({{"op", zto::op::kZoneTakeover}, {"ok", true}}, hs::hosts::Status::Ok);
		return;
	}
	ZoneSpec spec;
	spec.name      = req.zone;
	spec.instance  = req.instance_id;
	spec.is_static = req.is_static;
	spec.shadow    = true;
	if (m_driver.RefusesStarts()) {
		refuse("this host is shutting down", hs::hosts::Status::Refused);
		return;
	}
	for (const auto &j : m_jobs) {
		if (j->spec == spec && !j->done) {
			refuse("a takeover of the zone runs here already", hs::hosts::Status::Refused);
			return;
		}
	}
	if (m_driver.Find(spec)) {
		refuse("the zone runs here already", hs::hosts::Status::Refused);
		return;
	}
	auto blob = std::make_shared<std::string>();
	auto recent = std::make_shared<std::string>();
	const auto mode = hs::zone_copy::JsonStr(body, "load");
	uint64_t seq = 0;
	try {
		if (mode.empty()) {
			const auto *rx = m_copier.LastCopy(req);
			if (!rx) {
				refuse("no good copy matches the primary, zone and owner epoch", hs::hosts::Status::Refused);
				return;
			}
			*blob = rx->ToFull(true);
			seq = rx->map().seq();
			if (blob->empty()) {
				refuse("the copy did not make a full", hs::hosts::Status::Failed);
				return;
			}
			if (body.value("prepare", false)) {
				if (req.zone.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_") != std::string::npos) {
					refuse("invalid staging key", hs::hosts::Status::Refused);
					return;
				}
				reply(Prepare(req, body.at("history"), *blob, seq), hs::hosts::Status::Ok);
				return;
			}
		} else {
			const auto stage = StagePath(req);
			*recent = ReadBytes(stage);
			zs::Header h;
			if (!zs::PeekHeader(*recent, h, why) || !zto::MatchesCopy(req, req.from_host, h)) {
				refuse("isolated copy does not match the zone and epoch", hs::hosts::Status::Refused);
				return;
			}
			*blob = mode == "rollback" ? ReadBytes(stage.string() + ".old") : *recent;
			if (!zs::PeekHeader(*blob, h, why) || h.zone_id != req.zone_id || h.instance_id != req.instance_id ||
			    h.seq != hs::zone_copy::JsonU64(body, "seq")) {
				refuse("isolated snapshot mismatch", hs::hosts::Status::Refused);
				return;
			}
			seq = h.seq;
			fs::remove(stage);
			if (mode == "rollback") {
				fs::remove(stage.string() + ".old");
			}
		}
	} catch (const std::exception& e) {
		refuse(e.what(), hs::hosts::Status::Failed);
		return;
	}
	auto j        = std::make_unique<Job>();
	j->id         = m_next_id++;
	j->req        = req;
	j->spec       = spec;
	j->blob       = std::move(blob);
	j->seq        = seq;
	j->load = mode;
	j->recent = std::move(recent);
	j->started_ms = NowMs();
	if (!m_driver.Start(spec, &why)) {
		refuse("the zone did not start: " + why, hs::hosts::Status::Failed);
		return;
	}
	if (on_start) {
		on_start(spec, req.zone_id);
	}
	j->reply        = std::move(reply);
	j->started_zone = true;
	LogInfo("[host] Takeover [{}] of [{}] from [{}] ({}, epoch [{}]{}): the copy at seq [{}] ([{}] bytes); booting the "
		"zone frozen", j->id, spec.Text(), req.from_host, zto::CauseName(req.cause), req.epoch,
		req.require_expired ? ", once its lease has passed" : "", j->seq, j->blob->size());
	m_jobs.push_back(std::move(j));
}

void TakeoverHost::OnReport(const ZoneReport &r)
{
	for (auto &jp : m_jobs) {
		Job &j = *jp;
		if (!(j.spec == r.spec) || j.done) {
			continue;
		}
		switch (r.report.kind) {
			case zt::ReportKind::Started: {
				if (j.running) {
					break;
				}
				j.booted_ms = NowMs();
				auto *runner = m_driver.Find(j.spec);
				if (!runner) {
					Fail(j, "the zone went before its load");
					break;
				}
				auto           q    = m_queue;
				auto           blob = j.blob;
				const uint32_t id   = j.id;
				const uint64_t epoch = j.req.epoch;
				const bool     expired = j.req.require_expired;
				TakeoverHost  *self = this;
				const auto handed = runner->Exec([q, blob, id, epoch, expired, self, mode = j.load, recent = j.recent] {
					auto out = std::make_shared<hs::zone_takeover_z::Outcome>(
						hs::zone_takeover_z::Run(*blob, epoch, expired, mode, *recent));
					q->Post([self, id, out] {
						Job *jj = self->JobById(id);
						if (!jj || jj->done) {
							return;
						}
						if (!out->ok) {
							self->Fail(*jj, out->why);
							return;
						}
						auto &res        = jj->result;
						res.ok           = true;
						res.epoch        = out->epoch;
						res.uid_era      = out->uid_era;
						res.seq          = out->seq;
						res.digest       = out->digest;
						res.players      = out->players;
						res.leases_moved = out->leases_moved;
						res.effects      = out->effects;
						res.credits      = out->credits;
						res.take_ms      = out->take_ms;
						res.load_ms      = out->load_ms;
						self->Finish(*jj);
					});
					return std::string();
				});
				if (handed == 0) {
					Fail(j, "the zone's inbox refused the load");
					break;
				}
				j.running = true;
				break;
			}
			case zt::ReportKind::BootFailed:
				j.started_zone = false;
				Fail(j, r.report.text.empty() ? "the zone did not boot" : "the zone did not boot: " + r.report.text);
				break;
			case zt::ReportKind::Stopped:
				j.started_zone = false;
				Fail(j, fmt::format("the zone stopped before it ran (exit code {})", r.report.code));
				break;
			default:
				break;
		}
	}
}

void TakeoverHost::Fail(Job &j, const std::string &why)
{
	if (j.done) {
		return;
	}
	j.done = true;
	if (j.started_zone) {
		std::string stop_why;
		if (!m_driver.Stop(j.spec, zt::StopKind::Abandon, &stop_why)) {
			LogWarning("[host] Takeover [{}]: the shadow [{}] did not stop: {}", j.id, j.spec.Text(), stop_why);
		}
	}
	j.result.ok       = false;
	j.result.reason   = why;
	j.result.total_ms = NowMs() - j.started_ms;
	j.result.boot_ms  = j.booted_ms ? j.booted_ms - j.started_ms : 0;
	LogWarning("[host] Takeover [{}] of [{}] failed after [{}] ms: {}", j.id, j.spec.Text(), j.result.total_ms, why);
	if (j.reply) {
		j.reply(zto::ResultJson(j.result), hs::hosts::Status::Failed);
	}
}

void TakeoverHost::Finish(Job &j)
{
	auto *runner = m_driver.Find(j.spec);
	if (!runner || !runner->Post(zt::Command::MakeResume())) {
		Fail(j, "the loaded zone could not resume");
		return;
	}
	j.done = true;
	m_copier.TakenOver(j.req.zone, j.req.instance_id);
	j.result.total_ms = NowMs() - j.started_ms;
	j.result.boot_ms  = j.booted_ms ? j.booted_ms - j.started_ms : 0;
	LogInfo("[host] HS_TAKEOVER [{}] zone [{}] from [{}] cause [{}]: running here in [{}] ms (boot [{}] take [{}] load "
		"[{}]; hs-control's detection [{}] ms): epoch [{}] seq [{}] players [{}] leases [{}] effects [{}] credits [{}]",
		j.id, j.spec.Text(), j.req.from_host, zto::CauseName(j.req.cause), j.result.total_ms, j.result.boot_ms,
		j.result.take_ms, j.result.load_ms, j.req.detected_ms, j.result.epoch, j.result.seq, j.result.players,
		j.result.leases_moved, j.result.effects, j.result.credits);
	if (j.reply) {
		j.reply(zto::ResultJson(j.result), hs::hosts::Status::Ok);
	}
}

void TakeoverHost::Pump(uint64_t now_ms)
{
	for (auto &fn : m_queue->Take()) {
		fn();
	}
	for (auto &j : m_jobs) {
		if (!j->done && now_ms > j->started_ms + kBootWaitMs) {
			Fail(*j, fmt::format("the zone did not boot and load in {} ms", kBootWaitMs));
		}
	}
	// the finished jobs are kept a minute for Status
	m_jobs.erase(std::remove_if(m_jobs.begin(), m_jobs.end(), [&](const std::unique_ptr<Job> &j) {
		return j->done && now_ms > j->started_ms + 60000;
	}), m_jobs.end());
}

std::vector<std::string> TakeoverHost::Status() const
{
	std::vector<std::string> out;
	for (const auto &j : m_jobs) {
		out.push_back(fmt::format("takeover {} of {} from {}: {}", j->id, j->spec.Text(), j->req.from_host,
			!j->done ? (j->running ? "loading" : "booting") :
			j->result.ok ? fmt::format("running here ({} ms)", j->result.total_ms) : "failed: " + j->result.reason));
	}
	return out;
}

} // namespace hs::zonehost
