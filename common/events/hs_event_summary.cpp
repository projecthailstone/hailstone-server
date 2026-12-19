#include "common/events/hs_event_summary.h"

#include "common/database.h"
#include "common/eqemu_logsys.h"
#include "common/events/player_events.h"
#include "common/json/json.hpp"

#include "fmt/format.h"

#include <algorithm>
#include <cstdlib>

namespace hs::events {

namespace {

using json = nlohmann::json;

uint64_t U64(const json& j, const char* key)
{
	if (!j.is_object()) {
		return 0;
	}
	const auto it = j.find(key);
	if (it == j.end()) {
		return 0;
	}
	if (it->is_number_unsigned()) {
		return it->get<uint64_t>();
	}
	if (it->is_number_integer()) {
		const auto v = it->get<int64_t>();
		return v > 0 ? static_cast<uint64_t>(v) : 0;
	}
	if (it->is_number_float()) {
		const auto v = it->get<double>();
		return v > 0 ? static_cast<uint64_t>(v) : 0;
	}
	if (it->is_string()) { // a 64-bit number written as text
		const auto& s = it->get_ref<const std::string&>();
		if (!s.empty() && std::all_of(s.begin(), s.end(), [](char c) { return c >= '0' && c <= '9'; })) {
			return std::strtoull(s.c_str(), nullptr, 10);
		}
	}
	return 0;
}

// {platinum, gold, silver, copper} in copper
uint64_t Coin(const json& j)
{
	return U64(j, "platinum") * 1000 + U64(j, "gold") * 100 + U64(j, "silver") * 10 + U64(j, "copper");
}

const json& Member(const json& j, const char* key)
{
	static const json kNull;
	if (!j.is_object()) {
		return kNull;
	}
	const auto it = j.find(key);
	return it == j.end() ? kNull : *it;
}

uint64_t Count(const json& j, const char* key)
{
	const auto& v = Member(j, key);
	return v.is_array() ? v.size() : 0;
}

std::string Quote(const std::string& day) { return fmt::format("'{}'", day); }

bool Leap(int y) { return (y % 4 == 0 && y % 100 != 0) || y % 400 == 0; }

int DaysIn(int y, int m)
{
	static const int d[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
	return m == 2 && Leap(y) ? 29 : d[m - 1];
}

bool ParseDay(std::string_view s, int& y, int& m, int& d)
{
	if (s.size() != 10 || s[4] != '-' || s[7] != '-') {
		return false;
	}
	for (size_t i : {0, 1, 2, 3, 5, 6, 8, 9}) {
		if (s[i] < '0' || s[i] > '9') {
			return false;
		}
	}
	auto num = [&](size_t at, size_t n) {
		int v = 0;
		for (size_t i = 0; i < n; ++i) v = v * 10 + (s[at + i] - '0');
		return v;
	};
	y = num(0, 4);
	m = num(5, 2);
	d = num(8, 2);
	return y >= 1 && m >= 1 && m <= 12 && d >= 1 && d <= DaysIn(y, m);
}

std::string FormatDay(int y, int m, int d) { return fmt::format("{:04}-{:02}-{:02}", y, m, d); }

std::string RowText(const SummaryRow& r)
{
	return fmt::format(
		"character {} type {}: events {} coin_in {} coin_out {} items_in {} items_out {}", r.character_id,
		r.event_type_id, r.events, r.coin_in, r.coin_out, r.items_in, r.items_out
	);
}

} // namespace

const std::vector<int>& DetailedEventTypes()
{
	using namespace PlayerEvent;
	static const std::vector<int> t = [] {
		std::vector<int> v = {
			LOOT_ITEM, MERCHANT_PURCHASE, MERCHANT_SELL, TRADE, NPC_HANDIN, SPLIT_MONEY, TRADER_PURCHASE,
			TRADER_SELL, PARCEL_SEND, PARCEL_RETRIEVE, PARCEL_DELETE, BARTER_TRANSACTION, GUILD_BANK_DEPOSIT,
			GUILD_BANK_WITHDRAWAL, GUILD_TRIBUTE_DONATE_ITEM, GUILD_TRIBUTE_DONATE_PLAT, ITEM_DESTROY, DROPPED_ITEM,
			GROUNDSPAWN_PICKUP, FORAGE_SUCCESS, FISH_SUCCESS, ITEM_CREATION,
		};
		std::sort(v.begin(), v.end());
		return v;
	}();
	return t;
}

bool IsDetailedEventType(int event_type_id)
{
	const auto& t = DetailedEventTypes();
	return std::binary_search(t.begin(), t.end(), event_type_id);
}

int DefaultRetentionDays(int event_type_id)
{
	using namespace PlayerEvent;
	if (IsDetailedEventType(event_type_id)) {
		return kDetailRetentionDays;
	}
	switch (event_type_id) {
	case PLAYER_FEEDBACK:
	case PETITION_GUIDE:
	case SOULMARK_CHANGE:
		return 365;
	default:
		return kStockRetentionDays;
	}
}

Measure MeasureEvent(int event_type_id, int64_t character_id, std::string_view event_data)
{
	using namespace PlayerEvent;
	Measure m;
	if (!IsDetailedEventType(event_type_id)) {
		return m;
	}
	const json j = json::parse(event_data.begin(), event_data.end(), nullptr, false);
	if (j.is_discarded() || !j.is_object()) {
		return m;
	}

	switch (event_type_id) {
	case TRADE: {
		// logged once for each character with the same data
		const bool second = character_id != 0 && static_cast<uint64_t>(character_id) == U64(j, "character_2_id") &&
		                    U64(j, "character_1_id") != U64(j, "character_2_id");
		const char* mine   = second ? "character_2" : "character_1";
		const char* theirs = second ? "character_1" : "character_2";
		m.coin_out  = Coin(Member(j, fmt::format("{}_give_money", mine).c_str()));
		m.coin_in   = Coin(Member(j, fmt::format("{}_give_money", theirs).c_str()));
		m.items_out = Count(j, fmt::format("{}_give_items", mine).c_str());
		m.items_in  = Count(j, fmt::format("{}_give_items", theirs).c_str());
		break;
	}
	case NPC_HANDIN:
		m.items_out = Count(j, "handin_items");
		m.coin_out  = Coin(Member(j, "handin_money"));
		m.items_in  = Count(j, "return_items");
		m.coin_in   = Coin(Member(j, "return_money"));
		break;
	case MERCHANT_PURCHASE:
		m.items_in = 1;
		if (U64(j, "alternate_currency_id") == 0) {
			m.coin_out = U64(j, "cost");
		}
		break;
	case MERCHANT_SELL:
		m.items_out = 1;
		// a sale for an alternate currency is not coin. Zone logged those with alternate_currency_id 0 before D5-14
		// (Handle_OP_AltCurrencySell); its rows still tell by player_currency_balance, which a coin sale logs as 0
		if (U64(j, "alternate_currency_id") == 0 && U64(j, "player_currency_balance") == 0) {
			m.coin_in = U64(j, "cost");
		}
		break;
	case SPLIT_MONEY:
		m.coin_in = Coin(j);
		break;
	case TRADER_PURCHASE:
		m.items_in = 1;
		m.coin_out = U64(j, "total_cost");
		break;
	case TRADER_SELL:
		m.items_out = 1;
		m.coin_in   = U64(j, "total_cost");
		break;
	case BARTER_TRANSACTION: {
		// Logged for the seller, and across zones for the buyer too, with the same data: the row's character against
		// buyer_id and seller_id (logged since D5-14) picks the side. The seller gives the item and gets total_cost
		// and the buyer's trade_items (compensation stacks); the buyer the other way round. A failed (rolled back)
		// transaction, or a row without the ids (logged before D5-14: its side is unknown), is counted only.
		const auto& status = Member(j, "status");
		if (!status.is_string() || !status.get_ref<const std::string&>().starts_with("Successful")) {
			break;
		}
		const uint64_t me     = character_id > 0 ? static_cast<uint64_t>(character_id) : 0;
		const uint64_t buyer  = U64(j, "buyer_id");
		const uint64_t seller = U64(j, "seller_id");
		if (me == 0 || buyer == seller) {
			break;
		}
		if (me == seller) {
			m.items_out = 1;
			m.coin_in   = U64(j, "total_cost");
			m.items_in  = Count(j, "trade_items");
		}
		else if (me == buyer) {
			m.items_in  = 1;
			m.coin_out  = U64(j, "total_cost");
			m.items_out = Count(j, "trade_items");
		}
		break;
	}
	case PARCEL_SEND:
		if (U64(j, "item_id") == kParcelMoneyItemId) {
			m.coin_out = U64(j, "quantity");
		}
		else {
			m.items_out = 1;
		}
		break;
	case PARCEL_RETRIEVE:
		if (U64(j, "item_id") == kParcelMoneyItemId) {
			m.coin_in = U64(j, "quantity");
		}
		else {
			m.items_in = 1;
		}
		break;
	case GUILD_TRIBUTE_DONATE_PLAT:
		m.coin_out = U64(j, "plat") * 1000;
		break;
	case LOOT_ITEM:
	case GROUNDSPAWN_PICKUP:
	case FORAGE_SUCCESS:
	case FISH_SUCCESS:
	case ITEM_CREATION:
	case GUILD_BANK_WITHDRAWAL:
		m.items_in = 1;
		break;
	case ITEM_DESTROY:
	case DROPPED_ITEM:
	case GUILD_BANK_DEPOSIT:
	case GUILD_TRIBUTE_DONATE_ITEM:
		m.items_out = 1;
		break;
	default: // PARCEL_DELETE: the prune routine, counted only
		break;
	}
	return m;
}

void DayAccumulator::Add(const DetailRow& row)
{
	Add(row.character_id, row.event_type_id, MeasureEvent(row.event_type_id, row.character_id, row.event_data));
}

void DayAccumulator::Add(int64_t character_id, int event_type_id, const Measure& m)
{
	auto& r = m_rows[{character_id, event_type_id}];
	r.character_id  = character_id;
	r.event_type_id = event_type_id;
	for (auto* t : {&r, &m_total}) {
		t->events += 1;
		t->coin_in += m.coin_in;
		t->coin_out += m.coin_out;
		t->items_in += m.items_in;
		t->items_out += m.items_out;
	}
}

std::vector<SummaryRow> DayAccumulator::Rows(const std::string& day) const
{
	std::vector<SummaryRow> out;
	out.reserve(m_rows.size() + 1);
	for (const auto& [key, r] : m_rows) {
		if (key.first == 0 && key.second == 0) {
			continue; // the marker's key; no real event has type 0
		}
		out.push_back(r);
		out.back().day = day;
	}
	SummaryRow marker = m_total;
	marker.day           = day;
	marker.character_id  = 0;
	marker.event_type_id = 0;
	out.push_back(marker);
	return out;
}

void DayAccumulator::Clear()
{
	m_rows.clear();
	m_total = {};
}

bool IsDay(std::string_view day)
{
	int y, m, d;
	return ParseDay(day, y, m, d);
}

std::string NextDay(std::string_view day)
{
	int y, m, d;
	if (!ParseDay(day, y, m, d)) {
		return {};
	}
	if (++d > DaysIn(y, m)) {
		d = 1;
		if (++m > 12) {
			m = 1;
			++y;
		}
	}
	return FormatDay(y, m, d);
}

std::vector<std::string> WriteDaySql(const std::string& day, const std::vector<SummaryRow>& rows, size_t per_insert)
{
	std::vector<std::string> out;
	if (!IsDay(day)) {
		return out;
	}
	if (per_insert == 0) {
		per_insert = 1;
	}
	out.push_back(fmt::format("DELETE FROM `{}` WHERE `day` = {}", kSummaryTable, Quote(day)));
	for (size_t i = 0; i < rows.size(); i += per_insert) {
		std::string sql = fmt::format(
			"INSERT INTO `{}` (`day`, `character_id`, `event_type_id`, `events`, `coin_in`, `coin_out`, `items_in`, "
			"`items_out`) VALUES ",
			kSummaryTable
		);
		const size_t end = std::min(rows.size(), i + per_insert);
		for (size_t k = i; k < end; ++k) {
			const auto& r = rows[k];
			sql += fmt::format(
				"{}({}, {}, {}, {}, {}, {}, {}, {})", k == i ? "" : ", ", Quote(day), r.character_id,
				r.event_type_id, r.events, r.coin_in, r.coin_out, r.items_in, r.items_out
			);
		}
		out.push_back(std::move(sql));
	}
	return out;
}

std::string RetentionCondition(int days, const std::optional<std::string>& summarised_through)
{
	if (days <= 0 || !summarised_through || !IsDay(*summarised_through)) {
		return {};
	}
	return fmt::format(
		"created_at < (NOW() - INTERVAL {} DAY) AND created_at < {}", days, Quote(NextDay(*summarised_through))
	);
}

// ---- the database store

bool DbSummaryStore::LastSummarisedDay(std::optional<std::string>& out)
{
	out.reset();
	auto r = m_db.QueryDatabase(fmt::format(
		"SELECT MAX(`day`) FROM `{}` WHERE `character_id` = 0 AND `event_type_id` = 0", kSummaryTable
	));
	if (!r.Success()) {
		return false;
	}
	for (auto row = r.begin(); row != r.end(); ++row) {
		if (row[0] && IsDay(row[0])) {
			out = row[0];
		}
	}
	return true;
}

bool DbSummaryStore::FirstDetailDay(const std::string& from, std::optional<std::string>& out)
{
	out.reset();
	const std::string where = IsDay(from) ? fmt::format(" WHERE `created_at` >= {}", Quote(from)) : "";
	auto r = m_db.QueryDatabase(fmt::format("SELECT DATE(MIN(`created_at`)) FROM `player_event_logs`{}", where));
	if (!r.Success()) {
		return false;
	}
	for (auto row = r.begin(); row != r.end(); ++row) {
		if (row[0] && IsDay(row[0])) {
			out = row[0];
		}
	}
	return true;
}

bool DbSummaryStore::DayIsDue(const std::string& day, bool& due)
{
	due = false;
	if (!IsDay(day)) {
		return false;
	}
	auto r = m_db.QueryDatabase(fmt::format("SELECT {} < DATE(NOW() - INTERVAL {} HOUR)", Quote(day), kGraceHours));
	if (!r.Success()) {
		return false;
	}
	for (auto row = r.begin(); row != r.end(); ++row) {
		due = row[0] && std::string(row[0]) == "1";
	}
	return true;
}

bool DbSummaryStore::DayDetailIntact(const std::string& day, bool& intact)
{
	intact = false;
	if (!IsDay(day)) {
		return false;
	}
	// retention deletes created_at < NOW() - retention_days (ProcessRetentionTruncation); a day to spare covers a
	// retention run between this check and the write
	auto r = m_db.QueryDatabase(fmt::format(
		"SELECT TIMESTAMP({}) >= NOW() - INTERVAL (SELECT COALESCE(MIN(`retention_days`), {}) FROM "
		"`player_event_log_settings` WHERE `retention_days` > 0) DAY + INTERVAL 1 DAY",
		Quote(day), kStockRetentionDays
	));
	if (!r.Success()) {
		return false;
	}
	for (auto row = r.begin(); row != r.end(); ++row) {
		intact = row[0] && std::string(row[0]) == "1";
	}
	return true;
}

bool DbSummaryStore::DayIdRange(const std::string& day, int64_t& min_id, int64_t& max_id)
{
	min_id = max_id = 0;
	if (!IsDay(day)) {
		return false;
	}
	auto r = m_db.QueryDatabase(fmt::format(
		"SELECT MIN(`id`), MAX(`id`) FROM `player_event_logs` WHERE `created_at` >= {} AND `created_at` < {}",
		Quote(day), Quote(NextDay(day))
	));
	if (!r.Success()) {
		return false;
	}
	for (auto row = r.begin(); row != r.end(); ++row) {
		min_id = row[0] ? std::strtoll(row[0], nullptr, 10) : 0;
		max_id = row[1] ? std::strtoll(row[1], nullptr, 10) : 0;
	}
	return true;
}

bool DbSummaryStore::ReadChunk(
	const std::string& day, int64_t after_id, int64_t max_id, size_t limit, std::vector<DetailRow>& out
)
{
	out.clear();
	if (!IsDay(day)) {
		return false;
	}
	// the primary key bounds the scan; created_at keeps out another day's rows inside the id range
	auto r = m_db.QueryDatabase(fmt::format(
		"SELECT `id`, COALESCE(`character_id`, 0), COALESCE(`event_type_id`, 0), `event_data` FROM "
		"`player_event_logs` WHERE `id` > {} AND `id` <= {} AND `created_at` >= {} AND `created_at` < {} "
		"ORDER BY `id` LIMIT {}",
		after_id, max_id, Quote(day), Quote(NextDay(day)), limit
	));
	if (!r.Success()) {
		return false;
	}
	out.reserve(r.RowCount());
	for (auto row = r.begin(); row != r.end(); ++row) {
		DetailRow d;
		d.id            = row[0] ? std::strtoll(row[0], nullptr, 10) : 0;
		d.character_id  = row[1] ? std::strtoll(row[1], nullptr, 10) : 0;
		d.event_type_id = row[2] ? std::atoi(row[2]) : 0;
		d.event_data    = row[3] ? row[3] : "";
		out.push_back(std::move(d));
	}
	return true;
}

bool DbSummaryStore::WriteDay(const std::string& day, const std::vector<SummaryRow>& rows)
{
	const auto sql = WriteDaySql(day, rows);
	if (sql.empty()) {
		return false;
	}
	if (!m_db.TransactionBeginStrict().Success()) {
		return false;
	}
	for (const auto& s : sql) {
		if (!m_db.QueryDatabase(s).Success()) {
			m_db.TransactionFailStrict();
			break;
		}
	}
	if (m_db.TransactionStrictFailed()) {
		m_db.TransactionRollbackStrict();
		return false;
	}
	return m_db.TransactionCommitStrict().Success();
}

bool DbSummaryStore::ReadSummary(const std::string& day, std::vector<SummaryRow>& out)
{
	out.clear();
	if (!IsDay(day)) {
		return false;
	}
	auto r = m_db.QueryDatabase(fmt::format(
		"SELECT `character_id`, `event_type_id`, `events`, `coin_in`, `coin_out`, `items_in`, `items_out` FROM `{}` "
		"WHERE `day` = {} ORDER BY (`character_id` = 0 AND `event_type_id` = 0), `character_id`, `event_type_id`",
		kSummaryTable, Quote(day)
	));
	if (!r.Success()) {
		return false;
	}
	for (auto row = r.begin(); row != r.end(); ++row) {
		auto u = [&](int i) { return row[i] ? std::strtoull(row[i], nullptr, 10) : 0ull; };
		SummaryRow s;
		s.day           = day;
		s.character_id  = row[0] ? std::strtoll(row[0], nullptr, 10) : 0;
		s.event_type_id = row[1] ? std::atoi(row[1]) : 0;
		s.events        = u(2);
		s.coin_in       = u(3);
		s.coin_out      = u(4);
		s.items_in      = u(5);
		s.items_out     = u(6);
		out.push_back(std::move(s));
	}
	return true;
}

// ---- the summariser

Summariser::StepResult Summariser::Fail()
{
	m_state      = State::Idle;
	m_look_again = false;
	m_acc.Clear();
	return StepResult::Failed;
}

Summariser::StepResult Summariser::Step(SummaryStore& store, bool look)
{
	if (m_state == State::Idle) {
		if (!look && !m_look_again) {
			return StepResult::Idle;
		}
		m_look_again = false;

		std::optional<std::string> last;
		if (!store.LastSummarisedDay(last)) {
			LogError("Event summaries: cannot read the last summarised day from [{}]", kSummaryTable);
			return Fail();
		}
		// the first day with detail after the watermark; days without detail need no row
		std::optional<std::string> first;
		if (!store.FirstDetailDay(last ? NextDay(*last) : std::string(), first)) {
			LogError("Event summaries: cannot read the oldest detail day");
			return Fail();
		}
		if (!first) {
			return StepResult::Idle;
		}
		bool due = false;
		if (!store.DayIsDue(*first, due)) {
			return Fail();
		}
		if (!due) {
			return StepResult::Idle;
		}
		int64_t min_id = 0;
		int64_t max_id = 0;
		if (!store.DayIdRange(*first, min_id, max_id)) {
			return Fail();
		}
		m_day      = *first;
		m_after_id = min_id > 0 ? min_id - 1 : 0;
		m_max_id   = max_id;
		m_acc.Clear();
		m_state = State::Reading;
		LogInfo("Event summaries: summarising [{}], detail ids {} to {}", m_day, min_id, max_id);
		return StepResult::Working;
	}

	std::vector<DetailRow> chunk;
	if (m_max_id > m_after_id) {
		if (!store.ReadChunk(m_day, m_after_id, m_max_id, m_chunk_rows, chunk)) {
			LogError("Event summaries: cannot read the detail of [{}] after id [{}]", m_day, m_after_id);
			return Fail();
		}
		for (const auto& row : chunk) {
			m_acc.Add(row);
			m_after_id = std::max(m_after_id, row.id);
		}
	}
	if (chunk.size() >= m_chunk_rows && m_after_id < m_max_id) {
		return StepResult::Working;
	}

	const auto rows = m_acc.Rows(m_day);
	if (!store.WriteDay(m_day, rows)) {
		LogError("Event summaries: cannot write the summaries of [{}]", m_day);
		return Fail();
	}
	LogInfo("Event summaries: [{}] summarised: [{}] events, [{}] rows", m_day, m_acc.Events(), rows.size());
	m_state      = State::Idle;
	m_look_again = true; // a backlog goes on at the next step
	m_acc.Clear();
	return StepResult::Wrote;
}

int Summariser::RunUntilIdle(SummaryStore& store)
{
	int  written = 0;
	bool look    = true;
	for (;;) {
		const auto r = Step(store, look);
		look         = false;
		if (r == StepResult::Failed) {
			return -1;
		}
		if (r == StepResult::Wrote) {
			++written;
		}
		if (r == StepResult::Idle) {
			return written;
		}
	}
}

void CompareRows(const std::vector<SummaryRow>& expected, const std::vector<SummaryRow>& stored,
	std::vector<std::string>& problems)
{
	std::map<std::pair<int64_t, int>, const SummaryRow*> want;
	std::map<std::pair<int64_t, int>, const SummaryRow*> have;
	for (const auto& r : expected) want[{r.character_id, r.event_type_id}] = &r;
	for (const auto& r : stored) have[{r.character_id, r.event_type_id}] = &r;
	for (const auto& [k, w] : want) {
		const auto it = have.find(k);
		if (it == have.end()) {
			problems.push_back("missing " + RowText(*w));
			continue;
		}
		SummaryRow a = *w;
		SummaryRow b = *it->second;
		a.day = b.day = "";
		if (!(a == b)) {
			problems.push_back("differs: detail " + RowText(*w) + "; stored " + RowText(*it->second));
		}
	}
	for (const auto& [k, h] : have) {
		if (!want.contains(k)) {
			problems.push_back("extra " + RowText(*h));
		}
	}
}

namespace {

// Sums all of the day's detail rows at once (CheckDay, ResummariseDay). False when a query failed.
bool SumDay(SummaryStore& store, const std::string& day, DayAccumulator& acc)
{
	acc.Clear();
	int64_t min_id = 0;
	int64_t max_id = 0;
	if (!store.DayIdRange(day, min_id, max_id)) {
		return false;
	}
	int64_t                after = min_id > 0 ? min_id - 1 : 0;
	std::vector<DetailRow> chunk;
	while (after < max_id) {
		if (!store.ReadChunk(day, after, max_id, kChunkRows, chunk)) {
			return false;
		}
		if (chunk.empty()) {
			break;
		}
		for (const auto& row : chunk) {
			acc.Add(row);
			after = std::max(after, row.id);
		}
	}
	return true;
}

} // namespace

ResummariseResult ResummariseDay(SummaryStore& store, const std::string& day, uint64_t* events)
{
	if (events) {
		*events = 0;
	}
	if (!IsDay(day)) {
		return ResummariseResult::NotADay;
	}
	std::optional<std::string> last;
	if (!store.LastSummarisedDay(last)) {
		return ResummariseResult::Failed;
	}
	if (!last || day > *last) {
		return ResummariseResult::AfterWatermark;
	}
	bool due = false;
	if (!store.DayIsDue(day, due)) {
		return ResummariseResult::Failed;
	}
	if (!due) {
		return ResummariseResult::NotDue;
	}
	bool intact = false;
	if (!store.DayDetailIntact(day, intact)) {
		return ResummariseResult::Failed;
	}
	if (!intact) {
		return ResummariseResult::DetailGone;
	}
	DayAccumulator acc;
	if (!SumDay(store, day, acc)) {
		return ResummariseResult::Failed;
	}
	if (!store.WriteDay(day, acc.Rows(day))) {
		return ResummariseResult::Failed;
	}
	if (events) {
		*events = acc.Events();
	}
	LogInfo("Event summaries: [{}] summarised again: [{}] events", day, acc.Events());
	return ResummariseResult::Wrote;
}

bool CheckDay(SummaryStore& store, const std::string& day, std::vector<std::string>& problems)
{
	DayAccumulator acc;
	if (!SumDay(store, day, acc)) {
		return false;
	}
	std::vector<SummaryRow> stored;
	if (!store.ReadSummary(day, stored)) {
		return false;
	}
	if (stored.empty()) {
		problems.push_back(fmt::format("{} is not summarised", day));
		return true;
	}
	CompareRows(acc.Rows(day), stored, problems);
	return true;
}

} // namespace hs::events
