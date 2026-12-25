#include "hs-control/api/item_icons.h"
#include "common/hs_live_ops.h"
#include "fmt/format.h"

#include <algorithm>
#include <utility>

namespace hs::control::api {

http::Response ItemIcons(WorkerContext& ctx, const json& input)
{
	const bool models = input.is_object() && input.contains("models") && input.at("models") == true;
	const bool index = input.is_object() && input.contains("index") && input.at("index") == true;
	const auto q = StringField(input, "q");
	const auto slot = StringField(input, "slot");
	const auto type = StringField(input, "type");
	const auto icon = StringField(input, "icon");
	const auto page = StringField(input, "offset");
	uint32_t bit = 0, kind = 0, number = 0, offset = 0;
	if (!input.is_object() || !q || q->size() > 80 ||
	    std::any_of(q->begin(), q->end(), [](unsigned char c) { return c < 32 || c == 127; }) ||
	    !slot || (!slot->empty() && (!live::Number(*slot, bit) || bit > 22)) ||
	    !type || (!type->empty() && (!live::Number(*type, kind) || kind > 255)) ||
	    !icon || (!icon->empty() && (!live::Number(*icon, number) || number > INT32_MAX)) ||
	    !page || (!page->empty() && !live::Number(*page, offset))) {
		return http::Response::Error(400, "invalid", "Check the item search, equipment slot, type, icon and offset.");
	}
	const auto unavailable = [] {
		return http::Response::Error(503, "unavailable", "Item icon catalog unavailable.");
	};
	if (!ctx.ContentReady()) return unavailable();
	auto& db = ctx.Content();
	std::string sql = models
		? "SELECT DISTINCT CAST(SUBSTRING(idfile,3) AS UNSIGNED) AS model FROM items "
		  "WHERE UPPER(idfile) REGEXP '^IT[0-9]{1,9}$'"
		: index ? "SELECT DISTINCT icon,slots,itemtype FROM items WHERE icon IS NOT NULL"
		        : "SELECT id,Name,icon,slots,itemtype FROM items WHERE 1";
	// RoF2 equipment slots are bit positions, from charm (0) through ammo (22).
	if (!slot->empty()) sql += fmt::format(" AND (slots & {})<>0", 1u << bit);
	if (!type->empty()) sql += fmt::format(" AND itemtype={}", kind);
	if (!icon->empty()) sql += fmt::format(" AND icon={}", number);
	if (!q->empty()) {
		sql += fmt::format(" AND (LOCATE('{}',Name)>0", db.Escape(*q));
		uint32_t id;
		if (live::Number(*q, id) && id <= INT32_MAX) sql += fmt::format(" OR id={}", id);
		sql += ")";
	}
	if (index) {
		auto result = db.QueryDatabase(sql + " ORDER BY icon,slots,itemtype LIMIT 50001");
		if (!result.Success()) return unavailable();
		if (result.RowCount() > 50000) return http::Response::Error(422, "large", "Narrow the item name or ID.");
		json rows = json::array();
		for (auto r = result.begin(); r != result.end(); ++r) {
			rows.push_back({{"icon", r[0]}, {"slots", r[1] ? r[1] : "0"}, {"type", r[2] ? r[2] : ""}});
		}
		return Ok({{"rows", rows}, {"more", false}});
	}
	if (models) {
		auto result = db.QueryDatabase(sql + " ORDER BY model LIMIT 30001");
		if (!result.Success()) return unavailable();
		if (result.RowCount() > 30000) return http::Response::Error(422, "large", "Narrow the item filters.");
		json ids = json::array();
		for (auto r = result.begin(); r != result.end(); ++r) ids.push_back(r[0]);
		return Ok({{"models", ids}});
	}
	auto result = db.QueryDatabase(sql + fmt::format(" ORDER BY icon,id LIMIT 51 OFFSET {}", offset));
	if (!result.Success()) return unavailable();
	json rows = json::array();
	for (auto r = result.begin(); r != result.end() && rows.size() < 50; ++r) {
		rows.push_back({{"id", r[0] ? r[0] : ""}, {"name", r[1] ? r[1] : ""}, {"icon", r[2] ? r[2] : ""},
			{"slots", r[3] ? r[3] : ""}, {"type", r[4] ? r[4] : ""}});
	}
	return Ok({{"rows", rows}, {"more", result.RowCount() > 50}});
}

void RegisterItemIcons(http::Router& router, Services& s)
{
	for (const std::string route : {"item-models", "item-icons", "item-icon-index"}) {
		router.AddSession("GET", route, auth::kContentRead,
			[&s, route](http::Request& req, http::Reply reply) {
				json input = {{"models", route == "item-models"}, {"index", route == "item-icon-index"}};
				for (const auto* key : {"q", "slot", "type", "icon", "offset"}) input[key] = req.QueryParam(key).value_or("");
				s.workers.Then<http::Response>(s.loop, [input = std::move(input)](WorkerContext& ctx) {
					return ItemIcons(ctx, input);
				}, reply);
			});
	}
}

} // namespace hs::control::api
