#pragma once
// One reload of a host-shared object serves every zone that asked for it (zone-hosts.md 3.10, slice H5-3d).
//
// World fans a reload out to every zone (`ServerOP_ServerReloadRequest`, `ServerOP_RefreshCensorship`, a hot quest
// reload), so in a zone host N zone threads ask for the same reload of a host-shared object at about the same time.
// A SharedReload runs the reload once for such a burst: a request that arrives while a run is in progress waits for
// it and then runs once more only if that run began before the request arrived. Every caller returns after a run that
// began after it asked, so what it reads next is at least as fresh as its request, which is all a reload promises;
// N requests that arrive together cost one or two runs, never N.
//
// No keys are needed: the arrival counter is the deduplication, so the same object serves world's reload messages
// (one `(type, reload_at_unix)` per broadcast), a zone's own reload (a zone boot, `#reloadquests`) and anything else
// that wants the object fresh. Runs are serialised by the mutex: the reload itself needs no lock of its own against
// another run of it, only against readers (the objects publish snapshots or relaxed atomics for those, H5-2).
#include <atomic>
#include <cstdint>
#include <mutex>

namespace hs {

class SharedReload {
public:
	SharedReload()                               = default;
	SharedReload(const SharedReload&)            = delete;
	SharedReload& operator=(const SharedReload&) = delete;

	// Runs apply() unless a run that began after this call arrived has finished meanwhile; true when this call ran
	// it. apply runs on the calling thread under the reload's mutex; an exception leaves the request uncovered (the
	// next request runs again) and goes to the caller.
	template <typename Apply>
	bool Request(Apply&& apply)
	{
		const uint64_t me = m_arrivals.fetch_add(1, std::memory_order_acq_rel) + 1;
		std::lock_guard<std::mutex> lock(m_mutex);
		if (m_covered >= me) {
			m_coalesced.fetch_add(1, std::memory_order_relaxed);
			return false;
		}
		// every request counted so far arrived before this run began, so this run serves them all
		const uint64_t covers = m_arrivals.load(std::memory_order_acquire);
		apply();
		m_covered = covers;
		m_runs.fetch_add(1, std::memory_order_relaxed);
		return true;
	}

	// runs of apply so far, and requests served by another request's run (tests, logs)
	uint64_t Runs() const { return m_runs.load(std::memory_order_relaxed); }
	uint64_t Coalesced() const { return m_coalesced.load(std::memory_order_relaxed); }

private:
	std::mutex            m_mutex;
	std::atomic<uint64_t> m_arrivals{0};
	uint64_t              m_covered = 0; // the last arrival a finished run served; under m_mutex
	std::atomic<uint64_t> m_runs{0};
	std::atomic<uint64_t> m_coalesced{0};
};

} // namespace hs
