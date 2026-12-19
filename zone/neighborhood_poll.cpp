#include "zone/neighborhood_poll.h"

#include "common/rulesys.h"
#include "common/strings.h"
#include "zone/client.h"
#include "zone/zone.h"
#include "zone/zonedb.h"

#include <fmt/format.h>

#include <algorithm>
#include <cstring>
#include <ctime>
#include <set>
#include <string>
#include <vector>

#include "zone/zone_globals.h"

namespace {

constexpr uint32 kStatusUpcoming = 1;
constexpr uint32 kStatusOpen     = 2;
constexpr uint32 kStatusClosed   = 3;
constexpr uint32 kMaxChoices     = 512; // the client rejects more per poll
constexpr uint32 kMaxPolls       = 1024;

struct Choice {
	uint32      id{};
	uint32      order{};
	std::string text;
};

struct Poll {
	uint32              id{};
	uint32              type{};
	uint32              order{};
	std::string         question;
	uint32              start{};
	uint32              end{};
	uint32              status{};
	uint32              answer_limit{};
	std::string         location;
	bool                hide_results{};
	bool                listed{};
	std::vector<Choice> choices;
};

void PutU8(std::vector<uint8> &b, uint8 v) { b.push_back(v); }
void PutU16(std::vector<uint8> &b, uint16 v) { for (int i = 0; i < 2; ++i) b.push_back(uint8(v >> (8 * i))); }
void PutU32(std::vector<uint8> &b, uint32 v) { for (int i = 0; i < 4; ++i) b.push_back(uint8(v >> (8 * i))); }
void PutText(std::vector<uint8> &b, const std::string &s)
{
	PutU32(b, static_cast<uint32>(s.size()));
	b.insert(b.end(), s.begin(), s.end());
}

void Queue(Client *c, EmuOpcode op, const std::vector<uint8> &body)
{
	auto out = new EQApplicationPacket(op, static_cast<uint32>(body.size()));
	if (!body.empty()) {
		memcpy(out->pBuffer, body.data(), body.size());
	}
	c->QueuePacket(out);
	safe_delete(out);
}

std::string Col(MySQLRequestRow row, int i) { return row[i] ? std::string(row[i]) : std::string(); }
uint32 ColU32(MySQLRequestRow row, int i) { return Strings::ToUnsignedInt(Col(row, i)); }

// The neighborhood of the current zone/instance (0 = not a neighborhood zone).
uint32 CurrentNeighborhood()
{
	if (!zone) {
		return 0;
	}
	auto r = database.QueryDatabase(fmt::format(
		"SELECT `id` FROM `house_neighborhood` WHERE `zone` = '{}' AND `instance_id` = {} LIMIT 1",
		Strings::Escape(zone->GetShortName()), zone->GetInstanceID()));
	return (r.Success() && r.RowCount()) ? ColU32(r.begin(), 0) : 0;
}

// Status as the client should see it: an Open row outside its start/end window is not open.
uint32 EffectiveStatus(const Poll &p)
{
	const uint32 now = static_cast<uint32>(time(nullptr));
	if (p.status == kStatusOpen) {
		if (p.end && now >= p.end) {
			return kStatusClosed;
		}
		if (p.start && now < p.start) {
			return kStatusUpcoming;
		}
	}
	return p.status;
}

std::string PollWhere(uint32 hood, const std::string &extra = "")
{
	return fmt::format("(`neighborhood_id` = 0 OR `neighborhood_id` = {}){}", hood, extra);
}

// Polls that apply to a neighborhood, ordered, each with its choices. poll_id != 0 loads just that one.
std::vector<Poll> LoadPolls(uint32 hood, uint32 poll_id = 0)
{
	std::vector<Poll> polls;
	auto r = database.QueryDatabase(fmt::format(
		"SELECT `id`, `poll_type`, `sort_order`, `question`, `start_time`, `end_time`, `status`, `answer_limit`, "
		"`location`, `hide_results`, `listed` FROM `neighborhood_poll` WHERE {} "
		"AND `status` <> 0 ORDER BY `sort_order`, `id` LIMIT {}",
		PollWhere(hood, poll_id ? fmt::format(" AND `id` = {}", poll_id) : ""), kMaxPolls));
	if (!r.Success()) {
		return polls;
	}
	for (auto row = r.begin(); row != r.end(); ++row) {
		Poll p;
		p.id           = ColU32(row, 0);
		p.type         = ColU32(row, 1);
		p.order        = ColU32(row, 2);
		p.question     = Col(row, 3);
		p.start        = ColU32(row, 4);
		p.end          = ColU32(row, 5);
		p.status       = ColU32(row, 6);
		p.answer_limit = ColU32(row, 7);
		p.location     = Col(row, 8);
		p.hide_results = ColU32(row, 9) != 0;
		p.listed       = ColU32(row, 10) != 0;
		polls.push_back(std::move(p));
	}
	for (auto &p : polls) {
		auto cr = database.QueryDatabase(fmt::format(
			"SELECT `id`, `sort_order`, `text` FROM `neighborhood_poll_choice` WHERE `poll_id` = {} "
			"ORDER BY `sort_order`, `id` LIMIT {}", p.id, kMaxChoices));
		for (auto row = cr.begin(); cr.Success() && row != cr.end(); ++row) {
			p.choices.push_back({ColU32(row, 0), ColU32(row, 1), Col(row, 2)});
		}
	}
	return polls;
}

void WriteCatalogEntry(std::vector<uint8> &b, const Poll &p)
{
	PutU32(b, p.id);
	PutU32(b, p.type);
	PutU32(b, p.order);
	PutText(b, p.question);
	PutU32(b, p.start);
	PutU32(b, p.end);
	PutU32(b, EffectiveStatus(p));
	PutU32(b, 0); // server-independent flag
	PutU32(b, static_cast<uint32>(p.choices.size()));
	for (const auto &ch : p.choices) {
		PutU32(b, ch.id);
		PutU32(b, ch.order);
	}
	PutU32(b, p.answer_limit);
	PutText(b, p.location);
	PutU8(b, p.hide_results ? 1 : 0);
	PutU8(b, p.listed ? 1 : 0);
}

void QueueCatalog(Client *c, EmuOpcode op, const std::vector<Poll> &polls)
{
	std::vector<uint8> b;
	PutU16(b, static_cast<uint16>(polls.size()));
	for (const auto &p : polls) {
		WriteCatalogEntry(b, p);
	}
	Queue(c, op, b);
}

void AppendReceipts(std::vector<uint8> &b, uint16 &count, uint32 char_id, uint32 poll_id, uint32 hood)
{
	auto r = database.QueryDatabase(fmt::format(
		"SELECT v.`poll_id`, v.`choice_id` FROM `neighborhood_poll_vote` v "
		"JOIN `neighborhood_poll` p ON p.`id` = v.`poll_id` WHERE v.`character_id` = {} AND {}{}",
		char_id, "(p.`neighborhood_id` = 0 OR p.`neighborhood_id` = " + std::to_string(hood) + ")",
		poll_id ? fmt::format(" AND v.`poll_id` = {}", poll_id) : ""));
	for (auto row = r.begin(); r.Success() && row != r.end() && count < 4096; ++row) {
		PutU32(b, ColU32(row, 0));
		PutU32(b, char_id);
		PutU32(b, ColU32(row, 1));
		PutText(b, "");
		PutU8(b, 1);
		++count;
	}
}

} // namespace

