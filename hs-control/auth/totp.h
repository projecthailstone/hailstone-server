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

// TOTP (RFC 6238: HMAC-SHA1, 30 s steps, 6 digits, one step either side) and recovery codes
// (docs/server/management.md, "Login"). A code is accepted only when its step is above the account's last
// accepted step, so each code works once.

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace hs::control::auth {

constexpr int     kTotpDigits     = 6;
constexpr int64_t kTotpStepSeconds = 30;
constexpr size_t  kTotpSecretBytes = 20;

// RFC 4648 base32, upper case, no padding. Decode accepts lower case, spaces and '=' padding.
std::string Base32Encode(std::string_view bytes);
std::optional<std::string> Base32Decode(std::string_view text);

// RFC 4226 HOTP with `digits` digits.
std::string Hotp(std::string_view secret, uint64_t counter, int digits = kTotpDigits);
std::string TotpAt(std::string_view secret, int64_t unix_time, int digits = kTotpDigits);

// The step the code matches (now's step, one before or one after), when that step is above `last_step`.
std::optional<int64_t> TotpAccept(std::string_view secret, std::string_view code, int64_t now, int64_t last_step);

// otpauth://totp/<issuer>:<account>?secret=...&issuer=...&algorithm=SHA1&digits=6&period=30
std::string OtpauthUri(std::string_view issuer, std::string_view account, std::string_view secret);

// Ten one-time codes of 20 base32 characters (100 bits), shown as XXXXX-XXXXX-XXXXX-XXXXX. Stored as a JSON array
// of the SHA-256 hashes (hex) of the normalised codes.
struct RecoveryCodes {
	std::vector<std::string> shown;
	std::string              stored_json;
};
RecoveryCodes MakeRecoveryCodes();

// Upper case, '-' and spaces removed; "" when it is not 20 base32 characters.
std::string NormaliseRecoveryCode(std::string_view code);

// When `code` is one of the stored codes: the stored JSON without it. Otherwise nullopt.
std::optional<std::string> UseRecoveryCode(const std::string& stored_json, std::string_view code);

size_t RecoveryCodesLeft(const std::string& stored_json);

} // namespace hs::control::auth
