#include "common/hailstone/select_message.h"

#include <cstring>

namespace hs::select_message {

bool Sends(uint32 negotiated)
{
	return (negotiated & HAILSTONE_CAP_SELECT_MESSAGE) != 0;
}

std::string_view Clip(std::string_view text, size_t max_bytes)
{
	if (text.size() <= max_bytes) {
		return text;
	}
	size_t end = max_bytes;
	// back off over continuation bytes (10xxxxxx) to the lead byte of the character the cut is in, and drop it too
	while (end > 0 && (static_cast<uint8>(text[end]) & 0xC0) == 0x80) {
		--end;
	}
	return text.substr(0, end);
}

std::vector<uint8> Encode(uint16 reason, uint16 flags, std::string_view text)
{
	const auto body = Clip(text);

	HailstoneSelectMessageHeader h{};
	h.magic       = HAILSTONE_SELECT_MESSAGE_MAGIC;
	h.format      = HAILSTONE_SELECT_MESSAGE_FORMAT;
	h.reason      = reason;
	h.flags       = flags;
	h.text_length = static_cast<uint16>(body.size());

	std::vector<uint8> out(sizeof(h) + body.size());
	memcpy(out.data(), &h, sizeof(h));
	if (!body.empty()) {
		memcpy(out.data() + sizeof(h), body.data(), body.size());
	}
	return out;
}

std::optional<Message> Decode(const uint8* data, size_t size)
{
	if (!data || size < sizeof(HailstoneSelectMessageHeader)) {
		return std::nullopt;
	}
	HailstoneSelectMessageHeader h{};
	memcpy(&h, data, sizeof(h));
	if (h.magic != HAILSTONE_SELECT_MESSAGE_MAGIC || h.format == 0 || h.text_length > size - sizeof(h)) {
		return std::nullopt;
	}
	Message m;
	m.format = h.format;
	m.reason = h.reason;
	m.flags  = h.flags;
	m.text.assign(reinterpret_cast<const char*>(data + sizeof(h)), h.text_length);
	return m;
}

} // namespace hs::select_message