bool NeighborhoodPoll::Enabled(Client *c)
{
	return c && RuleB(Housing, EnableNeighborhoodPolls);
}

void NeighborhoodPoll::SendEnabled(Client *c, bool enabled)
{
	if (!Enabled(c)) {
		return;
	}
	Queue(c, OP_NeighborhoodPollEnabled, {static_cast<uint8>(enabled ? 1 : 0)});
}

void NeighborhoodPoll::SendCatalog(Client *c, uint32 hood)
{
	if (!Enabled(c)) {
		return;
	}
	QueueCatalog(c, OP_NeighborhoodPollCatalog, LoadPolls(hood));
}

void NeighborhoodPoll::SendUpdate(Client *c, uint32 poll_id)
{
	if (!Enabled(c) || !poll_id) {
		return;
	}
	auto polls = LoadPolls(CurrentNeighborhood(), poll_id);
	if (polls.size() == 1) { // the client accepts at most one entry
		QueueCatalog(c, OP_NeighborhoodPollUpdate, polls);
	}
}

void NeighborhoodPoll::SendLabels(Client *c, uint32 hood)
{
	if (!Enabled(c)) {
		return;
	}
	std::vector<uint8> b;
	uint16 count = 0;
	std::vector<uint8> body;
	for (const auto &p : LoadPolls(hood)) {
		for (const auto &ch : p.choices) {
			if (count >= 4096) {
				break;
			}
			PutU32(body, ch.id);
			PutText(body, ch.text.substr(0, 512));
			++count;
		}
	}
	PutU16(b, count);
	b.insert(b.end(), body.begin(), body.end());
	Queue(c, OP_NeighborhoodPollLabels, b);
}

