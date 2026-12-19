#include "common/database/content_reads.h"

#include "common/database.h"
#include "common/database/gtid_pos.h"
#include "common/database_schema.h"
#include "common/eqemu_config.h"
#include "common/eqemu_logsys.h"
#include "common/hs_db_unit.h"
#include "common/json/json.h"
#include "common/json/json.hpp"

#include <fmt/format.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <set>
#include <sstream>

namespace hs::db::content_reads {

namespace {

thread_local int t_primary_depth = 0;

// The text without comments (-- ..., # ..., /* ... */), lower case; string literals kept (their '@' counts: such a
// read only goes to the primary, which is always right).
std::string Folded(std::string_view sql)
{
	std::string out;
	out.reserve(sql.size());
	for (size_t i = 0; i < sql.size(); ++i) {
		const char c = sql[i];
		if (c == '\'' || c == '"' || c == '`') {
			const char q = c;
			out += c;
			for (++i; i < sql.size(); ++i) {
				out += static_cast<char>(std::tolower(static_cast<unsigned char>(sql[i])));
				if (sql[i] == '\\' && i + 1 < sql.size()) {
					out += sql[++i];
					continue;
				}
				if (sql[i] == q) {
					break;
				}
			}
			continue;
		}
		if (c == '#' || (c == '-' && i + 1 < sql.size() && sql[i + 1] == '-')) {
			while (i < sql.size() && sql[i] != '\n') {
				++i;
			}
			out += ' ';
			continue;
		}
		if (c == '/' && i + 1 < sql.size() && sql[i + 1] == '*') {
			const auto end = sql.find("*/", i + 2);
			i              = end == std::string_view::npos ? sql.size() : end + 1;
			out += ' ';
			continue;
		}
		out += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
	}
	return out;
}

// The first words of the folded text, '(' skipped.
std::vector<std::string> FirstWords(const std::string& folded, size_t n)
{
	std::vector<std::string> words;
	size_t                   i = 0;
	while (words.size() < n && i < folded.size()) {
		while (i < folded.size() && (std::isspace(static_cast<unsigned char>(folded[i])) || folded[i] == '(')) {
			++i;
		}
		std::string w;
		while (i < folded.size() && (std::isalnum(static_cast<unsigned char>(folded[i])) || folded[i] == '_')) {
			w += folded[i++];
		}
		if (w.empty()) {
			// a symbol: "=" of "SET autocommit = 0" is a word of its own
			if (i < folded.size()) {
				words.emplace_back(1, folded[i++]);
			}
			continue;
		}
		words.push_back(std::move(w));
	}
	return words;
}

std::string Cut(std::string_view s, size_t max)
{
	if (s.size() <= max) {
		return std::string(s);
	}
	return std::string(s.substr(0, max)) + "...";
}

} // namespace

const char* ModeName(Mode mode)
{
	switch (mode) {
	case Mode::Off: return "off";
	case Mode::Check: return "check";
	case Mode::Replica: return "replica";
	}
	return "off";
}

void ParseSettings(const Json::Value& block, Settings& out, std::vector<std::string>& problems)
{
	out = {};
	if (block.isNull()) {
		return;
	}
	if (!block.isObject()) {
		problems.push_back("database.content_reads must be an object");
		return;
	}
	if (block.isMember("mode")) {
		const auto& m = block["mode"];
		const auto  s = m.isString() ? m.asString() : std::string();
		if (s == "off") {
			out.mode = Mode::Off;
		}
		else if (s == "check") {
			out.mode = Mode::Check;
		}
		else if (s == "replica") {
			out.mode = Mode::Replica;
		}
		else {
			problems.push_back("database.content_reads.mode must be \"off\", \"check\" or \"replica\"; content reads stay off");
		}
	}
	if (block.isMember("credentials_file")) {
		const auto& f = block["credentials_file"];
		if (f.isString() && !f.asString().empty()) {
			out.credentials_file = f.asString();
		}
		else {
			problems.push_back("database.content_reads.credentials_file must be a file name");
		}
	}
	const auto number = [&](const char* key, uint32_t lo, uint32_t hi, uint32_t& into) {
		if (!block.isMember(key)) {
			return;
		}
		const auto& v = block[key];
		if (v.isInt64() && v.asInt64() >= lo && v.asInt64() <= hi) {
			into = static_cast<uint32_t>(v.asInt64());
		}
		else {
			problems.push_back(fmt::format("database.content_reads.{} must be {} to {}; {} kept", key, lo, hi, into));
		}
	};
	number("gtid_wait_ms", 100, 60000, out.gtid_wait_ms);
	number("gtid_poll_ms", 1, 1000, out.gtid_poll_ms);
}

bool ParseCredentials(const std::string& json_text, Credentials& out, std::string& error)
{
	nlohmann::json j = nlohmann::json::parse(json_text, nullptr, false);
	if (j.is_discarded() || !j.is_object()) {
		error = "not a JSON object";
		return false;
	}
	Credentials c;
	for (const char* key : {"user", "password"}) {
		if (!j.contains(key) || !j[key].is_string() || j[key].get<std::string>().empty()) {
			error = fmt::format("\"{}\" must be a non-empty string", key);
			return false;
		}
	}
	c.user     = j["user"].get<std::string>();
	c.password = j["password"].get<std::string>();
	for (auto [key, into] : {std::pair{"host", &c.host}, std::pair{"database", &c.database}}) {
		if (j.contains(key) && !j[key].is_null()) {
			if (!j[key].is_string()) {
				error = fmt::format("\"{}\" must be a string", key);
				return false;
			}
			*into = j[key].get<std::string>();
		}
	}
	if (j.contains("port") && !j["port"].is_null()) {
		if (!j["port"].is_number_unsigned() || j["port"].get<uint64_t>() == 0 || j["port"].get<uint64_t>() > 65535) {
			error = "\"port\" must be 1 to 65535";
			return false;
		}
		c.port = static_cast<uint32_t>(j["port"].get<uint64_t>());
	}
	out = std::move(c);
	return true;
}

bool LoadCredentials(const std::string& path, Credentials& out, std::string& error)
{
	error.clear();
	std::error_code ec;
	if (!std::filesystem::exists(path, ec)) {
		return false;
	}
	std::ifstream f(path, std::ios::binary);
	if (!f) {
		error = fmt::format("[{}] cannot be read", path);
		return false;
	}
	std::stringstream ss;
	ss << f.rdbuf();
	std::string why;
	if (!ParseCredentials(ss.str(), out, why)) {
		error = fmt::format("[{}]: {}", path, why);
		return false;
	}
	return true;
}

bool ReaderEligible(std::string_view sql)
{
	const auto folded = Folded(sql);
	const auto words  = FirstWords(folded, 1);
	if (words.empty() || (words[0] != "select" && words[0] != "with")) {
		return false;
	}
	if (hs::db::ClassifyStatement(sql) != hs::db::StatementKind::Read) {
		return false;
	}
	static const char* const kSession[] = {
		"@", "information_schema", "last_insert_id", "found_rows", "row_count", "get_lock", "release_lock",
		"release_all_locks", "is_free_lock", "is_used_lock", "connection_id", "nextval", "lastval", "setval",
		"next value for", "previous value for", "master_gtid_wait", "master_pos_wait", "outfile", "dumpfile",
	};
	for (const char* s : kSession) {
		if (folded.find(s) != std::string::npos) {
			return false;
		}
	}
	return true;
}

Txn TransactionEffect(std::string_view sql)
{
	const auto words = FirstWords(Folded(sql), 6);
	if (words.empty()) {
		return Txn::None;
	}
	const auto& w = words[0];
	if (w == "begin" && (words.size() == 1 || words[1] == "work")) {
		return Txn::Begin;
	}
	if (w == "start" && words.size() > 1 && words[1] == "transaction") {
		return Txn::Begin;
	}
	if (w == "commit") {
		return Txn::End;
	}
	if (w == "rollback") {
		// ROLLBACK [WORK] TO [SAVEPOINT] x keeps the transaction
		for (size_t i = 1; i < words.size(); ++i) {
			if (words[i] == "to") {
				return Txn::None;
			}
		}
		return Txn::End;
	}
	if (w == "set") {
		// SET [SESSION] autocommit = 0|1
		size_t i = 1;
		if (i < words.size() && (words[i] == "session" || words[i] == "local")) {
			++i;
		}
		if (i + 2 < words.size() && words[i] == "autocommit" && words[i + 1] == "=") {
			const auto& v = words[i + 2];
			if (v == "0" || v == "off" || v == "false") {
				return Txn::Begin;
			}
			if (v == "1" || v == "on" || v == "true") {
				return Txn::End;
			}
		}
		return Txn::None;
	}
	if (hs::db::ClassifyStatement(sql) == hs::db::StatementKind::Ddl) {
		return Txn::End; // DDL commits the open transaction (LOCK and UNLOCK TABLES too)
	}
	return Txn::None;
}

bool IsRefusal(uint32_t e)
{
	switch (e) {
	case 1044: // ER_DBACCESS_DENIED_ERROR
	case 1045: // ER_ACCESS_DENIED_ERROR
	case 1142: // ER_TABLEACCESS_DENIED_ERROR
	case 1143: // ER_COLUMNACCESS_DENIED_ERROR
	case 1227: // ER_SPECIFIC_ACCESS_DENIED_ERROR
	case 1290: // ER_OPTION_PREVENTS_STATEMENT (read_only)
	case 1370: // ER_PROCACCESS_DENIED_ERROR
	case 1792: // ER_CANT_EXECUTE_IN_READ_ONLY_TRANSACTION
		return true;
	default:
		return false;
	}
}

bool IsConnectionError(uint32_t e)
{
	return e >= 2000 && e < 3000;
}

std::string QueryShape(std::string_view sql, size_t max)
{
	std::string out;
	out.reserve(std::min(sql.size(), max + 8));
	bool space = false;
	auto put   = [&](char c) {
		if (c == ' ') {
			if (!out.empty()) {
				space = true;
			}
			return;
		}
		if (space) {
			out += ' ';
			space = false;
		}
		out += c;
	};
	for (size_t i = 0; i < sql.size() && out.size() < max; ++i) {
		const char c = sql[i];
		if (c == '\'' || c == '"') {
			for (++i; i < sql.size(); ++i) {
				if (sql[i] == '\\') {
					++i;
					continue;
				}
				if (sql[i] == c) {
					if (i + 1 < sql.size() && sql[i + 1] == c) { // a doubled quote inside the literal
						++i;
						continue;
					}
					break;
				}
			}
			put('?');
			continue;
		}
		if (c == '`') { // a quoted name stays
			put(c);
			for (++i; i < sql.size() && sql[i] != '`'; ++i) {
				put(sql[i]);
			}
			if (i < sql.size()) {
				put('`');
			}
			continue;
		}
		const bool word_before = !out.empty() && !space &&
			(std::isalnum(static_cast<unsigned char>(out.back())) || out.back() == '_');
		if (std::isdigit(static_cast<unsigned char>(c)) && !word_before) {
			while (i + 1 < sql.size() &&
			       (std::isalnum(static_cast<unsigned char>(sql[i + 1])) || sql[i + 1] == '.' || sql[i + 1] == '_')) {
				++i;
			}
			if (!out.empty() && out.back() == '-' && (out.size() < 2 || !std::isalnum(static_cast<unsigned char>(out[out.size() - 2])))) {
				out.pop_back(); // a negative number
			}
			put('?');
			continue;
		}
		put(std::isspace(static_cast<unsigned char>(c)) ? ' ' : c);
	}
	// "?, ?, ?" (an IN list or VALUES) as one "?"
	std::string collapsed;
	collapsed.reserve(out.size());
	for (size_t i = 0; i < out.size(); ++i) {
		collapsed += out[i];
		if (out[i] == '?') {
			while (true) {
				size_t j = i + 1;
				if (j < out.size() && out[j] == ',') {
					++j;
					if (j < out.size() && out[j] == ' ') {
						++j;
					}
					if (j < out.size() && out[j] == '?') {
						i = j;
						continue;
					}
				}
				break;
			}
		}
	}
	return Cut(collapsed, max);
}

const std::vector<std::string>& ReaderTables()
{
	static const std::vector<std::string> tables = [] {
		std::set<std::string> s;
		for (const auto& t : DatabaseSchema::GetContentTables()) {
			s.insert(t);
		}
		for (const char* t : {
			     // Hailstorm's content (docs/server/databases.md, the Content row)
			     "quest_scripts", "hs_quest", "hs_quest_action", "hs_quest_cond", "hs_quest_handin", "hs_quest_keyword",
			     "hs_quest_rule", "hs_quest_published", "hs_client_policy", "hs_fellowship_kit_categories",
			     "hs_fellowship_kits", "hs_change_sets", "hs_change_set_rows", "hs_content_meta", "hs_content_feed",
			     "hs_content_versions", "hs_content_history", "hs_content_holds",
			     // static bot spell lists, read through content_db by zone/bot_database.cpp
			     "bot_spells_entries",
		     }) {
			s.insert(t);
		}
		return std::vector<std::string>(s.begin(), s.end());
	}();
	return tables;
}

std::vector<std::string> ReaderGrantSql(
	std::string_view account, std::string_view schema, const std::vector<std::string>& existing
)
{
	const std::set<std::string> have(existing.begin(), existing.end());
	std::vector<std::string>    out, missing;
	for (const auto& t : ReaderTables()) {
		if (have.contains(t)) {
			out.push_back(fmt::format("GRANT SELECT ON `{}`.`{}` TO {};", schema, t, account));
		}
		else {
			missing.push_back(fmt::format("-- not granted (missing): {}", t));
		}
	}
	out.insert(out.end(), missing.begin(), missing.end());
	return out;
}

Probe ProbeFromAnswer(const char* value)
{
	if (!value) {
		return Probe::Failed;
	}
	const std::string_view v(value);
	if (v == "0") {
		return Probe::Reached;
	}
	if (v == "-1") {
		return Probe::NotYet;
	}
	return Probe::Failed;
}

Decision Step(
	WaitState& state, const Settings& settings, const std::string& pos, uint64_t now_ms,
	const std::function<Probe(const std::string&)>& probe
)
{
	if (state.polls > 0 && now_ms < state.next_poll_ms) {
		return Decision::Wait;
	}
	++state.polls;
	switch (probe(pos)) {
	case Probe::Reached:
		return Decision::Run;
	case Probe::Failed:
		return Decision::RunOnPrimary;
	case Probe::NotYet:
		break;
	}
	if (now_ms >= state.started_ms + settings.gtid_wait_ms) {
		return Decision::RunOnPrimary;
	}
	state.next_poll_ms = now_ms + settings.gtid_poll_ms;
	return Decision::Wait;
}

PrimaryScope::PrimaryScope() { ++t_primary_depth; }
PrimaryScope::~PrimaryScope() { --t_primary_depth; }
bool PrimaryScope::Active() { return t_primary_depth > 0; }

Router::Router(Mode mode, Settings settings, std::unique_ptr<DBcore> reader, Clock clock, ReaderFactory factory)
	: m_mode(mode), m_settings(std::move(settings)), m_clock(std::move(clock)), m_factory(std::move(factory))
{
	m_reader = std::move(reader);
	m_reader_up.store(m_reader != nullptr);
	if (m_factory && m_mode != Mode::Off) {
		m_thread = std::thread([this] { Reconnect(); });
	}
}

Router::~Router()
{
	{
		std::scoped_lock lock(m_thread_mutex);
		m_stop = true;
	}
	m_thread_cv.notify_all();
	if (m_thread.joinable()) {
		m_thread.join();
	}
}

DBcoreOptions Router::ReaderOptions()
{
	DBcoreOptions o;
	o.connect_timeout_s = 1;
	o.read_timeout_s    = 2;
	o.write_timeout_s   = 2;
	o.init_command      = "SET SESSION max_statement_time = 2";
	o.retry_once        = false;
	return o;
}

uint64_t Router::Now() const
{
	if (m_clock) {
		return m_clock();
	}
	return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
		std::chrono::steady_clock::now().time_since_epoch()).count());
}

