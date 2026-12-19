#pragma once

// Quest and event scripts kept in the content database (table quest_scripts) instead of the quests folder.
//
// A script's key is its path below the quests root, as in the quests git repository: "qeynos2/Guard_Bob.lua",
// "global/global_player.lua", "lua_modules/items.lua", "lua_modules/plugin.lua", "mods/load_order.txt". The zone
// still builds the on-disk paths it always has ("quests/qeynos2/10.lua", "lua_modules/items.lua"); Key() maps one
// to its key through the configured quest, lua_modules, plugins and mods folders.
//
// The store is on when quest_scripts has rows, unless hailstorm.json sets quests.source to "files". Off, every
// call falls through to the disk, as before. See docs/server/quests.md.

#include "common/hs_snapshot.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

class Database;

namespace hs::audit {
struct Entry;
}

namespace hs::quests {

class ScriptStore {
public:
	static ScriptStore& Instance();

	// Creates quest_scripts when missing and reads its index (paths and checksums, not bodies). Called at zone
	// boot and on every quest reload, so an edit in the database is picked up by #reloadquests.
	// Failed reloads keep an enabled index on the same connection. Bodies still require a working database.
	// The snapshot keeps &db to read script bodies later, from any thread that reads scripts: db must outlive every
	// snapshot that names it, and is then shared by those threads (its queries serialise on DBcore's mutex). In the
	// zone program that is the host's content connection (hs::zone_db::HostContent(), slice H5-3c), never a zone
	// thread's own: a zone's connection would dangle in the other zones' snapshot once that zone ends.
	void Load(Database& db);

	// A zone's own view of the store (zone-hosts.md 3.10, H5-3d). In a host every zone thread reads this one store,
	// and Load publishes for the whole host, so another zone's reload would change which scripts this zone finds
	// (new, removed or re-attached scripts) before this zone reloaded. Pin() makes the calling thread read the
	// snapshot current now until it pins again or calls Unpin(); QuestParserCollection::ReloadQuests pins after the
	// host's load, so a zone sees the index of its own last reload, as a zone process does today. Threads that never
	// pin (world, the other programs, the unit tests) read the current snapshot. A body is still read from
	// quest_scripts by path when the parser loads it, as before (a zone process today reads an edited body it had
	// not loaded yet without a reload too). SetForTest unpins the calling thread.
	void Pin();
	void Unpin();
	bool PinnedHere() const;

	// The connection the current snapshot reads bodies through (nullptr before the first Load). For tests.
	const Database* LoadedFrom() const { return Current()->db; }

	bool Enabled() const { return Current()->enabled; }
	size_t Count() const { return Current()->index.size(); }

	// The key for a path, or "" when the path is under none of the script folders.
	std::string Key(const std::string& path) const;

	// Whether the script exists: in the store when it is on and the path is under a script folder, else on disk.
	// In the store a path is a place the zone looks for a script, and the script found there is the one whose
	// quest.<kind>(...) header names that place, or, for a script without one, the one stored at that path.
	bool Exists(const std::string& path) const;

	// Reads a script's text from the same place Exists() looks.
	bool Read(const std::string& path, std::string& out) const;

	// Keys below a folder key ("plugins/"), sorted.
	std::vector<std::string> List(const std::string& prefix) const;

	// world quests:import and quests:export. Import makes the table match the folder (hidden files and folders
	// such as .git are skipped); export writes the table into the folder and deletes files the table does not
	// have, leaving hidden ones alone. Both return false with a message in error.
	//
	// The folder's quest_data/ holds quest data drafts, one quest_data/<name>.json per quest (common/
	// quest_data_store.h), not scripts: import writes them to the draft tables in the same transaction as the
	// scripts, export writes the drafts there. An import reads and checks the whole folder before it touches the
	// database, so a bad file changes nothing.
	struct Report {
		size_t added   = 0;
		size_t changed = 0;
		size_t removed = 0;
		size_t same    = 0;
		// quest data documents
		size_t data_added   = 0;
		size_t data_changed = 0;
		size_t data_removed = 0;
		size_t data_same    = 0;
	};
	// A quests folder in memory: scripts by key, quest data documents (canonical JSON) by quest name.
	struct Folder {
		std::map<std::string, std::string> scripts;
		std::map<std::string, std::string> data;
	};