void NeighborhoodPoll::SendEligibility(Client *c, uint32 hood, bool may_vote)
{
	if (!Enabled(c)) {
		return;
	}
	auto polls = LoadPolls(hood);
	std::vector<uint8> b;
	PutU32(b, static_cast<uint32>(polls.size()));
	for (const auto &p : polls) {
		PutU32(b, p.id);
		PutU8(b, may_vote ? 1 : 0);
	}
	Queue(c, OP_NeighborhoodPollEligibility, b);
}

void NeighborhoodPoll::SendResults(Client *c, uint32 poll_id)
{
	if (!Enabled(c) || !poll_id) {
		return;
	}
	auto polls = LoadPolls(CurrentNeighborhood(), poll_id);
	if (polls.empty() || polls[0].hide_results) {
		return;
	}
	std::vector<uint8> b;
	PutU16(b, 1);
	PutU32(b, poll_id);
	PutU32(b, static_cast<uint32>(polls[0].choices.size()));
	for (const auto &ch : polls[0].choices) {
		uint32 votes = 0;
		auto r = database.QueryDatabase(fmt::format(
			"SELECT COUNT(*) FROM `neighborhood_poll_vote` WHERE `poll_id` = {} AND `choice_id` = {}", poll_id, ch.id));
		if (r.Success() && r.RowCount()) {
			votes = ColU32(r.begin(), 0);
		}
		PutU32(b, ch.id);
		PutText(b, ch.text.substr(0, 512));
		PutU32(b, votes);
		PutU32(b, 0); // extra result metadata
	}
	Queue(c, OP_NeighborhoodPollResults, b);
}

void NeighborhoodPoll::SendVoteReceipts(Client *c, uint32 hood)
{
	if (!Enabled(c)) {
		return;
	}
	std::vector<uint8> body;
	uint16 count = 0;
	AppendReceipts(body, count, c->CharacterID(), 0, hood);
	std::vector<uint8> b;
	PutU16(b, count);
	b.insert(b.end(), body.begin(), body.end());
	Queue(c, OP_NeighborhoodPollVoteReceipt, b); // required even when empty: it marks the votes as received
}

void NeighborhoodPoll::SendPollList(Client *c, uint32 selected_poll_id, const std::string &heading)
{
	if (!Enabled(c)) {
		return;
	}
	std::vector<uint8> b;
	PutU32(b, selected_poll_id);
	const std::string h = heading.substr(0, 1024);
	b.insert(b.end(), h.begin(), h.end());
	b.push_back(0);
	Queue(c, OP_NeighborhoodPollList, b);
}

