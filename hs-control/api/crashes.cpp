#include "hs-control/api/crashes.h"
#include "hs-control/api/transactional.h"
#include "common/hs_crash_report.h"
#include "common/hs_live_ops.h"
#include "common/hs_release.h"
#include "fmt/format.h"

#include <algorithm>
#include <charconv>
#include <iterator>
#include <map>
#include <regex>
#include <utility>

namespace hs::control::api {
namespace {
using http::Response;

Response Invalid()
{
	return Response::Error(400, "invalid", "Check the crash selection, filters, action and reason.");
}

Response Conflict()
{
	return Response::Error(409, "conflict", "Crash missing, changed or already in that state. Refresh and review it.");
}

Response Unavailable()
{
	return Response::Error(503, "unavailable", "Crash triage unavailable. Check the hs_crash_actions migration and refresh.");
}

void RollbackFailedCommit(Database& db)
{
	// TransactionCommitStrict clears its local active flag even when COMMIT
	// fails, so TransactionRollbackStrict would become a no-op here.
	(void)db.QueryDatabase("ROLLBACK", 8, false);
}

bool Text(const std::string& value, size_t limit)
{
	return value.size() <= limit && std::none_of(value.begin(), value.end(), [](unsigned char c) {
		return c < 32 || c == 127;
	});
}

constexpr const char* columns[] = {
	"id", "at", "node", "process", "kind", "pid", "exitCode", "signal", "zone", "release",
	"revision", "state", "actor", "reason", "changedAt"
};

// hs-node's exit detail may include breadcrumbs, tick pages and filesystem
// paths. Only a bounded, well-formed release identifier can leave the DB.
// Append a sentinel so even a trailing newline cannot match the end anchor.
// Binary comparisons keep case-sensitive development stamps distinct.
const std::string release_id =
	"BINARY COALESCE(CASE WHEN JSON_VALID(p.detail) THEN CASE WHEN "
	"JSON_TYPE(JSON_EXTRACT(p.detail,'$.release'))='STRING' AND "
	"BINARY CONCAT(JSON_VALUE(p.detail,'$.release'),'#') REGEXP '^[0-9a-f]{40}(-dev-[a-zA-Z0-9-]{1,64})?#$' "
	"THEN JSON_VALUE(p.detail,'$.release') END END,'') AS release_id";
// Some hs-node versions only preserve the native signal in the crash breadcrumb while `signal` is zero. Expose only
// a small numeric signal value from a valid JSON breadcrumb; never return the breadcrumb, stack or free-form detail.
const std::string signal =
	"COALESCE(NULLIF(p.`signal`,0),CASE WHEN JSON_VALID(p.detail) AND "
	"JSON_TYPE(JSON_EXTRACT(p.detail,'$.breadcrumb'))='STRING' AND "
	"JSON_VALID(JSON_VALUE(p.detail,'$.breadcrumb')) AND "
	"JSON_TYPE(JSON_EXTRACT(JSON_VALUE(p.detail,'$.breadcrumb'),'$.signal'))='INTEGER' AND "
	"BINARY CONCAT(JSON_VALUE(JSON_VALUE(p.detail,'$.breadcrumb'),'$.signal'),'#') REGEXP '^(0|[1-9][0-9]{0,2})#$' "
	"THEN CAST(JSON_VALUE(JSON_VALUE(p.detail,'$.breadcrumb'),'$.signal') AS UNSIGNED) ELSE 0 END)";
const std::string source = " FROM hs_process_events p LEFT JOIN hs_crash_actions a ON a.event_id=p.id ";
const std::string projection =
	"SELECT p.id,UNIX_TIMESTAMP(p.`at`),p.node,p.process,p.kind,p.pid,p.exit_code," + signal + ",p.zone,"
	+ release_id + ",COALESCE(a.revision,0),COALESCE(a.state,'open'),a.actor,a.reason,a.`at`,a.actor_id" + source;
const std::string stack_key =
	"BINARY COALESCE(CASE WHEN JSON_VALID(p.detail) THEN CASE WHEN "
	"JSON_TYPE(JSON_EXTRACT(p.detail,'$.stack_key'))='STRING' AND "
	"BINARY CONCAT(JSON_VALUE(p.detail,'$.stack_key'),'#') REGEXP '^[0-9a-f]{64}#$' "
	"THEN JSON_VALUE(p.detail,'$.stack_key') END END,'')";
const std::string summaries =
	"SELECT " + release_id + ",COUNT(*),SUM(COALESCE(a.state,'open')='open'),"
	"SUM(COALESCE(a.state,'open')='resolved'),UNIX_TIMESTAMP(MIN(p.`at`)),UNIX_TIMESTAMP(MAX(p.`at`)),"
	"COUNT(DISTINCT NULLIF(" + stack_key + ",'')),"
	"COUNT(DISTINCT NULLIF(" + stack_key + ",''))-"
	"COUNT(DISTINCT CASE WHEN COALESCE(a.state,'open')='open' THEN NULLIF(" + stack_key + ",'') END)"
	+ source;

constexpr auto kinds = " WHERE p.kind IN ('crash','give_up')";

json Crash(MySQLRequestResult& result, MySQLRequestRow& row, bool single)
{
	json fields = json::object();
	for (size_t i = 0; i < std::size(columns); ++i) {
		// LengthOfColumn caches the first row. Retain embedded NULs while
		// comparing a single locked record to the operator's selection.
		std::string value;
		if (row[i]) value = single ? std::string(row[i], result.LengthOfColumn(i)) : std::string(row[i]);
		fields[columns[i]] = std::move(value);
	}
	return fields;
}

bool EventId(const std::string& key, uint64_t& id)
{
	const auto end = key.data() + key.size();
	const auto parsed = std::from_chars(key.data(), end, id);
	return parsed.ec == std::errc{} && parsed.ptr == end && id && std::to_string(id) == key;
}

Response Report(Database& db, const json& input, std::string_view server_dir)
{
	const auto key = StringField(input, "report");
	uint64_t id = 0;
	if (!key || !EventId(*key, id)) return Invalid();
	for (const auto* field : {"history", "group", "exact_release", "exact_stack", "id"})
		if (input.contains(field)) return Invalid();
	for (const auto* field : {"q", "state", "offset", "release"}) {
		const auto value = StringField(input, field);
		if (!value || !value->empty()) return Invalid();
	}

	auto result = db.QueryDatabase(fmt::format(
		"SELECT CASE WHEN JSON_VALID(p.detail) AND JSON_TYPE(JSON_EXTRACT(p.detail,'$.crash_id'))='STRING' "
		"THEN JSON_VALUE(p.detail,'$.crash_id') END, p.node FROM hs_process_events p "
		"WHERE p.id={} AND p.kind IN ('crash','give_up') LIMIT 1", id));
	if (!result.Success()) return Unavailable();
	if (!result.RowCount()) return Response::Error(404, "missing", "Crash event not found.");
	// The report file is on the machine of the node that saw the crash; only a local one can be read.
	const std::string node = result.begin()[1] ? result.begin()[1] : "";
	if (!result.begin()[0]) return Ok({{"available", false}});
	const std::string crash_id = result.begin()[0];
	std::string text;
	bool truncated = false;
	if (!hs::crash::ReadCrashReport(server_dir.empty() ? "." : server_dir, crash_id, text, truncated))
		return Ok({{"available", false}, {"node", node}});
	return Ok({{"available", true}, {"text", text}, {"truncated", truncated}});
}

Response History(Database& db, const json& input)
{
	const auto key = StringField(input, "history"), page = StringField(input, "offset");
	uint64_t id = 0;
	uint32_t offset = 0;
	if (!key || !EventId(*key, id) || !page || (!page->empty() && !live::Number(*page, offset))) return Invalid();

	// Scope decisions to a retained crash. Neither supervisor detail nor
	// another event's decisions are part of this response.
	auto result = db.QueryDatabase(fmt::format(
		"SELECT a.revision,a.state,a.actor,a.reason,a.`at` FROM hs_crash_actions a "
		"JOIN hs_process_events p ON p.id=a.event_id{} AND p.id={} "
		"ORDER BY a.revision DESC LIMIT 51 OFFSET {}", kinds, id, offset));
	if (!result.Success()) return Unavailable();
	json rows = json::array();
	for (auto row = result.begin(); row != result.end() && rows.size() < 50; ++row) {
		const auto field = [&](int i) { return row[i] ? row[i] : ""; };
		rows.push_back({{"revision", field(0)}, {"state", field(1)}, {"actor", field(2)},
		                {"reason", field(3)}, {"changedAt", field(4)}});
	}
	return Ok({{"rows", rows}, {"more", result.RowCount() > 50}});
}

Response Stacks(Database& db, const json& input)
{
	const bool grouped = input.contains("group");
	const bool exact = input.contains("exact_stack");
	const auto stack = StringField(input, "exact_stack");
	const auto release = StringField(input, "release");
	const auto q = StringField(input, "q"), state = StringField(input, "state"), page = StringField(input, "offset");
	uint32_t offset = 0;

	if (grouped == exact || (grouped && input.at("group") != "stack") ||
	    input.contains("history") || input.contains("exact_release") ||
	    input.contains("id") ||
	    !release || !release->empty() || !q || !q->empty() || !state || !state->empty() ||
	    !stack || (exact && (stack->size() != 64 ||
	               stack->find_first_not_of("0123456789abcdef") != std::string::npos)) ||
	    !page || (!page->empty() && !live::Number(*page, offset))) return Invalid();

	const std::string latest =
		"AND a.revision=(SELECT MAX(h.revision) FROM hs_crash_actions h WHERE h.event_id=p.id)";

	std::string sql;
	if (grouped) {
		sql = "SELECT " + stack_key + " AS stack_id,COUNT(*),SUM(COALESCE(a.state,'open')='open'),"
			"SUM(COALESCE(a.state,'open')='resolved'),UNIX_TIMESTAMP(MIN(p.`at`)),UNIX_TIMESTAMP(MAX(p.`at`))"
			+ source + latest + kinds +
			" GROUP BY stack_id HAVING stack_id<>''"
			" ORDER BY COUNT(*) DESC,MAX(p.`at`) DESC,stack_id ASC";
	} else {
		sql = projection + latest + kinds + " AND " + stack_key + "='" + db.Escape(*stack) + "'"
			" ORDER BY p.id DESC";
	}

	auto result = db.QueryDatabase(sql + fmt::format(" LIMIT 51 OFFSET {}", offset));
	if (!result.Success()) return Unavailable();

	json rows = json::array();
	for (auto row = result.begin(); row != result.end() && rows.size() < 50; ++row) {
		if (grouped) {
			const auto field = [&](int i) { return row[i] ? row[i] : ""; };
			rows.push_back({{"stack", field(0)}, {"total", field(1)}, {"open", field(2)},
			                {"resolved", field(3)}, {"firstAt", field(4)}, {"lastAt", field(5)}});
		} else {
			rows.push_back(Crash(result, row, false));
		}
	}
	json body = {{"rows", rows}, {"more", result.RowCount() > 50}};
	if (exact) body["stack"] = *stack;
	return Ok(body);
}

Response Read(Database& db, const json& input)
{
	const auto release = StringField(input, "release");
	const bool grouped = input.contains("group");
	const auto exact = StringField(input, "exact_release");
	const auto q = StringField(input, "q"), state = StringField(input, "state"), page = StringField(input, "offset");
	uint32_t offset = 0;
	if ((grouped && input.at("group") != "release") || !release || release->size() > 109 ||
	    release->find_first_not_of("0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ-") != std::string::npos ||
	    !exact || (input.contains("exact_release") && (grouped || !release->empty() || exact->size() > 109 ||
	               (*exact != "unknown" && !hs::release::IsReleaseName(*exact)))) ||
	    !q || !Text(*q, 64) || !state || (!state->empty() && *state != "open" && *state != "resolved") ||
	    !page || (!page->empty() && !live::Number(*page, offset))) return Invalid();

	std::string sql = (grouped ? summaries : projection) +
		"AND a.revision=(SELECT MAX(h.revision) FROM hs_crash_actions h WHERE h.event_id=p.id)" + kinds;
	if (!q->empty()) sql += fmt::format(" AND LOCATE('{}',p.process)>0", db.Escape(*q));
	if (!state->empty()) sql += " AND COALESCE(a.state,'open')='" + *state + "'";
	if (grouped) sql += " GROUP BY release_id";
	if (!release->empty()) sql += fmt::format(" HAVING BINARY release_id LIKE '{}%'", *release);
	if (!exact->empty()) sql += fmt::format(" HAVING BINARY release_id='{}'", *exact == "unknown" ? "" : *exact);
	sql += grouped ? " ORDER BY MAX(p.`at`) DESC,release_id ASC" : " ORDER BY p.id DESC";
	auto result = db.QueryDatabase(sql + fmt::format(" LIMIT 51 OFFSET {}", offset));
	if (!result.Success()) return Unavailable();
	json rows = json::array();
	for (auto row = result.begin(); row != result.end() && rows.size() < 50; ++row) {
		if (grouped) {
			const auto field = [&](int i) { return row[i] ? row[i] : ""; };
			rows.push_back({{"release", field(0)}, {"total", field(1)}, {"open", field(2)},
			                {"resolved", field(3)}, {"firstAt", field(4)}, {"lastAt", field(5)},
			                {"stacks", field(6)}, {"resolvedStacks", field(7)}});
			if (!state->empty() || !q->empty()) {
				rows.back().erase("stacks");
				rows.back().erase("resolvedStacks");
			}
		} else {
			rows.push_back(Crash(result, row, false));
		}
	}
	return Ok({{"rows", rows}, {"more", result.RowCount() > 50}});
}

Response Selected(Database& db, const json& input)
{
	const auto key = StringField(input, "id");
	uint64_t id = 0;
	if (input.size() != 1 || !key || !EventId(*key, id)) return Invalid();
	const auto sql = projection +
		"AND a.revision=(SELECT MAX(h.revision) FROM hs_crash_actions h WHERE h.event_id=p.id)" + kinds +
		fmt::format(" AND p.id={} LIMIT 1", id);
	auto result = db.QueryDatabase(sql);
	if (!result.Success()) return Unavailable();
	json rows = json::array();
	if (result.RowCount()) {
		auto row = result.begin();
		rows.push_back(Crash(result, row, false));
	}
	return Ok({{"rows", rows}, {"more", false}});
}

Response WriteStack(WorkerContext& ctx, const json& input, hs::audit::Entry entry)
{
	const auto action = StringField(input, "action").value_or("");
	const auto stack = StringField(input, "stack").value_or("");
	const auto reason = StringField(input, "reason").value_or("");
	const auto actor = entry.admin_id.value_or(0);
	// Every character must be lowercase hex.
	if (input.size() != 4 || !input.contains("before") || !input.at("before").is_array() ||
	    (action != "resolve_stack" && action != "reopen_stack") || stack.size() != 64 ||
	    !std::all_of(stack.begin(), stack.end(), [](char c) {
		    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
	    }) ||
	    !actor || entry.admin_name.empty() || !Text(entry.admin_name, 64) ||
	    !Text(reason, 200) || reason.find_first_not_of(' ') == std::string::npos)
		return Invalid();

	const auto& before = input.at("before");
	if (before.empty() || before.size() > 1000) return Invalid();
	for (const auto& item : before) {
		if (!item.is_object() || item.size() != std::size(columns)) return Invalid();
		for (const auto* field : columns) {
			if (!item.contains(field) || !item.at(field).is_string()) return Invalid();
		}
		uint64_t id = 0;
		uint32_t revision;
		if (!EventId(item.at("id").get_ref<const std::string&>(), id) ||
		    !live::Number(item.at("revision").get_ref<const std::string&>(), revision) || revision == UINT32_MAX)
			return Invalid();
	}

	auto& db = ctx.db;
	if (!ctx.store || !db.TransactionBeginStrict().Success()) return Unavailable();
	const auto abort = [&](Response response) {
		db.TransactionRollbackStrict();
		return response;
	};
	if (!Transactional(db, "hs_process_events") || !Transactional(db, "hs_crash_actions")) return abort(Unavailable());

	// kinds already contains WHERE.
	auto members = db.QueryDatabase(fmt::format(
		"SELECT p.id FROM hs_process_events p{} AND {}='{}' ORDER BY p.id DESC LIMIT 1001",
		kinds, stack_key, stack), false);
	if (!members.Success()) return abort(Unavailable());
	if (members.RowCount() != before.size()) return abort(Conflict());
	auto member = members.begin();
	for (size_t i = 0; i < before.size(); ++i, ++member) {
		if (!member[0]) return abort(Unavailable());
		if (before[i].at("id").get_ref<const std::string&>() != member[0]) return abort(Conflict());
	}

	const std::string state = action == "resolve_stack" ? "resolved" : "open";
	size_t changed = 0;
	// before is verified DESC, so reverse iteration locks in ASC order.
	// Lock and compare every member, including those already at the target.
	for (size_t i = before.size(); i-- > 0;) {
		const auto& row = before[i];
		const auto& key = row.at("id").get_ref<const std::string&>();
		auto lock = db.QueryDatabase(fmt::format(
			"SELECT p.id FROM hs_process_events p{} AND p.id={} AND {}='{}' FOR UPDATE",
			kinds, key, stack_key, stack), false);
		if (!lock.Success()) return abort(Unavailable());
		if (lock.RowCount() != 1) return abort(Conflict());

		const auto select = projection + kinds + fmt::format(" AND p.id={} ORDER BY a.revision DESC LIMIT 1 FOR UPDATE", key);
		auto current = db.QueryDatabase(select, false);
		if (!current.Success()) return abort(Unavailable());
		if (!current.RowCount() || Crash(current, current.begin(), true) != row) return abort(Conflict());
		if (row.at("state") == state) continue;

		uint32_t revision;
		if (!live::Number(row.at("revision").get_ref<const std::string&>(), revision)) return abort(Unavailable());
		auto inserted = db.QueryDatabase(fmt::format(
			"INSERT INTO hs_crash_actions(event_id,revision,actor_id,actor,reason,state,`at`) "
			"VALUES({},{},{},'{}','{}','{}',UNIX_TIMESTAMP())",
			key, revision + 1, actor, db.Escape(entry.admin_name), db.Escape(reason), state), false);
		if (!inserted.Success() || inserted.RowsAffected() != 1) return abort(Unavailable());

		auto saved = db.QueryDatabase(select, false);
		if (!saved.Success() || !saved.RowCount()) return abort(Unavailable());
		if (!saved.begin()[14] || !saved.begin()[15] || saved.begin()[15] != std::to_string(actor)) return abort(Unavailable());
		auto after = row;
		after["state"] = state;
		after["revision"] = std::to_string(revision + 1);
		after["actor"] = entry.admin_name;
		after["reason"] = reason;
		after["changedAt"] = saved.begin()[14];
		if (Crash(saved, saved.begin(), true) != after) return abort(Unavailable());

		auto audit = entry;
		audit.action = "crashes." + action;
		audit.target_type = "hs_process_events";
		audit.target_key = key;
		audit.before = Dump({{"stack", stack}, {"revision", row.at("revision")}, {"state", row.at("state")}});
		audit.after = Dump({{"stack", stack}, {"revision", after.at("revision")}, {"state", state}});
		audit.message.clear();
		if (!ctx.store->WriteAudit(audit)) return abort(Unavailable());
		++changed;
	}

	if (!changed) return abort(Conflict());
	if (!db.TransactionCommitStrict().Success()) {
		RollbackFailedCommit(db);
		return Unavailable();
	}
	return Ok({{"message", action == "resolve_stack" ? "Crash stack resolved." : "Crash stack reopened."}});
}

Response Write(WorkerContext& ctx, const json& input, hs::audit::Entry entry)
{
	const auto& before = input.at("before");
	const auto action = StringField(input, "action").value_or("");
	const auto reason = StringField(input, "reason").value_or("");
	const auto actor = entry.admin_id.value_or(0);
	if (input.size() != 3 || !before.is_object() || before.size() != std::size(columns) ||
	    (action != "resolve" && action != "reopen") || !actor || entry.admin_name.empty() || !Text(entry.admin_name, 64) ||
	    !Text(reason, 200) || reason.find_first_not_of(' ') == std::string::npos) return Invalid();
	for (const auto* field : columns) {
		if (!before.contains(field) || !before.at(field).is_string()) return Invalid();
	}
	const auto& key = before.at("id").get_ref<const std::string&>();
	uint64_t id = 0;
	uint32_t revision;
	if (!EventId(key, id) ||
	    !live::Number(before.at("revision").get_ref<const std::string&>(), revision) || revision == UINT32_MAX)
		return Invalid();

	auto& db = ctx.db;
	if (!ctx.store || !db.TransactionBeginStrict().Success()) return Unavailable();
	const auto abort = [&](Response response) {
		db.TransactionRollbackStrict();
		return response;
	};
	if (!Transactional(db, "hs_process_events") || !Transactional(db, "hs_crash_actions")) return abort(Unavailable());

	// Lock the event first to serialize initial decisions even when no action
	// exists yet, then use a current read for the latest revision.
	auto lock = db.QueryDatabase(fmt::format("SELECT p.id FROM hs_process_events p{} AND p.id={} FOR UPDATE", kinds, id), false);
	if (!lock.Success()) return abort(Unavailable());
	if (lock.RowCount() != 1) return abort(Conflict());
	const auto select = projection + kinds + fmt::format(" AND p.id={} ORDER BY a.revision DESC LIMIT 1 FOR UPDATE", id);
	auto current = db.QueryDatabase(select, false);
	if (!current.Success()) return abort(Unavailable());
	if (!current.RowCount() || Crash(current, current.begin(), true) != before ||
	    before.at("state") != (action == "resolve" ? "open" : "resolved")) return abort(Conflict());

	const std::string state = action == "resolve" ? "resolved" : "open";
	auto inserted = db.QueryDatabase(fmt::format(
		"INSERT INTO hs_crash_actions(event_id,revision,actor_id,actor,reason,state,`at`) "
		"VALUES({},{},{},'{}','{}','{}',UNIX_TIMESTAMP())",
		id, revision + 1, actor, db.Escape(entry.admin_name), db.Escape(reason), state), false);
	if (!inserted.Success() || inserted.RowsAffected() != 1) return abort(Unavailable());

	auto saved = db.QueryDatabase(select, false);
	if (!saved.Success() || !saved.RowCount()) return abort(Unavailable());
	auto after = before;
	after["state"] = state;
	after["revision"] = std::to_string(revision + 1);
	after["actor"] = entry.admin_name;
	after["reason"] = reason;
	if (!saved.begin()[14] || !saved.begin()[15] || saved.begin()[15] != std::to_string(actor)) return abort(Unavailable());
	after["changedAt"] = saved.begin()[14];
	if (Crash(saved, saved.begin(), true) != after) return abort(Unavailable());

	// Keep the operator's free text in the triage history only. The audit
	// chain links the event to its exact transition and author.
	entry.action = "crashes." + action;
	entry.target_type = "hs_process_events";
	entry.target_key = key;
	entry.before = Dump({{"revision", before.at("revision")}, {"state", before.at("state")}});
	entry.after = Dump({{"revision", after.at("revision")}, {"state", state}});
	entry.message.clear();
	if (!ctx.store->WriteAudit(entry)) return abort(Unavailable());
	if (!db.TransactionCommitStrict().Success()) {
		RollbackFailedCommit(db);
		return Unavailable();
	}
	return Ok({{"message", action == "resolve" ? "Crash marked resolved." : "Crash reopened."}});
}

constexpr const char* kArchiveSelect =
	"SELECT id,server_version,created_at,fingerprint,resolved,revision,source_resolved FROM hs_crash_archive";

Response ArchiveUnavailable()
{
	return Response::Error(503, "unavailable", "Crash archive unavailable. Check its migration and refresh.");
}

template <class T> bool ParseCell(const char* s, T& out)
{
	if (!s || !*s) return false;
	const std::string_view v(s);
	const auto r = std::from_chars(v.data(), v.data() + v.size(), out);
	return r.ec == std::errc{} && r.ptr == v.data() + v.size();
}

const char* const kEmptyMd5 = "d41d8cd98f00b204e9800998ecf8427e";

bool Hex32(const std::string& s)
{
	return s.size() == 32 && s.find_first_not_of("0123456789abcdef") == std::string::npos && s != kEmptyMd5;
}

bool SafeInteger(const json& v, uint64_t& out)
{
	if (!v.is_number_integer() || (!v.is_number_unsigned() && v.get<int64_t>() < 0)) return false;
	out = v.get<uint64_t>();
	return out <= 9007199254740991ULL;
}

bool ArchiveDate(const std::string& s)
{
	constexpr std::string_view mask = "0000-00-00 00:00:00";
	if (s.size() != mask.size()) return false;
	for (size_t i = 0; i < s.size(); ++i)
		if (mask[i] == '0' ? (s[i] < '0' || s[i] > '9') : s[i] != mask[i]) return false;
	const auto two = [&](size_t i) { return (s[i] - '0') * 10 + s[i + 1] - '0'; };
	const int y = two(0) * 100 + two(2), m = two(5), d = two(8);
	if (y < 1000 || m < 1 || m > 12 || d < 1) return false;
	constexpr int days[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
	const bool leap = y % 4 == 0 && (y % 100 != 0 || y % 400 == 0);
	return d <= days[m - 1] + (m == 2 && leap) && two(11) < 24 && two(14) < 60 && two(17) < 60;
}

bool ArchiveVersion(const std::string& s)
{
	static const std::regex re(R"(^(?!.*\.\.)[A-Za-z0-9](?:[A-Za-z0-9 ._+-]{0,48}[A-Za-z0-9._+-])?$)");
	return s.size() <= 50 && std::regex_match(s, re);
}

template <class R> bool ArchiveRow(R row, json& out)
{
	uint64_t id;
	uint32_t resolved, revision;
	if (!ParseCell(row[0], id) || !row[1] || !row[2] || !row[3] ||
	    !ParseCell(row[4], resolved) || !ParseCell(row[5], revision)) return false;
	out = {{"id", id}, {"server_version", row[1]}, {"created_at", row[2]},
	       {"fingerprint", row[3]}, {"resolved", resolved}, {"revision", revision}};
	return true;
}

Response ArchiveRecordDecision(WorkerContext& ctx, const json& input, hs::audit::Entry entry,
                               const std::string& action, const std::string& reason)
{
	if (!input.contains("before")) return Invalid();
	const auto& before = input.at("before");
	uint64_t id = 0, row_id = 0, resolved = 0, revision = 0;
	if (input.size() != 4 || !input.contains("id") || !SafeInteger(input.at("id"), id) || !id ||
	    !before.is_object() || before.size() != 6 || !before.contains("id")) return Invalid();
	if (!SafeInteger(before.at("id"), row_id) || row_id != id ||
	    !before.contains("resolved") || !SafeInteger(before.at("resolved"), resolved) || resolved > 1 ||
	    !before.contains("revision") || !SafeInteger(before.at("revision"), revision) || revision >= UINT32_MAX)
		return Invalid();
	for (const auto* key : {"server_version", "fingerprint", "created_at"})
		if (!before.contains(key) || !before.at(key).is_string()) return Invalid();
	if (!ArchiveVersion(before.at("server_version").get<std::string>()) ||
	    !ArchiveDate(before.at("created_at").get<std::string>())) return Invalid();
	const bool target = action == "resolve";
	if ((target && resolved != 0) || (!target && resolved != 1)) return Conflict();
	auto& db = ctx.db;
	if (!ctx.store ||
	    !db.QueryDatabase(std::string("SET TRANSACTION ISOLATION LEVEL REPEATABLE READ"), false).Success() ||
	    !db.TransactionBeginStrict().Success()) return ArchiveUnavailable();
	const auto abort = [&](Response response) { db.TransactionRollbackStrict(); return response; };
	if (!Transactional(db, "hs_crash_archive")) return abort(ArchiveUnavailable());
	auto locked = db.QueryDatabase(fmt::format("{} WHERE id={} FOR UPDATE", kArchiveSelect, id), false);
	if (!locked.Success()) return abort(ArchiveUnavailable());
	json current;
	if (!locked.RowCount()) return abort(Conflict());
	if (!ArchiveRow(locked.begin(), current)) return abort(ArchiveUnavailable());
	if (Dump(current) != Dump(before)) return abort(Conflict());
	auto updated = db.QueryDatabase(fmt::format(
		"UPDATE hs_crash_archive SET resolved={},revision=revision+1 WHERE id={} AND resolved={} AND revision={}",
		target ? 1 : 0, id, resolved, revision), false);
	if (!updated.Success()) return abort(ArchiveUnavailable());
	if (updated.RowsAffected() != 1) return abort(Conflict());
	entry.action = "crashes." + action;
	entry.target_type = "hs_crash_archive";
	entry.target_key = std::to_string(id);
	entry.before = Dump({{"resolved", resolved}, {"revision", revision}});
	entry.after = Dump({{"reason", reason}, {"resolved", target ? 1 : 0}, {"revision", revision + 1}});
	entry.message.clear();
	if (!ctx.store->WriteAudit(entry)) return abort(ArchiveUnavailable());
	if (!db.TransactionCommitStrict().Success()) {
		RollbackFailedCommit(db);
		return ArchiveUnavailable();
	}
	return Ok({{"message", target ? "Crash marked resolved." : "Crash reopened."}});
}

} // namespace

http::Response CrashArchive(WorkerContext& ctx, const json& input, hs::audit::Entry entry)
{
	if (!ctx.connected) return ArchiveUnavailable();
	if (!input.is_object()) return Invalid();
	auto& db = ctx.db;

	if (!input.contains("action")) {
		uint64_t offset = 0;
		std::string fingerprint, version;
		for (auto it = input.begin(); it != input.end(); ++it) {
			if (!it.value().is_string()) return Invalid();
			const auto& text = it.value().get_ref<const std::string&>();
			if (it.key() == "offset") {
				if (!ParseCell(text.c_str(), offset) || text.find('\0') != std::string::npos) return Invalid();
			} else if (it.key() == "fingerprint" && input.size() == 1 && Hex32(text)) fingerprint = text;
			else if (it.key() == "server_version" && ArchiveVersion(text)) version = text;
			else return Invalid();
		}
		if (input.contains("fingerprint") && input.size() != 1) return Invalid();
		const bool group = !fingerprint.empty();
		const auto version_filter = version.empty() ? std::string() :
			fmt::format(" WHERE BINARY server_version=BINARY '{}'", db.Escape(version));
		auto result = db.QueryDatabase(group
			? fmt::format("{} WHERE fingerprint='{}' ORDER BY id LIMIT 1001", kArchiveSelect, fingerprint)
			: fmt::format("{}{} ORDER BY id DESC LIMIT 51 OFFSET {}", kArchiveSelect, version_filter, offset), false);
		if (!result.Success()) return ArchiveUnavailable();
		if (group && result.RowCount() > 1000) return Conflict();
		json rows = json::array();
		bool more = false;
		for (auto it = result.begin(); it != result.end(); ++it) {
			if (!group && rows.size() == 50) { more = true; break; }
			json row;
			if (!ArchiveRow(it, row)) return ArchiveUnavailable();
			rows.push_back(std::move(row));
		}
		return Ok({{"rows", rows}, {"more", more}});
	}

	const bool import = input.at("action") == "import";
	const bool resolve = input.at("action") == "resolve";
	if (!import && !resolve && input.at("action") != "reopen") return Invalid();
	if (!input.contains("reason") || !input.at("reason").is_string()) return Invalid();
	std::string reason = input.at("reason").get<std::string>();
	const auto first = reason.find_first_not_of(" \t\r\n\f\v");
	if (first == std::string::npos) return Invalid();
	reason = reason.substr(first, reason.find_last_not_of(" \t\r\n\f\v") - first + 1);
	if (!Text(reason, 200) || !entry.admin_id.value_or(0) || entry.admin_name.empty() ||
	    !Text(entry.admin_name, 64)) return Invalid();
	if (!import && input.contains("id"))
		return ArchiveRecordDecision(ctx, input, std::move(entry), input.at("action").get<std::string>(), reason);

	struct Source { std::string version, fingerprint, created; uint64_t resolved; };
	std::map<uint64_t, Source> sources;
	std::string fingerprint, where;
	if (import) {
		if (input.size() != 3 || !input.contains("rows") || !input.at("rows").is_array() ||
		    input.at("rows").empty() || input.at("rows").size() > 100) return Invalid();
		for (const auto& r : input.at("rows")) {
			if (!r.is_object() || r.size() != 5 || !r.contains("id") || !r.contains("resolved")) return Invalid();
			for (const auto* key : {"server_version", "fingerprint", "created_at"})
				if (!r.contains(key) || !r.at(key).is_string()) return Invalid();
			uint64_t id, resolved;
			if (!SafeInteger(r.at("id"), id) || !id || !SafeInteger(r.at("resolved"), resolved) || resolved > 1)
				return Invalid();
			Source s{r.at("server_version").get<std::string>(), r.at("fingerprint").get<std::string>(),
			         r.at("created_at").get<std::string>(), resolved};
			if (s.fingerprint == kEmptyMd5) s.fingerprint.clear();
			if (!ArchiveVersion(s.version) || (!s.fingerprint.empty() && !Hex32(s.fingerprint)) ||
			    !ArchiveDate(s.created) || !sources.emplace(id, std::move(s)).second) return Invalid();
			where += (where.empty() ? "" : ",") + std::to_string(id);
		}
	} else {
		if (input.size() != 4 || !input.contains("fingerprint") || !input.at("fingerprint").is_string() ||
		    !input.contains("before") || !input.at("before").is_array() ||
		    input.at("before").empty() || input.at("before").size() > 1000) return Invalid();
		fingerprint = input.at("fingerprint").get<std::string>();
		if (!Hex32(fingerprint)) return Invalid();
		for (const auto& r : input.at("before")) {
			if (!r.is_object() || r.size() != 6) return Invalid();
			for (const auto* key : {"server_version", "fingerprint", "created_at"})
				if (!r.contains(key) || !r.at(key).is_string()) return Invalid();
			for (const auto* key : {"id", "resolved", "revision"}) {
				uint64_t number;
				if (!r.contains(key) || !SafeInteger(r.at(key), number)) return Invalid();
			}
		}
	}

	if (!ctx.store ||
	    !db.QueryDatabase(std::string("SET TRANSACTION ISOLATION LEVEL REPEATABLE READ"), false).Success() ||
	    !db.TransactionBeginStrict().Success()) return ArchiveUnavailable();
	const auto abort = [&](Response response) {
		db.TransactionRollbackStrict();
		return response;
	};
	if (!Transactional(db, "hs_crash_archive")) return abort(ArchiveUnavailable());

	auto locked = db.QueryDatabase(import
		? fmt::format("{} WHERE id IN ({}) ORDER BY id FOR UPDATE", kArchiveSelect, where)
		: fmt::format("{} FORCE INDEX (fingerprint_id) WHERE fingerprint='{}' ORDER BY id LIMIT 1001 FOR UPDATE",
		              kArchiveSelect, fingerprint), false);
	if (!locked.Success()) return abort(ArchiveUnavailable());

	json ids = json::array();
	uint64_t resolved_count = 0;
	if (import) {
		for (auto it = locked.begin(); it != locked.end(); ++it) {
			uint64_t id;
			if (!ParseCell(it[0], id) || !it[1] || !it[2] || !it[3] || !it[6]) return abort(ArchiveUnavailable());
			const auto found = sources.find(id);
			if (found == sources.end()) return abort(ArchiveUnavailable());
			const auto& s = found->second;
			if (it[1] != s.version || it[2] != s.created || it[3] != s.fingerprint ||
			    it[6] != std::to_string(s.resolved)) return abort(Conflict());
			sources.erase(found); // unchanged source: keep the current decision
		}
		for (const auto& [id, s] : sources) {
			auto inserted = db.QueryDatabase(fmt::format(
				"INSERT INTO hs_crash_archive(id,server_version,fingerprint,created_at,source_resolved,resolved,revision)"
				" VALUES({},'{}','{}','{}',{},{},0)",
				id, db.Escape(s.version), s.fingerprint, s.created, s.resolved, s.resolved), false);
			if (!inserted.Success() || inserted.RowsAffected() != 1) return abort(ArchiveUnavailable());
			ids.push_back(id);
			resolved_count += s.resolved;
		}
		entry.before.reset();
	} else {
		if (locked.RowCount() > 1000) return abort(Conflict());
		json current = json::array();
		bool changes = false;
		for (auto it = locked.begin(); it != locked.end(); ++it) {
			json row;
			if (!ArchiveRow(it, row)) return abort(ArchiveUnavailable());
			if (row["revision"] == UINT32_MAX) return abort(Conflict());
			const bool was_resolved = row["resolved"] == 1;
			changes |= was_resolved != resolve;
			resolved_count += was_resolved;
			ids.push_back(row["id"]);
			current.push_back(std::move(row));
		}
		if (Dump(current) != Dump(input.at("before")) || !changes) return abort(Conflict());
		auto updated = db.QueryDatabase(fmt::format(
			"UPDATE hs_crash_archive SET resolved={},revision=revision+1 WHERE fingerprint='{}'",
			resolve ? 1 : 0, fingerprint), false);
		if (!updated.Success() || updated.RowsAffected() != ids.size()) return abort(ArchiveUnavailable());
		entry.before = Dump({{"resolved", resolved_count}, {"open", ids.size() - resolved_count}});
		resolved_count = resolve ? ids.size() : 0;
	}

	entry.action = "crashes." + input.at("action").get<std::string>();
	entry.target_type = "hs_crash_archive";
	entry.target_key = import ? "import" : fingerprint;
	entry.after = Dump({{"reason", reason}, {"ids", ids},
	                    {"resolved", resolved_count}, {"open", ids.size() - resolved_count}});
	entry.message.clear();
	if (!ctx.store->WriteAudit(entry)) return abort(ArchiveUnavailable());
	if (!db.TransactionCommitStrict().Success()) {
		RollbackFailedCommit(db);
		return ArchiveUnavailable();
	}
	return Ok({{"message", "Crash archive updated."}});
}

http::Response Crashes(WorkerContext& ctx, const json& input, hs::audit::Entry entry, std::string_view server_dir)
{
	if (!ctx.connected) return Unavailable();
	if (!input.is_object()) return Invalid();
	if (input.contains("report")) return Report(ctx.db, input, server_dir);
	if (input.contains("stack")) return WriteStack(ctx, input, std::move(entry));
	if (input.contains("before")) return Write(ctx, input, std::move(entry));
	if (input.contains("action") || input.contains("reason")) return Invalid();
	if (input.contains("exact_stack") || (input.contains("group") && input.at("group") == "stack"))
		return Stacks(ctx.db, input);
	if (input.contains("history")) {
		if (input.contains("group") || input.contains("exact_release") || input.contains("id")) return Invalid();
		return History(ctx.db, input);
	}
	if (input.contains("id")) return Selected(ctx.db, input);
	return Read(ctx.db, input);
}

void RegisterCrashes(http::Router& router, Services& s)
{
	constexpr auto read = auth::kLogsRead | auth::kClusterRead;
	for (bool post : {false, true}) {
		router.AddSession(post ? "POST" : "GET", "crash-archive", post ? read | auth::kClusterManage : read,
			[&s, post](http::Request& req, http::Reply reply) {
				json input = json::object();
				if (post) {
					auto body = BodyObject(req, reply);
					if (!body) return;
					const auto action = body->find("action");
					if (action == body->end() || (*action != "import" && *action != "resolve" && *action != "reopen"))
						return reply(Invalid());
					input = std::move(*body);
				} else {
					for (const auto* key : {"offset", "fingerprint", "server_version"})
						if (auto value = req.QueryParam(key)) input[key] = *value;
				}
				hs::audit::Entry entry;
				entry.source = req.caller->AuditSource();
				entry.admin_id = req.caller->admin_id;
				entry.admin_name = req.caller->name;
				entry.role = auth::RoleName(req.caller->role);
				entry.request_id = req.request_id;
				s.workers.Then<Response>(s.loop, [input = std::move(input), entry](WorkerContext& ctx) {
					return api::CrashArchive(ctx, input, entry);
				}, reply);
			});
	}
	for (bool post : {false, true}) {
		router.AddSession(post ? "POST" : "GET", "crashes", post ? read | auth::kClusterManage : read,
			[&s, post](http::Request& req, http::Reply reply) {
				json input = json::object();
				if (post) {
					auto body = BodyObject(req, reply);
					if (!body) return;
					if (!body->contains("before")) return reply(Invalid());
					input = std::move(*body);
				} else {
					for (const auto* key : {"history", "group", "exact_release", "exact_stack", "report", "id"})
						if (auto value = req.QueryParam(key)) input[key] = *value;
					if (input.contains("id")) {
						for (const auto* key : {"q", "state", "offset", "release"})
							if (auto value = req.QueryParam(key)) input[key] = *value;
					} else {
						for (const auto* key : {"q", "state", "offset", "release"}) input[key] = req.QueryParam(key).value_or("");
					}
				}
				hs::audit::Entry entry;
				entry.source = req.caller->AuditSource();
				entry.admin_id = req.caller->admin_id;
				entry.admin_name = req.caller->name;
				entry.role = auth::RoleName(req.caller->role);
				entry.request_id = req.request_id;
				const auto server_dir = s.server_dir;
				s.workers.Then<Response>(s.loop, [input = std::move(input), entry, server_dir](WorkerContext& ctx) {
					return Crashes(ctx, input, entry, server_dir);
				}, reply);
			});
	}
}

} // namespace hs::control::api
