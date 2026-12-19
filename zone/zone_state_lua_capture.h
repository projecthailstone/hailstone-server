#pragma once

// Upvalue capture (docs/server/zone-state.md 3.9; slice S5-8): a quest script's file-level state, read from and put
// back into a lua_State. Only the Lua C API is used here, so the unit tests and the refusal report run it on a bare
// state; the zone gives the quest objects through LuaObjectHooks (zone/zone_state_lua.cpp).
//
// A quest script runs in its own environment table (registry[package], LuaParser::LoadScript), so its state is:
// - its globals: the entries of that table (a global a handler sets lands there too);
// - its file-level locals: upvalues of its functions. A local shared by several functions is one upvalue cell
//   (lua_upvalueid) and is written once.
// The functions themselves are code, not state: a load runs the chunk again and gets them back. Right after the
// chunk runs, LuaTakeBaseline remembers every function the script can reach (its globals, their upvalues, the tables
// they hold) under a path ("g:event_say", "g:event_say^helper", "g:handlers.say", "g:t[\"on.say\"]"; a key that is
// not an identifier is quoted, so two places never share a path, and a path two functions still share (two upvalues
// of one name) refuses what uses it), so a function value is written as that path and found again by it. A global
// that was one of the script's functions and that a handler removed is written as nil, so a load does not bring it
// back. A function made later (a closure a handler builds), a coroutine, or a userdata that
// is not a quest object cannot be carried: the script is then refused as a whole, with one line per value, and is
// reset at a load. Tables of the global table and modules (package.loaded), and the tables inside them (a few levels
// down, by string keys), are written by name and not walked: their state is not the script's, and a script that keeps
// one keeps sharing it with the module after a load.

#include "common/zone_state/lua_records.h"

#include <functional>
#include <string>
#include <string_view>

struct lua_State;

namespace hs::zone_state {

struct LuaObjectHooks {
	// The full userdata at `index`: true with `out` set when it is a quest object; false with `what` set to its class
	// name ("ItemInst") otherwise.
	std::function<bool(lua_State *L, int index, LuaObjectRef &out, std::string &what)> to_ref;
	// Pushes the object `ref` names here; pushes nil and returns false when it is gone. A ref with uid 0 is a null
	// object of its class.
	std::function<bool(lua_State *L, const LuaObjectRef &ref)> push;
};

// Right after `package`'s chunk ran (its environment is registry[package]): remember its functions and their paths.
// A second call (the script loaded again) replaces the first.
void LuaTakeBaseline(lua_State *L, const std::string &package);
bool LuaHasBaseline(lua_State *L, const std::string &package);

// A loaded script's environment and baseline kept aside (a registry reference), so that when loading it again fails
// (#zonestate load resetting it) the script that was running is put back as it was. LuaRestoreScript puts them back
// and frees the reference; LuaReleaseScript only frees it (the new load worked).
int  LuaKeepScript(lua_State *L, const std::string &package);
void LuaRestoreScript(lua_State *L, const std::string &package, int kept);
void LuaReleaseScript(lua_State *L, int kept);

struct LuaApplyStats {
	size_t globals = 0;      // globals set
	size_t upvalues = 0;     // upvalues set
	size_t cleared = 0;      // globals the record does not name, removed
	size_t objects_gone = 0; // quest objects no longer here (nil)
};

// One capture or apply pass over a state. It builds the names of the global table's values and of the modules once.
class LuaCapture {
public:
	LuaCapture(lua_State *L, LuaObjectHooks hooks);
	~LuaCapture();
	LuaCapture(const LuaCapture &) = delete;
	LuaCapture &operator=(const LuaCapture &) = delete;

	// The state of `package` now: `out.entries`, or `out.refused` when a value cannot be carried. `out.package`,
	// `filename` and `checksum` are the caller's. A package with no environment or no baseline gives no entries.
	void Capture(const std::string &package, LuaScriptRecord &out);

	// Puts a record's entries into the loaded `r.package`: globals into its environment (and the globals it does not
	// name, that a capture would write, removed), upvalues into its functions. Every value is read first, so nothing
	// changes when one does not read or names a function, module or upvalue that is not here (false, `error`).
	bool Apply(const LuaScriptRecord &r, LuaApplyStats &stats, std::string &error);

	// Encounter registrations (S5-9, zone-state.md 3.9): the function at `index` as `package` can find it again, as
	// the value bytes a capture writes for it: 'F' and the path of one of the script's own functions as its load made
	// them, or 'G' / 'M' for a function of the global table or of a module. False with `cause` (kLuaCauseFunction for
	// a function made at runtime, kLuaCauseAmbiguous, "not a function", "not loaded") when it has no such name.
	bool NameFunction(const std::string &package, int index, std::string &name, std::string &cause);
	// Pushes the function NameFunction's `name` gives in the loaded `package`; false with `error` (nothing pushed)
	// when it is not there.
	bool PushFunction(const std::string &package, std::string_view name, std::string &error);

private:
	lua_State     *L_;
	LuaObjectHooks hooks_;
	int            refs_ = -2; // registry ref of the table value -> "G<name>" / "M<name>" (LUA_NOREF)
};

} // namespace hs::zone_state
