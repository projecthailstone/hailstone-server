#include "hs-control/api/quest_state.h"
#include "hs-control/api/transactional.h"
#include "common/rulesys.h"
#include "common/mysql_stmt.h"
#include <string_view>
#include "common/hs_live_ops.h"
#include "fmt/format.h"

#include <charconv>
#include <cstdint>
#include <iterator>
#include <algorithm>
#include <utility>

namespace hs::control::api {
namespace {
using http::Response;

Response Invalid()
{
	return Response::Error(400, "invalid", "Check the quest state source, key filter, scope, expiry state and offset.");
}

Response Unavailable()
{
	return Response::Error(503, "unavailable", "Quest state query unavailable.");
}

constexpr const char* columns[] = {
	"id", "key", "account", "character", "npc", "bot", "zone", "instance", "scope", "state", "expires", "bytes"
};

std::string QuestSource(const std::string& mode, bool detail)
{
	const bool globals = mode == "globals";
	std::string source;
	if (globals) {
		source = "SELECT NULL AS row_id,name AS key_name,NULL AS acct,NULLIF(charid,0) AS char_id,"
			"NULLIF(npcid,0) AS npc,NULL AS bot,NULLIF(zoneid,0) AS zone_id,NULL AS inst,expdate AS expiry,"
			"CASE WHEN expdate IS NULL THEN 'permanent' WHEN expdate<=UNIX_TIMESTAMP() THEN 'expired' "
			"ELSE 'expiring' END AS expiry_state,COALESCE(OCTET_LENGTH(`value`),0) AS value_bytes";
	} else {
		source = "SELECT id AS row_id,`key` AS key_name,NULLIF(account_id,0) AS acct,NULLIF(character_id,0) AS char_id,"
			"NULLIF(npc_id,0) AS npc,NULLIF(bot_id,0) AS bot,NULLIF(zone_id,0) AS zone_id,NULLIF(instance_id,0) AS inst,"
			"NULLIF(expires,0) AS expiry,CASE WHEN COALESCE(expires,0)=0 THEN 'permanent' "
			"WHEN expires<UNIX_TIMESTAMP() THEN 'expired' ELSE 'expiring' END AS expiry_state,"
			"COALESCE(OCTET_LENGTH(`value`),0) AS value_bytes";
	}
	if (detail) source += ",LEFT(CAST(`value` AS BINARY),16384) AS raw_value,`value` IS NULL AS null_value";
	if (detail && globals) source += ",SHA2(CAST(name AS BINARY),256) AS name_hash";
	source += " FROM ";
	source += globals ? "quest_globals" : mode == "runtime" ? "runtime_data_buckets" : "data_buckets";
	return source;
}

bool BotTableAbsent(Database& db)
{
	if (RuleB(Bots, Enabled)) return false;
	auto res = db.QueryDatabase(
		std::string("SELECT bucket_name FROM bot_spells_entries LIMIT 0"), false);
	return !res.Success() && res.ErrorNumber() == 1146;
}

json BucketUsage(WorkerContext& ctx, const std::string& key)
{
	if (!ctx.ContentReady()) return nullptr;
	try {
		const auto read = [&key](Database& db, const char* sql) {
			auto stmt = db.Prepare(sql);
			auto opts = stmt.GetOptions();
			opts.buffer_results = opts.sensitive = true;
			stmt.SetOptions(opts);
			stmt.Execute({key});
			json samples = json::array();
			std::string total = "0";
			while (auto row = stmt.Fetch()) {
				total = row.GetStr(size_t{3}).value_or("0");
				samples.push_back({{"label", row.GetStr(size_t{0}).value_or("")},
				                   {"comparison", row.GetStr(size_t{1}).value_or("")},
				                   {"value", row.GetStr(size_t{2}).value_or("")}});
			}
			return json{{"total", total}, {"samples", std::move(samples)}};
		};
		const auto readBots = [&read](Database& db, const char* sql) -> json {
			if (BotTableAbsent(db)) return json{{"total", "0"}, {"samples", json::array()}};
			return read(db, sql);
		};
		return json{
			{"merchantlist", read(ctx.Content(),
				"SELECT CONCAT('Merchant ', m.merchantid, ' slot ', m.slot, ' · ', "
				"COALESCE(NULLIF(i.Name,''), CONCAT('Item #', m.item))), m.bucket_comparison, m.bucket_value, COUNT(*) OVER() "
				"FROM merchantlist m LEFT JOIN items i ON i.id=m.item "
				"WHERE m.bucket_name=? ORDER BY m.merchantid, m.slot LIMIT 6")},
			{"spell_buckets", read(ctx.db,
				"SELECT CONCAT('Spell #', spell_id), bucket_comparison, bucket_value, COUNT(*) OVER() "
				"FROM spell_buckets WHERE bucket_name=? ORDER BY spell_id LIMIT 6")},
			{"bot_spells_entries", readBots(ctx.Content(),
				"SELECT CONCAT('Entry #', id, ' · list ', npc_spells_id, ' · Spell #', spell_id), "
				"bucket_comparison, bucket_value, COUNT(*) OVER() "
				"FROM bot_spells_entries WHERE bucket_name=? ORDER BY id LIMIT 6")}};
	} catch (...) {
		return nullptr;
	}
}

bool HasControl(const std::string& s)
{
	for (size_t i = 0; i < s.size(); ++i) {
		const auto c = static_cast<unsigned char>(s[i]);
		if (c < 32 || c == 127 ||
		    (c == 0xC2 && i + 1 < s.size() && static_cast<unsigned char>(s[i + 1]) < 0xA0)) return true;
	}
	return false;
}

bool ValidBucketKey(const std::string& k)
{
	return !k.empty() && k.size() <= 100 && k.front() != ' ' && k.back() != ' ' &&
	       k.find('.') == std::string::npos && !HasControl(k) && hs::audit::CleanText(k) == k;
}

bool Canonical(std::string_view text, uint64_t& value)
{
	if (text.empty() || text.front() == '0') return false;
	const auto end = text.data() + text.size();
	const auto parsed = std::from_chars(text.data(), end, value);
	return parsed.ec == std::errc{} && parsed.ptr == end;
}

} // namespace

http::Response QuestState(WorkerContext& ctx, const json& input)
{
	const auto mode = StringField(input, "mode").value_or("");
	const auto key = StringField(input, "q");
	const auto scope = StringField(input, "scope");
	const auto state = StringField(input, "state");
	const auto page = StringField(input, "offset");
	uint32_t offset = 0;
	const bool globals = mode == "globals";
	if ((!globals && mode != "player" && mode != "runtime") ||
	    !key || key->size() > 128 || std::any_of(key->begin(), key->end(), [](unsigned char c) { return c < 32 || c == 127; }) ||
	    !scope || (!scope->empty() && *scope != "global" && *scope != "account" && *scope != "character" &&
	               *scope != "npc" && *scope != "bot" && *scope != "zone" && *scope != "instance" && *scope != "composite") ||
	    !state || (!state->empty() && *state != "active" && *state != "permanent" && *state != "expiring" && *state != "expired") ||
	    !page || (!page->empty() && !live::Number(*page, offset))) return Invalid();
	if (!ctx.connected) return Unavailable();

	// DataBucket::GetData considers a positive expiry equal to now valid.
	// QGlobalCache::Combine requires a future expiry and treats only NULL as permanent.
	std::string source = QuestSource(mode, false);

	const auto withRows = [](const std::string& src) {
		return "WITH source_rows AS (" + src + "), scoped_rows AS (SELECT *,CASE "
			"WHEN (acct IS NOT NULL)+(char_id IS NOT NULL)+(npc IS NOT NULL)+(bot IS NOT NULL)+"
			"(zone_id IS NOT NULL)+(inst IS NOT NULL)>1 THEN 'composite' "
			"WHEN acct IS NOT NULL THEN 'account' WHEN char_id IS NOT NULL THEN 'character' "
			"WHEN npc IS NOT NULL THEN 'npc' WHEN bot IS NOT NULL THEN 'bot' "
			"WHEN zone_id IS NOT NULL THEN 'zone' WHEN inst IS NOT NULL THEN 'instance' "
			"ELSE 'global' END AS scope_kind FROM source_rows) ";
	};

	// Summarize before the key filter is appended.
	auto totals = ctx.db.QueryDatabase(withRows(source) +
		"SELECT CAST(COUNT(*) AS CHAR),CAST(COALESCE(SUM(scope_kind='global'),0) AS CHAR),"
		"CAST(COALESCE(SUM(expiry_state<>'expired'),0) AS CHAR),"
		"CAST(COALESCE(SUM(expiry_state='expired'),0) AS CHAR),"
		"CAST(COALESCE(SUM(expiry_state='expiring'),0) AS CHAR) FROM scoped_rows");
	if (!totals.Success() || totals.RowCount() != 1 || totals.ColumnCount() != 5) return Unavailable();
	auto t = totals.begin();
	const json summary = {{"total", t[0]}, {"global", t[1]}, {"active", t[2]}, {"expired", t[3]}, {"expiring", t[4]}};

	if (!key->empty()) source += fmt::format(" WHERE LOCATE('{}',{})>0", ctx.db.Escape(*key), globals ? "name" : "`key`");
	std::string sql = withRows(source) +
		"SELECT row_id,key_name,acct,char_id,npc,bot,zone_id,inst,scope_kind,expiry_state,expiry,value_bytes "
		"FROM scoped_rows WHERE 1";
	if (!scope->empty()) sql += " AND scope_kind='" + *scope + "'";
	if (*state == "active") sql += " AND expiry_state<>'expired'";
	else if (!state->empty()) sql += " AND expiry_state='" + *state + "'";
	sql += globals ? " ORDER BY key_name,char_id,npc,zone_id,BINARY key_name" : " ORDER BY key_name,row_id";
	auto result = ctx.db.QueryDatabase(sql + fmt::format(" LIMIT 51 OFFSET {}", offset));
	if (!result.Success() || result.ColumnCount() != std::size(columns)) return Unavailable();

	json rows = json::array();
	for (auto row = result.begin(); row != result.end() && rows.size() < 50; ++row) {
		json fields = json::object();
		for (size_t i = 0; i < std::size(columns); ++i) fields[columns[i]] = row[i] ? row[i] : "";
		rows.push_back(std::move(fields));
	}
	return Ok({{"rows", rows}, {"more", result.RowCount() > 50}, {"summary", summary}});
}

http::Response QuestValue(WorkerContext& ctx, const json& input, hs::audit::Entry entry, bool includeUsage)
{
	const auto invalid = [] { return Response::Error(400, "invalid", "Invalid quest state row."); };
	const auto conflict = [] { return Response::Error(409, "conflict", "Quest state row is absent, ambiguous or stale."); };
	try {
		if (!input.is_object() || !input.contains("mode") || !input.at("mode").is_string() ||
		    !input.contains("row") || !input.at("row").is_object()) return invalid();
		const auto mode = input.at("mode").get<std::string>();
		const bool globals = mode == "globals";
		if (!globals && mode != "player" && mode != "runtime") return invalid();
		const json& row = input.at("row");
		if (row.size() != std::size(columns)) return invalid();
		for (const auto* name : columns)
			if (!row.contains(name) || !row.at(name).is_string()) return invalid();
		const auto field = [&row](const char* name) -> const std::string& {
			return row.at(name).get_ref<const std::string&>();
		};

		std::string where;
		std::string target;
		if (globals) {
			const auto dimension = [&](const char* name, int64_t& out) {
				const auto& text = field(name);
				out = 0;
				if (text.empty()) return true;
				const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), out);
				return error == std::errc{} && end == text.data() + text.size() && std::to_string(out) == text;
			};
			int64_t charid = 0, npcid = 0, zoneid = 0;
			if (!dimension("character", charid) || !dimension("npc", npcid) || !dimension("zone", zoneid)) return invalid();
			if (field("key").size() > 1024) return invalid();
			std::string hex;
			for (const unsigned char c : field("key")) hex += fmt::format("{:02X}", static_cast<unsigned>(c));
			where = fmt::format(" WHERE name=UNHEX('{}') AND charid={} AND npcid={} AND zoneid={}", hex, charid, npcid, zoneid);
			target = fmt::format("{}:{}:{}", charid, npcid, zoneid);
		} else {
			uint64_t id = 0;
			const auto& text = field("id");
			const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), id);
			if (error != std::errc{} || end != text.data() + text.size() || id == 0 || std::to_string(id) != field("id")) return invalid();
			target = std::to_string(id);
			where = " WHERE id=" + target;
		}

		if (!ctx.connected) return Unavailable();
		auto result = ctx.db.QueryDatabase(QuestSource(mode, true) + where + " LIMIT 2");
		if (!result.Success()) return Unavailable();
		if (result.RowCount() != 1) return conflict();
		if (result.ColumnCount() != (globals ? 14u : 13u)) return Unavailable();
		auto found = result.begin();

		// Result order: id,key,acct,char,npc,bot,zone,inst,expiry,state,bytes,raw,null. Scope is derived.
		constexpr int source_index[] = {0, 1, 2, 3, 4, 5, 6, 7, -1, 9, 8, 10};
		static_assert(std::size(source_index) == std::size(columns));
		for (size_t i = 0; i < std::size(columns); ++i) {
			const int at = source_index[i];
			if (at >= 0 && field(columns[i]) != (found[at] ? found[at] : "")) return conflict();
		}

		uint32_t bytes = 0;
		if (!found[10] || !live::Number(std::string(found[10]), bytes) || !found[12]) return Unavailable();
		if (bytes > 16384) return Response::Error(413, "too_large", "Quest state value exceeds 16384 bytes.");

		json value = nullptr;
		if (std::string_view(found[12]) != "1") {
			if (!found[11]) return Unavailable();
			const std::string raw(found[11], static_cast<size_t>(bytes));
			if (hs::audit::CleanText(raw) != raw) return invalid();
			value = raw;
		}

		if (globals) {
			if (!found[13]) return Unavailable();
			const std::string_view hash(found[13]);
			if (hash.size() != 64 || hash.find_first_not_of("0123456789abcdefABCDEF") != std::string_view::npos)
				return Unavailable();
			target += ':';
			target += hash;
		}
		entry.action = "quest_state.inspect";
		entry.target_type = mode;
		entry.target_key = target;
		if (!ctx.store || !ctx.store->WriteAudit(entry)) return Unavailable();
		json out = {{"value", std::move(value)}};
		if (includeUsage && !globals) out["usage"] = BucketUsage(ctx, field("key"));
		return Ok(std::move(out));
	} catch (...) {
		return Unavailable();
	}
}

