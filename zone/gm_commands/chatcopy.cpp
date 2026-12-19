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
#include "zone/client.h"
#include "zone/entity.h"

#include "zone/zone_globals.h"

// #chatcopy [name] [off]: ask a RoF2 player in this zone for copies of his chat (zone/chat_copy.cpp).
// Without a name, the target. A GM can only copy players of lower status.
void command_chatcopy(Client *c, const Seperator *sep)
{
	Client     *t   = nullptr;
	bool        off = false;
	std::string name;

	for (int i = 1; i <= sep->argnum; ++i) {
		if (Strings::EqualFold(sep->arg[i], "off")) {
			off = true;
		} else if (name.empty()) {
			name = sep->arg[i];
		}
	}

	if (!name.empty()) {
		t = entity_list.GetClientByName(name.c_str());
	} else if (c->GetTarget() && c->GetTarget()->IsClient()) {
		t = c->GetTarget()->CastToClient();
	}

	if (!t || t == c) {
		c->Message(Chat::White, "Usage: #chatcopy [Name] [off] - Copy a player's chat in this zone to you (or target a player).");
		return;
	}

	if (t->Admin() >= c->Admin()) {
		c->Message(Chat::Red, "You can only copy the chat of players of lower status.");
		return;
	}

	if (off) {
		t->StopChatCopy();
		c->Message(Chat::White, fmt::format("Chat copy of {} stopped.", t->GetCleanName()).c_str());
		return;
	}

	if (!t->StartChatCopy(c)) {
		c->Message(Chat::Red, "The chat copy request could not be sent.");
		return;
	}

	c->Message(
		Chat::White,
		fmt::format(
			"Chat copy requested from {}; the copies start if the player allows it.",
			t->GetCleanName()
		).c_str()
	);
}
