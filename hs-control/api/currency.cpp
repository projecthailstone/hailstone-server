#include "hs-control/api/currency.h"
#include "hs-control/api/transactional.h"
#include "common/hs_live_ops.h"
#include "fmt/format.h"

#include <algorithm>
#include <iterator>

namespace hs::control::api {
namespace {
using http::Response;
Response Invalid() { return Response::Error(400, "invalid", "Check the currency, character, request, amount and reason."); }
Response Conflict() { return Response::Error(409, "conflict", "Selection changed, duplicate request or pending adjustment. Refresh history and balance."); }
Response Unavailable() { return Response::Error(503, "unavailable", "Currency adjustment unavailable. Check history before retrying."); }

bool Number(const std::string& s, uint32_t& out)
{
	return live::Number(s, out) && s == std::to_string(out);
}

bool Name(const std::string& s)
{
	return !s.empty() && s.size() <= 64 && s.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz") == std::string::npos;
}

bool RequestId(const std::string& s)
{
	if (s.size() != 36) return false;
	for (size_t i = 0; i < s.size(); ++i) {
		if (i == 8 || i == 13 || i == 18 || i == 23) {
			if (s[i] != '-') return false;
		} else if (!((s[i] >= '0' && s[i] <= '9') || (s[i] >= 'a' && s[i] <= 'f'))) return false;
	}
	return true;
}

// Encode operator text independently of SQL quoting modes.
std::string Literal(const std::string& text)
{
	std::string hex;
	for (unsigned char c : text) hex += fmt::format("{:02x}", c);
	return "X'" + hex + "'";
}

constexpr auto state = "IF(state='pending' AND expires<=UNIX_TIMESTAMP(),'expired',state)";
} // namespace

http::Response CurrencyAccount(WorkerContext& ctx, const json& input)
{
	const auto character = StringField(input, "character").value_or("");
	uint32_t currency = 0, id = 0;
	if (!Number(StringField(input, "currency").value_or(""), currency) || !currency) return Invalid();
	std::string filter;
	if (Name(character)) filter = fmt::format("c.name='{}'", character);
	else if (Number(character, id) && id) filter = fmt::format("c.id={}", id);
	else return Invalid();
	if (!ctx.connected || !ctx.ContentReady()) return Unavailable();
	auto item = ctx.Content().QueryDatabase(fmt::format("SELECT item_id FROM alternate_currency WHERE id={} LIMIT 2", currency));
	if (!item.Success()) return Unavailable();
	if (item.RowCount() != 1 || !item.begin()[0]) return Conflict();
	auto result = ctx.db.QueryDatabase(fmt::format(
		"SELECT c.id,c.name,COALESCE(b.amount,0) FROM character_data c LEFT JOIN character_alt_currency b "
		"ON b.char_id=c.id AND b.currency_id={} WHERE c.deleted_at IS NULL AND {} LIMIT 2", currency, filter));
	if (!result.Success()) return Unavailable();
	if (!result.RowCount()) return Response::Error(404, "missing", "Active character not found.");
	if (result.RowCount() != 1) return Conflict();
	auto r = result.begin();
	return Ok({{"currency", std::to_string(currency)}, {"item", item.begin()[0]}, {"character", r[0]}, {"name", r[1]}, {"amount", r[2]}});
}

http::Response CurrencyHistory(WorkerContext& ctx, const json& input)
{
	const auto page = StringField(input, "offset");
	uint32_t currency = 0, offset = 0;
	if (!Number(StringField(input, "currency").value_or(""), currency) || !currency ||
	    !page || (!page->empty() && !Number(*page, offset))) return Invalid();
	if (!ctx.connected) return Unavailable();
	auto result = ctx.db.QueryDatabase(fmt::format(
		"SELECT id,character_id,character_name,operation,amount,expected,desired,{},reason,actor,`at`,expires,finished "
		"FROM hs_currency_adjustments WHERE currency_id={} ORDER BY id DESC LIMIT 51 OFFSET {}", state, currency, offset));
	if (!result.Success()) return Unavailable();
	constexpr const char* keys[] = {"id","character","name","operation","amount","before","after","state","reason","actor","at","expires","finished"};
	json rows = json::array();
	for (auto r = result.begin(); r != result.end() && rows.size() < 50; ++r) {
		json row = json::object();
		for (size_t i = 0; i < std::size(keys); ++i) row[keys[i]] = r[i] ? r[i] : "";
		rows.push_back(std::move(row));
	}
	return Ok({{"currency", std::to_string(currency)}, {"rows", rows}, {"more", result.RowCount() > 50}});
}

http::Response QueueCurrency(WorkerContext& ctx, const json& input, hs::audit::Entry entry)
{
	if (!input.is_object() || !entry.admin_id.value_or(0) || entry.admin_name.empty() || entry.admin_name.size() > 64) return Invalid();
	auto field = [&](const char* key) { return StringField(input, key).value_or(""); };
	const auto name = field("name"), request = field("request"), reason = field("reason"), op = field("operation");
	uint32_t id = 0, currency = 0, item = 0, expected = 0, amount = 0;
	if (!Number(field("character"), id) || !id || !Number(field("currency"), currency) || !currency ||
	    !Number(field("item"), item) || !item || !Number(field("expected"), expected) || !Number(field("amount"), amount) ||
	    !Name(name) || !RequestId(request) || reason.size() < 8 || reason.size() > 240 || reason.front() == ' ' || reason.back() == ' ' ||
	    std::any_of(reason.begin(), reason.end(), [](unsigned char c) { return c < 32 || c == 127; })) return Invalid();
	uint32_t desired = 0;
	if (op == "set") desired = amount;
	else if (op == "add" && amount <= UINT32_MAX - expected) desired = expected + amount;
	else if (op == "subtract" && amount <= expected) desired = expected - amount;
	else return Invalid();
	if (desired == expected) return Invalid();
	if (!ctx.connected || !ctx.ContentReady() || !ctx.store) return Unavailable();

	// Read the Content definition before the Player transaction: a slow content query must not hold the
	// character's row locks past a zone's 2 s lock wait (world-ha.md 6.3).
	auto definition = ctx.Content().QueryDatabase(fmt::format("SELECT item_id FROM alternate_currency WHERE id={} LIMIT 2", currency), false);
	auto& db = ctx.db;
	if (!db.TransactionBeginStrict().Success()) return Unavailable();
	auto abort = [&](Response response) {
		db.TransactionRollbackStrict();
		return response;
	};
	if (!Transactional(db, "hs_currency_adjustments") || !Transactional(db, "character_data") ||
	    !Transactional(db, "character_alt_currency")) return abort(Unavailable());

	// Serialize enqueues per character. A retry can arrive after delivery,
	// so check the durable receipt before comparing the current balance.
	auto owner = db.QueryDatabase(fmt::format(
		"SELECT name,account_id FROM character_data WHERE id={} AND deleted_at IS NULL FOR UPDATE", id), false);
	if (!owner.Success()) return abort(Unavailable());
	auto receipt = db.QueryDatabase(fmt::format(
		"SELECT id,{},actor_id,character_id,character_name,currency_id,item_id,operation,amount,expected,reason "
		"FROM hs_currency_adjustments WHERE request_id='{}' FOR UPDATE", state, request), false);
	if (!receipt.Success()) return abort(Unavailable());
	if (receipt.RowCount()) {
		auto r = receipt.begin();
		if (receipt.RowCount() != 1 || r[2] != std::to_string(*entry.admin_id) || r[3] != field("character") ||
		    r[4] != name || r[5] != field("currency") || r[6] != field("item") || r[7] != op ||
		    r[8] != field("amount") || r[9] != field("expected") || r[10] != reason) return abort(Conflict());
		return abort(Ok({{"id", r[0]}, {"state", r[1]}}));
	}
	uint32_t account = 0;
	if (owner.RowCount() != 1 || !owner.begin()[0] || owner.begin()[0] != name || !owner.begin()[1] ||
	    !Number(owner.begin()[1], account) || !account) return abort(Conflict());
	if (!definition.Success()) return abort(Unavailable());
	if (definition.RowCount() != 1 || !definition.begin()[0] || definition.begin()[0] != field("item")) return abort(Conflict());
	auto pending = db.QueryDatabase(fmt::format(
		"SELECT id FROM hs_currency_adjustments WHERE character_id={} AND currency_id={} AND state='pending' "
		"AND expires>UNIX_TIMESTAMP() LIMIT 1 FOR UPDATE", id, currency), false);
	if (!pending.Success()) return abort(Unavailable());
	if (pending.RowCount()) return abort(Conflict());
	auto balance = db.QueryDatabase(fmt::format(
		"SELECT amount FROM character_alt_currency WHERE char_id={} AND currency_id={} FOR UPDATE", id, currency), false);
	if (!balance.Success()) return abort(Unavailable());
	if (balance.RowCount() > 1 || (balance.RowCount() ? !balance.begin()[0] || balance.begin()[0] != field("expected") : expected != 0))
		return abort(Conflict());
	auto insert = db.QueryDatabase(fmt::format(
		"INSERT INTO hs_currency_adjustments(actor_id,actor,request_id,character_id,character_name,account_id,"
		"currency_id,item_id,operation,amount,expected,desired,reason,state,`at`,expires) "
		"VALUES({},{},'{}',{},'{}',{},{},{},'{}',{},{},{},{},'pending',UNIX_TIMESTAMP(),UNIX_TIMESTAMP()+86400)",
		*entry.admin_id, Literal(entry.admin_name), request, id, name, account, currency, item, op, amount, expected, desired, Literal(reason)), false);
	if (!insert.Success() || insert.RowsAffected() != 1) return abort(Unavailable());
	auto saved = db.QueryDatabase(std::string("SELECT LAST_INSERT_ID()"), false);
	if (!saved.Success() || !saved.RowCount() || !saved.begin()[0]) return abort(Unavailable());
	const std::string key = saved.begin()[0];
	entry.action = "currency.queue";
	entry.target_type = "hs_currency_adjustments";
	entry.target_key = key;
	entry.before = Dump({{"character", id}, {"currency", currency}, {"amount", expected}});
	entry.after = Dump({{"state", "pending"}, {"desired", desired}, {"item", item}});
	if (!ctx.store->WriteAudit(entry)) return abort(Unavailable());
	if (!db.TransactionCommitStrict().Success()) return Unavailable();
	return Ok({{"id", key}, {"state", "pending"}});
}

void RegisterCurrency(http::Router& router, Services& s)
{
	constexpr auto read = auth::kPlayersRead | auth::kLogsRead | auth::kContentRead;
	for (bool account : {false, true}) {
		router.AddSession("GET", account ? "currency-account" : "currency-adjustments", read,
			[&s, account](http::Request& req, http::Reply reply) {
				const auto key = account ? "character" : "offset";
				json input = {{"currency", req.QueryParam("currency").value_or("")}, {key, req.QueryParam(key).value_or("")}};
				s.workers.Then<Response>(s.loop, [input = std::move(input), account](WorkerContext& ctx) {
					return account ? CurrencyAccount(ctx, input) : CurrencyHistory(ctx, input);
				}, reply);
			});
	}
	router.AddSession("POST", "currency-adjustments", read | auth::kPlayersManage,
		[&s](http::Request& req, http::Reply reply) {
			auto body = BodyObject(req, reply);
			if (!body) return;
			hs::audit::Entry entry;
			entry.source = req.caller->AuditSource();
			entry.admin_id = req.caller->admin_id;
			entry.admin_name = req.caller->name;
			entry.role = auth::RoleName(req.caller->role);
			entry.request_id = req.request_id;
			s.workers.Then<Response>(s.loop, [input = std::move(*body), entry](WorkerContext& ctx) {
				return QueueCurrency(ctx, input, entry);
			}, reply);
		});
}

} // namespace hs::control::api
