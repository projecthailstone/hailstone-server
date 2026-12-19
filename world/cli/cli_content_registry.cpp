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
#include "world/world_server_cli.h"

#include "common/content_apply.h"
#include "common/content_build.h"
#include "common/content_publish.h"
#include "common/content_registry.h"
#include "common/eqemu_logsys.h"
#include "common/rulesys.h"
#include "world/world_boot.h"
#include "world/worlddb.h"

#include <fmt/format.h>

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <iostream>

// content:build-registry: runs the boot apply as world does when it starts (content-registry.md 7.4, slice R3c): the
// tables' edits are applied, and the registry's segments of the served version are reused or built and named by
// "current". Then it exits. For running zone commands (tests:*) without a world.
void WorldserverCLI::ContentBuildRegistry(int argc, char **argv, argh::parser &cmd, std::string &description)
{
	description = "Runs the boot apply and publishes the content registry (items, spells, AAs) as world does at boot, for zones run without world";
	if (cmd[{"-h", "--help"}]) {
		return;
	}

	// the rule set and variables world boots with
	database.LoadVariables();
	std::string rule_set;
	if (database.GetVariable("RuleSet", rule_set) && !rule_set.empty()) {
		RuleManager::Instance()->LoadRules(&database, rule_set, false);
	}

	if (!WorldBoot::BuildContentRegistry()) {
		std::exit(1);
	}
}

// content:build-segments (docs/server/hot-patch-ops.md 4.5 item 4, slice D5-2b): this binary's segments of the
// content version the journal holds (the published one), for its own build hash, and its current.<build hash>. For a
// release whose content layout differs from the running one's: run from the new release's bin/ before its zones start,
// while the running world serves. It applies nothing, takes no publish lock and writes no database row; it never
// touches another build's files, the legacy "current" or hs_content_meta. Exits 0 when the segments are ready.
void WorldserverCLI::ContentBuildSegments(int argc, char **argv, argh::parser &cmd, std::string &description)
{
	description = "Builds this release's content registry segments of the published content version and writes its current.<build hash>, beside the running release's (hot patch)";
	if (cmd[{"-h", "--help"}]) {
		return;
	}

	// the rule set and variables world boots with
	database.LoadVariables();
	std::string rule_set;
	if (database.GetVariable("RuleSet", rule_set) && !rule_set.empty()) {
		RuleManager::Instance()->LoadRules(&database, rule_set, false);
	}
	WorldBoot::RegisterContentDomains();

	std::string layout_note;
	const auto  layout = hs::content::ContentLayoutHash(&layout_note);
	if (!layout_note.empty()) {
		std::cout << "content:build-segments: " << layout_note << std::endl;
	}
	const auto rules = hs::content::ItemBuildRulesFromServer(&database);
	const auto build = hs::content::BuildHash(rules);
	const auto root  = hs::content::Registry::Instance().Root();
	std::error_code ec;
	std::filesystem::create_directories(root, ec);

	hs::content::ApplyInput in;
	in.kind                 = hs::content::ApplyKind::Adopt;
	in.who                  = "build-segments";
	in.note                 = "world content:build-segments";
	in.segments_only        = true;
	in.rules                = rules;
	in.registry_root        = root;
	in.compact_percent      = static_cast<uint32>(std::clamp(RuleI(Content, RegistryCompactPercent), 0, 1000));
	in.segment_keep_minutes = static_cast<uint32>(std::max(0, RuleI(Content, SegmentKeepMinutes)));

	const auto out = hs::content::RunApply(content_db, in);
	const auto& r  = out.registry;
	const std::string head = fmt::format(
		"build [{}] (content layout [{}]) under [{}]", hs::content::Hex16(build),
		hs::content::Hex16(layout), root
	);
	if (!out.ok) {
		std::cout << fmt::format("content:build-segments: {}: FAILED: {}", head, out.error) << std::endl;
		std::exit(1);
	}
	if (!r.kept || !r.ready) {
		std::cout << fmt::format(
			"content:build-segments: {}: NOT READY: {}", head,
			r.note.empty() ? out.message : r.note
		) << std::endl;
		std::exit(1);
	}
	std::cout << fmt::format(
		"content:build-segments: {}: set [{}] version [{}] {}{}; wrote [{}]", head, hs::content::Hex16(r.set_id),
		r.version, r.note, r.stale ? " (STALE: rows edited since wait for an apply)" : "",
		hs::content::CurrentName(r.build_hash)
	) << std::endl;
}

