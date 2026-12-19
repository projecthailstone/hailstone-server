#pragma once
// Character-select messages (docs/server/hailstone-native.md section 7, slice W5-4n): OP_HailstoneSelectMessage
// (0x1446, world to client), sent just before a stock OP_ZoneUnavail to a Hailstone client that negotiated
// HAILSTONE_CAP_SELECT_MESSAGE, so it shows the refusal's real reason at character select. A stock RoF2 client is
// never sent it and keeps the generic popup. World's sender is Client::SendHailstoneSelectMessage.
#include "common/hailstone_protocol.h"
#include "common/types.h"

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace hs::select_message {

// Whether world sends the message to a client whose negotiated caps (Client::GetHailstoneCaps: what it advertised,
// what world offered and what hs-control's release.caps kept) are `negotiated`.
bool Sends(uint32 negotiated);

// `text` cut to at most `max_bytes`, never inside a UTF-8 character (a cut lead byte and its continuation bytes go).
std::string_view Clip(std::string_view text, size_t max_bytes = HAILSTONE_SELECT_MESSAGE_MAX_TEXT);

// The packet's bytes: the 12-byte header (format 1) and the clipped text.
std::vector<uint8> Encode(uint16 reason, uint16 flags, std::string_view text);

struct Message {
	uint16      format = 0;
	uint16      reason = 0;
	uint16      flags  = 0;
	std::string text;
};

// The client's reading rules, here so the tests pin them: nullopt for a packet shorter than the header, another
// magic, format 0, or a text_length past the end; bytes after the text (a later format) are ignored.
std::optional<Message> Decode(const uint8* data, size_t size);

} // namespace hs::select_message