std::shared_ptr<DBcore> Router::Reader(uint64_t now) const
{
	if (m_factory) {
		if (!m_reader_up.load(std::memory_order_acquire)) {
			return nullptr;
		}
	}
	else if (now < m_down_until_ms.load(std::memory_order_relaxed)) {
		return nullptr;
	}
	std::scoped_lock lock(m_reader_mutex);
	return m_reader;
}

bool Router::ReaderUp() const
{
	return Reader(Now()) != nullptr;
}

void Router::MarkDown(uint64_t now, const std::string& why)
{
	if (m_factory) {
		const bool was_up = m_reader_up.exchange(false);
		{
			std::scoped_lock lock(m_reader_mutex);
			m_reader.reset(); // a statement still running on it keeps its own reference
		}
		if (was_up) {
			LogWarning(
				"Content reads: the content reader's connection failed ({}); content reads go to the primary while it is "
				"reopened (off the zone's thread)",
				why
			);
		}
		{
			std::scoped_lock lock(m_thread_mutex);
		}
		m_thread_cv.notify_all();
		return;
	}
	if (m_down_until_ms.exchange(now + kDownMs) <= now) {
		LogWarning(
			"Content reads: the content reader's connection failed ({}); reads go to the primary for [{}] ms", why, kDownMs
		);
	}
}

