#pragma once

// Player event summaries (docs/server/hot-patch-ops.md 12.6 and 12.10, slice D5-14).
//
// The plan keeps "90 days in detail, then summaries": the events that move items or money keep their detail rows
// (player_event_logs) for 90 days, and every day of detail is summed into hs_event_summaries (logs schema, kept for
// good) before any of it is deleted. A summary row is one (day, character, event type): how many events, and the
// coin and item stacks that came in and went out for that character, as the detail rows say (MeasureEvent). Each
// summarised day also has one marker row, character 0 and event type 0, with the day's totals: the newest marker day
// is the watermark. Retention never deletes a detail row at or after the day after the watermark, so no detail row is
// deleted before its day is summarised.
//
// World (or QueryServ, Logging:PlayerEventsQSProcess) runs the Summariser from PlayerEventLogs::Process, one chunk of
// detail rows a call, so a large day never stalls the main loop. A day is summarised once it is over and an hour has
// passed (DB clock), so batches still in a zone's queue at midnight are in it.

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

class Database;

namespace hs::events {

inline constexpr const char* kSummaryTable = "hs_event_summaries";

// Detail days kept for the events that move items or money (DetailedEventTypes); other events keep the stock 7.
inline constexpr int kDetailRetentionDays = 90;
// The stock default retention_days (player_event_logs.cpp); the data migration moves only rows still at it to 90.
inline constexpr int kStockRetentionDays = 7;
// Detail rows read per Summariser::Step.
inline constexpr size_t kChunkRows = 2000;
// A day is summarised once NOW() minus this is past the day's end (DB clock).
inline constexpr int kGraceHours = 1;
// PARCEL_MONEY_ITEM_ID (common/eq_constants.h): a parcel of this item carries `quantity` copper.
inline constexpr uint32_t kParcelMoneyItemId = 99990;

// The event types that move items or money: their default retention is kDetailRetentionDays (trade, loot, merchant,
// parcel, bazaar and barter, hand-ins, split money, guild bank and tribute, items destroyed, dropped, picked up or
// made). Sorted.
const std::vector<int>& DetailedEventTypes();
bool IsDetailedEventType(int event_type_id);
// The default retention_days of an event type before any database row overrides it: kDetailRetentionDays for the
// detailed types, the stock value otherwise (365 for feedback, petitions and soulmarks; 7 for the rest).
int DefaultRetentionDays(int event_type_id);

// What one detail row moved, from its character's side. Coin is in copper; items are item stacks (entries), not
// charges. Alternate currencies are not coin.
struct Measure {
	uint64_t coin_in   = 0;
	uint64_t coin_out  = 0;
	uint64_t items_in  = 0;
	uint64_t items_out = 0;

	bool operator==(const Measure&) const = default;
};
// event_data is the row's JSON (cereal's names, PlayerEvent::*Event). Missing keys count 0 (cereal leaves zero fields
// out); a row that is not JSON measures nothing. A trade (and a cross-zone barter) is logged for both characters with
// the same data: the row's character_id picks the side.
Measure MeasureEvent(int event_type_id, int64_t character_id, std::string_view event_data);

struct DetailRow {
	int64_t     id            = 0;
	int64_t     character_id  = 0;
	int         event_type_id = 0;
	std::string event_data;
};

struct SummaryRow {
	std::string day; // YYYY-MM-DD
	int64_t     character_id  = 0;
	int         event_type_id = 0;
	uint64_t    events        = 0;
	uint64_t    coin_in       = 0;
	uint64_t    coin_out      = 0;
	uint64_t    items_in      = 0;
	uint64_t    items_out     = 0;