http::Response UpdateBucket(WorkerContext& ctx, const json& input, hs::audit::Entry entry)
{
	const auto invalid = [] { return Response::Error(400, "invalid", "Invalid quest state update."); };
	const auto conflict = [] { return Response::Error(409, "conflict", "Quest state row is absent, ambiguous or stale."); };
	try {
		if (!input.is_object() || input.size() != 5 + input.count("expires") + input.count("allowReferencedKey")) return invalid();
		const bool remove = input.contains("confirmDelete");
		const bool allowReferenced = input.contains("allowReferencedKey");
		if (allowReferenced && (!remove || input.at("allowReferencedKey") != true)) return invalid();
		if (remove && (input.contains("expires") || !input.at("confirmDelete").is_boolean() ||
		               !input.at("confirmDelete").get<bool>())) return invalid();
		for (const auto* name : {"mode", "before", "reason"})
			if (!input.contains(name) || !input.at(name).is_string()) return invalid();
		if (!remove && (!input.contains("after") || !input.at("after").is_string())) return invalid();
		if (!input.contains("row") || !input.at("row").is_object() ||
		    input.at("mode").get_ref<const std::string&>() != "runtime") return invalid();

		const json& row = input.at("row");
		if (row.size() != std::size(columns)) return invalid();
		for (const auto* name : columns)
			if (!row.contains(name) || !row.at(name).is_string()) return invalid();
		const auto field = [&row](const char* name) -> const std::string& {
			return row.at(name).get_ref<const std::string&>();
		};

		uint64_t id = 0;
		const auto& id_text = field("id");
		const auto [end, error] = std::from_chars(id_text.data(), id_text.data() + id_text.size(), id);
		if (error != std::errc{} || end != id_text.data() + id_text.size() || id == 0 ||
		    std::to_string(id) != id_text) return invalid();

		if (field("key").size() > 1024) return invalid();
		if (!entry.admin_id.value_or(0) || entry.admin_name.empty()) return invalid();

		const auto valid_utf8 = [](const std::string& s) { return hs::audit::CleanText(s) == s; };
		std::string reason = input.at("reason").get<std::string>();
		const auto first = reason.find_first_not_of(" \t\r\n\f\v");
		if (first == std::string::npos) return invalid();
		reason = reason.substr(first, reason.find_last_not_of(" \t\r\n\f\v") - first + 1);
		if (reason.size() > 200 || !valid_utf8(reason)) return invalid();
		for (size_t i = 0; i < reason.size(); ++i) {
			const auto c = static_cast<unsigned char>(reason[i]);
			if (c < 32 || c == 127 ||
			    (c == 0xC2 && static_cast<unsigned char>(reason[i + 1]) < 0xA0)) return invalid();
		}

		const auto& before = input.at("before").get_ref<const std::string&>();
		const std::string after = remove ? std::string{} : input.at("after").get<std::string>();
		if (before.size() > 16384 || after.size() > 16384 || (!remove && after.empty() && !before.empty()) ||
		    !valid_utf8(before) || !valid_utf8(after)) return invalid();

		const std::string old_expires = field("expires").empty() ? "0" : field("expires");
		std::string new_expires = old_expires;
		if (input.contains("expires")) {
			if (!input.at("expires").is_string()) return invalid();
			new_expires = input.at("expires").get<std::string>();
			uint32_t n = 0;
			const auto* last = new_expires.data() + new_expires.size();
			const auto [p, ec] = std::from_chars(new_expires.data(), last, n);
			if (ec != std::errc{} || p != last || std::to_string(n) != new_expires) return invalid();
		}
		if (!remove && before == after && new_expires == old_expires) return invalid();

		if (!ctx.connected || !ctx.store) return Unavailable();
		auto& db = ctx.db;
		// A missing table error inside the strict transaction would abort the delete.
		if (remove && !ctx.ContentReady()) return Unavailable();
		const bool botAbsent = remove && BotTableAbsent(ctx.Content());
		if (!db.TransactionBeginStrict().Success()) return Unavailable();

		struct Rollback {
			Database& database;
			bool active = true;
			~Rollback()
			{
				if (!active) return;
				try { database.TransactionRollbackStrict(); } catch (...) {}
			}
		} transaction{db};

		if (!Transactional(db, "runtime_data_buckets")) return Unavailable();

		auto result = db.QueryDatabase(QuestSource("runtime", true) + fmt::format(
			" WHERE id={} AND character_id=0 AND account_id=0 AND zone_id=0 AND bot_id=0"
			" AND instance_id=0 AND npc_id>=0 AND (expires=0 OR expires>UNIX_TIMESTAMP())"
			" AND OCTET_LENGTH(`key`)={} LIMIT 2 FOR UPDATE", id, field("key").size()), false);
		if (!result.Success()) return Unavailable();
		if (result.RowCount() != 1) return conflict();
		if (result.ColumnCount() != 13) return Unavailable();
		auto found = result.begin();

		// The key length check in SQL prevents a truncated key from matching.
		constexpr int source_index[] = {0, 1, 2, 3, 4, 5, 6, 7, -1, 9, 8, 10};
		static_assert(std::size(source_index) == std::size(columns));
		for (size_t i = 0; i < std::size(columns); ++i) {
			const int at = source_index[i];
			if (at >= 0 && field(columns[i]) != (found[at] ? found[at] : "")) return conflict();
		}
		if (field("scope") != (found[4] ? "npc" : "global")) return conflict();

		uint32_t bytes = 0;
		if (!found[10] || !live::Number(std::string(found[10]), bytes) || !found[12]) return Unavailable();
		if (std::string_view(found[12]) != "0" || bytes != before.size()) return conflict();
		if (!found[11]) return Unavailable();
		if (std::string(found[11], static_cast<size_t>(bytes)) != before) return conflict();

		if (remove) {
			const auto& key = field("key");
			uint64_t merchants = 0, spells = 0, bots = 0;
			auto count = [&key](Database& db, const char* table) -> std::optional<uint64_t> {
				try {
					auto stmt = db.Prepare(std::string("SELECT COUNT(*) FROM ") + table + " WHERE bucket_name=?");
					auto opts = stmt.GetOptions();
					opts.sensitive = opts.buffer_results = true;
					stmt.SetOptions(opts);
					stmt.Execute({key});
					auto row = stmt.Fetch();
					if (!row) return std::nullopt;
					return row.Get<uint64_t>(size_t{0});
				} catch (const std::exception&) {
					return std::nullopt;
				}
			};
			const auto m = count(ctx.Content(), "merchantlist");
			if (!m) return Unavailable();
			const auto s = count(ctx.db, "spell_buckets");
			if (!s) return Unavailable();
			std::optional<uint64_t> b = 0;
			if (!botAbsent) b = count(ctx.Content(), "bot_spells_entries");
			if (!b) return Unavailable();
			merchants = *m; spells = *s; bots = *b;
			if (!allowReferenced && (merchants || spells || bots)) {
				auto response = Response::Error(409, "referenced", "Key is referenced by content records.");
				auto out = json::parse(response.body);
				out["error"]["details"]["counts"] = {
					{"merchantlist", merchants}, {"spell_buckets", spells}, {"bot_spells_entries", bots}};
				response.body = out.dump();
				return response;
			}
			auto erase = db.Prepare(
				"DELETE FROM runtime_data_buckets WHERE id=? AND (expires=0 OR expires>UNIX_TIMESTAMP())");
			if (erase.Execute({id}).RowsAffected() != 1) return conflict();
			auto gone = db.QueryDatabase(fmt::format("SELECT 1 FROM runtime_data_buckets WHERE id={}", id), false);
			if (!gone.Success() || gone.RowCount() != 0) return Unavailable();

			entry.action = "quest_state.delete";
			entry.target_type = "runtime";
			entry.target_key = std::to_string(id);
			entry.before = Dump({{"expires", old_expires}});
			entry.after = "{}";
			entry.message = reason;
			if (!ctx.store->WriteAudit(entry)) return Unavailable();
			if (!db.TransactionCommitStrict().Success()) return Unavailable();
			transaction.active = false;
			return Ok({{"ok", true}});
		}

		auto update = db.Prepare(
			"UPDATE runtime_data_buckets SET `value`=?, expires=?"
			" WHERE id=? AND (expires=0 OR expires>UNIX_TIMESTAMP()) AND (?=0 OR ?>UNIX_TIMESTAMP())");
		auto options = update.GetOptions();
		options.sensitive = true;
		update.SetOptions(options);
		const auto changed = update.Execute({after, new_expires, id, new_expires, new_expires});
		if (changed.RowsAffected() != 1) return conflict();

		auto verify = db.Prepare(
			"SELECT id FROM runtime_data_buckets WHERE id=? AND BINARY `value`=BINARY ? AND expires=?");
		options = verify.GetOptions();
		options.sensitive = true;
		options.buffer_results = true;
		verify.SetOptions(options);
		const auto verified = verify.Execute({id, after, new_expires});
		if (verified.RowCount() != 1) return Unavailable();

		entry.action = "quest_state.update";
		entry.target_type = "runtime";
		entry.target_key = std::to_string(id);
		entry.before = Dump({{"expires", old_expires}});
		entry.after = Dump({{"expires", new_expires}});
		entry.message = reason;
		if (!ctx.store->WriteAudit(entry)) return Unavailable();

		if (!db.TransactionCommitStrict().Success()) return Unavailable();
		transaction.active = false;
		return Ok({{"ok", true}});
	} catch (...) {
		return Unavailable();
	}
}

