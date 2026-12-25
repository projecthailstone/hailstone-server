#include "hs-control/api/storage.h"
#include "common/hs_live_ops.h"
#include "fmt/format.h"

#include <cstdlib>
#include <map>

namespace hs::control::api {
namespace {
using http::Response;

Response Invalid()
{
	return Response::Error(400, "invalid", "Supply an exact character name or positive ID, storage view and valid offset.");
}

struct Lookup {
	const char* table;
	const char* key;
	const char* output;
};

constexpr Lookup item{"items", "item", "name"};
constexpr Lookup achievement{"achievements", "achievement", "name"};
constexpr Lookup spell{"spells_new", "spell", "spellName"};
constexpr const char* mercenaryFields =
	"m.MercID AS id,m.Slot AS slot,m.Name AS mercenary,m.TemplateID AS template,m.IsSuspended AS suspended,"
	"m.SuspendedTime AS suspendedTime,m.TimerRemaining AS timer,m.StanceID AS stance,m.HP AS hp,m.Mana AS mana,"
	"m.Endurance AS endurance";

// Explicit projections exclude inventory custom data, parcel senders and notes,
// and all mail text and correspondents. Keep missing item definitions visible.
struct View {
	std::string fields;
	std::string join;
	std::string order;
	const Lookup* lookup = nullptr;
};

std::optional<View> SelectView(const std::string& mode)
{
	if (mode == "currency") return View{
		"v.currency_id AS currency,v.amount AS amount",
		"character_alt_currency v ON v.char_id=c.selected_id", "currency"};
	if (mode == "inventory") return View{
		"v.slot_id AS slot,v.item_id AS item,v.charges,"
		"CONCAT_WS(',',COALESCE(v.augment_one,0),COALESCE(v.augment_two,0),COALESCE(v.augment_three,0),"
		"COALESCE(v.augment_four,0),COALESCE(v.augment_five,0),COALESCE(v.augment_six,0)) AS augments",
		"inventory v ON v.character_id=c.selected_id", "slot", &item};
	if (mode == "snapshots") return View{
		"v.time_index AS `time`,v.slotid AS slot,v.itemid AS item,v.charges,"
		"CONCAT_WS(',',COALESCE(v.augslot1,0),COALESCE(v.augslot2,0),COALESCE(v.augslot3,0),"
		"COALESCE(v.augslot4,0),COALESCE(v.augslot5,0),COALESCE(v.augslot6,0)) AS augments",
		"inventory_snapshots v ON v.charid=c.selected_id", "`time` DESC,slot", &item};
	if (mode == "keyring") return View{
		"v.id AS id,v.item_id AS item",
		"keyring v ON v.char_id=c.selected_id", "id", &item};
	const std::string augments =
		"CONCAT_WS(',',COALESCE(v.aug_slot_1,0),COALESCE(v.aug_slot_2,0),COALESCE(v.aug_slot_3,0),"
		"COALESCE(v.aug_slot_4,0),COALESCE(v.aug_slot_5,0),COALESCE(v.aug_slot_6,0)) AS augments";
	if (mode == "parcels") return View{
		"v.id AS id,v.slot_id AS slot,v.item_id AS item,v.quantity,UNIX_TIMESTAMP(v.sent_date) AS sent," + augments,
		"character_parcels v ON v.char_id=c.selected_id", "sent DESC,id DESC", &item};
	if (mode == "contents") return View{
		"v.parcels_id AS parcel,v.slot_id AS slot,v.item_id AS item,v.quantity," + augments,
		"character_parcels p ON p.char_id=c.selected_id JOIN character_parcels_containers v ON v.parcels_id=p.id", "parcel DESC,slot,item,quantity,augments", &item};
	if (mode == "mail") return View{
		"v.msgid AS id,v.`timestamp` AS `time`,v.status", "mail v ON v.charid=c.selected_id", "`time` DESC,id DESC"};
	// Keep the character's recorded version and delivery state even when the
	// corresponding definition has since changed or been removed.
	const std::string owner = " v ON v.character_id=c.selected_id";
	if (mode == "completed") return View{
		"v.achievement_id AS achievement,v.`version`,v.completed_at AS completed",
		"character_achievements" + owner, "completed DESC,achievement", &achievement};
	if (mode == "progress") return View{
		"v.achievement_id AS achievement,v.`version`,v.component_type AS `type`,v.component_sequence AS `sequence`,"
		"v.component_id AS component,v.current_count AS `count`,v.completed,v.updated_at AS updated",
		"character_achievement_progress" + owner, "achievement,`type`,`sequence`,component", &achievement};
	if (mode == "rewards") return View{
		"v.achievement_id AS achievement,v.reward_id AS reward,v.status,v.attempt_count AS attempts,"
		"v.granted_at AS granted,v.last_attempt_at AS attempted",
		"character_achievement_rewards" + owner, "attempted DESC,achievement,reward", &achievement};
	if (mode == "selections") return View{
		"v.achievement_id AS achievement,v.reward_set_id AS `set`,v.selected_option_id AS `option`,"
		"v.status,v.attempt_count AS attempts,v.claimed_at AS claimed,v.last_attempt_at AS attempted",
		"character_achievement_reward_selections" + owner, "attempted DESC,achievement,`set`", &achievement};
	if (mode == "pending") return View{
		"v.update_id AS id,v.achievement_id AS achievement,v.`version`,v.`operation`,v.component_type AS `type`,"
		"v.component_id AS component,v.requested_value AS `value`,v.status,v.attempt_count AS attempts,"
		"v.created_at AS created,v.last_attempt_at AS attempted",
		"character_achievement_pending_updates" + owner, "id DESC", &achievement};
	if (mode == "mercs") return View{mercenaryFields,
		"mercs m ON m.OwnerCharacterID=c.selected_id", "slot,id"};
	if (mode == "merc-models") return View{
		"m.MercID AS id,m.Name AS mercenary,m.Gender AS gender,m.MercSize AS size,m.Face AS face,"
		"m.LuclinHairStyle AS hair,m.LuclinHairColor AS hairColor,m.LuclinEyeColor AS eye1,m.LuclinEyeColor2 AS eye2,"
		"m.LuclinBeard AS beard,m.LuclinBeardColor AS beardColor,m.DrakkinHeritage AS heritage,"
		"m.DrakkinTattoo AS tattoo,m.DrakkinDetails AS details",
		"mercs m ON m.OwnerCharacterID=c.selected_id", "id"};
	if (mode == "merc-buffs") return View{
		"b.MercBuffId AS id,b.MercId AS merc,m.Name AS mercenary,b.SpellId AS spell,"
		"b.CasterLevel AS `level`,b.TicsRemaining AS ticks,b.InitialDuration AS duration,b.Persistent AS `persistent`,"
		"b.PoisonCounters AS poison,b.DiseaseCounters AS disease,b.CurseCounters AS curse,b.CorruptionCounters AS corruption,"
		"b.DurationFormula AS durationFormula,b.HitCount AS hitCount,b.MeleeRune AS meleeRune,b.MagicRune AS magicRune,"
		"b.dot_rune AS dotRune,b.caston_x AS castX,b.caston_y AS castY,b.caston_z AS castZ,"
		"b.ExtraDIChance AS extraDiChance,b.instrument_mod AS instrumentMod",
		"mercs m ON m.OwnerCharacterID=c.selected_id JOIN merc_buffs b ON b.MercId=m.MercID", "merc,id", &spell};
	return std::nullopt;
}

// The Player query alone determines membership, order and pagination. Resolve
// labels only for the visible page, using the configured Content connection.
bool ResolveNames(WorkerContext& ctx, const Lookup& lookup, json& rows)
{
	if (!ctx.ContentReady()) return false;
	std::map<std::string, std::string> names;
	std::string ids;
	for (auto& row : rows) {
		row[lookup.output] = "";
		const auto& key = row.at(lookup.key).get_ref<const std::string&>();
		uint32_t id;
		if (!live::Number(key, id) || key != std::to_string(id) || !names.try_emplace(key).second) continue;
		if (!ids.empty()) ids += ",";
		ids += std::to_string(id);
	}
	if (ids.empty()) return true;
	auto result = ctx.Content().QueryDatabase(fmt::format("SELECT id,name FROM {} WHERE id IN ({})", lookup.table, ids));
	if (!result.Success()) return false;
	for (auto row = result.begin(); row != result.end(); ++row) {
		if (!row[0] || !row[1]) continue;
		auto found = names.find(row[0]);
		if (found != names.end()) found->second = row[1];
	}
	for (auto& row : rows) {
		auto found = names.find(row.at(lookup.key).get_ref<const std::string&>());
		if (found != names.end()) row[lookup.output] = found->second;
	}
	return true;
}

// Player owns both records. ZoneDatabase::LoadMercenaryBuffs consumes saved
// buffs, so this reports persisted rows only, never live effects.
Response MercenaryDirectory(WorkerContext& ctx, const json& input)
{
	const auto query = StringField(input, "q");
	const auto state = StringField(input, "state");
	const auto page = StringField(input, "offset");
	uint32_t offset = 0;
	if (!query || query->size() > 80 || !state || (!state->empty() && *state != "active" && *state != "suspended") ||
	    !page || (!page->empty() && !live::Number(*page, offset)) || StringField(input, "character") != "") {
		return Response::Error(400, "invalid", "Supply a mercenary search, state and valid offset without a character selection.");
	}
	std::string filter = state->empty() ? "1" : *state == "active" ? "m.IsSuspended=0" : "m.IsSuspended=1";
	if (!query->empty()) {
		std::string hex;
		for (unsigned char c : *query) {
			if (c < 32 || c == 127) return Response::Error(400, "invalid", "Use a printable mercenary or owner search.");
			hex += fmt::format("{:02x}", c);
		}
		// Literal substring match, including underscores and percent signs.
		filter += fmt::format(" AND (LOCATE(CONVERT(X'{0}' USING utf8mb4),m.Name)>0 OR "
		                      "(c.deleted_at IS NULL AND LOCATE(CONVERT(X'{0}' USING utf8mb4),c.name)>0)", hex);
		uint32_t id;
		if (live::Number(*query, id) && *query == std::to_string(id))
			filter += fmt::format(" OR m.MercID={0} OR m.OwnerCharacterID={0}", id);
		filter += ")";
	}
	if (!ctx.connected) return Response::Error(503, "unavailable", "Player database unavailable.");
	// One statement keeps the page, filtered count and buff totals consistent.
	auto result = ctx.db.QueryDatabase(fmt::format(
		"WITH matching_mercs AS (SELECT {},m.OwnerCharacterID AS `owner`,IF(c.deleted_at IS NULL,c.name,NULL) AS ownerName,"
		"CASE WHEN c.id IS NULL THEN 'missing' WHEN c.deleted_at IS NOT NULL THEN 'deleted' ELSE 'active' END AS ownerState "
		"FROM mercs m LEFT JOIN character_data c ON c.id=m.OwnerCharacterID WHERE {}), "
		"visible AS (SELECT * FROM matching_mercs ORDER BY mercenary,id LIMIT 30 OFFSET {}) "
		"SELECT t.n,v.*,(SELECT COUNT(*) FROM merc_buffs b WHERE b.MercId=v.id) AS buffs "
		"FROM (SELECT COUNT(*) AS n FROM matching_mercs) t LEFT JOIN visible v ON 1=1 ORDER BY v.mercenary,v.id",
		mercenaryFields, filter, offset));
	if (!result.Success() || !result.RowCount()) return Response::Error(503, "unavailable", "Mercenary lookup unavailable.");
	const auto total = std::strtoull(result.begin()[0], nullptr, 10);
	json rows = json::array();
	for (auto row = result.begin(); row != result.end(); ++row) {
		if (!row[1]) continue;
		json fields = json::object();
		for (uint32_t i = 1; i < result.ColumnCount(); ++i) fields[result.FieldName(i)] = row[i] ? row[i] : "";
		rows.push_back(std::move(fields));
	}
	return Ok({{"total",total},{"more",offset + rows.size() < total},{"rows",std::move(rows)}});
}
} // namespace

http::Response Storage(WorkerContext& ctx, const json& input)
{
	const auto mode = StringField(input, "mode").value_or("");
	if (mode == "merc-directory") return MercenaryDirectory(ctx, input);
	const auto view = SelectView(mode);
	const auto character = StringField(input, "character").value_or("");
	const auto page = StringField(input, "offset");
	uint32_t offset = 0, id = 0;
	if (!view || character.empty() || character.size() > 64 || !page ||
	    (!page->empty() && !live::Number(*page, offset))) return Invalid();

	std::string filter;
	if (live::Number(character, id)) {
		if (!id || std::to_string(id) != character) return Invalid();
		filter = fmt::format("id={}", id);
	} else {
		if (character.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz") != std::string::npos)
			return Invalid();
		filter = fmt::format("name='{}'", character);
	}

	// Resolve the character and its page in one statement. The outer join
	// preserves identity for an empty page and refuses ambiguous selections.
	const auto sql = fmt::format(
		"WITH selected_character AS (SELECT COUNT(*) AS total,MIN(id) AS selected_id,MIN(name) AS name "
		"FROM character_data WHERE deleted_at IS NULL AND {}), "
		"storage_rows AS (SELECT {} FROM selected_character c JOIN {} WHERE c.total=1 ORDER BY {} LIMIT 51 OFFSET {}) "
		"SELECT c.total,c.selected_id AS character_id,c.name AS character_name,r.* FROM selected_character c "
		"LEFT JOIN storage_rows r ON c.total=1 ORDER BY {}",
		filter, view->fields, view->join, view->order, offset, view->order);
	if (!ctx.connected) return Response::Error(503, "unavailable", "Storage database unavailable.");
	auto result = ctx.db.QueryDatabase(sql);
	if (!result.Success() || !result.RowCount()) return Response::Error(503, "unavailable", "Storage query unavailable.");
	auto first = result.begin();
	if (!first[0] || std::string(first[0]) == "0") return Response::Error(404, "missing", "Active character not found.");
	if (std::string(first[0]) != "1" || !first[1] || !first[2])
		return Response::Error(409, "conflict", "Ambiguous character. Use a unique active character ID.");
	json response = {{"id", first[1]}, {"name", first[2]}, {"rows", json::array()}, {"more", result.RowCount() > 50}};
	auto& rows = response["rows"];
	for (auto row = result.begin(); row != result.end() && rows.size() < 50; ++row) {
		if (!row[3]) continue;
		json fields = json::object();
		for (uint32_t col = 3; col < result.ColumnCount(); ++col)
			fields[result.FieldName(col)] = row[col] ? row[col] : "";
		rows.push_back(std::move(fields));
	}
	if (view->lookup && !ResolveNames(ctx, *view->lookup, rows))
		return Response::Error(503, "unavailable", "Storage content lookup unavailable.");
	return Ok(response);
}

http::Response ReadCurrencyBalances(WorkerContext& ctx, const json& input)
{
	const auto selection = StringField(input, "currency").value_or("");
	const auto query = StringField(input, "q");
	const auto page = StringField(input, "offset");
	uint32_t currency = 0, offset = 0;
	if (!live::Number(selection, currency) || !currency || selection != std::to_string(currency) ||
	    !page || (!page->empty() && !live::Number(*page, offset)) || !query || query->size() > 64) {
		return Response::Error(400, "invalid", "Supply a positive currency ID, a short character filter and valid offset.");
	}
	std::string filter = "1";
	if (!query->empty()) {
		// Encode the literal independently of SQL quoting modes. Character names are ASCII.
		std::string hex;
		for (unsigned char ch : *query) {
			if (ch < 32 || ch > 126) return Response::Error(400, "invalid", "Use a printable character name or ID.");
			hex += fmt::format("{:02x}", ch);
		}
		filter = fmt::format("LOCATE(CONVERT(X'{}' USING ascii),COALESCE(c.name,''))>0", hex);
		uint32_t id = 0;
		if (live::Number(*query, id) && std::to_string(id) == *query) filter += fmt::format(" OR b.char_id={}", id);
	}

	if (!ctx.connected || !ctx.ContentReady()) return Response::Error(503, "unavailable", "Currency database unavailable.");
	auto definition = ctx.Content().QueryDatabase(fmt::format("SELECT id FROM alternate_currency WHERE id={} LIMIT 2", currency));
	if (!definition.Success()) return Response::Error(503, "unavailable", "Currency lookup unavailable.");
	if (!definition.RowCount()) return Response::Error(404, "missing", "Currency definition not found.");
	if (definition.RowCount() != 1) return Response::Error(409, "conflict", "Ambiguous currency definition.");

	// One Player statement keeps the filtered page and totals consistent even
	// on an empty page. Count orphan balances so held units always reconcile.
	auto result = ctx.db.QueryDatabase(fmt::format(
		"WITH balances AS (SELECT b.char_id,b.amount,c.name,CASE WHEN c.id IS NULL THEN 'missing' "
		"WHEN c.deleted_at IS NOT NULL THEN 'deleted' ELSE 'active' END AS owner_state,({}) AS hit "
		"FROM character_alt_currency b LEFT JOIN character_data c ON c.id=b.char_id WHERE b.currency_id={}), "
		"totals AS (SELECT COUNT(*) AS n,COALESCE(SUM(amount),0) AS held,COALESCE(SUM(hit),0) AS hits FROM balances), "
		"visible AS (SELECT * FROM balances WHERE hit ORDER BY amount DESC,char_id LIMIT 50 OFFSET {}) "
		"SELECT t.n,t.held,t.hits,v.char_id,v.name,v.owner_state,v.amount FROM totals t LEFT JOIN visible v ON 1=1 "
		"ORDER BY v.amount DESC,v.char_id", filter, currency, offset));
	if (!result.Success() || !result.RowCount()) return Response::Error(503, "unavailable", "Balance query unavailable.");
	auto first = result.begin();
	json response = {{"currency",selection},{"total",first[0]},{"held",first[1]},{"matched",first[2]},{"rows",json::array()}};
	for (auto row = result.begin(); row != result.end(); ++row) {
		if (row[3]) response["rows"].push_back({
			{"character",row[3]}, {"name",row[4] ? row[4] : ""}, {"state",row[5]}, {"amount",row[6]}});
	}
	return Ok(response);
}

http::Response CurrencyReplacement(WorkerContext& ctx, const json& input)
{
	const auto source = StringField(input, "currency").value_or("");
	const auto target = StringField(input, "target").value_or("");
	uint32_t from = 0, to = 0;
	if (!live::Number(source, from) || !from || source != std::to_string(from) ||
	    !live::Number(target, to) || !to || target != std::to_string(to) || from == to) {
		return Response::Error(400, "invalid", "Select two distinct positive currency IDs.");
	}
	if (!ctx.connected || !ctx.ContentReady()) return Response::Error(503, "unavailable", "Currency database unavailable.");

	// Independent role snapshots are advisory. Never use these counts to
	// authorize a later write or assume they reflect an online zone's state.
	auto usage = ctx.Content().QueryDatabase(fmt::format(
		"SELECT dst.item_id,(SELECT COUNT(*) FROM npc_types WHERE alt_currency_id=src.id),"
		"(SELECT COUNT(*) FROM tasks WHERE reward_point_type=src.id) "
		"FROM alternate_currency src JOIN alternate_currency dst ON dst.id={} WHERE src.id={} LIMIT 2", to, from));
	if (!usage.Success()) return Response::Error(503, "unavailable", "Currency usage unavailable.");
	if (!usage.RowCount()) return Response::Error(404, "missing", "Source or target definition not found.");
	auto info = usage.begin();
	if (usage.RowCount() != 1 || !info[0]) return Response::Error(409, "conflict", "Check the currency definitions.");

	// Widen before addition so even two maximum balances can be displayed.
	auto result = ctx.db.QueryDatabase(fmt::format(
		"WITH pairs AS (SELECT s.char_id,s.amount AS src,t.amount AS dst,"
		"CAST(s.amount AS UNSIGNED)+CAST(t.amount AS UNSIGNED) AS combined "
		"FROM character_alt_currency s LEFT JOIN character_alt_currency t ON t.char_id=s.char_id AND t.currency_id={} "
		"WHERE s.currency_id={}), "
		"summary AS (SELECT COUNT(*) AS n,COALESCE(SUM(src),0) AS held,COUNT(dst) AS collisions,"
		"COUNT(CASE WHEN combined>4294967295 THEN 1 END) AS over_limit FROM pairs), "
		"examples AS (SELECT * FROM pairs WHERE combined>4294967295 ORDER BY char_id LIMIT 10) "
		"SELECT a.n,a.held,a.collisions,a.over_limit,e.char_id,e.src,e.dst,e.combined "
		"FROM summary a LEFT JOIN examples e ON 1=1 ORDER BY e.char_id", to, from));
	if (!result.Success() || !result.RowCount()) return Response::Error(503, "unavailable", "Currency preview unavailable.");
	auto first = result.begin();
	json response = {
		{"currency", source}, {"target", target}, {"item", info[0]}, {"npcs", info[1]}, {"tasks", info[2]},
		{"balances", first[0]}, {"held", first[1]}, {"collisions", first[2]}, {"overflow", first[3]}, {"examples", json::array()}
	};
	for (auto row = result.begin(); row != result.end(); ++row) {
		if (row[4]) response["examples"].push_back({
			{"character", row[4]}, {"source", row[5]}, {"target", row[6]}, {"combined", row[7]}});
	}
	return Ok(response);
}

void RegisterStorage(http::Router& router, Services& s)
{
	constexpr auto currency_read = auth::kPlayersRead | auth::kLogsRead | auth::kContentRead;
	router.AddSession("GET", "currency-replacement", currency_read,
		[&s](http::Request& req, http::Reply reply) {
			json input = {{"currency", req.QueryParam("currency").value_or("")}, {"target", req.QueryParam("target").value_or("")}};
			s.workers.Then<Response>(s.loop, [input = std::move(input)](WorkerContext& ctx) {
				return CurrencyReplacement(ctx, input);
			}, reply);
		});
	router.AddSession("GET", "currency-balances", currency_read,
		[&s](http::Request& req, http::Reply reply) {
			json input = json::object();
			for (const auto* key : {"currency", "q", "offset"}) input[key] = req.QueryParam(key).value_or("");
			s.workers.Then<Response>(s.loop, [input = std::move(input)](WorkerContext& ctx) {
				return ReadCurrencyBalances(ctx, input);
			}, reply);
		});
	router.AddSession("GET", "storage", auth::kPlayersRead | auth::kLogsRead,
		[&s](http::Request& req, http::Reply reply) {
			json input = json::object();
			for (const auto* key : {"character", "mode", "offset", "q", "state"}) input[key] = req.QueryParam(key).value_or("");
			s.workers.Then<Response>(s.loop, [input = std::move(input)](WorkerContext& ctx) {
				return Storage(ctx, input);
			}, reply);
		});
}

} // namespace hs::control::api