void Router::Reconnect()
{
	// its log lines go to the console and the file only, never the GM say or Discord hooks of the main loop
	EQEmuLogSys::MarkWorkerThread();
	uint64_t                     wait_ms = kReconnectMinMs;
	std::unique_lock<std::mutex> lock(m_thread_mutex);
	while (!m_stop) {
		m_thread_cv.wait(lock, [this] { return m_stop || !m_reader_up.load(std::memory_order_acquire); });
		if (m_stop) {
			break;
		}
		lock.unlock();
		std::unique_ptr<DBcore> fresh = m_factory();
		lock.lock();
		if (m_stop) {
			break;
		}
		if (fresh) {
			{
				std::scoped_lock reader_lock(m_reader_mutex);
				m_reader = std::move(fresh);
			}
			m_reader_up.store(true, std::memory_order_release);
			LogInfo("Content reads: the content reader is connected; content reads go to it again");
			wait_ms = kReconnectMinMs;
			continue;
		}
		m_thread_cv.wait_for(lock, std::chrono::milliseconds(wait_ms), [this] { return m_stop; });
		wait_ms = std::min(wait_ms * 2, kReconnectMaxMs);
	}
}

bool Router::Note(ShapeLog& log, std::string_view sql, uint64_t* count)
{
	const auto shape = QueryShape(sql);
	auto       it    = log.counts.find(shape);
	if (it == log.counts.end()) {
		if (log.counts.size() >= kMaxShapes) {
			++log.dropped;
			*count = 0;
			return false;
		}
		it = log.counts.emplace(shape, 0).first;
	}
	*count = ++it->second;
	uint64_t n = *count;
	while (n % 10 == 0) {
		n /= 10;
	}
	return n == 1; // 1, 10, 100, ...
}