http::Response CreateBucket(WorkerContext& ctx, const json& input, hs::audit::Entry entry)
{
	const auto invalid = [] { return Response::Error(400, "invalid", "Invalid quest state creation."); };
	try {
		if (!input.is_object() || input.size() != 5) return invalid();
		for (const auto* name : {"key", "value", "npc", "expires", "reason"})
			if (!input.contains(name) || !input.at(name).is_string()) return invalid();

		const std::string& key = input.at("key").get_ref<const std::string&>();
		if (!ValidBucketKey(key)) return invalid();

		const std::string& value = input.at("value").get_ref<const std::string&>();
		if (value.size() > 16384 || hs::audit::CleanText(value) != value) return invalid();

		const auto parse_u32 = [](const std::string& s, uint32_t& n) {
			const auto* last = s.data() + s.size();
			const auto [p, ec] = std::from_chars(s.data(), last, n);
			return ec == std::errc{} && p == last && std::to_string(n) == s;
		};
		const std::string& npc_str = input.at("npc").get_ref<const std::string&>();
		const std::string& expires_str = input.at("expires").get_ref<const std::string&>();
		uint32_t npc_id = 0, expires_ts = 0;
		if (!parse_u32(npc_str, npc_id) || !parse_u32(expires_str, expires_ts)) return invalid();

		std::string reason = input.at("reason").get<std::string>();
		if (HasControl(reason)) return invalid();
		const auto first = reason.find_first_not_of(' ');
		if (first == std::string::npos) return invalid();
		reason = reason.substr(first, reason.find_last_not_of(' ') - first + 1);
		if (reason.size() > 200 || hs::audit::CleanText(reason) != reason) return invalid();
		if (!entry.admin_id.value_or(0) || entry.admin_name.empty()) return invalid();
		if (!ctx.connected || !ctx.store) return Unavailable();

		auto& db = ctx.db;
		if (!db.TransactionBeginStrict().Success()) return Unavailable();

		struct Rollback {
			Database& database;
			bool active = true;
			~Rollback()
			{
				if (!active) return;
				try { database.TransactionRollbackStrict(); } catch (...) {}
			}
		} transaction{db};

		if (!Transactional(db, "runtime_data_buckets")) return Unavailable();

		auto dup = db.Prepare(
			"SELECT 1 FROM runtime_data_buckets"
			" WHERE `key`=? AND npc_id=?"
			" AND account_id=0 AND character_id=0 AND bot_id=0"
			" AND zone_id=0 AND instance_id=0 LIMIT 1 FOR UPDATE");
		auto opts = dup.GetOptions();
		opts.sensitive = true;
		opts.buffer_results = true;
		dup.SetOptions(opts);
		const auto dup_result = dup.Execute({key, npc_id});
		if (dup_result.RowCount() > 0)
			return Response::Error(409, "conflict", "Quest state key already exists.");

		auto ins = db.Prepare(
			"INSERT INTO runtime_data_buckets"
			" (`key`, `value`, expires, account_id, character_id,"
			"  npc_id, bot_id, zone_id, instance_id)"
			" SELECT ?, ?, ?, 0, 0, ?, 0, 0, 0"
			" WHERE (?=0 OR ?>UNIX_TIMESTAMP())");
		opts = ins.GetOptions();
		opts.sensitive = true;
		ins.SetOptions(opts);
		const auto inserted = ins.Execute({key, value, expires_ts, npc_id, expires_ts, expires_ts});
		if (inserted.RowsAffected() != 1) return Response::Error(409, "expired", "Expiry must be in the future.");

		const uint64_t id = static_cast<uint64_t>(inserted.LastInsertID());
		if (!id) return Unavailable();

		auto verify = db.Prepare(
			"SELECT 1 FROM runtime_data_buckets"
			" WHERE id=? AND BINARY `key`=BINARY ? AND BINARY `value`=BINARY ?"
			" AND npc_id=? AND expires=?"
			" AND account_id=0 AND character_id=0 AND bot_id=0"
			" AND zone_id=0 AND instance_id=0 LIMIT 1");
		opts = verify.GetOptions();
		opts.sensitive = true;
		opts.buffer_results = true;
		verify.SetOptions(opts);
		const auto verified = verify.Execute({id, key, value, npc_id, expires_ts});
		if (verified.RowCount() != 1) return Unavailable();

		entry.action      = "quest_state.create";
		entry.target_type = "runtime";
		entry.target_key  = std::to_string(id);
		entry.before.reset();
		entry.after       = Dump({{"npc", npc_str}, {"expires", expires_str}});
		entry.message     = reason;
		if (!ctx.store->WriteAudit(entry)) return Unavailable();

		if (!db.TransactionCommitStrict().Success()) return Unavailable();
		transaction.active = false;
		return Ok({{"id", std::to_string(id)}});
	} catch (...) {
		return Unavailable();
	}
}

