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
#include "hs-control/auth/crypto.h"

#include "fmt/format.h"
#include "sodium.h"

#include <filesystem>
#include <fstream>
#include <system_error>

#ifndef _WIN32
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace hs::control::auth {

bool CryptoReady()
{
	static const bool ok = sodium_init() >= 0;
	return ok;
}

std::string RandomBytes(size_t n)
{
	CryptoReady();
	std::string out(n, '\0');
	randombytes_buf(out.data(), n);
	return out;
}

std::string Base64Url(std::string_view bytes)
{
	CryptoReady();
	const size_t len = sodium_base64_ENCODED_LEN(bytes.size(), sodium_base64_VARIANT_URLSAFE_NO_PADDING);
	std::string  out(len, '\0');
	sodium_bin2base64(
		out.data(), len, reinterpret_cast<const unsigned char*>(bytes.data()), bytes.size(),
		sodium_base64_VARIANT_URLSAFE_NO_PADDING
	);
	out.resize(std::char_traits<char>::length(out.c_str()));
	return out;
}

std::string Hex(std::string_view bytes)
{
	static const char* digits = "0123456789abcdef";
	std::string        out;
	out.reserve(bytes.size() * 2);
	for (unsigned char c : bytes) {
		out += digits[c >> 4];
		out += digits[c & 15];
	}
	return out;
}

std::optional<std::string> Unhex(std::string_view hex)
{
	if (hex.size() % 2) {
		return std::nullopt;
	}
	auto nibble = [](char c) -> int {
		if (c >= '0' && c <= '9') return c - '0';
		if (c >= 'a' && c <= 'f') return c - 'a' + 10;
		if (c >= 'A' && c <= 'F') return c - 'A' + 10;
		return -1;
	};
	std::string out;
	out.reserve(hex.size() / 2);
	for (size_t i = 0; i < hex.size(); i += 2) {
		const int hi = nibble(hex[i]);
		const int lo = nibble(hex[i + 1]);
		if (hi < 0 || lo < 0) {
			return std::nullopt;
		}
		out += static_cast<char>(hi * 16 + lo);
	}
	return out;
}

std::string Sha256(std::string_view data)
{
	CryptoReady();
	std::string out(crypto_hash_sha256_BYTES, '\0');
	crypto_hash_sha256(
		reinterpret_cast<unsigned char*>(out.data()), reinterpret_cast<const unsigned char*>(data.data()), data.size()
	);
	return out;
}

bool ConstantTimeEqual(std::string_view a, std::string_view b)
{
	if (a.size() != b.size()) {
		return false;
	}
	unsigned char diff = 0;
	for (size_t i = 0; i < a.size(); ++i) {
		diff |= static_cast<unsigned char>(a[i] ^ b[i]);
	}
	return diff == 0;
}

std::string Seal(const SecretKey& key, std::string_view plain)
{
	CryptoReady();
	std::string out(crypto_secretbox_NONCEBYTES + crypto_secretbox_MACBYTES + plain.size(), '\0');
	auto*       nonce = reinterpret_cast<unsigned char*>(out.data());
	randombytes_buf(nonce, crypto_secretbox_NONCEBYTES);
	crypto_secretbox_easy(
		nonce + crypto_secretbox_NONCEBYTES, reinterpret_cast<const unsigned char*>(plain.data()), plain.size(), nonce,
		key.data()
	);
	return out;
}

std::optional<std::string> Open(const SecretKey& key, std::string_view sealed)
{
	CryptoReady();
	if (sealed.size() < crypto_secretbox_NONCEBYTES + crypto_secretbox_MACBYTES) {
		return std::nullopt;
	}
	const auto* nonce = reinterpret_cast<const unsigned char*>(sealed.data());
	const size_t box  = sealed.size() - crypto_secretbox_NONCEBYTES;
	std::string out(box - crypto_secretbox_MACBYTES, '\0');
	if (crypto_secretbox_open_easy(
		reinterpret_cast<unsigned char*>(out.data()), nonce + crypto_secretbox_NONCEBYTES, box, nonce, key.data()
	) != 0) {
		return std::nullopt;
	}
	return out;
}

bool LoadOrCreateKey(const std::string& path, SecretKey& key, std::string& error)
{
	namespace fs = std::filesystem;
	std::error_code ec;
	if (fs::exists(path, ec)) {
		std::ifstream in(path, std::ios::binary);
		std::string   data((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
		if (data.size() != key.size()) {
			error = fmt::format("{} holds {} bytes, not {}: fix or remove it by hand", path, data.size(), key.size());
			return false;
		}
		std::copy(data.begin(), data.end(), key.begin());
		return true;
	}
	const auto parent = fs::path(path).parent_path();
	if (!parent.empty()) {
		fs::create_directories(parent, ec);
	}
	const auto bytes = RandomBytes(key.size());
#ifndef _WIN32
	const int fd = ::open(path.c_str(), O_WRONLY | O_CREAT | O_EXCL, 0600);
	if (fd < 0) {
		error = fmt::format("cannot create {}", path);
		return false;
	}
	const bool written = ::write(fd, bytes.data(), bytes.size()) == static_cast<ssize_t>(bytes.size());
	::close(fd);
#else
	std::ofstream out(path, std::ios::binary);
	out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
	const bool written = static_cast<bool>(out);
#endif
	if (!written) {
		error = fmt::format("cannot write {}", path);
		return false;
	}
	std::copy(bytes.begin(), bytes.end(), key.begin());
	return true;
}

} // namespace hs::control::auth
