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
#include "hs-control/deploys.h"

#include "common/database.h"
#include "common/database/database_update.h"
#include "common/hs_release.h"
#include "common/rulesys.h"

#include "fmt/format.h"

#include <algorithm>
#include <fstream>
#include <set>
#include <sstream>

namespace hs::control::deploy {

namespace fs = std::filesystem;

namespace {

std::string ReadFile(const fs::path& p)
{
	std::ifstream in(p, std::ios::binary);
	std::stringstream ss;
	ss << in.rdbuf();
	return ss.str();
}

// The release folder a path names: a link to .../releases/<name> (or to <name>), or a folder of that name.
std::string NameOfPath(const fs::path& p)
{
	std::error_code ec;
	if (fs::is_symlink(p, ec)) {
		auto target = fs::read_symlink(p, ec);
		if (!ec) {
			auto name = target.lexically_normal().filename().string();
			if (name.empty()) {
				name = target.lexically_normal().parent_path().filename().string();
			}
			if (hs::release::IsReleaseName(name)) {
				return name;
			}
		}
	}
	auto canon = fs::weakly_canonical(p, ec);
	if (!ec && hs::release::IsReleaseName(canon.filename().string())) {
		return canon.filename().string();
	}
	return "";
}

std::string Text(const char* s)
{
	return s ? std::string(s) : std::string();
}

json TextOrNull(const char* s)
{
	return s ? json(std::string(s)) : json(nullptr);
}

json JsonOrNull(const char* s)
{
	if (!s) {
		return nullptr;
	}
	auto j = json::parse(s, nullptr, false);
	return j.is_discarded() ? json(std::string(s)) : j;
}

std::string Dump(const json& j)
{
	return j.dump(-1, ' ', false, json::error_handler_t::replace);
}

std::string MsTime(int64_t ms)
{
	return ms > 0 ? fmt::format("FROM_UNIXTIME({}.{:03d})", ms / 1000, static_cast<int>(ms % 1000)) : std::string("NOW(3)");
}

// "7000-7024" -> {7000, 7024}
bool ParseRange(const json& v, int& low, int& high)
{
	if (!v.is_string()) {
		return false;
	}
	const auto s    = v.get<std::string>();
	const auto dash = s.find('-');
	if (dash == std::string::npos) {
		return false;
	}
	try {
		low  = std::stoi(s.substr(0, dash));
		high = std::stoi(s.substr(dash + 1));
	}
	catch (...) {
		return false;
	}
	return low <= high;
}

} // namespace

// --- Release folders ---

std::vector<std::string> ReleaseNames(const fs::path& dir)
{
	std::vector<std::string> out;
	std::error_code          ec;
	for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
		const auto name = it->path().filename().string();
		if (hs::release::IsReleaseName(name) && it->is_directory(ec)) {
			out.push_back(name);
		}
	}
	std::sort(out.begin(), out.end());
	return out;
}

std::optional<json> ReadManifest(const fs::path& dir, const std::string& name, std::string& error)
{
	const auto file = dir / name / std::string(hs::release::kManifestFile);
	std::error_code ec;
	if (!fs::is_regular_file(file, ec)) {
		error = fmt::format("{} has no release.json", name);
		return std::nullopt;
	}
	auto m = json::parse(ReadFile(file), nullptr, false);
	if (m.is_discarded()) {
		error = fmt::format("{}/release.json is not JSON", name);
		return std::nullopt;
	}
	std::string why;
	if (!hs::release::CheckManifest(m, &why)) {
		error = fmt::format("{}: {}", name, why);
		return std::nullopt;
	}
	m["release"] = name;
	return m;
}

std::string SwitchRelease(const fs::path& root, const std::string& from, const std::string& to)
{
	try {
		for (const auto& name : {from, to}) {
			if (name.empty() || name == "." || name == ".." || fs::path(name).has_parent_path() ||
			    !fs::is_regular_file(root / "releases" / name / "release.json")) {
				return "missing or invalid staged release " + name;
			}
		}
		const auto current = CommittedRelease(root);
		if (current == to && RollbackRelease(root) == from) {
			return {}; // resumed between the rename and the step record
		}
		if (!current.empty() && current != from) {
			return "committed release changed during deployment";
		}
		const auto replace = [](const fs::path& path, const fs::path& target) {
			auto tmp = path;
			tmp += ".deploy-tmp";
			if (fs::is_symlink(tmp)) {
				fs::remove(tmp);
			}
			fs::create_symlink(target, tmp);
			fs::rename(tmp, path);
		};
		replace(root / "state" / "previous-release", fs::path("..") / "releases" / from);
		replace(root / "current", fs::path("releases") / to);
		return {};
	} catch (const fs::filesystem_error& e) {
		return e.what();
	}
}

