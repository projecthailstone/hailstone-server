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
#include "hs-control/auth/totp.h"
#include "hs-control/auth/crypto.h"

#include "common/json/json.hpp"

#include "fmt/format.h"

#include <openssl/evp.h>
#include <openssl/hmac.h>

#include <cctype>

namespace hs::control::auth {

namespace {

constexpr const char* kBase32 = "ABCDEFGHIJKLMNOPQRSTUVWXYZ234567";

std::string UriEscape(std::string_view in)
{
	std::string out;
	for (unsigned char c : in) {
		if (std::isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') {
			out += static_cast<char>(c);
		}
		else {
			out += fmt::format("%{:02X}", c);
		}
	}
	return out;
}

} // namespace

std::string Base32Encode(std::string_view bytes)
{
	std::string out;
	uint32_t    buffer = 0;
	int         bits   = 0;
	for (unsigned char c : bytes) {
		buffer = (buffer << 8) | c;
		bits += 8;
		while (bits >= 5) {
			out += kBase32[(buffer >> (bits - 5)) & 31];
			bits -= 5;
		}
	}
	if (bits > 0) {
		out += kBase32[(buffer << (5 - bits)) & 31];
	}
	return out;
}

std::optional<std::string> Base32Decode(std::string_view text)
{
	std::string out;
	uint32_t    buffer = 0;
	int         bits   = 0;
	for (char ch : text) {
		if (ch == ' ' || ch == '=' || ch == '-') {
			continue;
		}
		const char c = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
		int        v;
		if (c >= 'A' && c <= 'Z') {
			v = c - 'A';
		}
		else if (c >= '2' && c <= '7') {
			v = c - '2' + 26;
		}
		else {
			return std::nullopt;
		}
		buffer = (buffer << 5) | static_cast<uint32_t>(v);
		bits += 5;
		if (bits >= 8) {
			out += static_cast<char>((buffer >> (bits - 8)) & 0xff);
			bits -= 8;
		}
	}
	return out;
}

std::string Hotp(std::string_view secret, uint64_t counter, int digits)
{
	unsigned char msg[8];
	for (int i = 7; i >= 0; --i) {
		msg[i] = static_cast<unsigned char>(counter & 0xff);
		counter >>= 8;
	}
	unsigned char mac[EVP_MAX_MD_SIZE];
	unsigned int  mac_len = 0;
	HMAC(EVP_sha1(), secret.data(), static_cast<int>(secret.size()), msg, sizeof(msg), mac, &mac_len);
	const int      offset = mac[mac_len - 1] & 0x0f;
	const uint32_t bin    = (static_cast<uint32_t>(mac[offset] & 0x7f) << 24) |
	                        (static_cast<uint32_t>(mac[offset + 1]) << 16) |
	                        (static_cast<uint32_t>(mac[offset + 2]) << 8) | static_cast<uint32_t>(mac[offset + 3]);
	uint32_t mod = 1;
	for (int i = 0; i < digits; ++i) {
		mod *= 10;
	}
	return fmt::format("{:0{}}", bin % mod, digits);
}

std::string TotpAt(std::string_view secret, int64_t unix_time, int digits)
{
	return Hotp(secret, static_cast<uint64_t>(unix_time / kTotpStepSeconds), digits);
}

std::optional<int64_t> TotpAccept(std::string_view secret, std::string_view code, int64_t now, int64_t last_step)
{
	if (code.size() != static_cast<size_t>(kTotpDigits)) {
		return std::nullopt;
	}
	for (char c : code) {
		if (c < '0' || c > '9') {
			return std::nullopt;
		}
	}
	const int64_t step = now / kTotpStepSeconds;
	for (int64_t s : {step - 1, step, step + 1}) {
		if (s <= last_step || s < 0) {
			continue;
		}
		if (ConstantTimeEqual(Hotp(secret, static_cast<uint64_t>(s)), code)) {
			return s;
		}
	}
	return std::nullopt;
}

std::string OtpauthUri(std::string_view issuer, std::string_view account, std::string_view secret)
{
	return fmt::format(
		"otpauth://totp/{}:{}?secret={}&issuer={}&algorithm=SHA1&digits={}&period={}", UriEscape(issuer),
		UriEscape(account), Base32Encode(secret), UriEscape(issuer), kTotpDigits, kTotpStepSeconds
	);
}

std::string NormaliseRecoveryCode(std::string_view code)
{
	std::string out;
	for (char ch : code) {
		if (ch == '-' || ch == ' ') {
			continue;
		}
		const char c = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
		if (!((c >= 'A' && c <= 'Z') || (c >= '2' && c <= '7'))) {
			return {};
		}
		out += c;
	}
	return out.size() == 20 ? out : std::string();
}

RecoveryCodes MakeRecoveryCodes()
{
	RecoveryCodes  codes;
	nlohmann::json hashes = nlohmann::json::array();
	for (int i = 0; i < 10; ++i) {
		const auto plain = Base32Encode(RandomBytes(13)).substr(0, 20); // 104 random bits, 100 kept
		codes.shown.push_back(fmt::format(
			"{}-{}-{}-{}", plain.substr(0, 5), plain.substr(5, 5), plain.substr(10, 5), plain.substr(15, 5)
		));
		hashes.push_back(Hex(Sha256(plain)));
	}
	codes.stored_json = hashes.dump();
	return codes;
}

std::optional<std::string> UseRecoveryCode(const std::string& stored_json, std::string_view code)
{
	const auto norm = NormaliseRecoveryCode(code);
	if (norm.empty() || stored_json.empty()) {
		return std::nullopt;
	}
	auto hashes = nlohmann::json::parse(stored_json, nullptr, false);
	if (!hashes.is_array()) {
		return std::nullopt;
	}
	const auto want = Hex(Sha256(norm));
	for (auto it = hashes.begin(); it != hashes.end(); ++it) {
		if (it->is_string() && ConstantTimeEqual(it->get<std::string>(), want)) {
			hashes.erase(it);
			return hashes.dump();
		}
	}
	return std::nullopt;
}

size_t RecoveryCodesLeft(const std::string& stored_json)
{
	if (stored_json.empty()) {
		return 0;
	}
	auto hashes = nlohmann::json::parse(stored_json, nullptr, false);
	return hashes.is_array() ? hashes.size() : 0;
}

} // namespace hs::control::auth