	// Import's options. `who` names the importer in the audit rows (quest-data.md 9: every draft the import writes
	// or deletes gets a quest_data.import row in hs_audit_log, in the import's transaction, plus one quests.import
	// row for the import; the table is made before the transaction). `expect`, when given, is the folder the
	// database must still hold: it is compared inside the import's transaction, under the publish lock every writer
	// of quest_scripts and the drafts takes, and any difference refuses the import with the differing files named
	// (quest-data.md 11.7: a Q8 batch is imported only over the state it was converted from, so a publish that
	// landed after the batch was prepared is never overwritten).
	struct ImportOptions {
		std::string   who    = "quests:import";
		const Folder* expect = nullptr;
	};
	static bool Import(Database& db, const std::string& dir, Report& report, std::string& error,
		const ImportOptions& options);
	static bool Import(Database& db, const std::string& dir, Report& report, std::string& error);
	static bool Export(Database& db, const std::string& dir, Report& report, std::string& error);

	// Import's two pure helpers. Differences: the file keys (script paths, quest_data/<name>.json) where the
	// database, scripts by checksum (`index`) and drafts by canonical JSON (`drafts`), is not `expect`, sorted.
	// DraftAudit: the quest_data.import row of one draft (`after` nullopt for a delete, `before` for a new one).
	static std::vector<std::string> Differences(const std::map<std::string, std::string>& index,
		const std::map<std::string, std::string>& drafts, const Folder& expect);
	static hs::audit::Entry DraftAudit(const std::string& name, const std::optional<std::string>& before,
		const std::optional<std::string>& after, const std::string& who, const std::string& dir);
	// The two halves of Import and Export that touch no database. ReadFolder fails on the first file that cannot
	// be stored (a path, an unreadable file, a quest data file that is not a valid document or whose name is not
	// its path). WriteFolder writes what differs and deletes files the folder in memory does not have.
	static bool ReadFolder(const std::string& dir, Folder& out, std::string& error);
	// Export's database half: quest_scripts and the quest data drafts into `out`, in one consistent snapshot.
	// `also`, when given, runs inside that snapshot before the reads (hs-control's git export reads the change sets
	// waiting to be committed there, so they match the folder: slice M4c); its false fails the read.
	static bool ReadTable(Database& db, Folder& out, std::string& error,
		const std::function<bool(std::string& error)>& also = nullptr);
	static bool WriteFolder(const std::string& dir, const Folder& in, Report& report, std::string& error);

	// Where a script's header attaches it: the first line that starts with quest.<kind>( names a target, which
	// becomes the path stem the zone's lookups try, without extension: quest.npc({zone = "qeynos2", file =
	// "Guard_Bob"}, ...) is "qeynos2/Guard_Bob", quest.npc(1234, ...) is "global/1234" (that NPC type in any
	// zone), quest.player({zone = "droga", version = 1}, ...) is "droga/v1/player". "" when there is no header or
	// its target is not a literal: the script attaches by its own path.
	static std::string AttachStem(const std::string& body);

	// Which event handlers a script has, for the Find window's quest NPCs (docs/server/hailstone-native.md
	// section 3): kHandlerTrade when it has `function event_trade`, `event_trade =`, Perl's `sub EVENT_ITEM`, or a
	// top-level `trade` key (`trade =`, `["trade"] =`) in the handler table of a line starting `quest.npc(` (the
	// quest format's second argument; a `local trade` elsewhere does not count); kHandlerSay the same for say
	// (`sub EVENT_SAY`). The event_ and sub forms are a plain text scan: a comment naming them counts, as it did
	// for hailstone.lua.
	// Kept in quest_scripts.handlers for the body whose checksum is attach_sum, so a zone never reads bodies to
	// answer.
	static constexpr uint8_t kHandlerTrade = 1;
	static constexpr uint8_t kHandlerSay   = 2;
	static uint8_t Handlers(const std::string& body);

