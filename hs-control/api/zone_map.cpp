#include "hs-control/api/zone_map.h"
#include "common/hs_live_ops.h"
#include "fmt/format.h"

#include <algorithm>
#include <charconv>
#include <iterator>
#include <utility>

namespace hs::control::api {
namespace {
using http::Response;

Response Invalid()
{
	return Response::Error(400, "invalid", "Check the zone selection, filters and offset.");
}

Response Unavailable()
{
	return Response::Error(503, "unavailable", "Zone map data unavailable.");
}

constexpr auto projection =
	"z.id,z.zoneidnumber,z.version,z.short_name,z.long_name,z.expansion,z.canbind,z.cancombat,"
	"z.min_level,z.max_level,z.safe_x,z.safe_y,z.safe_z,z.type,z.castoutdoor,z.hotzone,z.canlevitate";
constexpr const char* summary_fields[] = {
	"id", "number", "version", "short", "long", "expansion", "bind", "combat", "min", "max", "x", "y", "z",
	"type", "outdoor", "hotzone", "levitate"
};
constexpr const char* point_fields[] = {"kind", "id", "version", "x", "y", "z", "heading", "label"};

json Summary(MySQLRequestRow& row)
{
	json fields = json::object();
	for (size_t i = 0; i < std::size(summary_fields); ++i) fields[summary_fields[i]] = row[i] ? row[i] : "";
	return fields;
}

bool ZoneId(const std::string& selection, uint32_t& id)
{
	return live::Number(selection, id) && id && id <= INT32_MAX && selection == std::to_string(id);
}

template<size_t N>
Response ReadLayer(Database& db, const std::string& sql, const char* key, const char* const (&columns)[N])
{
	auto result = db.QueryDatabase(sql);
	if (!result.Success()) return Unavailable();
	if (!result.RowCount()) return Response::Error(404, "missing", "Zone record not found.");

	const auto zone = Summary(result.begin());
	json points = json::array();
	for (auto r = result.begin(); r != result.end() && points.size() < 5000; ++r) {
		constexpr size_t start = std::size(summary_fields);
		if (!r[start]) continue;
		json fields = json::object();
		for (size_t i = 0; i < N; ++i)
			fields[columns[i]] = r[start + i] ? r[start + i] : "";
		points.push_back(std::move(fields));
	}
	return Ok({{"zone", zone}, {key, points}, {"more", result.RowCount() > 5000}});
}

Response Detail(Database& db, uint32_t id)
{
	// One Content snapshot, including zones with no points. Match the zone
	// loaders' version rules. These are stored definitions, so include even
	// rows gated by expansion, content flags or runtime spawn conditions.
	// PEQ door names can be latin1. Normalize all four UNION labels independently of the connection collation.
	const auto sql = fmt::format(
		"WITH selected_zone AS (SELECT {} FROM zone z WHERE z.id={}), "
		"map_points AS ("
		"SELECT 'spawn' AS kind,s.id,s.version,s.x,s.y,s.z,s.heading,CAST(s.spawngroupID AS CHAR CHARACTER SET utf8mb4) AS label "
		"FROM selected_zone z JOIN spawn2 s ON s.zone=z.short_name AND (s.version=z.version OR s.version=-1) "
		"UNION ALL SELECT 'door',d.id,d.version,d.pos_x,d.pos_y,d.pos_z,d.heading,CONVERT(d.name USING utf8mb4) "
		"FROM selected_zone z JOIN doors d ON d.zone=z.short_name AND (d.version=z.version OR d.version=-1) "
		"UNION ALL SELECT 'trap',t.id,t.version,t.x,t.y,t.z,NULL,CAST(t.effect AS CHAR CHARACTER SET utf8mb4) "
		"FROM selected_zone z JOIN traps t ON t.zone=z.short_name AND t.version=z.version "
		"UNION ALL SELECT 'exit',e.id,e.version,e.x,e.y,e.z,e.heading,CAST(e.target_zone_id AS CHAR CHARACTER SET utf8mb4) "
		"FROM selected_zone z JOIN zone_points e ON e.zone=z.short_name AND (e.version=z.version OR e.version=-1)) "
		"SELECT {},p.kind,p.id,p.version,p.x,p.y,p.z,p.heading,p.label "
		"FROM selected_zone z LEFT JOIN map_points p ON 1=1 ORDER BY p.kind,p.id LIMIT 5001",
		projection, id, projection);
	return ReadLayer(db, sql, "points", point_fields);
}
} // namespace

http::Response ZonePaths(WorkerContext& ctx, const std::string& selection, const std::string& after)
{
	uint32_t id;
	if (!ZoneId(selection, id)) return Invalid();
	// Continue after the last composite key, including when a grid straddles pages.
	std::string next;
	if (!after.empty()) {
		const auto split = after.find(':');
		if (split == std::string::npos || after.size() > 23) return Invalid();
		int32_t grid, number;
		auto parse = [](std::string_view text, int32_t& value) {
			auto end = text.data() + text.size();
			auto result = std::from_chars(text.data(), end, value);
			return result.ec == std::errc{} && result.ptr == end;
		};
		const std::string_view key(after);
		if (!parse(key.substr(0, split), grid) || !parse(key.substr(split + 1), number)) return Invalid();
		next = fmt::format(" AND (g.gridid>{} OR (g.gridid={} AND g.number>{}))", grid, grid, number);
	}
	if (!ctx.ContentReady()) return Unavailable();

	// GridEntriesRepository::GetZoneGridEntries shares paths by zone number
	// across versions. Preserve its ordering and keep empty zones selectable.
	constexpr const char* fields[] = {"grid", "number", "x", "y", "z", "heading", "pause", "center"};
	const auto sql = fmt::format(
		"SELECT {},g.gridid,g.number,g.x,g.y,g.z,g.heading,g.pause,g.centerpoint "
		"FROM zone z LEFT JOIN grid_entries g ON g.zoneid=z.zoneidnumber{} "
		"WHERE z.id={} ORDER BY g.gridid,g.number LIMIT 5001", projection, next, id);
	return ReadLayer(ctx.Content(), sql, "paths", fields);
}

http::Response ZoneMap(WorkerContext& ctx, const json& input)
{
	const auto selection = StringField(input, "id");
	const auto q = StringField(input, "q");
	const auto expansion = StringField(input, "expansion");
	const auto bind = StringField(input, "bind");
	const auto combat = StringField(input, "combat");
	const auto min_level = StringField(input, "min_level");
	const auto zone_type = StringField(input, "zone_type");
	const auto outdoor = StringField(input, "outdoor");
	const auto hotzone = StringField(input, "hotzone");
	const auto page = StringField(input, "offset");
	uint32_t offset = 0, era = 0, id = 0, minimum = 0, type = 0;
	if (!input.is_object() || !selection || !q || q->size() > 80 ||
	    std::any_of(q->begin(), q->end(), [](unsigned char c) { return c < 32 || c == 127; }) ||
	    !expansion || (!expansion->empty() && *expansion != "-1" && (!live::Number(*expansion, era) || era > 127)) ||
	    !bind || (!bind->empty() && *bind != "0" && *bind != "1") ||
	    !combat || (!combat->empty() && *combat != "0" && *combat != "1") ||
	    !min_level || (!min_level->empty() && (!live::Number(*min_level, minimum) || minimum > 255)) ||
	    !zone_type || (!zone_type->empty() && (!live::Number(*zone_type, type) || type > 5)) ||
	    !outdoor || (!outdoor->empty() && *outdoor != "0" && *outdoor != "1") ||
	    !hotzone || (!hotzone->empty() && *hotzone != "0" && *hotzone != "1") ||
	    !page || (!page->empty() && !live::Number(*page, offset))) return Invalid();

	if (!selection->empty()) {
		if (!ZoneId(*selection, id) ||
		    !q->empty() || !expansion->empty() || !bind->empty() || !combat->empty() ||
		    !min_level->empty() || !zone_type->empty() || !outdoor->empty() || !hotzone->empty() || offset) return Invalid();
		return ctx.ContentReady() ? Detail(ctx.Content(), id) : Unavailable();
	}

	if (!ctx.ContentReady()) return Unavailable();
	auto& db = ctx.Content();
	auto sql = fmt::format("SELECT {} FROM zone z WHERE 1", projection);
	if (!q->empty()) {
		const auto term = db.Escape(*q);
		sql += fmt::format(" AND (LOCATE('{}',z.short_name)>0 OR LOCATE('{}',z.long_name)>0", term, term);
		if (live::Number(*q, id) && id <= INT32_MAX) sql += fmt::format(" OR z.zoneidnumber={}", id);
		sql += ")";
	}
	if (!expansion->empty()) sql += *expansion == "-1" ? " AND z.expansion=-1" : fmt::format(" AND z.expansion={}", era);
	if (!bind->empty()) sql += *bind == "1" ? " AND z.canbind<>0" : " AND z.canbind=0";
	if (!combat->empty()) sql += *combat == "1" ? " AND z.cancombat<>0" : " AND z.cancombat=0";
	if (!min_level->empty() && minimum) sql += fmt::format(" AND z.min_level>={}", minimum);
	if (!zone_type->empty()) sql += fmt::format(" AND z.type={}", type);
	if (!outdoor->empty()) sql += *outdoor == "1" ? " AND z.castoutdoor<>0" : " AND z.castoutdoor=0";
	if (!hotzone->empty()) sql += *hotzone == "1" ? " AND z.hotzone<>0" : " AND z.hotzone=0";
	auto result = db.QueryDatabase(sql + fmt::format(" ORDER BY z.zoneidnumber,z.version,z.id LIMIT 51 OFFSET {}", offset));
	if (!result.Success()) return Unavailable();
	json rows = json::array();
	for (auto r = result.begin(); r != result.end() && rows.size() < 50; ++r) rows.push_back(Summary(r));
	return Ok({{"rows", rows}, {"more", result.RowCount() > 50}});
}

void RegisterZoneMap(http::Router& router, Services& s)
{
	router.AddSession("GET", "zone-paths", auth::kContentRead,
		[&s](http::Request& req, http::Reply reply) {
			s.workers.Then<http::Response>(s.loop, [id = req.QueryParam("id").value_or(""),
			                                after = req.QueryParam("after").value_or("")](WorkerContext& ctx) {
				return ZonePaths(ctx, id, after);
			}, reply);
		});
	router.AddSession("GET", "zone-map", auth::kContentRead,
		[&s](http::Request& req, http::Reply reply) {
			json input = json::object();
			for (const auto* key : {"id", "q", "expansion", "bind", "combat", "min_level", "zone_type",
			                        "outdoor", "hotzone", "offset"})
				input[key] = req.QueryParam(key).value_or("");
			s.workers.Then<http::Response>(s.loop, [input = std::move(input)](WorkerContext& ctx) {
				return ZoneMap(ctx, input);
			}, reply);
		});
}

} // namespace hs::control::api