http::Response BucketHistory(WorkerContext& ctx, const std::string& mode, const std::string& id, const std::string& before)
{
	if (!ctx.connected) return Unavailable();
	if (mode != "player" && mode != "runtime") return Invalid();
	uint64_t key;
	if (!Canonical(id, key)) return Invalid();
	std::string cursor;
	if (!before.empty()) {
		uint64_t n;
		if (!Canonical(before, n)) return Invalid();
		cursor = fmt::format(" AND id<{}", n);
	}
	auto result = ctx.db.QueryDatabase(fmt::format(
		"SELECT id,`at`,admin_name,action,result,message FROM hs_audit_log "
		"WHERE target_type='{0}' AND target_key='{1}' "
		"AND action IN ('quest_state.create','quest_state.update',"
		"'quest_state.delete','quest_state.inspect'){2} ORDER BY id DESC LIMIT 26",
		mode, key, cursor));
	if (!result.Success()) return Unavailable();
	json rows = json::array();
	std::string last;
	for (auto r = result.begin(); r != result.end() && rows.size() < 25; ++r) {
		last = r[0];
		rows.push_back({{"id", last}, {"at", r[1] ? r[1] : ""}, {"actor", r[2] ? r[2] : ""},
		                {"action", r[3]}, {"result", r[4] ? r[4] : ""}, {"reason", r[5] ? r[5] : ""}});
	}
	return Ok({{"rows", rows}, {"next", result.RowCount() > 25 ? last : ""}});
}

