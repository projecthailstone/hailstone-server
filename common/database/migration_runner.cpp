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
#include "common/database/migration_runner.h"

#include "common/json/json.hpp"

#include "fmt/format.h"

#include <algorithm>
#include <fstream>
#include <set>
#include <utility>

namespace hs::migrations {

namespace {

bool IsLowerHex(std::string_view s)
{
	return std::all_of(s.begin(), s.end(), [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); });
}

std::vector<const ManifestEntry*> Sorted(const std::vector<ManifestEntry>& entries)
{
	std::vector<const ManifestEntry*> v;
	v.reserve(entries.size());
	for (const auto& e : entries) {
		v.push_back(&e);
	}
	std::ranges::sort(v, {}, &ManifestEntry::version);
	return v;
}

std::string Trim(std::string s)
{
	const auto b = s.find_first_not_of(" \t\r\n");
	const auto e = s.find_last_not_of(" \t\r\n");
	return b == std::string::npos ? std::string() : s.substr(b, e - b + 1);
}

// the release a path names: a link into releases/<name>[/...], a folder with release.json, or a file naming it
std::string ReleaseOf(const std::filesystem::path& p)
{
	std::error_code ec;
	std::filesystem::path target;
	if (std::filesystem::is_symlink(p, ec) || std::filesystem::is_directory(p, ec)) {
		target = std::filesystem::weakly_canonical(p, ec);
		if (ec) {
			return {};
		}
		// a link to releases/<name>/bin names <name>
		if (target.filename() == "bin") {
			target = target.parent_path();
		}
	}
	else if (std::filesystem::is_regular_file(p, ec)) {
		std::ifstream f(p);
		std::string   line;
		std::getline(f, line);
		target = Trim(line);
		if (target.filename() == "bin") {
			target = target.parent_path();
		}
	}
	else {
		return {};
	}
	// a release folder says its own commit
	if (std::ifstream f(target / "release.json"); f) {
		try {
			const auto j = nlohmann::json::parse(f);
			if (j.contains("sha") && j["sha"].is_string()) {
				const auto sha = j["sha"].get<std::string>();
				if (sha.size() == 40 && IsLowerHex(sha)) {
					return sha;
				}
			}
		}
		catch (const std::exception&) {
		}
	}
	std::string name = target.filename().string();
	if (name.empty()) {
		name = target.parent_path().filename().string();
	}
	// "<sha40>" or "<sha40>-dev-<stamp>": the commit is the first 40 characters
	if (name.size() >= 40 && IsLowerHex(std::string_view(name).substr(0, 40))) {
		return name.substr(0, 40);
	}
	return {};
}

} // namespace

const char* TrackName(Track t)
{
	switch (t) {
		case Track::Server: return "server";
		case Track::Bots: return "bots";
		case Track::Custom: return "custom";
	}
	return "?";
}

const char* PhaseName(MigrationPhase p)
{
	switch (p) {
		case MigrationPhase::Unset: return "unset";
		case MigrationPhase::Expand: return "expand";
		case MigrationPhase::Data: return "data";
		case MigrationPhase::Contract: return "contract";
		case MigrationPhase::Offline: return "offline";
	}
	return "?";
}

std::optional<MigrationPhase> ParsePhase(std::string_view name)
{
	for (auto p : {MigrationPhase::Expand, MigrationPhase::Data, MigrationPhase::Contract, MigrationPhase::Offline}) {
		if (name == PhaseName(p)) {
			return p;
		}
	}
	return std::nullopt;
}

bool ParsePhaseList(std::string_view text, PhaseSet* out, std::string* error)
{
	PhaseSet set = 0;
	size_t   pos = 0;
	while (pos <= text.size()) {
		const auto  comma = text.find(',', pos);
		const auto  part  = text.substr(pos, comma == std::string_view::npos ? std::string_view::npos : comma - pos);
		if (part == "all") {
			set |= kAllPhases;
		}
		else if (auto p = ParsePhase(part)) {
			set |= Bit(*p);
		}
		else {
			if (error) {
				*error = fmt::format(
					"unknown phase [{}]: expand, data, contract, offline or all, separated by commas", part
				);
			}
			return false;
		}
		if (comma == std::string_view::npos) {
			break;
		}
		pos = comma + 1;
	}
	*out = set;
	return true;
}

