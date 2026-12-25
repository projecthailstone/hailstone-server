#include "common/hs_currency.h"
#include "common/database.h"
#include "fmt/format.h"

#include <charconv>
#include <string>
#include <string_view>

namespace hs::currency {
namespace {

template<typename T>
bool Number(const char* field, T& value)
{
	if (!field) return false;
	const std::string_view text(field);
	const auto end = text.data() + text.size();
	const auto result = std::from_chars(text.data(), end, value);
	return result.ec == std::errc{} && result.ptr == end;
}

bool Transactional(Database& db)
{
	// Pin metadata before inspecting the engines. All five tables are on
	// Player, even when Content and Logs have separate connections.
	auto opened = db.QueryDatabase(std::string(
		"SELECT 1 FROM hs_character_online CROSS JOIN hs_holders CROSS JOIN character_data "
		"CROSS JOIN hs_currency_adjustments CROSS JOIN character_alt_currency WHERE 0"), false);
	if (!opened.Success()) return false;
	auto engines = db.QueryDatabase(std::string(
		"SELECT TABLE_NAME FROM information_schema.TABLES WHERE TABLE_SCHEMA=DATABASE() AND TABLE_TYPE='BASE TABLE' "
		"AND ENGINE='InnoDB' AND TABLE_NAME IN ('hs_character_online','hs_holders','character_data',"
		"'hs_currency_adjustments','character_alt_currency')"), false);
	return engines.Success() && engines.RowCount() == 5;
}

bool LockOwner(Database& db, const lease::Holder& holder, const lease::AcquireRequest& request)
{
	auto owner = db.QueryDatabase(fmt::format(
		"SELECT c.character_id FROM hs_character_online c "
		"WHERE c.character_id={} "
		"AND c.account_id={} AND c.state=1 AND c.holder_id=BINARY '{}' AND c.holder_epoch={} AND c.lease_token={} FOR UPDATE",
		request.character_id, request.account_id, db.Escape(holder.holder_id), holder.epoch, request.token), false);
	if (!owner.Success() || owner.RowCount() != 1) return false;
	auto identity = db.QueryDatabase(fmt::format(
		"SELECT id FROM character_data WHERE id={} AND account_id={} AND deleted_at IS NULL FOR UPDATE",
		request.character_id, request.account_id), false);
	return identity.Success() && identity.RowCount() == 1;
}

bool ApplyPending(Database& db, uint32_t character, const std::map<uint32_t, uint32_t>& definitions)
{
	auto pending = db.QueryDatabase(fmt::format(
		"SELECT a.id,a.currency_id,a.item_id,a.expected,a.desired,a.expires<=UNIX_TIMESTAMP(),"
		"(a.account_id=c.account_id AND BINARY a.character_name=BINARY c.name) "
		"FROM hs_currency_adjustments a JOIN character_data c ON c.id=a.character_id "
		"WHERE a.character_id={} AND a.state='pending' ORDER BY a.currency_id,a.id FOR UPDATE", character), false);
	if (!pending.Success()) return false;
	for (auto row = pending.begin(); row != pending.end(); ++row) {
		uint64_t receipt;
		uint32_t currency, item, expected, desired;
		if (!Number(row[0], receipt) || !receipt || !Number(row[1], currency) || !Number(row[2], item) ||
		    !Number(row[3], expected) || !Number(row[4], desired) || !row[5] || !row[6]) return false;

		const auto definition = definitions.find(currency);
		const char* state = "stale";
		if (*row[5] == '1') {
			state = "expired";
		} else if (*row[6] == '1' && definition != definitions.end() && definition->second == item) {
			const auto selector = fmt::format(" WHERE char_id={} AND currency_id={}", character, currency);
			const auto select = "SELECT amount FROM character_alt_currency" + selector + " FOR UPDATE";
			auto balance = db.QueryDatabase(select, false);
			uint32_t amount = 0;
			if (!balance.Success() || balance.RowCount() > 1 ||
			    (balance.RowCount() && !Number(balance.begin()[0], amount))) return false;
			if (amount == expected && desired != expected) {
				std::string sql;
				if (!desired) sql = "DELETE FROM character_alt_currency" + selector;
				else if (balance.RowCount()) sql = fmt::format("UPDATE character_alt_currency SET amount={}", desired) + selector;
				else sql = fmt::format(
					"INSERT INTO character_alt_currency(char_id,currency_id,amount) VALUES({},{},{})",
					character, currency, desired);
				auto changed = db.QueryDatabase(sql, false);
				if (!changed.Success() || changed.RowsAffected() != 1) return false;
				auto saved = db.QueryDatabase(select, false);
				if (!saved.Success() || saved.RowCount() != (desired ? 1u : 0u) ||
				    (desired && (!Number(saved.begin()[0], amount) || amount != desired))) return false;
				state = "applied";
			}
		}
		auto done = db.QueryDatabase(fmt::format(
			"UPDATE hs_currency_adjustments SET state='{}',finished=UNIX_TIMESTAMP() "
			"WHERE id={} AND character_id={} AND state='pending'", state, receipt, character), false);
		if (!done.Success() || done.RowsAffected() != 1) return false;
	}
	return true;
}

} // namespace

bool Deliver(
	Database& db, const lease::Holder& holder, const lease::AcquireRequest& request,
	const std::map<uint32_t, uint32_t>& definitions, uint32_t holder_dead_s
)
{
	if (definitions.empty() || !holder_dead_s || !request.character_id || !request.account_id || !request.token || request.force ||
	    holder.holder_id.empty() || !holder.epoch) return false;

	// Avoid acquiring any additional locks on ordinary zone-ins. A request
	// queued after this read waits for a later acquisition.
	auto exists = db.QueryDatabase(fmt::format(
		"SELECT 1 FROM hs_currency_adjustments WHERE character_id={} AND state='pending' LIMIT 1",
		request.character_id), false);
	if (!exists.Success()) return false;
	if (!exists.RowCount()) return true;

	if (!db.TransactionBeginStrict().Success()) return false;
	if (!Transactional(db) || !LockOwner(db, holder, request) || !ApplyPending(db, request.character_id, definitions)) {
		db.TransactionRollbackStrict();
		return false;
	}
	// Lock the holder only after all possibly blocking player work. Holding
	// its row during a wait would delay heartbeats for unrelated characters.
	auto live = db.QueryDatabase(fmt::format(
		"SELECT epoch FROM hs_holders WHERE holder_id=BINARY '{}' AND epoch={} "
		"AND heartbeat_at>NOW(3)-INTERVAL {} SECOND LOCK IN SHARE MODE",
		db.Escape(holder.holder_id), holder.epoch, holder_dead_s), false);
	if (!live.Success() || live.RowCount() != 1) {
		db.TransactionRollbackStrict();
		return false;
	}
	return db.TransactionCommitStrict().Success();
}

} // namespace hs::currency