std::string CommittedRelease(const fs::path& server_dir)
{
	return NameOfPath(server_dir / "current");
}

std::string RollbackRelease(const fs::path& server_dir)
{
	const auto      p = server_dir / "state" / "previous-release";
	std::error_code ec;
	if (fs::is_symlink(p, ec) || fs::is_directory(p, ec)) {
		return NameOfPath(p);
	}
	if (fs::is_regular_file(p, ec)) {
		std::istringstream in(ReadFile(p));
		std::string        line;
		std::getline(in, line);
		while (!line.empty() && (line.back() == '\r' || line.back() == ' ' || line.back() == '\n')) {
			line.pop_back();
		}
		auto name = fs::path(line).lexically_normal().filename().string();
		return hs::release::IsReleaseName(name) ? name : std::string();
	}
	return "";
}

json ReleaseSummary(const json& m, const std::string& state, const std::vector<std::string>& nodes, bool local)
{
	return json{
		{"release", m.value("release", m.value("sha", std::string()))},
		{"sha", m.value("sha", std::string())},
		{"build_id", m.value("build_id", std::string())},
		{"dev", m.value("dev", false)},
		{"built_at", m.value("built_at", std::string())},
		{"state", state},
		{"nodes", nodes},
		{"local", local},
	};
}

// --- The cluster picture ---

static bool ActiveProcess(const json& p)
{
	const auto state = p.value("state", std::string());
	return state == "running" || state == "stopping" || state == "backoff" || state == "waiting";
}

void AddCluster(Live& live, const json& processes, const json& world_zones)
{
	struct Block {
		size_t host;
		int    low, high;
	};
	std::vector<Block> blocks;
	if (processes.contains("nodes") && processes["nodes"].is_array()) {
		for (const auto& n : processes["nodes"]) {
			if (!n.value("connected", false)) {
				continue;
			}
			const auto node = n.value("node", std::string());
			Machine    m;
			m.name          = node;
			m.node_protocol = n.value("node_protocol", 0);
			if (n.contains("port_pool") && n["port_pool"].is_object()) {
				const auto& pool = n["port_pool"];
				m.free_blocks  = pool.value("free", 0);
				m.spare_blocks = pool.value("spare", 0);
				// The pool comes with the hello, every metrics event and every exit; the process table can be newer
				// still (a start between two metrics). Blocks the table shows leased are never free.
				if (pool.contains("blocks") && pool["blocks"].is_array() && n.contains("processes") && n["processes"].is_array()) {
					int leased = 0;
					for (const auto& p : n["processes"]) {
						if (p.is_object() && p.contains("ports") && p["ports"].is_string() && !p["ports"].get<std::string>().empty()) {
							++leased;
						}
					}
					m.free_blocks = std::min(m.free_blocks, std::max(0, static_cast<int>(pool["blocks"].size()) - leased));
				}
			}
			live.machines.push_back(m);
			if (!n.contains("processes") || !n["processes"].is_array()) {
				continue;
			}
			for (const auto& p : n["processes"]) {
				if (p.value("kind", std::string()) != "zonehost" || !ActiveProcess(p)) {
					continue;
				}
				Host h;
				h.name    = p.value("name", std::string());
				h.node    = node;
				h.machine = node;
				h.release = p.contains("release") && p["release"].is_string() ? p["release"].get<std::string>() : std::string();
				live.hosts.push_back(h);
				int low = 0, high = 0;
				if (p.contains("ports") && ParseRange(p["ports"], low, high)) {
					blocks.push_back(Block{live.hosts.size() - 1, low, high});
				}
			}
		}
	}
	if (!world_zones.is_array()) {
		return;
	}
	for (const auto& z : world_zones) {
		Zone zone;
		zone.short_name = z.value("short_name", std::string());
		zone.zone_id    = z.value("zone_id", 0u);
		zone.instance   = z.value("instance", 0u);
		zone.players    = z.value("players", 0);
		zone.port       = z.value("port", 0);
		zone.booting    = z.value("booting", false);
		if (zone.zone_id == 0 && zone.short_name.empty()) {
			continue; // a zone server that holds no zone
		}
		bool placed = false;
		for (const auto& b : blocks) {
			if (zone.port >= b.low && zone.port <= b.high) {
				live.hosts[b.host].zones.push_back(zone);
				placed = true;
				break;
			}
		}
		if (!placed) {
			live.loose.push_back(zone);
		}
	}
}