std::string PhaseListName(PhaseSet phases)
{
	if ((phases & kAllPhases) == kAllPhases) {
		return "all";
	}
	std::string s;
	for (auto p : {MigrationPhase::Expand, MigrationPhase::Data, MigrationPhase::Contract, MigrationPhase::Offline}) {
		if (phases & Bit(p)) {
			s += s.empty() ? "" : ",";
			s += PhaseName(p);
		}
	}
	return s.empty() ? "none" : s;
}

MigrationPhase EffectivePhase(Track track, const ManifestEntry& e)
{
	if (e.phase == MigrationPhase::Unset && track != Track::Custom) {
		return MigrationPhase::Offline; // owner answer 4.36
	}
	return e.phase;
}

bool Applied::Has(int version) const
{
	if (auto it = rows.find(version); it != rows.end()) {
		return !it->second.stale;
	}
	return version <= high_water;
}

int ContiguousHigh(const std::vector<ManifestEntry>& entries, const Applied& applied)
{
	std::set<int> have;
	for (const auto& e : entries) {
		have.insert(e.version);
	}
	int v = 0;
	while (have.contains(v + 1) && applied.Has(v + 1)) {
		++v;
	}
	return std::max(v, applied.high_water);
}

bool SameRelease(std::string_view a, std::string_view b)
{
	if (a.size() < 7 || b.size() < 7 || !IsLowerHex(a) || !IsLowerHex(b)) {
		return false;
	}
	const auto n = std::min(a.size(), b.size());
	return a.substr(0, n) == b.substr(0, n);
}

std::string ContractRefusal(const ManifestEntry& e, const ReleaseState& state)
{
	if (!state.cluster) {
		return {}; // one build at a time: nothing older can still read what the entry removes
	}
	if (e.after_release.empty()) {
		return "a contract entry without after_release";
	}
	if (state.committed.empty()) {
		return fmt::format("no committed release: waits for release [{}] to be committed", e.after_release);
	}
	auto at_or_after = [&](const std::string& release) -> std::optional<bool> {
		if (SameRelease(release, e.after_release)) {
			return true;
		}
		if (state.at_or_after) {
			return state.at_or_after(release, e.after_release);
		}
		return std::nullopt;
	};
	// both releases (hot-patch-ops.md 5.2): either may be the older one. After a rollback deploy (7.6) current is the
	// older R and previous-release the newer T, so checking only one of them would let R lose what it reads.
	std::vector<std::pair<const char*, const std::string*>> releases = {{"committed", &state.committed}};
	if (!state.rollback.empty()) {
		releases.emplace_back("rollback", &state.rollback);
	}
	for (const auto& [which, release] : releases) {
		const auto ok = at_or_after(*release);
		if (!ok.has_value()) {
			return fmt::format(
				"the {} release [{}] is not known to be [{}] or later (after_release)", which, *release, e.after_release
			);
		}
		if (!*ok) {
			return fmt::format("the {} release [{}] is older than after_release [{}]", which, *release, e.after_release);
		}
	}
	return {};
}

ReleaseState LoadReleaseState(const std::filesystem::path& root, bool cluster)
{
	ReleaseState s;
	s.cluster   = cluster;
	s.committed = ReleaseOf(root / "current");
	s.rollback  = ReleaseOf(root / "state" / "previous-release");
	return s;
}

const char* OutcomeName(Outcome o)
{
	switch (o) {
		case Outcome::Applied: return "applied";
		case Outcome::AlreadyApplied: return "already applied";
		case Outcome::Warmed: return "warm-up";
		case Outcome::SkippedPhase: return "pending, phase not run";
		case Outcome::Refused: return "refused";
		case Outcome::Failed: return "failed";
	}
	return "?";
}

int Report::Count(Outcome o) const
{
	return static_cast<int>(std::ranges::count(steps, o, &Step::outcome));
}

