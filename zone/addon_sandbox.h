#pragma once

// A server add-on's Lua state (docs/server/addons.md "Sandbox"): one per add-on, as the client gives each script
// its own. It opens only what cannot reach outside the add-on: the base library without dofile and loadfile (and load
// takes text only), string (no string.dump), table, math, utf8 and coroutine; no io, os, debug, package, native
// modules or ffi. require loads Lua files of the add-on's own folder alone.
//
// The limits are the client's: a heap the add-on cannot grow past (its allocator refuses), and a time each call into
// the add-on may run (a count hook and the vendored Lua's long-match check, both sticky: a pcall around them in the
// add-on passes the error on). An add-on that hits either is Fatal(): the host disables it.
//
// Nothing here knows the zone: the add-on host (zone/addon_host.h) adds the hs.* API.

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>

struct lua_State;
struct lua_Debug;

namespace hs {

struct SandboxLimits {
	std::size_t memory_bytes = 64u << 20;
	int call_ms = 50;
};

class AddonSandbox {
public:
	// Handler calls made on this thread so far (S5-19: a continuous copy gathers the add-ons again only after one ran)
	static uint64_t ThreadCalls();
	// `folder`: the add-on's folder, which require reads. The state is made at once: Ok() says whether it was.
	AddonSandbox(std::string name, std::string folder, SandboxLimits limits);
	~AddonSandbox();
	AddonSandbox(const AddonSandbox&) = delete;
	AddonSandbox& operator=(const AddonSandbox&) = delete;

	bool Ok() const { return L_ != nullptr; }
	lua_State* L() const { return L_; }
	const std::string& Name() const { return name_; }
	const std::string& Folder() const { return folder_; }

	// Runs the add-on's file `relative` (as require would find it, but by path: "main.lua"), leaving `nresults`
	// results on the stack; false with *error why not.
	bool RunFile(const std::string& relative, int nresults, std::string* error);
	// Runs `code` as a chunk named `chunk_name`.
	bool RunString(std::string_view code, std::string_view chunk_name, int nresults, std::string* error);
	// Calls the function below `nargs` arguments on the stack within the limits, leaving `nresults` results; on an
	// error nothing is left, *error says why, and Fatal() says whether it was a limit.
	bool Call(int nargs, int nresults, std::string* error);

	// Ran past its time, or reached its memory limit: the host disables it.
	bool Fatal() const { return !fatal_.empty(); }
	const std::string& FatalReason() const { return fatal_; }
	std::size_t MemoryUsed() const { return memory_; }
	const SandboxLimits& Limits() const { return limits_; }

	// Where print goes (the host's log).
	void SetPrint(std::function<void(const std::string&)> print) { print_ = std::move(print); }

	// The sandbox a state belongs to (its allocator's), or null for a state of another kind.
	static AddonSandbox* Of(lua_State* L);

	// The add-on's file `relative`, read; false when it is not a file of its folder or is too large.
	bool ReadFile(const std::string& relative, std::string& out, std::string* error) const;

private:
	static void* Alloc(void* ud, void* ptr, std::size_t old_size, std::size_t new_size);
	static void Hook(lua_State* L, lua_Debug* ar);
	static int MatchCheck(lua_State* L);
	static int Require(lua_State* L);
	static int Print(lua_State* L);
	static int Load(lua_State* L);
	static int CollectGarbage(lua_State* L);
	void CheckTime(lua_State* L);
	void OpenLibraries();

	std::string name_;
	std::string folder_;
	SandboxLimits limits_;
	lua_State* L_ = nullptr;
	std::size_t memory_ = 0;
	bool limited_ = false;  // the memory limit holds (not while the state is being made)
	bool alloc_failed_ = false;
	int depth_ = 0;
	std::chrono::steady_clock::time_point deadline_{};
	bool runaway_ = false;
	std::string fatal_;
	std::function<void(const std::string&)> print_;
};

// Plain data, as hs.state, add-on calls and cross-zone messages carry it: nil, booleans, numbers, strings, and tables
// of them keyed by booleans, numbers and strings, without a table twice. The value at `index`, as bytes; false with
// *error naming what cannot be saved ("state.timer is a function").
bool SerializeValue(lua_State* L, int index, std::string& out, std::string* error, std::string_view what = "value",
                    std::size_t max_bytes = 4u << 20);
// Pushes the value `data` holds; false (nothing pushed) when it does not read.
bool DeserializeValue(lua_State* L, std::string_view data, std::string* error);

} // namespace hs
