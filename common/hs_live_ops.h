#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <charconv>

namespace hs::live {

struct Target {
	uint32_t character, zone, instance, server;
	uint64_t session;

	bool Matches(const Target& current) const
	{
		return character && server && zone && session && character == current.character &&
			zone == current.zone && instance == current.instance && server == current.server &&
			session == current.session;
	}
};

inline bool Number(std::string_view text, uint32_t& value)
{
	if (text.empty()) return false;
	const auto end = text.data() + text.size();
	auto parsed = std::from_chars(text.data(), end, value);
	return parsed.ec == std::errc{} && parsed.ptr == end;
}

inline bool Filter(std::string_view text)
{
	return text.size() <= 64 && text.find_first_not_of(
		"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789.-_: ") == std::string_view::npos;
}

} // namespace hs::live