void NeighborhoodPoll::OnZoneIn(Client *c)
{
	if (!Enabled(c)) {
		return;
	}
	const uint32 hood = CurrentNeighborhood();
	if (!hood) {
		SendEnabled(c, false);
		return;
	}
	SendEnabled(c, true);
	SendCatalog(c, hood);
	SendLabels(c, hood);
	SendEligibility(c, hood, true); // every visitor of a neighborhood zone may vote
	SendVoteReceipts(c, hood);
	for (const auto &p : LoadPolls(hood)) {
		if (!p.hide_results) {
			SendResults(c, p.id);
		}
	}
}

void NeighborhoodPoll::HandleVote(Client *c, const unsigned char *body, uint32 len)
{
	if (!Enabled(c)) {
		return;
	}
	// u32 poll, u32 response, u8 active, u32 n, n x u32: exactly 13 + 4n bytes.
	if (len < 13) {
		return;
	}
	uint32 poll_id = 0, response = 0, n = 0;
	memcpy(&poll_id, body, 4);
	memcpy(&response, body + 4, 4);
	const bool active = body[8] != 0;
	memcpy(&n, body + 9, 4);
	if (n > kMaxChoices || len != 13 + 4 * n) {
		return; // malformed: no reply, there is no poll we can name
	}

	const uint32 hood = CurrentNeighborhood();
	bool apply = false;
	bool hide  = true;
	if (hood) {
		auto polls = LoadPolls(hood, poll_id);
		if (polls.size() == 1) {
			const Poll &p = polls[0];
			hide          = p.hide_results;
			const bool choice_ok =
				std::any_of(p.choices.begin(), p.choices.end(), [&](const Choice &ch) { return ch.id == response; });
			apply = EffectiveStatus(p) == kStatusOpen && choice_ok;
			if (apply) {
				const uint32 cid = c->CharacterID();
				auto cur = database.QueryDatabase(fmt::format(
					"SELECT `choice_id` FROM `neighborhood_poll_vote` WHERE `poll_id` = {} AND `character_id` = {}",
					poll_id, cid));
				std::set<uint32> held;
				for (auto row = cur.begin(); cur.Success() && row != cur.end(); ++row) {
					held.insert(ColU32(row, 0));
				}
				if (active) {
					if (p.answer_limit < 2) {
						database.QueryDatabase(fmt::format(
							"DELETE FROM `neighborhood_poll_vote` WHERE `poll_id` = {} AND `character_id` = {}",
							poll_id, cid));
						held.clear();
					}
					if (!held.count(response) && p.answer_limit >= 2 && held.size() >= p.answer_limit) {
						apply = false; // over the answer limit
					}
					if (apply) {
						database.QueryDatabase(fmt::format(
							"INSERT IGNORE INTO `neighborhood_poll_vote` (`poll_id`, `choice_id`, `character_id`) "
							"VALUES ({}, {}, {})", poll_id, response, cid));
					}
				} else if (p.answer_limit > 1) { // a single-answer vote cannot be withdrawn
					database.QueryDatabase(fmt::format(
						"DELETE FROM `neighborhood_poll_vote` WHERE `poll_id` = {} AND `choice_id` = {} AND "
						"`character_id` = {}", poll_id, response, cid));
				}
			}
		}
	}

	// Always answer with the vote's actual state: the client holds the vote until this receipt arrives.
	bool holds = false;
	auto r = database.QueryDatabase(fmt::format(
		"SELECT 1 FROM `neighborhood_poll_vote` WHERE `poll_id` = {} AND `choice_id` = {} AND `character_id` = {} LIMIT 1",
		poll_id, response, c->CharacterID()));
	holds = r.Success() && r.RowCount() > 0;
	std::vector<uint8> b;
	PutU16(b, 1);
	PutU32(b, poll_id);
	PutU32(b, c->CharacterID());
	PutU32(b, response);
	PutText(b, "");
	PutU8(b, holds ? 1 : 0);
	Queue(c, OP_NeighborhoodPollVoteReceipt, b);

	if (apply && !hide) {
		SendResults(c, poll_id);
	}
}
