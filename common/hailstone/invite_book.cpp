#include "common/hailstone/invite_book.h"

#include <algorithm>
#include <cctype>
#include <chrono>

namespace hailstone {

int64_t SteadyMs()
{
	using namespace std::chrono;
	return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
}

std::string InviteBook::Key(std::string_view name)
{
	const auto  end = name.find('\0');
	std::string out(name.substr(0, std::min({end, name.size(), kMaxName})));
	for (auto& c : out) {
		c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
	}
	return out;
}

InviteBook::Slot* InviteBook::Find(const std::string& key, int64_t now_ms)
{
	if (key.empty()) {
		return nullptr;
	}
	for (auto& s : m_slots) {
		if (s.inviter == key && s.expires > now_ms) {
			return &s;
		}
	}
	return nullptr;
}

void InviteBook::Record(std::string_view inviter, int64_t now_ms)
{
	const auto key = Key(inviter);
	if (key.empty()) {
		return;
	}
	Slot* slot = Find(key, now_ms);
	if (!slot) {
		// A free or expired slot, else the one closest to expiring.
		slot = &m_slots[0];
		for (auto& s : m_slots) {
			if (s.inviter.empty() || s.expires <= now_ms) {
				slot = &s;
				break;
			}
			if (s.expires < slot->expires) {
				slot = &s;
			}
		}
		slot->inviter = key;
	}
	slot->expires = now_ms + kInviteLifetimeMs;
}

bool InviteBook::Has(std::string_view inviter, int64_t now_ms) const
{
	return const_cast<InviteBook*>(this)->Find(Key(inviter), now_ms) != nullptr;
}

bool InviteBook::Take(std::string_view inviter, int64_t now_ms)
{
	Slot* slot = Find(Key(inviter), now_ms);
	if (!slot) {
		return false;
	}
	*slot = Slot{};
	return true;
}

size_t InviteBook::Count(int64_t now_ms) const
{
	size_t n = 0;
	for (const auto& s : m_slots) {
		if (!s.inviter.empty() && s.expires > now_ms) {
			++n;
		}
	}
	return n;
}

void InviteBook::Clear()
{
	for (auto& s : m_slots) {
		s = Slot{};
	}
}

void RateCounter::Expire(int64_t now_ms)
{
	while (!m_entries.empty() && m_entries.front().at <= now_ms - m_window_ms) {
		m_entries.pop_front();
	}
}

bool RateCounter::Allow(int64_t now_ms, int limit)
{
	if (limit <= 0) {
		m_refused = 0;
		return true;
	}
	Expire(now_ms);
	if (m_entries.size() >= static_cast<size_t>(limit)) {
		++m_refused;
		return false;
	}
	m_entries.push_back({now_ms, 0});
	m_refused = 0;
	return true;
}

bool RateCounter::AllowTarget(uint64_t target, int64_t now_ms, int limit)
{
	if (limit <= 0) {
		m_refused = 0;
		return true;
	}
	Expire(now_ms);
	for (const auto& e : m_entries) {
		if (e.target == target) {
			m_refused = 0;
			return true;
		}
	}
	if (m_entries.size() >= static_cast<size_t>(limit)) {
		++m_refused;
		return false;
	}
	m_entries.push_back({now_ms, target});
	m_refused = 0;
	return true;
}

} // namespace hailstone
