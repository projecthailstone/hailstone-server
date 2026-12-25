#pragma once

#include "common/json/json.hpp"

#include <cstdint>
#include <functional>
#include <memory>
#include <string>

namespace hs::control::restarts {

using json = nlohmann::json;

// Event-loop owned. Every side effect follows a successful checkpoint. Never
// replay an operation for which the remote outcome may be unknown.
struct IO {
	std::function<bool(const json&)> save;
	std::function<json()> targets; // eligible hosts and local installations with process identities
	std::function<bool()> busy;
	std::function<void(int)> warn; // minutes, zero cancels
	std::function<void(const json&)> restart;
	std::function<void(const json&)> audit;
};

struct Result {
	int status;
	std::string message;
};

class Scheduler {
public:
	explicit Scheduler(IO io);
	bool Restore(const json& saved, int64_t now);
	// Pending network replies may outlive the scheduler during teardown.
	std::weak_ptr<void> Lifetime() const { return lifetime; }
	bool Reserved() const { return in_flight || (healthy && Active()); }
	bool Healthy() const { return healthy; }
	bool Active() const { return !state.at("active").is_null(); }
	json View(int64_t now) const;
	Result Change(const json& body, int64_t now);
	void Tick(int64_t now);
	void AwaitReadiness(int64_t run, int64_t now);
	void Complete(int64_t run, const std::string& outcome, const std::string& message);

private:
	bool Commit(json next);
	void End(const std::string& outcome, const std::string& message);

	std::shared_ptr<void> lifetime = std::make_shared<int>(0);
	bool in_flight = false;
	IO io;
	json state;
	bool healthy = true;
	int64_t boot = 0;
	int64_t readiness_deadline = 0;
	int last_warning = -1;
};

} // namespace hs::control::restarts