void Router::DryRun(std::string_view sql, uint64_t now)
{
	auto reader = Reader(now);
	if (!reader) {
		return;
	}
	auto r = reader->QueryDatabase(fmt::format("EXPLAIN {}", sql), false);
	if (r.Success()) {
		return;
	}
	const uint32_t e = r.ErrorNumber();
	if (IsConnectionError(e)) {
		MarkDown(now, r.ErrorMessage());
		return;
	}
	if (!IsRefusal(e)) {
		return; // EXPLAIN may not take every read; only the privilege answer matters here
	}
	uint64_t count = 0;
	bool     log   = false;
	{
		std::scoped_lock lock(m_mutex);
		++m_counters.refused;
		log = Note(m_refused, sql, &count);
	}
	if (log) {
		LogWarning(
			"Content reads: REFUSED for the content reader ({}; checked with EXPLAIN, the read itself runs on the primary "
			"in a transaction or a unit) (seen [{}]): {}",
			r.ErrorMessage(), count, Cut(sql, 400)
		);
	}
}

std::optional<MySQLRequestResult> Router::Route(std::string_view sql, bool pinned)
{
	if (m_mode == Mode::Off) {
		return std::nullopt;
	}
	switch (TransactionEffect(sql)) {
	case Txn::Begin:
		m_txn = true;
		return std::nullopt;
	case Txn::End:
		m_txn = false;
		return std::nullopt;
	case Txn::None:
		break;
	}
	const auto kind = hs::db::ClassifyStatement(sql);
	if (kind != hs::db::StatementKind::Read) {
		uint64_t count = 0;
		bool     log   = false;
		{
			std::scoped_lock lock(m_mutex);
			++m_counters.writes;
			log = m_mode == Mode::Check && Note(m_writes, sql, &count);
		}
		if (log) {
			LogInfo("Content reads: write through content_db (on the primary, seen [{}]): {}", count, Cut(sql, 400));
		}
		return std::nullopt;
	}
	if (!ReaderEligible(sql)) {
		return std::nullopt;
	}
	const uint64_t now = Now();
	if (pinned || m_txn || PrimaryScope::Active()) {
		if (m_mode == Mode::Check) {
			DryRun(sql, now);
		}
		return std::nullopt;
	}
	if (m_holding.load(std::memory_order_acquire)) {
		std::scoped_lock lock(m_mutex);
		++m_counters.held;
		return std::nullopt;
	}
	auto reader = Reader(now);
	if (!reader) {
		return std::nullopt;
	}

	// no retry: a lost reader is reopened by the reconnect thread, never here on the zone's thread
	auto r = reader->QueryDatabase(std::string(sql), false);
	if (r.Success()) {
		std::scoped_lock lock(m_mutex);
		++m_counters.routed;
		return r;
	}

	const uint32_t e = r.ErrorNumber();
	if (IsConnectionError(e)) {
		{
			std::scoped_lock lock(m_mutex);
			++m_counters.failed;
		}
		MarkDown(now, r.ErrorMessage());
		return std::nullopt;
	}
	uint64_t count = 0;
	bool     log   = false;
	{
		std::scoped_lock lock(m_mutex);
		if (IsRefusal(e)) {
			++m_counters.refused;
			log = Note(m_refused, sql, &count);
		}
		else {
			++m_counters.failed;
			log = Note(m_errors, sql, &count);
		}
	}
	if (log) {
		LogWarning(
			"Content reads: {} for the content reader ({}), run on the primary (seen [{}]): {}",
			IsRefusal(e) ? "REFUSED" : "failed", r.ErrorMessage(), count, Cut(sql, 400)
		);
	}
	return std::nullopt;
}

