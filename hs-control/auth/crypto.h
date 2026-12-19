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

// Small crypto helpers for hs-control's accounts (docs/server/management.md, "Admin accounts and auth"): random
// bytes, base64url, hex, SHA-256 and the secretbox that seals TOTP secrets under the key file. libsodium underneath.

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace hs::control::auth {

using SecretKey = std::array<uint8_t, 32>;

// sodium_init once (thread safe); false when libsodium cannot start.
bool CryptoReady();

std::string RandomBytes(size_t n);

// base64url without padding (32 bytes -> 43 characters).
std::string Base64Url(std::string_view bytes);

std::string Hex(std::string_view bytes); // lower case
std::optional<std::string> Unhex(std::string_view hex);

// SHA-256, 32 raw bytes.
std::string Sha256(std::string_view data);

bool ConstantTimeEqual(std::string_view a, std::string_view b);

// crypto_secretbox_easy with a random nonce: nonce || box. Open gives nullopt when the box was changed or the key is
// another.
std::string Seal(const SecretKey& key, std::string_view plain);
std::optional<std::string> Open(const SecretKey& key, std::string_view sealed);

// Reads the 32-byte key file, or creates it (mode 0600, parent folders made) when it does not exist. A file of
// another size is an error (never overwritten: it would make every sealed TOTP secret unreadable).
bool LoadOrCreateKey(const std::string& path, SecretKey& key, std::string& error);

} // namespace hs::control::auth
