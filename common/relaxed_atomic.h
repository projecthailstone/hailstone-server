#pragma once
// A value that several threads read and one may write at any time, where no other memory hangs off it: log levels,
// flags (zone-hosts.md 3.10, slice H5-2). Every load and store is a relaxed atomic, so a reader on another thread
// never sees a torn value and TSan sees no race, at the cost of a plain load on x86. It reads and assigns like the
// plain value, so `settings.level = 3`, `if (settings.level > 0)` and array copies of a struct of them compile as
// before.
#include <atomic>

#include "fmt/format.h"

namespace hs {

template <typename T>
class Relaxed {
public:
	constexpr Relaxed() noexcept : m_value(T{}) {}
	constexpr Relaxed(T value) noexcept : m_value(value) {} // NOLINT: converts like the plain value
	Relaxed(const Relaxed& other) noexcept : m_value(other.load()) {}
	Relaxed& operator=(const Relaxed& other) noexcept
	{
		store(other.load());
		return *this;
	}
	Relaxed& operator=(T value) noexcept
	{
		store(value);
		return *this;
	}

	operator T() const noexcept { return load(); } // NOLINT
	T    load() const noexcept { return m_value.load(std::memory_order_relaxed); }
	void store(T value) noexcept { m_value.store(value, std::memory_order_relaxed); }

private:
	std::atomic<T> m_value;
};

} // namespace hs

// fmt prints it as the plain value.
template <typename T, typename Char>
struct fmt::formatter<hs::Relaxed<T>, Char> : fmt::formatter<T, Char> {
	template <typename Context>
	auto format(const hs::Relaxed<T>& v, Context& ctx) const
	{
		return fmt::formatter<T, Char>::format(v.load(), ctx);
	}
};
