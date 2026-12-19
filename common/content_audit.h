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
#pragma once

// common/hs_audit plugged into the registry's audit sink (docs/server/management.md "The audit log", slice M3;
// content-registry.md 8.1 "Audit hook"). RunApply calls the sink on the thread it runs on (world's apply worker),
// inside the journal transaction, for the audited kinds (apply, boot, undo, rollback, import-apply) when a version is
// written; the row is one action row:
//
//   action        content.apply | content.boot | content.undo | content.rollback | content.import
//   source        the actor's (hs-control's content.apply: web or cli); else system for boot, world otherwise
//   admin_*       the actor's; for a GM: account id, "account (character)" and "status N"
//   target        content, {"set":"<16 hex>"}
//   content_version the version written
//   after         {"set","version","from_version","added","changed","removed","domains":[..],
//                  "keys":[[domain,"key"],..],"keys_total":N}  (keys cut at kAuditKeysMax)
//   message       "Content version N (apply) by WHO: NOTE; A added, C changed, R removed"
//
// The per-key before and after belong to hs_content_history (R6), linked by content_version. A sink that cannot
// write fails the apply, so a version is never committed without its row.

#include "common/content_apply.h"
#include "common/hs_audit.h"

namespace hs::content {

constexpr size_t kAuditKeysMax = 2000;

// The audit row of one written version (pure; tested in tests/hs_control_protocol_test.h).
hs::audit::Entry AuditEntryFor(const AppliedVersion& version);

// The audit row of a GM's quest reload that world passed on (#reload quest, #rq; management.md "The audit log"):
// action quests.reload, the actor's source and names (world, "account (character)", "status N"), target zones with
// `zones` ("*" or the zone's short name as JSON), message "quests reloaded[ (timers reset)] in ZONES by WHO".
hs::audit::Entry QuestReloadAuditEntry(const AuditActor& actor, const std::string& zones, bool reset_timers);

// The sink that writes it with hs::audit::Write on the apply's own connection (inside its transaction). The table
// must exist before the first apply (hs::audit::EnsureTable is DDL, which would commit the journal's transaction):
// world makes it at boot.
AuditSink HsAuditSink();

} // namespace hs::content