http::Response SpireBucketHistory(WorkerContext& ctx, const std::string& mode, const std::string& id, const std::string& before)
{
	if (!ctx.connected) return Unavailable();
	if (mode != "player") return Invalid();

	uint64_t key;
	if (!Canonical(id, key)) return Invalid();

	std::string cursor;
	if (!before.empty()) {
		uint64_t n;
		if (!Canonical(before, n)) return Invalid();
		cursor = fmt::format(" AND h.event_id<{}", n);
	}

	auto result = ctx.db.QueryDatabase(fmt::format(
		"SELECT g.lo,g.hi,h.event_id,h.user_id,h.event_name,h.created_at,h.reason "
		"FROM (SELECT MIN(connection_id) AS lo,MAX(connection_id) AS hi "
		"FROM hs_spire_bucket_history) AS g "
		"LEFT JOIN hs_spire_bucket_history AS h ON g.lo=g.hi "
		"AND h.record_id={0} "
		"AND BINARY h.event_name IN "
		"('DATA_BUCKET_CREATE','DATA_BUCKET_UPDATE','DATA_BUCKET_DELETE'){1} "
		"ORDER BY h.event_id DESC LIMIT 26",
		key, cursor));

	if (!result.Success() || result.RowCount() == 0) return Unavailable();

	json rows = json::array();
	std::string last;
	for (auto r = result.begin(); r != result.end(); ++r) {
		if (r[0] && r[1] && std::string(r[0]) != r[1]) return Unavailable();
		if (!r[2] || rows.size() >= 25) break;
		last = r[2];
		rows.push_back({{"id", last}, {"at", r[5] ? r[5] : ""},
		                {"actor", fmt::format("Spire user #{}", r[3] ? r[3] : "")},
		                {"action", r[4]}, {"result", "Spire"}, {"reason", r[6] ? r[6] : ""}});
	}

	return Ok({{"rows", rows}, {"next", result.RowCount() > 25 ? last : ""}});
}

