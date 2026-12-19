#pragma once

// The native answer to Hailstone's settings request (docs/server/hailstone-native.md section 4), which
// hailstone.lua gave before: OP_HailstoneSettingsRequest 0x1432 {u32 'NMSP'; u16 1} is answered with
// OP_HailstoneSettings 0x1433 (HailstoneSettingsReply, common/hailstone_protocol.h). The zone handler is
// Client::Handle_OP_HailstoneSettingsRequest; what it decides is here, so it is tested without a zone.

#include "common/hailstone_protocol.h"
#include "common/types.h"

#include <array>
#include <cstddef>
#include <optional>
#include <string>

namespace hs::settings {

constexpr uint32 kMaxRequests   = 5;     // answered per character in a window, as the script did
constexpr uint32 kWindowSeconds = 10;

// A request the zone answers: at least 6 bytes, starting with the magic. The version is not checked (the script
// did not either); a later request version still gets the version-1 answer.
bool ValidRequest(const uint8* data, size_t size);

// hailstone.lua's operator switch hailstone:enabled (a data bucket, read as the script reads it, at most every
// kSwitchesRefreshSeconds): 0 turns Hailstone's settings answer off, as the script's send_settings. With no 0x1433
// (or, for a client with capability bit 1, no 0x1442) the client does not start asking for quest NPCs and zone
// links. N8c removed the script's other two switches (hailstone:server_management, hailstone:client_files): the
// policy's [management] min_status decides bit 1 instead.
constexpr uint32 kSwitchesRefreshSeconds = 10;
constexpr double kEnabledDefault         = 1;

// A bucket's value as the script's tonumber() reads it: the number, or `fallback` when the value is empty or not a
// finite number (surrounding blanks allowed).
double BucketNumber(const std::string& value, double fallback);

// Whether the settings answer (0x1433) and the session message (0x1442) are sent: not when hailstone:enabled is 0.
bool Answers(double enabled);

// Bit 1 (Server Management offered, slice N8c): an account status of at least 1 and at least the policy's
// [management] min_status (hs::management::MinStatus: 200 when the key is not set; nullopt, never offered, when its
// value is unreadable). The window's requests are authorized again on every open and save (hs-control), so this only
// decides whether the client shows the window.
bool OffersManagement(int status, std::optional<int> min_status);

// The reply's flags: the status bit always, bit 1 with `management`, the vitals bit when World:HailstoneGroupVitals
// is on.
uint32 Flags(bool group_vitals, bool management = false);

// An account status (Client::Admin()) as the reply carries it: clamped to 0 to 32767.
uint16 ClampStatus(int status);

// The 12 bytes of the reply.
std::array<uint8, sizeof(HailstoneSettingsReply)> Encode(uint32 flags, uint16 account_status);

// The 16 bytes of OP_HailstoneSession (0x1442), the same flags and status for a client with HAILSTONE_CAP_POLICY.
std::array<uint8, sizeof(HailstoneSession)> EncodeSession(uint32 flags, uint16 account_status);

// Requests counted in a fixed window, the script's limiter: the window starts at the first request after the last
// one expired. Allow() counts the request and says whether it is answered; FirstOver() is true for the first request
// refused in a window, so a flood is logged once.
class RequestWindow {
public:
	bool Allow(uint32 now_ms);
	bool FirstOver() const { return count_ == kMaxRequests + 1; }

private:
	bool   started_ = false;
	uint32 start_ms_ = 0;
	uint32 count_ = 0;
};

} // namespace hs::settings