	// The quest data a script names (docs/server/quest-data.md 10, slice Q6): NAME of the first line that starts
	// (after blanks) with quest.data("NAME" or quest.data('NAME' (the parenthesis may be left out, as Lua allows); ""
	// when there is none, or the name is not a literal (a variable, a concatenation, an escape) or cannot be a quest's
	// (longer than 64, outside [A-Za-z0-9_#./-], "..", a leading '/'). Kept in quest_scripts.data_name (NULL for ""),
	// filled with attach and handlers; the zone's batch read of published quest data joins on it.
	static constexpr size_t kDataNameMax = 64;
	static std::string DataName(const std::string& body);

	// Whether a row's attach, attach_sum and handlers must be computed again from its body: attach_sum (NULL when
	// never computed) is not the row's checksum, or handlers is NULL (a row written before the column existed, or
	// by a tool that does not fill it, such as a REPLACE without the column).
	static bool IsStale(const std::string& checksum, const char* attach_sum, bool handlers_is_null);

	// The handler mask of a stored key (as Resolve() gives it): 0 when the key is unknown, is a module, or has
	// neither handler.
	uint8_t HandlersOf(const std::string& key) const;

	// The quest data name a stored key's script names (DataName, kept in quest_scripts.data_name): "" when the key is
	// unknown, is a module, or its script calls no quest.data with a literal name. The Find window joins it with
	// hs_quest_published (quest-data.md 10, slice Q10).
	std::string DataNameOf(const std::string& key) const;

	// Creates quest_scripts when missing, and adds the columns later builds added (attach, attach_sum, handlers,
	// data_name; adding data_name NULLs every handlers, so each script is scanned once more).
	static bool EnsureTable(Database& db);
	static std::string Checksum(const std::string& body);

	// Whether a key is a plain relative path that stays inside the folder it is exported to (no "..", no
	// absolute path, no hidden part such as .git).
	static bool SafeKey(const std::string& key);

	// Replaces the folders Key() maps (normally read from PathManager in Load()), and turns the store on with an
	// index of the given keys; for the unit tests.
	// attach gives a key's header stem (AttachStem), for keys that have one; handlers a key's handler mask;
	// data_names a key's quest data name.
	void SetForTest(
		const std::vector<std::pair<std::string, std::string>>& roots,
		const std::vector<std::string>&                         keys,
		const std::vector<std::pair<std::string, std::string>>& attach     = {},
		const std::vector<std::pair<std::string, uint8_t>>&     handlers   = {},
		const std::vector<std::pair<std::string, std::string>>& data_names = {},
		Database*                                              db = nullptr
	);

	// The stored key a lookup key resolves to, "" when none.
	std::string Resolve(const std::string& key) const;

private:
	struct Root {
		std::string dir;    // as PathManager gives it, normalised, with a trailing '/'
		std::string prefix; // key prefix: "", "lua_modules/", "plugins/", "mods/"
	};

	// Everything a load reads, published whole as an immutable snapshot (zone-hosts.md 3.10, slice H5-2): Load builds
	// a new one and swaps it in, so a zone thread reading scripts never sees a load half done on another thread, and
	// keeps the state it took for as long as it holds it.
	struct State {
		// The connection ReadStored reads bodies through, from any reader thread; not owned. Load's caller keeps it
		// alive for as long as any snapshot names it (see Load: the host's connection since H5-3c).
		Database*                                    db      = nullptr;
		bool                                         enabled = false;
		std::vector<Root>                            roots;
		std::unordered_map<std::string, std::string> index;      // key -> checksum
		std::unordered_map<std::string, std::string> targets;    // lookup key -> stored key
		std::unordered_map<std::string, uint8_t>     handlers;   // stored key -> handler mask, when not 0
		std::unordered_map<std::string, std::string> data_names; // stored key -> quest data name, when not ""
	};

	static void LoadRoots(State& st);
	static void SortRoots(State& st);
	static std::string KeyIn(const State& st, const std::string& path);
	static std::string ResolveIn(const State& st, const std::string& key);
	static bool ReadStored(const State& st, const std::string& key, std::string& out);
	static std::unordered_map<std::string, std::string> LoadAttach(State& st, Database& db);
	static void BuildTargets(State& st, const std::unordered_map<std::string, std::string>& attach);

	// the calling thread's pinned snapshot when it has one (Pin), else the current one
	std::shared_ptr<const State> Current() const;

	hs::Snapshot<State> m_state{std::make_shared<const State>()};
};

} // namespace hs::quests
