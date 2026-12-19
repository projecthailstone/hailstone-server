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

// The content feed, world side (docs/server/content-feed.md). World owns the feed (common/content_feed.h): it
// applies changes (on its apply worker, common/content_apply.h), tells the zones, and answers requests, its own
// clients' and the ones zones pass on.

#include "common/content_apply.h"
#include "common/hailstone/client_policy.h"
#include "common/types.h"

#include <functional>
#include <memory>
#include <string>

class ServerPacket;
class ZoneServer;

namespace WorldContentFeed {

// The answer to a request, on world's main thread: the result line (also logged).
using Reply = std::function<void(const std::string& text)>;

// The apply at boot, on this thread (content-registry.md 8.1: "the apply at boot calls the same function inline"),
// on the apply worker's own connection, waiting up to hs::content::kBootLockSeconds for the publish lock. When the
// lock stays held (a publish), it adopts the journal instead. Logs the result and returns it as one line. Opens the
// worker's connection; Start() then runs later applies on its thread.
std::string Apply(bool at_boot);

// The boot (content-registry.md 7.4, slice R3c): Apply(true), then world maps the registry's segments the served
// version plays by. False, with the reason, when there are none (the tables hold changes that fail validation and
// no segments of the journal's version exist for this build): world must not start.
bool Boot(std::string& error);

// Starts the apply worker's thread (after the boot apply). Without it, requests run on the main thread.
void Start();
// Stops it (world shutdown); a job that is running finishes first.
void Stop();

// Queues an apply (#content apply, the console): reads, validates and journals on the worker, then the feed takes
// the result on the main thread, world reloads its own copies and tells every zone. kind is Apply, Check or
// CheckAll. Refused at once when another apply is running, or (publish lock) when content is being published.
void RequestApply(hs::content::ApplyKind kind, const std::string& who, const std::string& note, Reply reply);

// What an apply came to, for callers that need more than the line (hs-control's content.apply, management.md M3).
struct Result {
	bool        ok      = false;
	bool        changed = false; // the served version moved (an apply, or a catch-up to a journal ahead of world)
	bool        written = false; // this apply wrote a version, and the audit sink wrote its row in that transaction
	bool        busy    = false; // refused before it ran: another apply, or content being published
	std::string message;
	uint64      set_id  = 0;     // what the feed serves afterwards
	uint32      version = 0;
};
using ResultReply = std::function<void(const Result& result)>;
// As RequestApply, with the actor the audit row names (hs-control's admin).
void RequestApply(
	hs::content::ApplyKind         kind,
	const std::string&             who,
	const std::string&             note,
	const hs::content::AuditActor& actor,
	ResultReply                    reply
);

// What a request carries beyond its kind (slice R6): the version a rollback goes back to, a selective apply's keys.
struct Extra {
	uint32                 target_version = 0;
	hs::content::Selection only;
};
// As RequestApply with an actor, with the extras.
void RequestApply(
	hs::content::ApplyKind         kind,
	const std::string&             who,
	const std::string&             note,
	const hs::content::AuditActor& actor,
	const Extra&                   extra,
	ResultReply                    reply
);

// #content history <domain> <key>: the versions at which the row changed (content-registry.md 4), read from the
// content database on this thread (a few rows).
std::string HistoryText(uint8 domain, const std::string& key);

// The #content status text: the feed's status, the domain handlers', an apply running, the rule.
std::string StatusText();
// An apply job is queued or running.
bool Applying();

// Called on the main thread whenever the served set or version moves: `by` is "boot", "gm" (a GM or the console),
// or "control" (hs-control's content.apply, or an adopt of its publish). world_control_link sends feed.version.
using VersionListener = std::function<void(uint64 set_id, uint32 version, const std::string& by)>;
void SetVersionListener(VersionListener listener);

// Adopts the version another process journaled (hs-control's publish, management.md content.published): RunApply
// kind adopt on the worker, then the same main-thread steps as an apply. Nothing when the journal is not ahead.
void AdoptJournal(Reply reply = {});
// The same, answered with the whole result (hs-control's content.published, management.md slice M4a). `who` names
// the asker in the logs; an adopt writes no audit row (whoever journaled the version wrote its own).
void AdoptJournal(const std::string& who, ResultReply reply);

// Hands finished applies to the feed, and sends the version again to zones that have not taken it
// (Content:ZoneAckSeconds). Call from world's main loop.
void Process();

// Whether world offers the feed to clients: the rule World:ContentFeed, and a version to serve.
bool On();

// The server keys of the policy (hailstone-native.md "Server enforcement", slice N8b) from the served domain-24 row:
// the feed's state after every apply, adopt or Restore. A withheld or missing row gives the defaults (no
// min_build, fast camp on). Logged when it changes.
hs::policy::ServerPolicy ServerPolicy();

// Tells one zone server the feed's set and version and the registry's segments, with nothing to reload (a zone that
// just connected); it answers ServerOP_HailstoneContentTaken.
void SendVersion(ZoneServer *zone);

// ServerOP_HailstoneContentApply, ServerOP_HailstoneContentRequest and ServerOP_HailstoneContentTaken from a zone.
void HandleZoneApply(ZoneServer *zone, ServerPacket *pack);
void HandleZoneRequest(ZoneServer *zone, ServerPacket *pack);
void HandleZoneTaken(ZoneServer *zone, ServerPacket *pack);

} // namespace WorldContentFeed