Report RunCustom(const std::vector<ManifestEntry>& entries, Applied& applied, const RunOptions& options, Store& store)
{
	Report report;
	bool   applying = false;
	for (const ManifestEntry* e : Sorted(entries)) {
		if (e->version > options.binary_high || applied.Has(e->version)) {
			continue;
		}
		const auto phase = EffectivePhase(Track::Custom, *e);
		Step       step{e->version, e->description, phase, Outcome::SkippedPhase, {}};
		auto       done = [&](Outcome o, std::string detail = {}) {
			step.outcome = o;
			step.detail  = std::move(detail);
			report.steps.push_back(step);
		};

		if (phase == MigrationPhase::Unset) {
			done(Outcome::Refused, "a custom entry without a phase");
			continue;
		}
		if (!(options.phases & Bit(phase))) {
			done(Outcome::SkippedPhase);
			continue;
		}
		std::string missing;
		for (int n : e->needs) {
			if (!applied.Has(n)) {
				missing += missing.empty() ? std::to_string(n) : fmt::format(", {}", n);
			}
		}
		if (!missing.empty()) {
			done(Outcome::Refused, fmt::format("needs [{}], not applied", missing));
			continue;
		}
		if (phase == MigrationPhase::Contract) {
			if (auto why = ContractRefusal(*e, options.release); !why.empty()) {
				done(Outcome::Refused, why);
				continue;
			}
		}

		const bool warmup = phase == MigrationPhase::Data && options.data_warmup;
		std::string error;
		// A data entry's check can't see rows the old build changed after the warm-up converted them (stale, not
		// NULL), so the pass that counts (the commit's, or the one after a rollback marked it stale) always runs it
		// in full; data entries are idempotent (hot-patch-ops.md 5.1 rules 3 and 4). Only a warm-up trusts the check.
		const bool trust_check = phase != MigrationPhase::Data || warmup;
		if (trust_check && !store.NeedsRun(*e)) {
			if (warmup) {
				done(Outcome::Warmed, "its check says there is nothing to do");
				continue;
			}
			if (!store.Record(*e, phase, &error)) {
				done(Outcome::Failed, fmt::format("recording it: {}", error));
				report.failed = true;
				break;
			}
			applied.rows[e->version] = AppliedRow{phase, false};
			done(Outcome::AlreadyApplied);
			continue;
		}
		if (!applying) {
			store.BeforeFirstApply();
			applying = true;
		}
		if (!store.Apply(*e, &error)) {
			done(Outcome::Failed, error);
			report.failed = true;
			break;
		}
		if (warmup) {
			done(Outcome::Warmed, "not marked applied: the pass that counts runs at the deploy's commit");
			continue;
		}
		if (!store.Record(*e, phase, &error)) {
			done(Outcome::Failed, fmt::format("ran, but recording it failed: {}", error));
			report.failed = true;
			break;
		}
		applied.rows[e->version] = AppliedRow{phase, false};
		done(Outcome::Applied);
	}
	return report;
}

int FirstBlockedVersion(Track track, const std::vector<ManifestEntry>& entries, int low, int high, PhaseSet phases)
{
	for (const ManifestEntry* e : Sorted(entries)) {
		if (e->version > low && e->version <= high && !(phases & Bit(EffectivePhase(track, *e)))) {
			return e->version;
		}
	}
	return 0;
}

int RequiredExpandVersion(const std::vector<ManifestEntry>& entries, int required)
{
	int v = 0;
	for (const auto& e : entries) {
		if (e.version <= required && EffectivePhase(Track::Custom, e) == MigrationPhase::Expand) {
			v = std::max(v, e.version);
		}
	}
	return v;
}

std::vector<std::string> CheckBoot(const std::vector<ManifestEntry>& custom, const Applied& applied, const BootInputs& in)
{
	std::vector<std::string> missing;
	if (in.db_server < in.binary_server) {
		missing.push_back(fmt::format(
			"server (upstream) migrations: database at [{}], this build needs [{}] (offline: a maintenance window, "
			"world database:updates --phase offline)", in.db_server, in.binary_server
		));
	}
	if (in.binary_bots > 0 && in.db_bots < in.binary_bots) {
		missing.push_back(fmt::format(
			"bots migrations: database at [{}], this build needs [{}] (offline: a maintenance window, "
			"world database:updates --phase offline)", in.db_bots, in.binary_bots
		));
	}
	for (const ManifestEntry* e : Sorted(custom)) {
		const auto phase = EffectivePhase(Track::Custom, *e);
		// an entry without a phase is treated as required: it can't be shown to be harmless to skip
		if (e->version > in.required || (phase != MigrationPhase::Expand && phase != MigrationPhase::Unset)) {
			continue;
		}
		if (!applied.Has(e->version)) {
			missing.push_back(fmt::format(
				"custom migration [{}] [{}] ({}) is not applied", e->version, e->description, PhaseName(phase)
			));
		}
	}
	return missing;
}

