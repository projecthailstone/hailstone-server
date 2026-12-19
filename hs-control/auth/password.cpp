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
#include "hs-control/auth/password.h"
#include "hs-control/auth/crypto.h"

#include "sodium.h"

namespace hs::control::auth {

std::string HashPassword(std::string_view password)
{
	if (!CryptoReady()) {
		return {};
	}
	char buffer[crypto_pwhash_STRBYTES] = {};
	if (crypto_pwhash_str(
		buffer, password.data(), password.size(), crypto_pwhash_OPSLIMIT_INTERACTIVE, crypto_pwhash_MEMLIMIT_INTERACTIVE
	) != 0) {
		return {};
	}
	return buffer;
}

bool VerifyPassword(const std::string& hash, std::string_view password)
{
	if (!CryptoReady() || hash.empty()) {
		return false;
	}
	return crypto_pwhash_str_verify(hash.c_str(), password.data(), password.size()) == 0;
}

const std::string& DummyHash()
{
	static const std::string hash = HashPassword(Base64Url(RandomBytes(24)));
	return hash;
}

std::string PasswordProblem(std::string_view password)
{
	if (password.size() < 12) {
		return "a password needs at least 12 characters";
	}
	if (password.size() > 256) {
		return "a password may have at most 256 characters";
	}
	return {};
}

PasswordPool::PasswordPool(size_t threads, size_t max_waiting) : m_max_waiting(max_waiting)
{
	for (size_t i = 0; i < threads; ++i) {
		m_threads.emplace_back([this] { Run(); });
	}
}

PasswordPool::~PasswordPool()
{
	Stop();
}

void PasswordPool::Stop()
{
	{
		std::lock_guard<std::mutex> lock(m_mutex);
		m_stop = true;
		m_queue.clear(); // jobs still waiting are dropped, as Workers drops its own
	}
	m_cv.notify_all();
	for (auto& t : m_threads) {
		if (t.joinable()) {
			t.join();
		}
	}
}

bool PasswordPool::Submit(std::function<void()> job)
{
	{
		std::lock_guard<std::mutex> lock(m_mutex);
		if (m_stop || m_queue.size() >= m_max_waiting) {
			return false;
		}
		m_queue.push_back(std::move(job));
	}
	m_cv.notify_one();
	return true;
}

size_t PasswordPool::Waiting() const
{
	std::lock_guard<std::mutex> lock(m_mutex);
	return m_queue.size();
}

void PasswordPool::Run()
{
	while (true) {
		std::function<void()> job;
		{
			std::unique_lock<std::mutex> lock(m_mutex);
			m_cv.wait(lock, [this] { return m_stop || !m_queue.empty(); });
			if (m_queue.empty()) {
				return; // stopping, nothing left
			}
			job = std::move(m_queue.front());
			m_queue.pop_front();
		}
		job();
	}
}

} // namespace hs::control::auth