// content:retire-layout {layout|own} (hot-patch-ops.md 4.5.1, slice D5-2b): removes the current.<hash> files of a
// release's content layout that no world or zone runs any more (and the legacy "current" when it names that layout),
// then prunes as a publish does, so that release's segments go (PruneSegments keeps every version a "current" names).
// D5-6 runs it, when the two releases' layouts differ, at a deploy's commit (the old release's binary, `own`) and
// rollback (the new one's); by hand: after a release is gone. `own` is needed to retire this binary's own layout. It
// touches no database row. Exit 0 when done.
void WorldserverCLI::ContentRetireLayout(int argc, char **argv, argh::parser &cmd, std::string &description)
{
	description = "Retires another release's content layout: removes its current.<build hash> files so its registry segments are pruned (hot patch)";

	std::vector<std::string> arguments = {"{layout: 16 hex digits, or own}"};
	std::vector<std::string> options   = {};
	if (cmd[{"-h", "--help"}]) {
		return;
	}
	EQEmuCommand::ValidateCmdInput(arguments, options, cmd, argc, argv);

	// "own": this binary's layout (the retired release's own world binary, run once none of its processes runs)
	const std::string arg    = cmd(2).str();
	const bool        own    = arg == "own";
	uint64            layout = own ? hs::content::ContentLayoutHash() : 0;
	if (!own && !hs::content::ParseLayoutHash(arg, layout)) {
		std::cout << fmt::format(
			"content:retire-layout: [{}] is not a content layout (16 hex digits) or \"own\"", arg
		) << std::endl;
		std::exit(1);
	}
	const auto  root = hs::content::Registry::Instance().Root();
	std::string error;
	if (!hs::content::RetireLayout(root, layout, own, error)) {
		std::cout << fmt::format("content:retire-layout: layout [{}] under [{}]: FAILED: {}", hs::content::Hex16(layout),
			root, error) << std::endl;
		std::exit(1);
	}
	std::cout << fmt::format("content:retire-layout: layout [{}] under [{}]: its current files are gone",
		hs::content::Hex16(layout), root) << std::endl;

	// prune now, as a publish would: every version a remaining "current" names stays, and files younger than
	// Content:SegmentKeepMinutes (a zone of the retired release may still be mapping them)
	database.LoadVariables();
	std::string rule_set;
	if (database.GetVariable("RuleSet", rule_set) && !rule_set.empty()) {
		RuleManager::Instance()->LoadRules(&database, rule_set, false);
	}
	const auto all = hs::content::AllCurrent(root);
	hs::content::Manifest keep;
	std::string           why;
	if (all.empty() || !hs::content::ReadPublishedManifest(root, all.front().set_id, all.front().version,
		all.front().build_hash, keep, why)) {
		std::cout << "content:retire-layout: no readable current left to prune by; the next publish prunes" << std::endl;
		return;
	}
	std::vector<std::string> warnings;
	const auto keep_for = std::chrono::minutes(std::max(0, RuleI(Content, SegmentKeepMinutes)));
	const size_t removed = hs::content::PruneSegments(root, keep, keep_for, &warnings);
	for (const auto& w : warnings) {
		std::cout << "content:retire-layout: " << w << std::endl;
	}
	std::cout << fmt::format(
		"content:retire-layout: pruned {} file(s) (files newer than {} minutes stay until a later prune)", removed,
		keep_for.count()
	) << std::endl;
}
