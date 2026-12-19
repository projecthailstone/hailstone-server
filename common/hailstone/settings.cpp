#include "common/hailstone/settings.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>

namespace hs::settings {

bool ValidRequest(const uint8* data, size_t size)
{
	if (data == nullptr || size < 6) {
		return false;
	}
	uint32 magic = 0;
	std::memcpy(&magic, data, sizeof(magic));
	return magic == HAILSTONE_SETTINGS_MAGIC;
}

double BucketNumber(const std::string& value, double fallback)
{
	const auto blank = [](char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v'; };
	size_t b = 0;
	size_t e = value.size();
	while (b < e && blank(value[b])) {
		++b;
	}
	while (e > b && blank(value[e - 1])) {
		--e;
	}
	if (b == e) {
		return fallback;
	}
	const std::string text = value.substr(b, e - b);
	char* end = nullptr;
	const double v = std::strtod(text.c_str(), &end);
	if (end != text.c_str() + text.size() || !std::isfinite(v)) {
		return fallback;
	}
	return v;
}

bool Answers(double enabled)
{
	return enabled != 0;
}

bool OffersManagement(int status, std::optional<int> min_status)
{
	return status >= 1 && min_status && status >= *min_status;
}

uint32 Flags(bool group_vitals, bool management)
{
	return HAILSTONE_SETTINGS_STATUS
		| (management ? HAILSTONE_SETTINGS_MANAGEMENT : 0u)
		| (group_vitals ? HAILSTONE_SETTINGS_GROUP_VITALS : 0u);
}

uint16 ClampStatus(int status)
{
	return static_cast<uint16>(std::clamp(status, 0, 32767));
}

std::array<uint8, sizeof(HailstoneSettingsReply)> Encode(uint32 flags, uint16 account_status)
{
	HailstoneSettingsReply r{};
	r.magic          = HAILSTONE_SETTINGS_MAGIC;
	r.version        = HAILSTONE_SETTINGS_VERSION;
	r.flags          = flags;
	r.account_status = account_status;
	std::array<uint8, sizeof(HailstoneSettingsReply)> out{};
	std::memcpy(out.data(), &r, sizeof(r));
	return out;
}

std::array<uint8, sizeof(HailstoneSession)> EncodeSession(uint32 flags, uint16 account_status)
{
	HailstoneSession r{};
	r.magic          = HAILSTONE_SESSION_MAGIC;
	r.format         = HAILSTONE_SESSION_FORMAT;
	r.flags          = flags;
	r.account_status = account_status;
	std::array<uint8, sizeof(HailstoneSession)> out{};
	std::memcpy(out.data(), &r, sizeof(r));
	return out;
}

bool RequestWindow::Allow(uint32 now_ms)
{
	if (!started_ || now_ms - start_ms_ >= kWindowSeconds * 1000) {
		started_  = true;
		start_ms_ = now_ms;
		count_    = 0;
	}
	if (count_ <= kMaxRequests + 1) {
		++count_; // saturates two past the limit, so FirstOver() holds for the first refused request only
	}
	return count_ <= kMaxRequests;
}

} // namespace hs::settings
