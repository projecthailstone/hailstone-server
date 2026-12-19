/*	EQEmu: EQEmulator

	Copyright (C) 2001-2026 EQEmu Development Team

	This program is free software; you can redistribute it and/or modify
	it under the terms of the GNU General Public License as published by
	the Free Software Foundation; either version 3 of the License, or
	(at your option) any later version.

	This program is distributed in the hope that it will be useful,
	but WITHOUT ANY WARRANTY; without even the implied warranty of
	MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
	GNU General Public License for more details.

	You should have received a copy of the GNU General Public License
	along with this program. If not, see <http://www.gnu.org/licenses/>.
*/
#include "hs-control/delivery.h"

#include "hs-control/api/api.h"
#include "hs-control/changesets.h"
#include "hs-control/workers.h"
#include "hs-control/world_link.h"

#include "common/content_changes.h"
#include "common/database.h"
#include "common/database/gtid_pos.h"
#include "common/eqemu_logsys.h"
#include "common/event/timer.h"

namespace hs::control {

namespace {

namespace cc    = hs::content::changes;
namespace proto = hs::control::protocol;

struct Read {
	bool                     ok = false;
	std::string              error;
	std::vector<cc::Pending> pending;
	std::string              gtid; // @@global.gtid_binlog_pos read after the pending sets (D5-13); "" when none
};

// The primary's binary log position (MariaDB GTIDs), "" when there is none or it cannot be read.
std::string BinlogPosition(Database& db)
{
	auto r = db.QueryDatabase(std::string("SELECT @@global.gtid_binlog_pos"));
	if (!r.Success() || r.RowCount() == 0) {
		return {};
	}
	auto& row = r.begin();
	return row[0] && hs::db::gtid::Valid(row[0]) ? hs::db::gtid::Merge("", row[0]) : std::string();
}

} // namespace

Delivery::Delivery(api::Services& services, bool hold) : m_services(services), m_hold(hold)
{
	if (m_hold) {
		LogWarning(
			"control.debug_hold_delivery is on: published change sets stay pending and world is not told (a test "
			"setting; restart hs-control without it to deliver them)"
		);
	}
	m_timer = std::make_unique<EQ::Timer>(60000, true, [this](EQ::Timer*) {
		if (!m_running) {
			Kick();
		}
	});
}

Delivery::~Delivery() = default;

void Delivery::Kick()
{
	if (m_hold) {
		return;
	}
	if (!m_services.world || !m_services.world->Connected()) {
		return; // world's hello kicks again
	}
	if (m_running) {
		m_again = true;
		return;
	}
	m_running = true;
	m_again   = false;
	Run();
}

void Delivery::Run()
{
	m_services.workers.Then<Read>(
		m_services.loop,
		[](WorkerContext& ctx) {
			Read r;
			if (!ctx.ContentReady()) {
				r.error = "no content database connection";
				return r;
			}
			r.ok = changesets::PendingSets(ctx.Content(), r.pending, r.error);
			if (r.ok && !r.pending.empty()) {
				// hot-patch-ops.md 12.7 (slice D5-13): a position read after the pending sets were read is at or after
				// their commits; zones reading content from a replica wait for it. Empty without a binary log.
				r.gtid = BinlogPosition(ctx.Content());
			}
			return r;
		},
		[this](Read r) {
			if (!r.ok) {
				LogWarning("Delivery of published change sets: {}", r.error);
				Done();
				return;
			}
			if (r.pending.empty()) {
				Done();
				return;
			}
			if (!m_services.world || !m_services.world->Connected()) {
				Done();
				return;
			}
			// the position on each pending set before the merge, so a merged request that would not fit with it is
			// split (MergePublished measures the request with its gtid)
			for (auto& pending : r.pending) {
				pending.effects.gtid = r.gtid;
			}
			const auto requests = cc::MergePending(r.pending);
			LogInfo(
				"Delivering [{}] published change sets to world in [{}] content.published requests", r.pending.size(),
				requests.size()
			);
			m_waiting = requests.size();
			for (const auto& p : requests) {
				auto fields = proto::PublishedJson(p);
				fields.erase("op");
				m_services.world->Request(proto::op::kContentPublished, fields, [this, p](WorldLink::Result res) {
					const bool ok = res.answered && res.status == proto::Status::Ok;
					if (!ok) {
						LogWarning(
							"Change sets {} not confirmed live by world ({}): retried at the next hello, publish or minute",
							proto::Dump(nlohmann::json(p.changesets)),
							res.answered ? res.body.value("message", std::string("refused")) : res.error
						);
					}
					else {
						LogInfo("World: {}", res.body.value("message", std::string()));
						// marked live before this request counts as answered: the next delivery (a kick that came
						// meanwhile) reads the pending sets only after the update committed, so it never sends these
						// again (a second reset_quest_timers would kill timers scripts restarted)
						std::vector<uint64_t> ids(p.changesets.begin(), p.changesets.end());
						m_services.workers.Then<bool>(
							m_services.loop,
							[ids](WorkerContext& ctx) {
								std::string error;
								if (!ctx.ContentReady() || !changesets::MarkLive(ctx.Content(), ids, error)) {
									LogError("Change sets delivered but not marked live: {}", error);
									return false;
								}
								return true;
							},
							[this, ids](bool marked) {
								if (marked) {
									api::PublishEvent(
										m_services, "changesets",
										nlohmann::json{{"action", "live"}, {"ids", ids}, {"live_state", "live"}}
									);
								}
								Answered();
							}
						);
						return;
					}
					Answered();
				});
			}
		}
	);
}

void Delivery::Answered()
{
	if (m_waiting && --m_waiting == 0) {
		Done();
	}
}

void Delivery::Done()
{
	m_running = false;
	if (m_again) {
		Kick();
	}
}

} // namespace hs::control