Probe Router::ProbeGtid(const std::string& pos)
{
	if (!hs::db::gtid::Valid(pos) || pos.empty()) {
		return Probe::Failed;
	}
	if (m_probe_hook) {
		return m_probe_hook(pos);
	}
	const uint64_t now    = Now();
	auto           reader = Reader(now);
	if (!reader) {
		return Probe::Failed;
	}
	auto r = reader->QueryDatabase(fmt::format("SELECT MASTER_GTID_WAIT('{}', 0)", pos), false);
	if (!r.Success()) {
		if (IsConnectionError(r.ErrorNumber())) {
			MarkDown(now, r.ErrorMessage());
		}
		else {
			LogWarning("Content reads: MASTER_GTID_WAIT on the content reader failed ({})", r.ErrorMessage());
		}
		return Probe::Failed;
	}
	if (r.RowCount() == 0) {
		return Probe::Failed;
	}
	auto& row = r.begin();
	return ProbeFromAnswer(row[0]);
}

void Router::HoldPrimaryUntil(const std::string& pos, uint64_t now_ms, std::string_view why)
{
	if (m_mode != Mode::Replica || pos.empty() || !hs::db::gtid::Valid(pos)) {
		return;
	}
	bool started = false;
	std::string held;
	{
		std::scoped_lock lock(m_mutex);
		started = !m_holding.load(std::memory_order_relaxed);
		if (started) {
			m_hold_pos.clear();
			m_hold_since_ms = now_ms;
			m_hold_warned   = false;
		}
		m_hold_pos       = hs::db::gtid::Merge(m_hold_pos, pos);
		m_hold_next_poll = now_ms; // the next tick polls
		held             = m_hold_pos;
		m_holding.store(true, std::memory_order_release);
	}
	LogInfo(
		"Content reads: {} content reads on the primary until the replica reaches [{}] ({})",
		started ? "holding" : "still holding", held, why
	);
}