std::vector<std::string> RunningReleases(const json& processes, const std::string& committed)
{
	std::set<std::string> out;
	if (!committed.empty()) {
		out.insert(committed);
	}
	if (processes.contains("nodes") && processes["nodes"].is_array()) {
		for (const auto& n : processes["nodes"]) {
			if (!n.value("connected", false) || !n.contains("processes") || !n["processes"].is_array()) {
				continue;
			}
			for (const auto& p : n["processes"]) {
				if (p.contains("release") && p["release"].is_string() && !p["release"].get<std::string>().empty() &&
					ActiveProcess(p)) {
					out.insert(p["release"].get<std::string>());
				}
			}
		}
	}
	return {out.begin(), out.end()};
}

// --- Records ---

bool ReadDbState(Database& db, Live& live, std::string& error)
{
	DatabaseUpdate upd;
	upd.SetDatabase(&db);
	const auto v = upd.GetDatabaseVersions();
	live.db_server = v.server_database_version;
	live.db_bots   = v.bots_database_version;
	live.bots_enabled = RuleB(Bots, Enabled);
	if (!upd.LoadApplied(&live.applied, nullptr)) {
		error = "cannot read hs_migrations_applied";
		return false;
	}
	live.db_known = true;
	for (const auto& e : DatabaseUpdate::CustomEntries()) {
		live.custom_phases[e.version] =
			hs::migrations::PhaseName(hs::migrations::EffectivePhase(hs::migrations::Track::Custom, e));
	}
	return true;
}

bool SaveRelease(Database& db, const std::string& name, const json& manifest, const std::string& state, std::string& error)
{
	auto m = manifest;
	m.erase("release");
	auto r = db.QueryDatabase(fmt::format(
		"INSERT INTO hs_releases (sha, manifest, added_at, state) VALUES ('{}', '{}', NOW(3), '{}') "
		"ON DUPLICATE KEY UPDATE manifest = VALUES(manifest), state = VALUES(state)",
		db.Escape(name), db.Escape(Dump(m)), db.Escape(state)), false);
	if (!r.Success()) {
		error = r.ErrorMessage();
		return false;
	}
	return true;
}

bool MarkVerified(Database& db, const std::string& name, bool ok, const json& detail, std::string& error)
{
	auto r = db.QueryDatabase(fmt::format(
		"UPDATE hs_releases SET {}verify_detail = '{}' WHERE sha = '{}'", ok ? "verified_at = NOW(3), " : "",
		db.Escape(Dump(detail)), db.Escape(name)), false);
	if (!r.Success()) {
		error = r.ErrorMessage();
		return false;
	}
	return true;
}

json ReleaseRows(Database& db)
{
	json out = json::object();
	auto r   = db.QueryDatabase(
		std::string("SELECT sha, UNIX_TIMESTAMP(added_at), UNIX_TIMESTAMP(verified_at), verify_detail, state FROM hs_releases"), false);
	if (!r.Success()) {
		return out;
	}
	for (auto row = r.begin(); row != r.end(); ++row) {
		out[Text(row[0])] = json{
			{"added_at", row[1] ? json(static_cast<int64_t>(std::stod(row[1]))) : json(nullptr)},
			{"verified_at", row[2] ? json(static_cast<int64_t>(std::stod(row[2]))) : json(nullptr)},
			{"verify_detail", JsonOrNull(row[3])},
			{"row_state", Text(row[4])},
		};
	}
	return out;
}

