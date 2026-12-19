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
#include "common/content_audit.h"

#include "common/database.h"
#include "common/json/json.hpp"

#include "fmt/format.h"

namespace hs::content {

namespace {

const char* ActionFor(ApplyKind kind)
{
	switch (kind) {
	case ApplyKind::Boot: return "content.boot";
	case ApplyKind::Undo: return "content.undo";
	case ApplyKind::Rollback: return "content.rollback";
	case ApplyKind::ImportApply: return "content.import";
	case ApplyKind::Publish: return "content.publish";
	default: return "content.apply";
	}
}

} // namespace

hs::audit::Entry AuditEntryFor(const AppliedVersion& v)
{
	using nlohmann::json;

	hs::audit::Entry e;
	e.action = ActionFor(v.kind);
	e.result = "ok";
	if (!v.actor.source.empty()) {
		e.source     = v.actor.source;
		e.admin_id   = v.actor.admin_id;
		e.admin_name = v.actor.name.empty() ? v.who : v.actor.name;
		e.role       = v.actor.role;
		e.request_id = v.actor.request_id;
	}
	else {
		e.source     = v.kind == ApplyKind::Boot ? "system" : "world";
		e.admin_name = v.who;
	}
	e.target_type     = "content";
	e.target_key      = fmt::format("{{\"set\":\"{:016x}\"}}", v.set_id);
	e.content_version = v.version;

	json domains = json::array();
	for (uint32 d = 0; d < 32; ++d) {
		if (v.domains & (1u << d)) {
			domains.push_back(d);
		}
	}
	json keys = json::array();
	for (size_t i = 0; i < v.keys.size() && i < kAuditKeysMax; ++i) {
		keys.push_back(json::array({v.keys[i].first, v.keys[i].second}));
	}
	json after{
		{"set", fmt::format("{:016x}", v.set_id)},
		{"version", v.version},
		{"from_version", v.from_version},
		{"added", v.added},
		{"changed", v.changed},
		{"removed", v.removed},
		{"domains", domains},
		{"keys", keys},
		{"keys_total", v.keys.size()},
	};
	e.after = after.dump(-1, ' ', false, json::error_handler_t::replace);

	e.message = fmt::format(
		"Content version {} ({}) by {}{}{}; {} added, {} changed, {} removed",
		v.version,
		ApplyKindName(v.kind),
		e.admin_name.empty() ? std::string("?") : e.admin_name,
		v.note.empty() ? "" : ": ",
		v.note,
		v.added,
		v.changed,
		v.removed
	);
	return e;
}

hs::audit::Entry QuestReloadAuditEntry(const AuditActor& actor, const std::string& zones, bool reset_timers)
{
	hs::audit::Entry e;
	e.source      = actor.source.empty() ? "world" : actor.source;
	e.admin_id    = actor.admin_id;
	e.admin_name  = actor.name;
	e.role        = actor.role;
	e.request_id  = actor.request_id;
	e.action      = "quests.reload";
	e.result      = "ok";
	e.target_type = "zones";
	e.target_key  = nlohmann::json(zones == "*" ? nlohmann::json("*") : nlohmann::json::array({zones})).dump();
	e.message     = fmt::format(
		"quests reloaded{} in {} by {}",
		reset_timers ? " (timers reset)" : "",
		zones == "*" ? std::string("every zone") : zones,
		actor.name.empty() ? std::string("?") : actor.name
	);
	return e;
}

AuditSink HsAuditSink()
{
	return [](Database& db, const AppliedVersion& version, std::string& error) {
		return hs::audit::Write(db, AuditEntryFor(version), &error);
	};
}

} // namespace hs::content
