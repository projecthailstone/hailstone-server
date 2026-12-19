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
#include "common/content_history.h"
#include "common/servertalk.h"
#include "common/strings.h"
#include "zone/client.h"
#include "zone/zone_content_feed.h"

// #content: the content feed (docs/server/content-feed.md). Edits to the content tables reach players when they
// are applied; world does the work and answers in a message.
void command_content(Client *c, const Seperator *sep)
{
	const std::string sub = Strings::ToLower(sep->arg[1]);

	if (sub == "apply" && Strings::ToLower(sep->arg[2]) == "only") {
		// content-registry.md 4 (selective apply): only these keys move; other edits stay unapplied
		hs::content::Selection only;
		std::string            note;
		std::string            error;
		if (!hs::content::ParseSelection(sep->argplus[3], only, note, error)) {
			c->Message(Chat::White, fmt::format("#content apply only: {}", error).c_str());
			return;
		}
		const auto text = only.Text();
		if (text.size() >= sizeof(ServerHailstoneContentApply_Struct::only)) {
			c->Message(Chat::White, "#content apply only: the selection is too long; apply it in parts");
			return;
		}
		c->Message(Chat::White, fmt::format("Applying {}; world answers when it is done.", text).c_str());
		ZoneContentFeed::RequestApply(c, HAILSTONE_CONTENT_ACTION_APPLY, note, 0, 0, "", text);
		return;
	}
	if (sub == "apply") {
		c->Message(Chat::White, "Applying content changes; world answers when it is done.");
		ZoneContentFeed::RequestApply(c, HAILSTONE_CONTENT_ACTION_APPLY, sep->argplus[2]);
		return;
	}
	if (sub == "undo") {
		// content-registry.md 11: the last version taken back, as a new version
		c->Message(Chat::White, "Undoing the last content version; world answers when it is done.");
		ZoneContentFeed::RequestApply(c, HAILSTONE_CONTENT_ACTION_UNDO, sep->argplus[2]);
		return;
	}
	if (sub == "rollback") {
		if (!sep->IsNumber(2) || Strings::ToUnsignedInt(sep->arg[2]) == 0) {
			c->Message(Chat::White, "Usage: #content rollback <version> [note]");
			return;
		}
		const auto version = Strings::ToUnsignedInt(sep->arg[2]);
		c->Message(Chat::White, fmt::format("Rolling content back to version {}; world answers when it is done.", version).c_str());
		ZoneContentFeed::RequestApply(c, HAILSTONE_CONTENT_ACTION_ROLLBACK, sep->argplus[3], version);
		return;
	}
	if (sub == "history") {
		uint8 domain = 0;
		const std::string key = sep->arg[3];
		if (!hs::content::ParseDomain(sep->arg[2], domain) || key.empty()) {
			c->Message(Chat::White, "Usage: #content history <domain> <key> - for example #content history 16 1001 (items) or #content history spells 3");
			return;
		}
		ZoneContentFeed::RequestApply(c, HAILSTONE_CONTENT_ACTION_HISTORY, "", 0, domain, key);
		return;
	}
	if (sub == "check" && Strings::ToLower(sep->arg[2]) == "only") {
		hs::content::Selection only;
		std::string            note;
		std::string            error;
		if (!hs::content::ParseSelection(sep->argplus[3], only, note, error)) {
			c->Message(Chat::White, fmt::format("#content check only: {}", error).c_str());
			return;
		}
		const auto text = only.Text();
		if (text.size() >= sizeof(ServerHailstoneContentApply_Struct::only)) {
			c->Message(Chat::White, "#content check only: the selection is too long");
			return;
		}
		c->Message(Chat::White, fmt::format("Checking {}; world answers when it is done.", text).c_str());
		ZoneContentFeed::RequestApply(c, HAILSTONE_CONTENT_ACTION_CHECK, "", 0, 0, "", text);
		return;
	}
	if (sub == "check") {
		// content-registry.md 6: validates what an apply would take, items and spells included; writes nothing
		const bool all = Strings::ToLower(sep->arg[2]) == "all";
		c->Message(
			Chat::White,
			all ? "Checking every content row (this reads the whole items table); world answers when it is done."
			    : "Checking content changes; world answers when it is done."
		);
		ZoneContentFeed::RequestApply(c, all ? HAILSTONE_CONTENT_ACTION_CHECK_ALL : HAILSTONE_CONTENT_ACTION_CHECK);
		return;
	}
	if (sub == "status") {
		ZoneContentFeed::RequestApply(c, HAILSTONE_CONTENT_ACTION_STATUS);
		return;
	}

	c->Message(Chat::White, "Usage: #content apply [note] - Validate and apply edits to the content tables (db_str, spells_new, base_data, skill_caps, zone, quest data drafts and the other content domains); players get them at once");
	c->Message(Chat::White, "Usage: #content apply only <domain>:<key>[,<key>...] [...] [note] - Apply only these rows (<domain>:* for a whole domain); other edits stay unapplied. Domains by number or name: 2 or spell, 16 or item, 22 or quest");
	c->Message(Chat::White, "Usage: #content check - Validate the edits an apply would take (items, spells and quest data included) and list the problems; writes nothing");
	c->Message(Chat::White, "Usage: #content check all - The same, and also list every unchanged row that breaks a strict rule (warnings)");
	c->Message(Chat::White, "Usage: #content check only <domain>:<key>[,<key>...] [...] - Check what #content apply only would take");
	c->Message(Chat::White, "Usage: #content status - Show the content set, its version, the row counts and quest data drift");
	c->Message(Chat::White, "Usage: #content undo [note] - Put the content back as it was before the last version (a new version; refused while the tables hold unapplied edits)");
	c->Message(Chat::White, "Usage: #content rollback <version> [note] - Put the content back as it was at that version (a new version), within Content:HistoryDays");
	c->Message(Chat::White, "Usage: #content history <domain> <key> - The versions at which that row changed, who applied them and their notes");
}