void Router::Reached(const std::string& pos, uint64_t now_ms)
{
	if (!m_holding.load(std::memory_order_acquire) || pos.empty()) {
		return;
	}
	std::string held;
	uint64_t    since = 0;
	{
		std::scoped_lock lock(m_mutex);
		// covered: merging the held position into `pos` changes nothing
		if (!m_holding.load(std::memory_order_relaxed) ||
		    hs::db::gtid::Merge(pos, m_hold_pos) != hs::db::gtid::Merge(pos, "")) {
			return;
		}
		held  = m_hold_pos;
		since = m_hold_since_ms;
		m_hold_pos.clear();
		m_holding.store(false, std::memory_order_release);
	}
	LogInfo(
		"Content reads: the replica reached [{}] after [{}] ms; content reads go to it again", held, now_ms - since
	);
}

std::string Router::HeldPosition() const
{
	std::scoped_lock lock(m_mutex);
	return m_holding.load(std::memory_order_relaxed) ? m_hold_pos : std::string();
}

void Router::Tick(uint64_t now_ms)
{
	if (!m_holding.load(std::memory_order_acquire)) {
		return;
	}
	std::string pos;
	uint64_t    since = 0;
	{
		std::scoped_lock lock(m_mutex);
		if (now_ms < m_hold_next_poll) {
			return;
		}
		pos   = m_hold_pos;
		since = m_hold_since_ms;
	}
	const auto probe = ProbeGtid(pos);
	bool       ended = false;
	bool       warn  = false;
	{
		std::scoped_lock lock(m_mutex);
		if (probe == Probe::Reached && m_hold_pos == pos) { // not if a newer position came meanwhile
			m_holding.store(false, std::memory_order_release);
			m_hold_pos.clear();
			ended = true;
		}
		else {
			m_hold_next_poll = now_ms + (probe == Probe::NotYet ? m_settings.gtid_poll_ms : kHoldDownPollMs);
			if (!m_hold_warned && now_ms >= since + m_settings.gtid_wait_ms) {
				m_hold_warned = true;
				warn          = true;
			}
		}
	}
	if (ended) {
		LogInfo(
			"Content reads: the replica reached [{}] after [{}] ms; content reads go to it again", pos, now_ms - since
		);
	}
	else if (warn) {
		LogWarning(
			"Content reads: the replica has not reached [{}] after [{}] ms ({}); content reads stay on the primary "
			"until it does",
			pos, now_ms - since, probe == Probe::NotYet ? "behind" : "not answering"
		);
	}
}