uint64_t SaveDeploy(Database& db, const DeployRecord& rec, std::string& error)
{
	db.TransactionBegin();
	auto r = db.QueryDatabase(fmt::format(
		"INSERT INTO hs_deploys (from_sha, to_sha, state, active, dry_run, options, started_by, source, started_at, ended_at) "
		"VALUES ('{}', '{}', '{}', NULL, {}, '{}', '{}', '{}', {}, {})",
		db.Escape(rec.from), db.Escape(rec.to), db.Escape(rec.state), rec.dry_run ? 1 : 0, db.Escape(Dump(rec.options)),
		db.Escape(rec.started_by.substr(0, 64)), db.Escape(rec.source.substr(0, 16)), MsTime(rec.started_ms),
		rec.ended_ms ? MsTime(rec.ended_ms) : std::string("NULL")), false);
	if (!r.Success()) {
		error = r.ErrorMessage();
		db.TransactionRollback();
		return 0;
	}
	const uint64_t id  = r.LastInsertedID();
	int            seq = 0;
	for (const auto& s : rec.steps) {
		auto sr = db.QueryDatabase(fmt::format(
			"INSERT INTO hs_deploy_steps (deploy_id, seq, phase, target, state, started_at, ended_at, detail) "
			"VALUES ({}, {}, '{}', '{}', '{}', {}, {}, '{}')",
			id, ++seq, db.Escape(s.phase), db.Escape(s.target.substr(0, 128)), db.Escape(s.state), MsTime(s.started_ms),
			s.ended_ms ? MsTime(s.ended_ms) : std::string("NULL"), db.Escape(Dump(s.detail))), false);
		if (!sr.Success()) {
			error = sr.ErrorMessage();
			db.TransactionRollback();
			return 0;
		}
	}
	auto c = db.TransactionCommit();
	if (!c.Success()) {
		error = c.ErrorMessage();
		return 0;
	}
	return id;
}

uint64_t StartDeploy(Database& db, const DeployRecord& rec, std::string& error, bool& busy)
{
	busy = false;
	db.TransactionBegin();
	auto r = db.QueryDatabase(fmt::format(
		"INSERT INTO hs_deploys (from_sha, to_sha, state, active, dry_run, options, started_by, source, started_at) "
		"VALUES ('{}', '{}', '{}', 1, 0, '{}', '{}', '{}', {})",
		db.Escape(rec.from), db.Escape(rec.to), db.Escape(rec.state.empty() ? std::string("running") : rec.state),
		db.Escape(Dump(rec.options)), db.Escape(rec.started_by.substr(0, 64)), db.Escape(rec.source.substr(0, 16)),
		MsTime(rec.started_ms)), false);
	if (!r.Success()) {
		busy  = r.ErrorNumber() == 1062; // ER_DUP_ENTRY on the unique key `active`
		error = busy ? std::string("another deploy is active (hs_deploys.active)") : r.ErrorMessage();
		db.TransactionRollback();
		return 0;
	}
	const uint64_t id  = r.LastInsertedID();
	int            seq = 0;
	for (auto s : rec.steps) {
		if (s.detail.is_object() && s.detail.contains("run") && s.detail["run"].is_object()) {
			s.detail["run"]["id"] = id;
		}
		std::string why;
		if (!SaveStep(db, id, ++seq, s, why)) {
			error = why;
			db.TransactionRollback();
			return 0;
		}
	}
	auto c = db.TransactionCommit();
	if (!c.Success()) {
		error = c.ErrorMessage();
		return 0;
	}
	return id;
}

bool SaveStep(Database& db, uint64_t id, int seq, const StepRecord& s, std::string& error)
{
	auto r = db.QueryDatabase(fmt::format(
		"INSERT INTO hs_deploy_steps (deploy_id, seq, phase, target, state, started_at, ended_at, detail) "
		"VALUES ({}, {}, '{}', '{}', '{}', {}, {}, '{}') ON DUPLICATE KEY UPDATE state = VALUES(state), "
		"started_at = VALUES(started_at), ended_at = VALUES(ended_at), detail = VALUES(detail)",
		id, seq, db.Escape(s.phase), db.Escape(s.target.substr(0, 128)), db.Escape(s.state), MsTime(s.started_ms),
		s.ended_ms ? MsTime(s.ended_ms) : std::string("NULL"), db.Escape(Dump(s.detail))), false);
	if (!r.Success()) {
		error = r.ErrorMessage();
		return false;
	}
	return true;
}

