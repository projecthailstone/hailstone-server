/*
	GM chat copy for RoF2 clients (Hailstone parity, group find-misc).

	  #chatcopy [name|target] [off]
	    -> 0x1ba8 ChatCopyRequest (Z->C) to the player: {char[64] the player's name, NUL the GM's name}.
	       The player's client asks its user whether to allow it (client src/net/game_connection_social.cpp:727).
	    -> 0x5a94 ChatCopyCancel (Z->C) with "off": {NUL the player's name}.
	  0x225b ChatCopyLine (C->Z): {char[64] recipient, char[64] original target, char[64] original sender,
	       u32 channel, NUL text, 4 zero bytes} (client src/net/social_packets.cpp:1059). The client sends
	       one for each of the player's own outgoing lines (game_connection_social.cpp:718, sender = the
	       player) and for each channel line the player receives (game_connection_social.cpp:1195, sender =
	       the other speaker). A line whose sender is not the player is labelled as received, with the
	       sender marked as the client's claim. The server relays it to the GM who asked, in any zone, while
	       that GM keeps the status he had when asking (checked here, and by the GM's zone on delivery).

	The copy lasts until the player leaves the zone (the client drops it then and so does this Client
	object), the GM turns it off, or the player answers /chatcopy off.
*/
#include "common/eq_packet.h"
#include "common/strings.h"
#include "zone/client.h"
#include "zone/entity.h"
#include "zone/worldserver.h"

#include <fmt/format.h>

#include <cstring>
#include <string>

#include "zone/zone_globals.h"

namespace {

constexpr size_t kNameField = 64;
constexpr size_t kMaxText   = 2048;

// The channels the client copies (client src/net/game_connection_social.cpp:752).
const char *ChannelName(uint32 channel)
{
	switch (channel) {
		case 0: return "Guild";
		case 2: return "Group";
		case 3: return "Shout";
		case 4: return "Auction";
		case 5: return "OOC";
		case 7: return "Tell";
		case 8: return "Say";
		case 14: return "Channel 14";
		case 15: return "Raid";
		case 17: return "Channel 17";
		case 21: return "Fellowship";
		case 22: return "Emote";
		default: return nullptr;
	}
}

std::string FixedName(const unsigned char *p)
{
	return std::string(reinterpret_cast<const char *>(p), strnlen(reinterpret_cast<const char *>(p), kNameField - 1));
}

} // namespace

// 0x1ba8 ChatCopyRequest (Z->C), client src/net/social_packets.cpp:1030: 66..128 bytes.
bool Client::StartChatCopy(Client *gm)
{
	if (!gm || gm == this) {
		return false;
	}

	const std::string recipient = gm->GetName();
	const std::string self      = GetName();
	if (recipient.empty() || recipient.size() >= kNameField || self.empty() || self.size() >= kNameField) {
		return false;
	}

	m_chat_copy_recipient = recipient;
	m_chat_copy_status    = gm->Admin();

	EQApplicationPacket outapp(OP_ChatCopyRequest, static_cast<uint32>(kNameField + recipient.size() + 1));
	memset(outapp.pBuffer, 0, outapp.size);
	memcpy(outapp.pBuffer, self.c_str(), self.size());
	memcpy(outapp.pBuffer + kNameField, recipient.c_str(), recipient.size());
	QueuePacket(&outapp);
	return true;
}

// 0x5a94 ChatCopyCancel (Z->C), client src/net/social_packets.cpp:1030: the player's name, 2..64 bytes.
void Client::StopChatCopy()
{
	m_chat_copy_recipient.clear();
	m_chat_copy_status = 0;

	const std::string self = GetName();
	if (self.empty() || self.size() >= kNameField) {
		return;
	}

	EQApplicationPacket outapp(OP_ChatCopyCancel, static_cast<uint32>(self.size() + 1));
	memcpy(outapp.pBuffer, self.c_str(), self.size() + 1);
	QueuePacket(&outapp);
}

// 0x225b ChatCopyLine (C->Z).
void Client::Handle_OP_ChatCopyLine(const EQApplicationPacket *app)
{
	constexpr size_t kFixed = kNameField * 3 + sizeof(uint32);
	if (app->size < kFixed + 1 + 4 || app->size > kFixed + kMaxText + 1 + 4) {
		LogError("OP_ChatCopyLine: bad size [{}]", app->size);
		return;
	}

	// Only while a GM asked for this player's chat, and only to that GM.
	if (m_chat_copy_recipient.empty()) {
		return;
	}

	const std::string recipient = FixedName(app->pBuffer);
	if (!Strings::EqualFold(recipient, m_chat_copy_recipient)) {
		return;
	}

	const std::string target = FixedName(app->pBuffer + kNameField);
	const std::string sender = FixedName(app->pBuffer + kNameField * 2);
	uint32            channel = 0;
	memcpy(&channel, app->pBuffer + kNameField * 3, sizeof(channel));
	const char *channel_name = ChannelName(channel);
	if (!channel_name) {
		return;
	}

	const auto *text_start = reinterpret_cast<const char *>(app->pBuffer + kFixed);
	const size_t text_room = app->size - kFixed;
	const size_t text_len  = strnlen(text_start, text_room);
	if (text_len == 0 || text_len == text_room) {
		return;
	}
	std::string text(text_start, text_len);

	// An outgoing line (no sender, or this player's name) is the player's own. Anything else is a line the
	// player received: the sender is only what the player's client says it was, so the GM is told so.
	const bool outgoing = sender.empty() || Strings::EqualFold(sender, GetName()) ||
		Strings::EqualFold(sender, GetCleanName());
	std::string line;
	if (outgoing) {
		line = target.empty() ?
			fmt::format("[Chat copy] {} ({}): {}", GetCleanName(), channel_name, text) :
			fmt::format("[Chat copy] {} -> {} ({}): {}", GetCleanName(), target, channel_name, text);
	}
	else {
		line = fmt::format(
			"[Chat copy] {} received ({}) from {} (sender as reported by {}'s client): {}",
			GetCleanName(),
			channel_name,
			sender,
			GetCleanName(),
			text
		);
	}

	Client *gm = entity_list.GetClientByName(m_chat_copy_recipient.c_str());
	if (gm) {
		if (gm->Admin() >= m_chat_copy_status) {
			gm->Message(Chat::Yellow, "%s", line.c_str());
		}
		return;
	}

	// In another zone: the GM's zone shows it as is and only while his status is still at least
	// m_chat_copy_status (zone/worldserver.cpp, ServerOP_EmoteMessage). That zone splits the text into
	// lines at '^', which would let the player forge a second "[Chat copy]" line, so '^' goes out as '-'.
	worldserver.SendEmoteMessage(
		m_chat_copy_recipient.c_str(),
		0,
		m_chat_copy_status,
		Chat::Yellow,
		"%s",
		Strings::Replace(line, "^", "-").c_str()
	);
}