void RegisterQuestState(http::Router& router, Services& s)
{
	router.AddSession("GET", "quest-state/history",
		auth::kPlayersRead | auth::kLogsRead | auth::kQuestsEdit | auth::kAuditRead,
		[&s](http::Request& req, http::Reply reply) {
			s.workers.Then<Response>(s.loop, [mode = req.QueryParam("mode").value_or(""),
			                                 id = req.QueryParam("id").value_or(""),
			                                 before = req.QueryParam("before").value_or("")](WorkerContext& ctx) {
				return BucketHistory(ctx, mode, id, before);
			}, reply);
		});
	router.AddSession("GET", "quest-state/spire-history",
		auth::kPlayersRead | auth::kLogsRead | auth::kQuestsEdit | auth::kAuditRead,
		[&s](http::Request& req, http::Reply reply) {
			s.workers.Then<Response>(s.loop, [mode = req.QueryParam("mode").value_or(""),
			                                 id = req.QueryParam("id").value_or(""),
			                                 before = req.QueryParam("before").value_or("")](WorkerContext& ctx) {
				return SpireBucketHistory(ctx, mode, id, before);
			}, reply);
		});
	router.AddSession("POST", "quest-state/create",
		auth::kPlayersRead | auth::kLogsRead | auth::kQuestsEdit | auth::kPlayersManage | auth::kChangesPublish,
		[&s](http::Request& req, http::Reply reply) {
			auto body = BodyObject(req, reply);
			if (!body) return;
			if (body->size() != 5 || !body->contains("key") || !body->at("key").is_string() ||
			    !ValidBucketKey(body->at("key").get_ref<const std::string&>()))
				return reply(Response::Error(400, "invalid", "Invalid quest state creation."));

			hs::audit::Entry entry;
			entry.source     = req.caller->AuditSource();
			entry.admin_id   = req.caller->admin_id;
			entry.admin_name = req.caller->name;
			entry.role       = auth::RoleName(req.caller->role);
			entry.request_id = req.request_id;

			s.workers.Then<Response>(s.loop,
				[input = std::move(*body), entry](WorkerContext& ctx) {
					return CreateBucket(ctx, input, entry);
				}, reply);
		});

	router.AddSession("POST", "quest-state/update",
		auth::kPlayersRead | auth::kLogsRead | auth::kQuestsEdit | auth::kPlayersManage | auth::kChangesPublish,
		[&s](http::Request& req, http::Reply reply) {
			auto body = BodyObject(req, reply);
			if (!body) return;
			if (!body->contains("row") || !body->at("row").is_object())
				return reply(Response::Error(400, "invalid", "Invalid quest state update."));
			hs::audit::Entry entry;
			entry.source = req.caller->AuditSource();
			entry.admin_id = req.caller->admin_id;
			entry.admin_name = req.caller->name;
			entry.role = auth::RoleName(req.caller->role);
			entry.request_id = req.request_id;
			s.workers.Then<Response>(s.loop, [input = std::move(*body), entry](WorkerContext& ctx) {
				return UpdateBucket(ctx, input, entry);
			}, reply);
		});
	router.AddSession("POST", "quest-state/value",
		auth::kPlayersRead | auth::kLogsRead | auth::kQuestsEdit | auth::kPlayersManage,
		[&s](http::Request& req, http::Reply reply) {
			auto body = BodyObject(req, reply);
			if (!body) return;
			if (!body->contains("row") || !body->at("row").is_object())
				return reply(Response::Error(400, "invalid", "Invalid quest state row."));
			const bool canReadContent = (req.caller->perms & auth::kContentRead) != 0;
			hs::audit::Entry entry;
			entry.source = req.caller->AuditSource();
			entry.admin_id = req.caller->admin_id;
			entry.admin_name = req.caller->name;
			entry.role = auth::RoleName(req.caller->role);
			entry.request_id = req.request_id;
			s.workers.Then<Response>(s.loop, [input = std::move(*body), entry, canReadContent](WorkerContext& ctx) {
				return QuestValue(ctx, input, entry, canReadContent);
			}, reply);
		});
	router.AddSession("GET", "quest-state", auth::kPlayersRead | auth::kLogsRead | auth::kQuestsEdit,
		[&s](http::Request& req, http::Reply reply) {
			json input = json::object();
			for (const auto* key : {"mode", "q", "scope", "state", "offset"}) input[key] = req.QueryParam(key).value_or("");
			s.workers.Then<Response>(s.loop, [input = std::move(input)](WorkerContext& ctx) {
				return QuestState(ctx, input);
			}, reply);
		});
}

} // namespace hs::control::api