Router::Counters Router::GetCounters() const
{
	std::scoped_lock lock(m_mutex);
	return m_counters;
}

std::map<std::string, uint64_t> Router::RefusedShapes() const
{
	std::scoped_lock lock(m_mutex);
	return m_refused.counts;
}

std::shared_ptr<Router> RouterFor(const DBcore& db)
{
	return std::dynamic_pointer_cast<Router>(db.GetRoute());
}

void AttachFromConfig(DBcore& content_db, const EQEmuConfig& config, const std::string& server_dir)
{
	Settings                 s;
	std::vector<std::string> problems;
	Json::Value              block = config.HailstormContentReads;
	if (const char* env = std::getenv(kSettingsEnv); env && *env) {
		// the live tests start single zones with their own settings, leaving hailstorm.json alone
		Json::Value        from_env;
		std::istringstream in(env);
		try {
			in >> from_env;
			block = from_env;
			LogWarning("Content reads: settings from {} (not hailstorm.json)", kSettingsEnv);
		}
		catch (std::exception&) {
			LogError("Content reads: {} is not JSON: ignored", kSettingsEnv);
		}
	}
	ParseSettings(block, s, problems);
	for (const auto& p : problems) {
		LogWarning("hailstorm.json: {}", p);
	}
	if (s.mode == Mode::Off) {
		return;
	}

	std::filesystem::path file(s.credentials_file);
	if (file.is_relative()) {
		file = std::filesystem::path(server_dir) / file;
	}
	Credentials creds;
	std::string error;
	if (!LoadCredentials(file.string(), creds, error)) {
		LogError(
			"Content reads ({}): {}; content reads stay on the primary", ModeName(s.mode),
			error.empty() ? fmt::format("[{}] does not exist (utils/db/d5_13_content_user.sh makes it)", file.string())
			              : error
		);
		return;
	}
	const bool own_content = !config.ContentDbHost.empty();
	if (creds.host.empty()) {
		creds.host = own_content ? config.ContentDbHost : config.DatabaseHost;
	}
	if (creds.port == 0) {
		creds.port = own_content ? config.ContentDbPort : config.DatabasePort;
	}
	if (creds.database.empty()) {
		creds.database = own_content ? config.ContentDbName : config.DatabaseDB;
	}

	// opens one reader: the zone's thread at start, the Router's reconnect thread afterwards
	auto open = [creds]() -> std::unique_ptr<DBcore> {
		auto reader = std::make_unique<Database>();
		reader->SetOptions(Router::ReaderOptions());
		reader->SetLogErrors(false); // the Router reports refusals and failures, once per query shape
		if (!reader->Connect(creds.host, creds.user, creds.password, creds.database, creds.port, "content reader")) {
			return nullptr;
		}
		return reader;
	};
	auto       first     = open();
	const bool connected = first != nullptr;
	content_db.SetRoute(std::make_shared<Router>(s.mode, s, std::move(first), Router::Clock{}, open));
	LogInfo(
		"Content reads: mode [{}], content_db's plain reads go to [{}] at [{}:{}] database [{}]{}{}",
		ModeName(s.mode), creds.user, creds.host, creds.port, creds.database,
		s.mode == Mode::Replica ? fmt::format(", publishes wait up to [{}] ms for the replica", s.gtid_wait_ms) : "",
		connected ? "" : " (not connected yet: reads use the primary until it connects)"
	);
}

std::string PrimaryPosition(DBcore& db)
{
	PrimaryScope primary;
	auto         r = db.QueryDatabase(std::string("SELECT @@global.gtid_binlog_pos"));
	if (!r.Success() || r.RowCount() == 0) {
		return {};
	}
	auto& row = r.begin();
	return row[0] && hs::db::gtid::Valid(row[0]) ? hs::db::gtid::Merge("", row[0]) : std::string();
}