bool UpdateDeploy(Database& db, uint64_t id, const json& row, std::string& error)
{
	std::vector<std::string> sets;
	if (row.contains("state") && row["state"].is_string()) {
		sets.push_back(fmt::format("state = '{}'", db.Escape(row["state"].get<std::string>())));
	}
	if (row.contains("active") && row["active"].is_boolean()) {
		sets.push_back(row["active"].get<bool>() ? "active = 1" : "active = NULL");
	}
	if (row.contains("ended_ms") && row["ended_ms"].is_number_integer()) {
		sets.push_back(fmt::format("ended_at = {}", MsTime(row["ended_ms"].get<int64_t>())));
	}
	for (const auto* k : {"gtid_before_expand", "gtid_after_expand"}) {
		if (row.contains(k) && row[k].is_string()) {
			sets.push_back(fmt::format("{} = '{}'", k, db.Escape(row[k].get<std::string>().substr(0, 255))));
		}
	}
	if (sets.empty()) {
		return true;
	}
	std::string joined;
	for (const auto& s : sets) {
		joined += (joined.empty() ? "" : ", ") + s;
	}
	auto r = db.QueryDatabase(fmt::format("UPDATE hs_deploys SET {} WHERE id = {}", joined, id), false);
	if (!r.Success()) {
		error = r.ErrorMessage();
		return false;
	}
	return true;
}

json ActiveDeploy(Database& db, std::string& error)
{
	auto r = db.QueryDatabase(std::string("SELECT id FROM hs_deploys WHERE active = 1 LIMIT 1"), false);
	if (!r.Success()) {
		error = r.ErrorMessage();
		return nullptr;
	}
	if (r.RowCount() == 0) {
		return nullptr;
	}
	auto row = r.begin();
	return GetDeploy(db, std::stoull(row[0]), error);
}

std::string GtidNow(Database& db)
{
	auto r = db.QueryDatabase(std::string("SELECT @@GLOBAL.gtid_current_pos"), false);
	if (!r.Success() || r.RowCount() != 1) {
		return "";
	}
	auto row = r.begin();
	return row[0] ? row[0] : "";
}

namespace {

constexpr const char* kDeployColumns =
	"id, from_sha, to_sha, state, active, dry_run, options, started_by, source, UNIX_TIMESTAMP(started_at), "
	"UNIX_TIMESTAMP(ended_at), gtid_before_expand, gtid_after_expand";

json DeployRow(auto& row)
{
	auto t = [](const char* s) { return s ? json(static_cast<int64_t>(std::stod(s))) : json(nullptr); };
	return json{
		{"id", std::stoull(row[0])},
		{"from", Text(row[1])},
		{"to", Text(row[2])},
		{"state", Text(row[3])},
		{"active", row[4] != nullptr},
		{"dry_run", Text(row[5]) == "1"},
		{"options", JsonOrNull(row[6])},
		{"started_by", Text(row[7])},
		{"source", Text(row[8])},
		{"started_at", t(row[9])},
		{"ended_at", t(row[10])},
		{"gtid_before_expand", TextOrNull(row[11])},
		{"gtid_after_expand", TextOrNull(row[12])},
	};
}

} // namespace

json ListDeploys(Database& db, int limit, std::string& error)
{
	json out = json::array();
	auto r   = db.QueryDatabase(fmt::format("SELECT {} FROM hs_deploys ORDER BY id DESC LIMIT {}", kDeployColumns,
		std::clamp(limit, 1, 500)), false);
	if (!r.Success()) {
		error = r.ErrorMessage();
		return out;
	}
	for (auto row = r.begin(); row != r.end(); ++row) {
		out.push_back(DeployRow(row));
	}
	return out;
}

json GetDeploy(Database& db, uint64_t id, std::string& error)
{
	auto r = db.QueryDatabase(fmt::format("SELECT {} FROM hs_deploys WHERE id = {}", kDeployColumns, id), false);
	if (!r.Success()) {
		error = r.ErrorMessage();
		return nullptr;
	}
	if (r.RowCount() == 0) {
		return nullptr;
	}
	auto first = r.begin();
	auto d     = DeployRow(first);
	auto s   = db.QueryDatabase(fmt::format(
		"SELECT seq, phase, target, state, UNIX_TIMESTAMP(started_at), UNIX_TIMESTAMP(ended_at), detail "
		"FROM hs_deploy_steps WHERE deploy_id = {} ORDER BY seq", id), false);
	json steps = json::array();
	if (s.Success()) {
		for (auto row = s.begin(); row != s.end(); ++row) {
			steps.push_back(json{
				{"seq", std::stoi(row[0])},
				{"phase", Text(row[1])},
				{"target", Text(row[2])},
				{"state", Text(row[3])},
				{"started_at", row[4] ? json(std::stod(row[4])) : json(nullptr)},
				{"ended_at", row[5] ? json(std::stod(row[5])) : json(nullptr)},
				{"detail", JsonOrNull(row[6])},
			});
		}
	}
	d["steps"] = steps;
	return d;
}

} // namespace hs::control::deploy
