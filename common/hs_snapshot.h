#pragma once
// An immutable value published for many reader threads (zone-hosts.md 3.10, treatment S; slice H5-2). A writer builds
// a whole new value and publishes it; a reader takes the current one as a shared_ptr and keeps reading it while it
// holds it, however many times the writer publishes meanwhile. Nothing is ever changed in place, so a reader needs
// no lock and never sees half an update.
#include <atomic>
#include <memory>

namespace hs {

template <typename T>
class Snapshot {
public:
	Snapshot() = default;
	explicit Snapshot(std::shared_ptr<const T> initial) : m_value(std::move(initial)) {}
	Snapshot(const Snapshot&)            = delete;
	Snapshot& operator=(const Snapshot&) = delete;

	// The current value; null before the first Publish (unless given at construction).
	std::shared_ptr<const T> Get() const { return m_value.load(std::memory_order_acquire); }
	void Publish(std::shared_ptr<const T> value) { m_value.store(std::move(value), std::memory_order_release); }
	void Publish(T value) { Publish(std::make_shared<const T>(std::move(value))); }

private:
	std::atomic<std::shared_ptr<const T>> m_value;
};

} // namespace hs
