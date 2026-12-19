#pragma once

// The zone's server add-ons (docs/server/addons.md): each folder addons/<name>/ with a hailstone-addon.txt of
// kind server, loaded at boot in dependency order, each in its own sandbox (zone/addon_sandbox.h) with the hs.* API
// its granted capabilities allow. Their handlers live on the zone's event bus (zone/event_bus.h).
//
// A reload is all or nothing: the new code loads into a new state while the old one runs; only when it has loaded
// and its on_reload (or on_load) has returned does it take the old one's place, with hs.state and its timers. If it
// fails, the old version keeps running. An add-on that errors too often, runs past its time or reaches its memory
// limit is disabled, and the zone goes on.

#include "common/hailstone/addon_manifest.h"
#include "zone/addon_sandbox.h"
#include "zone/event_bus.h"

#include <cstdint>
#include <deque>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

class Client;
class Mob;

namespace hs::zone_state {
struct AddonState;
}

namespace hs {

class AddonHost;

// One loaded version of an add-on.
struct Addon {
	AddonHost* host = nullptr;
	hailstone::ServerAddonManifest manifest;
	std::string folder;
	std::set<std::string> caps; // granted: the manifest's, less what the server's policy withholds
	std::unique_ptr<AddonSandbox> sandbox;
	bool active = false;        // its handlers are on the bus (it finished loading)

	struct Sub {
		std::string event;
		int priority = 0;
		EventFilter filter;
		int ref = -2; // LUA_NOREF
		std::uint64_t id = 0;
		bool formula = false;
	};
	std::vector<Sub> subs;

	struct Command {
		int ref = -2;
		int level = 0;
		std::string help;
	};
	std::map<std::string, Command> commands;
	std::map<std::string, int> exports;
	std::map<std::string, int> timer_handlers;

	struct Timer {
		std::int64_t interval_ms = 0;
		std::int64_t due_ms = 0;
		bool repeat = false;
		std::string data; // SerializeValue'd
	};
	std::map<std::string, Timer> timers;

	int net_handler = -2;
	int cross_zone_handler = -2;
	int errors = 0;
	std::deque<std::string> recent_errors;

	bool Has(std::string_view cap) const { return caps.count(std::string(cap)) != 0; }
	const std::string& Name() const { return manifest.name; }
};

struct AddonStatus {
	std::string name;
	std::string version;
	std::string state;  // running, disabled: why, refused: why
	std::vector<std::string> caps;
	std::size_t memory = 0;
	std::size_t handlers = 0;
	int errors = 0;
	bool signed_ = false;
};

class AddonHost {
public:
	explicit AddonHost(EventBus& bus);
	~AddonHost();

	// Every add-on in addons/, in dependency order (at zone boot); then each's on_load.
	void LoadAll();
	// Each running add-on's on_unload, and every add-on out (at shutdown).
	void UnloadAll();

	// The add-on again from its folder, keeping hs.state and its timers; false with *error, the old one running.
	bool Reload(const std::string& name, std::string* error);
	bool Disable(const std::string& name, const std::string& why);
	// A disabled or refused add-on loaded again (its last state, if it had one).
	bool Enable(const std::string& name, std::string* error);

	// Timers that are due.
	void Process();

	// An add-on's #command; false when no add-on has it (the zone says it is not a command).
	bool Command(Client* c, const std::string& command, const std::string& args);
	// A client's add-on message (OP_HailstoneAddonMessage) for the add-on it names.
	void ClientMessage(Client* c, std::string_view addon, std::string_view payload);
	// Another zone's add-on message (ServerOP_HailstoneAddon) for the add-on it names.
	void CrossZoneMessage(std::string_view addon, std::string_view from_zone, std::string_view payload);

	std::vector<AddonStatus> Status() const;
	std::vector<std::string> Errors(const std::string& name) const;
	std::vector<std::pair<std::string, std::string>> CommandList(int admin_level) const; // name, help
	bool SetSetting(const std::string& addon, const std::string& key, const std::string& value, std::string* error);
	std::optional<std::string> GetSetting(const Addon& a, const std::string& key) const;

	Addon* Find(const std::string& name);
	EventBus& Bus() { return bus_; }
	std::string AddonsPath() const;
	// The time the host's timers count in (ms, monotonic).
	static std::int64_t NowMs();

	// Puts handlers an add-on registered after loading on the bus.
	void Attach(Addon& a);
	// An add-on's handler failed; disables it past the limit, or at once when its sandbox is Fatal().
	void ReportError(Addon& a, const std::string& what);
	// hs.state to the database (hailstone_addon_state), for this zone's next boot: at shutdown, when disabled, and on
	// hs.save_state(). Not in a dynamic instance (its id is not the next one's). False with *error when it fails.
	bool PersistState(Addon& a, std::string* error);

	// The zone state (docs/server/zone-state.md 3.10, section 20; slice S5-9). Gather: every running add-on's
	// hs.state, timers (ms left at `now`, NowMs's clock), error count and version, and every disabled one's last
	// state, as records. Apply: a saved set put back, in place and add-on by add-on. An add-on whose record equals what
	// it holds now is left as it is (so a load of the state just taken changes nothing). A running one is otherwise
	// loaded again from its folder with the saved hs.state and timers (rebased on `now`) and its on_reload(old_state)
	// called, the path #addon reload takes, so its handlers, commands and exports are its own new ones; a state the
	// save could not serialize keeps the add-on's own. A record that says disabled disables it (its saved state kept
	// for #addon enable); a disabled or refused add-on the record says ran is enabled with it. An add-on the record
	// names that this zone does not have is a note; one the record does not name is left as it is.
	void GatherZoneState(zone_state::AddonState& out, std::int64_t now) const;
	void ApplyZoneState(const zone_state::AddonState& in, std::vector<std::string>& notes, std::int64_t now);

private:
	struct Found {
		std::string folder;
		std::optional<hailstone::ServerAddonManifest> manifest;
		std::string problem;
	};
	std::vector<Found> Discover() const;
	std::set<std::string> GrantedCaps(const hailstone::ServerAddonManifest& m, std::string* refused) const;
	bool ApplyMigrations(Addon& a, std::string* error);
	// A new version in its own state, loaded to the end of its main file (handlers recorded, not yet on the bus).
	std::unique_ptr<Addon> Build(const Found& found, std::string* error);
	void Activate(Addon& a);
	void Deactivate(Addon& a);
	// on_load / on_reload(old_state) / on_unload, when the add-on has it.
	bool CallLifecycle(Addon& a, const char* fn, const std::string* state, std::string* error);
	bool SaveState(const Addon& a, std::string& out, std::string* error) const;
	// Reload's work: `state` and `timers` (when given) instead of the running version's.
	bool ReloadWith(const std::string& name, const std::string* state, const std::map<std::string, Addon::Timer>* timers,
	                std::string* error);
	bool WriteSavedState(const std::string& addon, const std::string& state, std::string* error);
	std::optional<std::string> SavedState(const std::string& addon);
	void EnsureTables();

	EventBus& bus_;
	std::map<std::string, std::unique_ptr<Addon>> addons_;     // running
	std::map<std::string, std::string> refused_;               // name -> why (not loaded, or disabled)
	std::map<std::string, std::string> kept_state_;            // a disabled add-on's last state, for Enable
	std::map<std::string, std::string> kept_folder_;
	bool tables_ready_ = false;
};

// The running zone's add-ons, or null (zone/zone.cpp).
AddonHost* ZoneAddons();

} // namespace hs