bool IsBatched(const ManifestEntry& e)
{
	return e.sql.find(kBatchToken) != std::string::npos;
}

std::string BatchSql(const std::string& sql, int batch_rows)
{
	std::string out = sql;
	const auto  n   = std::to_string(std::max(1, batch_rows));
	for (size_t pos = out.find(kBatchToken); pos != std::string::npos; pos = out.find(kBatchToken, pos + n.size())) {
		out.replace(pos, kBatchToken.size(), n);
	}
	return out;
}

int MaxBatchPasses(int batch_rows)
{
	return static_cast<int>(kMaxBatchedRows / static_cast<uint64_t>(std::max(1, batch_rows))) + 1;
}

BatchResult RunBatches(const std::function<bool(uint64_t* rows, std::string* error)>& pass, int batch_rows)
{
	BatchResult r;
	const int   max_passes = MaxBatchPasses(batch_rows);
	for (;;) {
		if (r.passes >= max_passes) {
			r.error = fmt::format(
				"still matching rows after [{}] batches of [{}] ({} rows): its WHERE must exclude the rows it already "
				"converted (the connection counts rows matched, not rows changed)", r.passes, std::max(1, batch_rows),
				r.rows
			);
			return r;
		}
		uint64_t n = 0;
		if (!pass(&n, &r.error)) {
			return r;
		}
		++r.passes;
		r.rows += n;
		if (n == 0) {
			r.ok = true;
			return r;
		}
	}
}

const std::string& AppliedTableSql()
{
	static const std::string sql = R"(CREATE TABLE IF NOT EXISTS `hs_migrations_applied` (
  `set` varchar(16) NOT NULL COMMENT 'server, bots or custom',
  `version` int(11) NOT NULL,
  `phase` varchar(16) NOT NULL COMMENT 'expand, data, contract or offline',
  `state` enum('applied','stale') NOT NULL DEFAULT 'applied',
  `applied_at` datetime NOT NULL DEFAULT current_timestamp(),
  `release` varchar(64) NOT NULL DEFAULT '' COMMENT 'build id of the runner, or db_version for a recorded old entry',
  `gtid_after` varchar(255) NOT NULL DEFAULT '' COMMENT '@@gtid_current_pos after the entry',
  PRIMARY KEY (`set`,`version`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4)";
	return sql;
}

std::vector<std::string> LintEntries(Track track, const std::vector<ManifestEntry>& entries)
{
	std::vector<std::string> problems;
	std::set<int>            versions;
	for (const auto& e : entries) {
		if (!versions.insert(e.version).second) {
			problems.push_back(fmt::format("{} [{}]: the version is used twice", TrackName(track), e.version));
		}
	}
	for (const auto& e : entries) {
		const auto name  = fmt::format("{} [{}] [{}]", TrackName(track), e.version, e.description);
		const auto phase = EffectivePhase(track, e);
		if (phase == MigrationPhase::Unset) {
			problems.push_back(name + ": no phase (custom entries must name one)");
		}
		if (phase == MigrationPhase::Contract) {
			if (e.after_release.size() < 7 || e.after_release.size() > 40 || !IsLowerHex(e.after_release)) {
				problems.push_back(name + ": a contract entry needs after_release, a commit sha of 7-40 hex digits");
			}
		}
		else if (!e.after_release.empty()) {
			problems.push_back(name + ": after_release is for contract entries only");
		}
		for (int n : e.needs) {
			if (n >= e.version || !versions.contains(n)) {
				problems.push_back(fmt::format("{}: needs [{}], which is not an earlier entry", name, n));
			}
		}
		if (IsBatched(e) && phase != MigrationPhase::Data) {
			problems.push_back(name + ": {batch_rows} is for data entries only");
		}
	}
	return problems;
}

} // namespace hs::migrations
