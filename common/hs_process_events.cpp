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
#include "common/hs_process_events.h"

#include "fmt/format.h"

namespace hs::process_events {

using nlohmann::json;

const char* const kCreateSql = R"(
CREATE TABLE IF NOT EXISTS `hs_process_events` (
  `id` bigint unsigned NOT NULL AUTO_INCREMENT,
  `at` datetime NOT NULL,
  `node` varchar(64) NOT NULL DEFAULT '' COMMENT 'hs-node id',
  `process` varchar(64) NOT NULL COMMENT 'the process entry name (zonehost-1, world, ...)',
  `kind` varchar(16) NOT NULL COMMENT 'start, restart, exit, crash, give_up',
  `pid` int NOT NULL DEFAULT 0,
  `exit_code` int NULL DEFAULT NULL COMMENT 'an exit status; NULL for a signal or a start',
  `signal` int NOT NULL DEFAULT 0 COMMENT 'the signal that ended it, 0 none',
  `zone` varchar(64) NOT NULL DEFAULT '' COMMENT 'a zone host exit: the zone its crash record or tick page names',
  `detail` longtext NULL DEFAULT NULL COMMENT 'JSON: the event as hs-node sent it',
  PRIMARY KEY (`id`),
  KEY `process_at` (`process`, `at`),
  KEY `at` (`at`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;
)";

namespace {

std::string Str(const json& j, const char* key)
{
	const auto it = j.find(key);
	return it != j.end() && it->is_string() ? it->get<std::string>() : std::string();
}

int64_t Int(const json& j, const char* key, int64_t fallback = 0)
{
	const auto it = j.find(key);
	return it != j.end() && it->is_number_integer() ? it->get<int64_t>() : fallback;
}

bool Bool(const json& j, const char* key)
{
	const auto it = j.find(key);
	return it != j.end() && it->is_boolean() && it->get<bool>();
}

std::string ZoneText(const json& j)
{
	const auto zone = Str(j, "zone");
	if (zone.empty()) {
		return "";
	}
	const auto instance = Int(j, "instance");
	return instance > 0 ? fmt::format("{}@{}", zone, instance) : zone;
}

std::string Detail(const json& event)
{
	json d = event;
	if (d.is_object()) {
		d.erase("port_pool");
		d.erase("op");
	}
	return d.dump(-1, ' ', false, json::error_handler_t::replace);
}

} // namespace

std::string ZoneOf(const json& exit)
{
	if (const auto it = exit.find("breadcrumb"); it != exit.end() && it->is_string()) {
		const auto record = json::parse(it->get<std::string>(), nullptr, false);
		if (record.is_object()) {
			if (auto z = ZoneText(record); !z.empty()) {
				return z;
			}
		}
	}
	if (const auto it = exit.find("tick_page"); it != exit.end() && it->is_object()) {
		if (const auto st = it->find("stuck"); st != it->end() && st->is_object()) {
			return ZoneText(*st);
		}
	}
	return "";
}

Row FromExit(const json& exit)
{
	Row r;
	r.at      = Int(exit, "at");
	r.node    = Str(exit, "node");
	r.process = Str(exit, "name");
	r.pid     = static_cast<int>(Int(exit, "pid"));
	r.signal  = static_cast<int>(Int(exit, "signal"));
	if (const auto it = exit.find("status"); it != exit.end() && it->is_number_integer()) {
		r.exit_code = it->get<int>();
	}
	const auto reason = Str(exit, "reason");
	if (Bool(exit, "crash_loop")) {
		r.kind = kind::kGiveUp;
	}
	else if (reason == "crash" || reason == "hang" || (reason == "exit" && (!r.exit_code || *r.exit_code != 0))) {
		// a start that failed (no exit status) counts as abnormal too, as hs-node counts it
		r.kind = kind::kCrash;
	}
	else {
		r.kind = kind::kExit; // exit 0, stop, fenced
	}
	r.zone   = ZoneOf(exit);
	r.detail = Detail(exit);
	return r;
}

Row FromStarted(const json& started)
{
	Row r;
	r.at      = Int(started, "at");
	r.node    = Str(started, "node");
	r.process = Str(started, "name");
	r.pid     = static_cast<int>(Int(started, "pid"));
	r.kind    = Bool(started, "restart") ? kind::kRestart : kind::kStart;
	r.detail  = Detail(started);
	return r;
}

std::string InsertSql(const Row& row, const std::function<std::string(const std::string&)>& escape)
{
	const auto q = [&](const std::string& s, size_t max) { return fmt::format("'{}'", escape(s.substr(0, max))); };
	return fmt::format(
		"INSERT INTO `{}` (`at`, `node`, `process`, `kind`, `pid`, `exit_code`, `signal`, `zone`, `detail`) VALUES "
		"({}, {}, {}, {}, {}, {}, {}, {}, {})",
		kTable, row.at > 0 ? fmt::format("FROM_UNIXTIME({})", row.at) : std::string("NOW()"), q(row.node, 64),
		q(row.process, 64), q(row.kind, 16), row.pid, row.exit_code ? std::to_string(*row.exit_code) : "NULL",
		row.signal, q(row.zone, 64), row.detail.empty() ? std::string("NULL") : q(row.detail, 1u << 20)
	);
}

} // namespace hs::process_events