void HoldForFeedNotice(DBcore& db, uint64_t now_ms)
{
	auto router = RouterFor(db);
	if (!router || router->GetMode() != Mode::Replica) {
		return;
	}
	const auto pos = PrimaryPosition(db);
	if (pos.empty()) {
		return; // no binary log: nothing a replica could lag behind
	}
	router->HoldPrimaryUntil(pos, now_ms, "a content feed notice");
}

void Tick(DBcore& db, uint64_t now_ms)
{
	if (!db.GetRoute()) {
		return;
	}
	if (auto router = RouterFor(db)) {
		router->Tick(now_ms);
	}
}

Decision RereadGate::Check(DBcore& db, std::string_view pos, bool new_incomplete, uint64_t now_ms)
{
	auto router = RouterFor(db);
	if (!router || router->GetMode() != Mode::Replica) {
		return Decision::Run;
	}
	const bool starting = !m_active;
	if (starting) {
		m_active = true;
		m_pos.clear();
		m_state            = {};
		m_state.started_ms = now_ms;
	}
	if (!pos.empty() && hs::db::gtid::Valid(pos)) {
		m_pos = hs::db::gtid::Merge(m_pos, pos);
	}
	// a hold (a feed notice's position) is waited for too, so the re-read is not sent to the primary by it
	if (const auto held = router->HeldPosition(); !held.empty()) {
		m_pos = hs::db::gtid::Merge(m_pos, held);
	}
	if (new_incomplete || (starting && m_pos.empty())) {
		// messages without a position: the primary's, read now, is at or after their publishes' commits
		const auto primary_pos = PrimaryPosition(db);
		if (!primary_pos.empty()) {
			m_pos = hs::db::gtid::Merge(m_pos, primary_pos);
		}
	}

	const auto finish = [&](Decision d) {
		m_waited_ms  = now_ms - m_state.started_ms;
		m_polls      = m_state.polls;
		m_waited_pos = m_pos;
		m_active     = false;
		if (d == Decision::Run) {
			router->Reached(m_pos, now_ms);
		}
		if (d == Decision::RunOnPrimary) {
			// what the re-read leaves for later (an NPC type read at its next spawn) must not come from the replica
			// either, until it has the position
			router->HoldPrimaryUntil(m_pos, now_ms, "a publish's re-read could not wait for the replica");
		}
		return d;
	};
	if (m_pos.empty()) {
		return finish(Decision::Run); // no binary log position: nothing to wait for
	}
	const auto d = Step(m_state, router->GetSettings(), m_pos, now_ms, [&](const std::string& p) {
		return router->ProbeGtid(p);
	});
	return d == Decision::Wait ? d : finish(d);
}

void RereadGate::Done(DBcore& db, Decision how, uint32_t version, uint64_t now_ms)
{
	(void) now_ms;
	auto router = RouterFor(db);
	if (!router || router->GetMode() != Mode::Replica) {
		return;
	}
	// the connection that served the re-read: the primary after a timed-out wait, or while a hold (a feed notice's,
	// or an earlier timed-out wait's) still waits for the replica
	const bool on_primary = how == Decision::RunOnPrimary || router->Holding();
	std::string shows;
	bool        stale = false;
	if (version > 0) {
		std::optional<PrimaryScope> primary;
		if (on_primary) {
			primary.emplace();
		}
		auto r = db.QueryDatabase(std::string("SELECT version FROM hs_content_meta WHERE id = 1"));
		if (r.Success() && r.RowCount() > 0) {
			auto&       row = r.begin();
			const auto  v   = row[0] ? std::strtoull(row[0], nullptr, 10) : 0ull;
			shows           = fmt::format(" - it shows content version [{}] publish [{}]", v, version);
			stale           = v < version;
		}
	}
	const char* from = how == Decision::RunOnPrimary
		? "primary (the replica did not reach the position in time)"
		: on_primary ? "primary (content reads held there until the replica reaches the feed notice's position)"
		             : "replica";
	const auto line = fmt::format(
		"Content reads: publish re-read from the {} after [{}] ms with [{}] polls at position [{}]{}", from, m_waited_ms,
		m_polls, m_waited_pos.empty() ? "none" : m_waited_pos, shows
	);
	if (stale) {
		LogWarning("{}: STALE", line);
	}
	else {
		LogInfo("{}", line);
	}
}

} // namespace hs::db::content_reads