	bool operator==(const SummaryRow&) const = default;
};

// Sums one day's detail rows.
class DayAccumulator {
public:
	void Add(const DetailRow& row);
	void Add(int64_t character_id, int event_type_id, const Measure& m);
	// One row per (character, event type) in key order, then the marker row (0, 0) with the totals. A day with no
	// detail rows gives the marker alone, events 0.
	std::vector<SummaryRow> Rows(const std::string& day) const;
	uint64_t                Events() const { return m_total.events; }
	void                    Clear();

private:
	std::map<std::pair<int64_t, int>, SummaryRow> m_rows;
	SummaryRow                                    m_total;
};

// "YYYY-MM-DD" checks and arithmetic (proleptic Gregorian, no time zone).
bool        IsDay(std::string_view day);
std::string NextDay(std::string_view day); // "" when `day` is not a day

// The SQL that replaces a day's summary rows: DELETE of the day, then INSERTs of at most `per_insert` rows each.
std::vector<std::string> WriteDaySql(const std::string& day, const std::vector<SummaryRow>& rows, size_t per_insert = 500);

// The retention delete's condition for `days`, gated by the watermark: "" (delete nothing) when no day is summarised
// yet, else created_at older than `days` and before the day after `summarised_through`.
std::string RetentionCondition(int days, const std::optional<std::string>& summarised_through);

// The database side of the Summariser (a fake in tests/event_summary_test.h).
class SummaryStore {
public:
	virtual ~SummaryStore() = default;
	// The newest marker day, or nullopt when none. False when the query failed.
	virtual bool LastSummarisedDay(std::optional<std::string>& out) = 0;
	// The day of the oldest detail row at or after `from` ("" = any), or nullopt when there is none.
	virtual bool FirstDetailDay(const std::string& from, std::optional<std::string>& out) = 0;
	// The day ended at least kGraceHours ago.
	virtual bool DayIsDue(const std::string& day, bool& due) = 0;
	// No retention_days (player_event_log_settings, > 0) reaches into the day, with a day to spare: all of its detail
	// rows are still there.
	virtual bool DayDetailIntact(const std::string& day, bool& intact) = 0;
	// The lowest and highest id of the day's detail rows; false when the query failed. Both 0 for a day without rows.
	virtual bool DayIdRange(const std::string& day, int64_t& min_id, int64_t& max_id) = 0;
	// The day's rows with after_id < id <= max_id, in id order, at most `limit`.
	virtual bool ReadChunk(const std::string& day, int64_t after_id, int64_t max_id, size_t limit,
		std::vector<DetailRow>& out) = 0;
	// Replaces the day's summary rows (the marker included) in one transaction.
	virtual bool WriteDay(const std::string& day, const std::vector<SummaryRow>& rows) = 0;
	// The day's stored summary rows, in key order with the marker last (as DayAccumulator::Rows gives them).
	virtual bool ReadSummary(const std::string& day, std::vector<SummaryRow>& out) = 0;
};

class DbSummaryStore : public SummaryStore {
public:
	explicit DbSummaryStore(Database& db) : m_db(db) {}
	bool LastSummarisedDay(std::optional<std::string>& out) override;
	bool FirstDetailDay(const std::string& from, std::optional<std::string>& out) override;
	bool DayIsDue(const std::string& day, bool& due) override;
	bool DayDetailIntact(const std::string& day, bool& intact) override;
	bool DayIdRange(const std::string& day, int64_t& min_id, int64_t& max_id) override;
	bool ReadChunk(const std::string& day, int64_t after_id, int64_t max_id, size_t limit,
		std::vector<DetailRow>& out) override;
	bool WriteDay(const std::string& day, const std::vector<SummaryRow>& rows) override;
	bool ReadSummary(const std::string& day, std::vector<SummaryRow>& out) override;

private:
	Database& m_db;
};

// Summarises the days after the watermark, oldest first, one chunk a Step.
class Summariser {
public:
	enum class StepResult {
		Idle,    // nothing due (or `look` was false and nothing in progress)
		Working, // read a chunk, or found a day to start
		Wrote,   // wrote a day
		Failed,  // a query failed: back to idle, retried at the next look
	};

	explicit Summariser(size_t chunk_rows = kChunkRows) : m_chunk_rows(chunk_rows ? chunk_rows : 1) {}

	// One step. While idle it looks for a due day only when `look` is true (the caller's timer); after a day is
	// written it looks again at once, so a backlog is worked through one chunk a step.
	StepResult Step(SummaryStore& store, bool look);
	// Steps until nothing is due or a step fails (the CLI). Returns the days written, or -1 on a failure.
	int RunUntilIdle(SummaryStore& store);

	bool               Busy() const { return m_state != State::Idle; }
	const std::string& Day() const { return m_day; }

private:
	enum class State { Idle, Reading };

	StepResult Fail();

	size_t         m_chunk_rows;
	State          m_state = State::Idle;
	bool           m_look_again = false;
	std::string    m_day;
	int64_t        m_after_id = 0;
	int64_t        m_max_id   = 0;
	DayAccumulator m_acc;
};

// Summarises one day again, whole, regardless of the Summariser: for a day already summarised (at or before the
// watermark) whose detail changed, such as the live test's seeded rows (`world events:summaries --day`). Refused for a
// day after the watermark (the Summariser takes those in order, so the watermark never skips a day), a day not yet
// due, and a day retention may have cut into (its summary would lose events). `events` gets the day's event count.
enum class ResummariseResult { Wrote, NotADay, AfterWatermark, NotDue, DetailGone, Failed };
ResummariseResult ResummariseDay(SummaryStore& store, const std::string& day, uint64_t* events = nullptr);

// Recomputes `day` from the detail rows and compares it with the stored summary rows (the CLI's --check and the
// live test). Each difference is one line in `problems`. False when a query failed.
bool CheckDay(SummaryStore& store, const std::string& day, std::vector<std::string>& problems);
// Compares two row sets for one day; each difference is one line in `problems`.
void CompareRows(const std::vector<SummaryRow>& expected, const std::vector<SummaryRow>& stored,
	std::vector<std::string>& problems);

} // namespace hs::events
