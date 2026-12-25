#include "hs-control/api/client_files.h"
#include "common/content_feed.h"
#include "common/repositories/base/base_base_data_repository.h"
#include "common/repositories/base/base_db_str_repository.h"
#include "common/repositories/base/base_spells_new_repository.h"
#include "common/strings.h"

namespace hs::control::api {
namespace {
using http::Response;

struct Export {
	std::string filename;
	std::string table;
	std::vector<std::string> fields;
	size_t keys;
};

// Match client_files/export/main.cpp. The first keys columns define the
// ordering and must identify a single record in a legacy file.
std::optional<Export> Format(const std::string& type)
{
	if (type == "spells") return Export{"spells_us.txt", "spells_new", BaseSpellsNewRepository::Columns(), 1};
	if (type == "basedata") return Export{"BaseData.txt", "base_data", BaseBaseDataRepository::Columns(), 2};
	if (type == "dbstring") return Export{"dbstr_us.txt", "db_str", BaseDbStrRepository::Columns(), 2};
	if (type == "skills") return Export{"SkillCaps.txt", "skill_caps", {"class_id", "skill_id", "level", "cap", "class_"}, 3};
	return std::nullopt;
}

Response Invalid()
{
	return Response::Error(400, "invalid", "Choose a supported client file.");
}

Response Unavailable()
{
	return Response::Error(503, "unavailable", "Client file generation unavailable.");
}

Response Malformed()
{
	return Response::Error(422, "invalid_record", "A stored record cannot be represented in the legacy file.");
}
} // namespace

http::Response ClientFile(WorkerContext& ctx, const std::string& type, hs::audit::Entry entry)
{
	auto spec = Format(type);
	if (!spec) return Invalid();
	if (!ctx.ContentReady() || !ctx.connected || !ctx.store) return Unavailable();
	auto& db = ctx.Content();
	// Pin all pages to the same published snapshot even when a new change
	// set is committed during a large download. Never retry on a new connection.
	if (!db.QueryDatabase(std::string("SET TRANSACTION ISOLATION LEVEL REPEATABLE READ"), false).Success() ||
	    !db.TransactionBeginStrict().Success()) return Unavailable();
	auto abort = [&](Response error) {
		db.TransactionRollbackStrict();
		return error;
	};
	const auto columns = Strings::Implode(",", spec->fields);
	const auto order = Strings::Implode(",", std::vector<std::string>(spec->fields.begin(), spec->fields.begin() + spec->keys));
	// The database iterator supplies C strings. Detect embedded NULs before
	// they can be mistaken for the end of a field.
	const auto select = "SELECT " + columns + ",LOCATE(CHAR(0),BINARY CONCAT_WS(''," + columns + ")) FROM " + spec->table;
	constexpr size_t max_bytes = 64u * 1024u * 1024u;
	constexpr size_t batch = 512;
	Response output;
	std::string cursor;
	std::vector<const char*> fields(spec->fields.size());
	for (;;) {
		const std::string where = cursor.empty() ? "" : " WHERE (" + order + ")>(" + cursor + ")";
		auto rows = db.QueryDatabase(select + where + " ORDER BY " + order + " LIMIT " + std::to_string(batch + 1), false);
		if (!rows.Success() || rows.ColumnCount() != fields.size() + 1) return abort(Unavailable());
		size_t count = 0;
		for (auto row = rows.begin(); row != rows.end(); ++row) {
			std::string next;
			for (size_t i = 0; i < spec->keys; ++i) {
				if (!row[i]) return abort(Malformed());
				if (i) next += ",";
				next += "'" + db.Escape(row[i]) + "'";
			}
			if (next == cursor) return abort(Malformed());
			// Look ahead one row so a duplicate at the page boundary cannot disappear.
			if (count++ == batch) break;
			cursor = std::move(next);
			if (!row[fields.size()] || std::string_view(row[fields.size()]) != "0") return abort(Malformed());
			for (size_t i = 0; i < fields.size(); ++i) {
				fields[i] = row[i];
				if (!fields[i] && (type == "dbstring" || type == "skills")) return abort(Malformed());
				if (fields[i] && std::string_view(fields[i]).find_first_of("^\r\n") != std::string_view::npos)
					return abort(Malformed());
			}
			auto line = hs::content::FileLine(fields);
			if (type == "dbstring") line += "^0";
			if (!output.body.empty()) output.body.push_back('\n');
			if (output.body.size() + line.size() > max_bytes)
				return abort(Response::Error(413, "too_large", "Client file exceeds 64 MiB."));
			output.body += line;
		}
		if (rows.RowCount() <= batch) break;
	}
	if (!db.TransactionCommitStrict().Success()) return Unavailable();
	if (output.body.empty()) return Response::Error(404, "empty", "No records to export.");
	// Audit generation before releasing any bytes. HTTP delivery itself
	// cannot be guaranteed after the client has disconnected.
	entry.action = "client_files.export";
	entry.target_type = "client_file";
	entry.target_key = spec->filename;
	entry.message = std::to_string(output.body.size()) + " bytes generated";
	if (!ctx.store->WriteAudit(entry)) return Unavailable();
	output.SetHeader("Content-Type", "text/plain; charset=utf-8");
	output.SetHeader("Content-Disposition", "attachment; filename=\"" + spec->filename + "\"");
	return output;
}

void RegisterClientFiles(http::Router& router, Services& s)
{
	router.AddSession("GET", "client-file-columns", auth::kContentRead | auth::kChangesEdit | auth::kChangesPublish,
		[](http::Request&, http::Reply reply) {
			json layout = json::object();
			for (const auto* type : {"spells", "dbstring"}) {
				auto spec = Format(type);
				for (auto& field : spec->fields) {
					if (field.size() >= 2 && field.front() == '`' && field.back() == '`')
						field = field.substr(1, field.size() - 2);
				}
				layout[type] = std::move(spec->fields);
			}
			reply(Ok(layout));
		});
	router.AddSession("GET", "client-files", auth::kContentRead | auth::kChangesPublish,
		[&s](http::Request& req, http::Reply reply) {
			const auto type = req.QueryParam("type").value_or("");
			if (!Format(type)) return reply(Invalid());
			hs::audit::Entry entry;
			entry.source = req.caller->AuditSource();
			entry.admin_id = req.caller->admin_id;
			entry.admin_name = req.caller->name;
			entry.role = auth::RoleName(req.caller->role);
			entry.request_id = req.request_id;
			s.workers.Then<Response>(s.loop, [type, entry](WorkerContext& ctx) {
				return ClientFile(ctx, type, entry);
			}, reply);
		});
}

} // namespace hs::control::api
