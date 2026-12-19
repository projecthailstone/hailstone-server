#include "common/database/script_store.h"

#include "common/database.h"
#include "common/database/engine_ddl.h"
#include "common/eqemu_config.h"
#include "common/eqemu_logsys.h"
#include "common/hs_db_unit.h"
#include "common/file.h"
#include "common/hs_audit.h"
#include "common/md5.h"
#include "common/path_manager.h"
#include "common/quest_data_store.h"
#include "common/quest_data_edit.h"

#include "fmt/format.h"

#include <algorithm>
#ifdef _WIN32
#include <process.h>
#else
#include <unistd.h>
#endif
#include <filesystem>
#include <fstream>
#include <cctype>
#include <cstdlib>
#include <map>
#include <set>
#include <sstream>

namespace fs = std::filesystem;

namespace hs::quests {

namespace {

std::string Normal(const std::string& path)
{
	std::error_code ec;
	auto p = fs::absolute(fs::path{path}, ec);
	if (ec) {
		p = fs::path{path};
	}
	return p.lexically_normal().generic_string();
}

bool ReadFile(const std::string& path, std::string& out)
{
	std::ifstream f(path, std::ios::binary);
	if (!f) {
		return false;
	}
	std::ostringstream s;
	s << f.rdbuf();
	out = s.str();
	return true;
}

bool WriteFileAtomic(const fs::path& path, const std::string& body)
{
	std::error_code ec;
	fs::create_directories(path.parent_path(), ec);
	// zones share the cache folder: write a private temporary file and rename it over the old one
#ifdef _WIN32
	const auto pid = ::_getpid();
#else
	const auto pid = ::getpid();
#endif
	const auto tmp = path.string() + fmt::format(".tmp{}", static_cast<unsigned long>(pid));
	{
		std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
		if (!f) {
			return false;
		}
		f.write(body.data(), static_cast<std::streamsize>(body.size()));
		if (!f) {
			return false;
		}
	}
	fs::rename(tmp, path, ec);
	if (ec) {
		fs::remove(tmp, ec);
		return false;
	}
	return true;
}

bool Hidden(const fs::path& relative)
{
	for (const auto& part : relative) {
		const auto s = part.generic_string();
		if (!s.empty() && s[0] == '.') {
			return true;
		}
	}
	return false;
}

// a key's extension with its dot ("lua_modules/x.lua" -> ".lua"), "" when the file name has none
std::string Extension(const std::string& key)
{
	const auto slash = key.rfind('/');
	const auto dot   = key.rfind('.');
	return dot == std::string::npos || (slash != std::string::npos && dot < slash) ? std::string() : key.substr(dot);
}

// keys below these attach only by their path: they are modules and mods, not quests
bool ModuleKey(const std::string& key)
{
	return key.rfind("lua_modules/", 0) == 0 || key.rfind("plugins/", 0) == 0 || key.rfind("mods/", 0) == 0;
}

// The literal target of a quest.<kind>(...) header, read with a small scanner over Lua's syntax.
struct Header {
	std::string                        kind;
	std::string                        positional; // quest.npc(1234, ...) or quest.item("script", ...)
	bool                               positional_number = false;
	std::map<std::string, std::string> fields;     // quest.npc({zone = "qeynos2", file = "Guard_Bob"}, ...)
};

class Scanner {
public:
	Scanner(const std::string& s, size_t i) : m_s(s), m_i(i) {}

	void Space()
	{
		while (m_i < m_s.size() && (m_s[m_i] == ' ' || m_s[m_i] == '\t' || m_s[m_i] == '\r' || m_s[m_i] == '\n')) {
			m_i++;
		}
	}

	bool Eat(char c)
	{
		Space();
		if (m_i < m_s.size() && m_s[m_i] == c) {
			m_i++;
			return true;
		}
		return false;
	}

	bool Name(std::string& out)
	{
		Space();
		const auto start = m_i;
		while (m_i < m_s.size() && (std::isalnum(static_cast<unsigned char>(m_s[m_i])) || m_s[m_i] == '_')) {
			m_i++;
		}
		out = m_s.substr(start, m_i - start);
		return !out.empty() && !std::isdigit(static_cast<unsigned char>(out[0]));
	}

	// a string, number or boolean literal; number tells which
	bool Value(std::string& out, bool& number)
	{
		Space();
		number = false;
		if (m_i >= m_s.size()) {
			return false;
		}
		const char q = m_s[m_i];
		if (q == '"' || q == '\'') {
			out.clear();
			for (m_i++; m_i < m_s.size() && m_s[m_i] != q; m_i++) {
				if (m_s[m_i] == '\\' || m_s[m_i] == '\n') {
					return false; // escapes are not worth reading for a target
				}
				out += m_s[m_i];
			}
			return m_i++ < m_s.size();
		}
		if (std::isdigit(static_cast<unsigned char>(q))) {
			const auto start = m_i;
			while (m_i < m_s.size() && std::isdigit(static_cast<unsigned char>(m_s[m_i]))) {
				m_i++;
			}
			out    = m_s.substr(start, m_i - start);
			number = true;
			return true;
		}
		std::string word;
		if (Name(word) && (word == "true" || word == "false")) {
			out = word;
			return true;
		}
		return false;
	}

	bool Table(std::map<std::string, std::string>& fields)
	{
		if (!Eat('{')) {
			return false;
		}
		while (!Eat('}')) {
			std::string key, value;
			bool        number = false;
			if (Eat('[')) {
				if (!Value(key, number) || !Eat(']')) {
					return false;
				}
			}
			else if (!Name(key)) {
				return false;
			}
			if (!Eat('=') || !Value(value, number)) {
				return false;
			}
			fields[key] = value;
			if (!Eat(',') && !Eat(';')) {
				return Eat('}');
			}
		}
		return true;
	}

private:
	const std::string& m_s;
	size_t             m_i;
};

const std::set<std::string> kAttachKinds = {
	"npc", "global_npc", "player", "global_player", "item", "spell", "encounter", "zone", "global_zone", "bot",
	"global_bot", "merc", "global_merc",
};

bool ReadHeader(const std::string& body, Header& h)
{
	for (size_t line = 0; line < body.size();) {
		const auto end = std::min(body.find('\n', line), body.size());
		if (body.compare(line, 6, "quest.") == 0) {
			Scanner sc(body, line + 6);
			if (!sc.Name(h.kind) || !kAttachKinds.count(h.kind) || !sc.Eat('(')) {
				line = end + 1;
				continue; // quest.say(...) and the like at the top level
			}
			if (sc.Table(h.fields)) {
				return sc.Eat(',') || sc.Eat(')');
			}
			Scanner pos(body, line + 6);
			std::string kind;
			pos.Name(kind);
			pos.Eat('(');
			return pos.Value(h.positional, h.positional_number) && (pos.Eat(',') || pos.Eat(')'));
		}
		line = end + 1;
	}
	return false;
}

// a value that can be one part of a path
bool PathPart(const std::string& v)
{
	return !v.empty() && v.size() <= 128 && v[0] != '.' && v.find_first_of("/\\") == std::string::npos &&
	       v.find('\0') == std::string::npos;
}

} // namespace

std::string ScriptStore::AttachStem(const std::string& body)
{
	Header h;
	if (!ReadHeader(body, h)) {
		return {};
	}
	auto field = [&](const char* name) {
		auto it = h.fields.find(name);
		return it == h.fields.end() ? std::string() : it->second;
	};

	if (h.kind.rfind("global_", 0) == 0) {
		return "global/" + h.kind;
	}

	const auto zone    = field("zone");
	const auto version = field("version");
	if ((!zone.empty() && !PathPart(zone)) || (!version.empty() && !std::all_of(version.begin(), version.end(), ::isdigit))) {
		return {};
	}
	const std::string base = zone.empty() ? "global" : version.empty() ? zone : zone + "/v" + version;

	std::string leaf;
	if (h.kind == "npc") {
		auto name = field("name");
		std::replace(name.begin(), name.end(), ' ', '_');
		leaf = !field("id").empty() ? field("id") : !name.empty() ? name : !field("file").empty() ? field("file")
			: field("default") == "true" ? "default" : "";
		if (leaf.empty() && !h.positional.empty()) {
			leaf = h.positional;
			std::replace(leaf.begin(), leaf.end(), ' ', '_');
		}
	}
	else if (h.kind == "player" || h.kind == "zone" || h.kind == "bot" || h.kind == "merc") {
		return base + "/" + h.kind;
	}
	else if (h.kind == "item") {
		leaf = !field("file").empty() ? field("file") : !field("script").empty() ? field("script") : h.positional;
		leaf = leaf.empty() ? "" : "items/" + leaf;
	}
	else if (h.kind == "spell") {
		leaf = !field("id").empty() ? field("id") : !field("file").empty() ? field("file") : h.positional;
		leaf = leaf.empty() ? "" : "spells/" + leaf;
	}
	else if (h.kind == "encounter") {
		leaf = !field("name").empty() ? field("name") : !field("file").empty() ? field("file") : h.positional;
		leaf = leaf.empty() ? "" : "encounters/" + leaf;
	}
	const auto slash = leaf.find('/');
	if (leaf.empty() || !PathPart(slash == std::string::npos ? leaf : leaf.substr(slash + 1))) {
		return {};
	}
	return base + "/" + leaf;
}

bool ScriptStore::SafeKey(const std::string& key)
{
	if (key.empty() || key[0] == '/' || key.find("//") != std::string::npos || key.find('\\') != std::string::npos || key.find('\0') != std::string::npos) {
		return false;
	}
	for (const auto& part : fs::path{key}) {
		const auto s = part.generic_string();
		if (s == ".." || s == "." || s.empty()) {
			return false;
		}
	}
	return !Hidden(fs::path{key});
}

namespace {

bool WordChar(char c)
{
	return std::isalnum(static_cast<unsigned char>(c)) || c == '_';
}

bool Blank(char c)
{
	return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

// `word` standing alone (not part of a longer name) at `at`
bool WordAt(const std::string& body, size_t at, const std::string& word)
{
	return body.compare(at, word.size(), word) == 0 && (at == 0 || !WordChar(body[at - 1])) &&
	       (at + word.size() >= body.size() || !WordChar(body[at + word.size()]));
}

// whether `word` appears alone followed by blanks and then `next`; with assign, `next` is '=' and not '=='
bool WordThen(const std::string& body, const std::string& word, const std::string& next, bool assign = false)
{
	for (size_t at = body.find(word); at != std::string::npos; at = body.find(word, at + 1)) {
		if (!WordAt(body, at, word)) {
			continue;
		}
		size_t i = at + word.size();
		while (i < body.size() && Blank(body[i])) {
			i++;
		}
		if (body.compare(i, next.size(), next) != 0) {
			continue;
		}
		if (assign && i + 1 < body.size() && body[i + 1] == '=') {
			continue;
		}
		return true;
	}
	return false;
}

// `first` then at least one blank then `second` (`function event_say`, `sub EVENT_SAY`)
bool WordsApart(const std::string& body, const std::string& first, const std::string& second)
{
	for (size_t at = body.find(first); at != std::string::npos; at = body.find(first, at + 1)) {
		if (!WordAt(body, at, first)) {
			continue;
		}
		size_t i = at + first.size();
		const size_t blanks = i;
		while (i < body.size() && Blank(body[i])) {
			i++;
		}
		if (i > blanks && WordAt(body, i, second)) {
			return true;
		}
	}
	return false;
}

// at '[': a long bracket ([[ ]], [==[ ]==]) is skipped and true returned; anything else leaves i and is false
bool SkipLongBracket(const std::string& s, size_t& i)
{
	size_t j = i + 1;
	while (j < s.size() && s[j] == '=') {
		j++;
	}
	if (j >= s.size() || s[j] != '[') {
		return false;
	}
	const std::string close = "]" + std::string(j - i - 1, '=') + "]";
	const auto        end   = s.find(close, j + 1);
	i = end == std::string::npos ? s.size() : end + close.size();
	return true;
}

// blanks and Lua comments (-- to the end of the line, --[[ ]])
void SkipTrivia(const std::string& s, size_t& i)
{
	while (i < s.size()) {
		if (Blank(s[i])) {
			i++;
		}
		else if (s.compare(i, 2, "--") == 0) {
			i += 2;
			if (i < s.size() && s[i] == '[' && SkipLongBracket(s, i)) {
				continue;
			}
			const auto nl = s.find('\n', i);
			i = nl == std::string::npos ? s.size() : nl + 1;
		}
		else {
			return;
		}
	}
}

// a string literal at i is skipped and true returned
bool SkipString(const std::string& s, size_t& i)
{
	if (s[i] == '"' || s[i] == '\'') {
		const char q = s[i++];
		while (i < s.size() && s[i] != q && s[i] != '\n') {
			i += s[i] == '\\' ? 2 : 1;
		}
		i = std::min(i + 1, s.size());
		return true;
	}
	return s[i] == '[' && SkipLongBracket(s, i);
}

// Moves i over one Lua expression (a function body included) to the ',' ';' or closing bracket that ends it,
// counting brackets and the blocks function/if/do/repeat ... end/until; false when the body ends first
bool SkipExpression(const std::string& s, size_t& i)
{
	int brackets = 0;
	int blocks   = 0;
	while (true) {
		SkipTrivia(s, i);
		if (i >= s.size()) {
			return false;
		}
		const char c = s[i];
		if (SkipString(s, i)) {
			continue;
		}
		if (WordChar(c)) {
			const size_t start = i;
			while (i < s.size() && WordChar(s[i])) {
				i++;
			}
			auto is = [&](const char* w) { return s.compare(start, i - start, w) == 0; };
			if (is("function") || is("if") || is("do") || is("repeat")) {
				blocks++;
			}
			else if (is("end") || is("until")) {
				blocks--;
			}
			continue;
		}
		if (brackets == 0 && blocks <= 0 && (c == ',' || c == ';' || c == ')' || c == '}' || c == ']')) {
			return true;
		}
		if (c == '(' || c == '{' || c == '[') {
			brackets++;
		}
		else if (c == ')' || c == '}' || c == ']') {
			brackets--;
		}
		i++;
	}
}

// The top-level keys (`say = ...`, `["say"] = ...`) of the handler table, the second argument of the quest.npc( at
// i (just past its parenthesis), added to keys
void NpcTableKeys(const std::string& s, size_t i, std::set<std::string>& keys)
{
	if (!SkipExpression(s, i) || s[i] != ',') {
		return;
	}
	i++;
	SkipTrivia(s, i);
	if (i >= s.size() || s[i] != '{') {
		return;
	}
	i++;
	while (true) {
		SkipTrivia(s, i);
		if (i >= s.size() || s[i] == '}') {
			return;
		}
		// `name =` or `["name"] =` (not `==`); anything else is a value without a key
		size_t      j = i;
		std::string key;
		if (WordChar(s[j]) && !std::isdigit(static_cast<unsigned char>(s[j]))) {
			while (j < s.size() && WordChar(s[j])) {
				key += s[j++];
			}
		}
		else if (s[j] == '[') {
			j++;
			SkipTrivia(s, j);
			if (j < s.size() && (s[j] == '"' || s[j] == '\'')) {
				const char q = s[j++];
				while (j < s.size() && s[j] != q && s[j] != '\\' && s[j] != '\n') {
					key += s[j++];
				}
				if (j < s.size() && s[j] == q) {
					j++;
					SkipTrivia(s, j);
					if (j < s.size() && s[j] == ']') {
						j++;
					}
					else {
						key.clear();
					}
				}
				else {
					key.clear();
				}
			}
		}
		if (!key.empty()) {
			SkipTrivia(s, j);
			if (j < s.size() && s[j] == '=' && (j + 1 >= s.size() || s[j + 1] != '=')) {
				keys.insert(key);
				i = j + 1;
			}
		}
		if (!SkipExpression(s, i) || (s[i] != ',' && s[i] != ';')) {
			return;
		}
		i++;
	}
}

// The handler table keys of every line that starts with quest.npc( (the quest format's header, docs/server/quests.md)
std::set<std::string> NpcHandlerKeys(const std::string& body)
{
	std::set<std::string> keys;
	for (size_t line = 0; line < body.size();) {
		size_t i = line;
		while (i < body.size() && (body[i] == ' ' || body[i] == '\t')) {
			i++;
		}
		if (body.compare(i, 10, "quest.npc(") == 0) {
			NpcTableKeys(body, i + 10, keys);
		}
		const auto end = body.find('\n', line);
		if (end == std::string::npos) {
			break;
		}
		line = end + 1;
	}
	return keys;
}

std::map<std::string, std::string> ReadIndex(Database& db, bool& ok)
{
	std::map<std::string, std::string> index;
	auto r = db.QueryDatabase("SELECT path, checksum FROM quest_scripts");
	ok = r.Success();
	for (auto row = r.begin(); row != r.end(); ++row) {
		index[row[0]] = row[1];
	}
	return index;
}

} // namespace

uint8_t ScriptStore::Handlers(const std::string& body)
{
	const auto keys = NpcHandlerKeys(body);
	auto has = [&](const char* event, const char* perl, const char* field) {
		return WordsApart(body, "function", event) || WordThen(body, event, "=", true) || WordsApart(body, "sub", perl) ||
		       keys.count(field) > 0;
	};
	uint8_t mask = 0;
	if (has("event_trade", "EVENT_ITEM", "trade")) {
		mask |= kHandlerTrade;
	}
	if (has("event_say", "EVENT_SAY", "say")) {
		mask |= kHandlerSay;
	}
	return mask;
}

std::string ScriptStore::DataName(const std::string& body)
{
	auto name_char = [](char c) {
		return std::isalnum(static_cast<unsigned char>(c)) || c == '_' || c == '#' || c == '.' || c == '/' || c == '-';
	};
	for (size_t line = 0; line < body.size();) {
		size_t i = line;
		while (i < body.size() && (body[i] == ' ' || body[i] == '\t')) {
			i++;
		}
		if (body.compare(i, 10, "quest.data") == 0 && (i + 10 >= body.size() || !WordChar(body[i + 10]))) {
			i += 10;
			while (i < body.size() && (body[i] == ' ' || body[i] == '\t')) {
				i++;
			}
			const bool paren = i < body.size() && body[i] == '(';
			if (paren) {
				i++;
				while (i < body.size() && (body[i] == ' ' || body[i] == '\t')) {
					i++;
				}
			}
			if (i < body.size() && (body[i] == '"' || body[i] == '\'')) {
				const char  q = body[i++];
				std::string name;
				while (i < body.size() && body[i] != q && name_char(body[i]) && name.size() <= kDataNameMax) {
					name += body[i++];
				}
				// a literal name only: an escape, a line end or a name that cannot be a quest's is not recorded
				if (i < body.size() && body[i] == q && !name.empty() && name.size() <= kDataNameMax &&
					name.find("..") == std::string::npos && name[0] != '/') {
					// the whole first argument: `quest.data("a/" .. b)` names no literal quest
					size_t j = i + 1;
					while (j < body.size() && (body[j] == ' ' || body[j] == '\t')) {
						j++;
					}
					const char next = j < body.size() ? body[j] : '\n';
					if (paren ? (next == ')' || next == ',') : next != '.') {
						return name;
					}
				}
			}
		}
		const auto end = body.find('\n', line);
		if (end == std::string::npos) {
			break;
		}
		line = end + 1;
	}
	return {};
}

bool ScriptStore::IsStale(const std::string& checksum, const char* attach_sum, bool handlers_is_null)
{
	return attach_sum == nullptr || checksum != attach_sum || handlers_is_null;
}

uint8_t ScriptStore::HandlersOf(const std::string& key) const
{
	const auto st = Current();
	auto       it = st->handlers.find(key);
	return it == st->handlers.end() ? 0 : it->second;
}

std::string ScriptStore::DataNameOf(const std::string& key) const
{
	const auto st = Current();
	auto       it = st->data_names.find(key);
	return it == st->data_names.end() ? std::string() : it->second;
}

namespace {
// the snapshot a zone thread pinned at its last quest reload (Pin), and the store it belongs to: class Z, per zone
// (zone-hosts.md 3.10, H5-3d)
thread_local std::shared_ptr<const void> t_pinned_state;
thread_local const void*                 t_pinned_store = nullptr;
} // namespace

std::shared_ptr<const ScriptStore::State> ScriptStore::Current() const
{
	if (t_pinned_store == this && t_pinned_state) {
		return std::static_pointer_cast<const State>(t_pinned_state);
	}
	return m_state.Get();
}

void ScriptStore::Pin()
{
	t_pinned_state = m_state.Get();
	t_pinned_store = this;
}

void ScriptStore::Unpin()
{
	if (t_pinned_store == this) {
		t_pinned_state.reset();
		t_pinned_store = nullptr;
	}
}

bool ScriptStore::PinnedHere() const
{
	return t_pinned_store == this && t_pinned_state != nullptr;
}

ScriptStore& ScriptStore::Instance()
{
	static ScriptStore store;
	return store;
}

std::string ScriptStore::Checksum(const std::string& body)
{
	MD5 m(body.data(), static_cast<uint32>(body.size()));
	return std::string(static_cast<const char*>(m));
}

bool ScriptStore::EnsureTable(Database& db)
{
	// the statements are in the engine DDL registry (common/database/engine_ddl.cpp, hot-patch-ops.md 5.4).
	// attach is AttachStem(body), handlers Handlers(body) and data_name DataName(body) for the body whose checksum
	// is attach_sum ("", 0 and NULL when it has no header, handler or quest.data call). A handlers column added here
	// is NULL in every row, so the next load computes them all once (IsStale). data_name (quest-data.md 10, slice Q6)
	// may be missing from a table an older build made: NULL is a valid value there (no quest.data call), so the
	// registry entry quest_scripts.columns NULLs every handlers when it adds data_name (its follow-up), wherever it
	// runs: here in create mode, or world database:updates --phase expand before this process starts
	return hs::db::EnsureEngineDdl(db, "quest_scripts") && hs::db::EnsureEngineDdl(db, "quest_scripts.columns");
}

void ScriptStore::LoadRoots(State& st)
{
	st.roots.clear();
	auto add = [&](const std::string& dir, const std::string& prefix) {
		if (dir.empty()) {
			return;
		}
		auto d = Normal(dir);
		if (d.empty() || d.back() != '/') {
			d += '/';
		}
		st.roots.push_back({d, prefix});
	};

	auto pm = PathManager::Instance();
	for (const auto& d : pm->GetLuaModulePaths()) {
		add(d, "lua_modules/");
	}
	for (const auto& d : pm->GetPluginPaths()) {
		add(d, "plugins/");
	}
	add(pm->GetLuaModsPath(), "mods/");
	for (const auto& d : pm->GetQuestPaths()) {
		add(d, "");
	}
	SortRoots(st);
}

void ScriptStore::SortRoots(State& st)
{
	// the most specific folder wins (lua_modules may sit inside the quests folder)
	std::stable_sort(st.roots.begin(), st.roots.end(), [](const Root& a, const Root& b) {
		return a.dir.size() > b.dir.size();
	});
}

void ScriptStore::SetForTest(
	const std::vector<std::pair<std::string, std::string>>& roots,
	const std::vector<std::string>&                         keys,
	const std::vector<std::pair<std::string, std::string>>& attach,
	const std::vector<std::pair<std::string, uint8_t>>&     handlers,
	const std::vector<std::pair<std::string, std::string>>& data_names,
	Database*                                              db
)
{
	State st;
	for (const auto& [dir, prefix] : roots) {
		auto d = Normal(dir);
		if (d.back() != '/') {
			d += '/';
		}
		st.roots.push_back({d, prefix});
	}
	SortRoots(st);
	for (const auto& k : keys) {
		st.index.emplace(k, "");
	}
	st.enabled = !keys.empty();
	st.db      = db;
	for (const auto& [k, h] : handlers) {
		if (h) {
			st.handlers[k] = h;
		}
	}
	for (const auto& [k, n] : data_names) {
		if (!n.empty()) {
			st.data_names[k] = n;
		}
	}
	BuildTargets(st, {attach.begin(), attach.end()});
	m_state.Publish(std::move(st));
	Unpin(); // the test reads what it set
}

void ScriptStore::Load(Database& db)
{
	// Built aside and published whole: readers on other threads keep the state they hold (slice H5-2).
	// Outside any unit (world-ha.md 6.3, W5-5b): a load makes and alters quest_scripts (DDL, refused inside a unit
	// that has written, which would fail the boot's, shutdown's or tick's unit) and fills the attach cache under a
	// named lock. It is store upkeep, not part of the action that asked for a reload.
	hs::db::OutsideUnit outside_unit;
	State st;
	st.db = &db;
	LoadRoots(st);

	// Use the host's latest publication, not a zone's older pinned view. A transient
	// failure during takeover must not switch database quests to unrelated files.
	auto failed = [&](const char* operation) {
		const auto previous = m_state.Get();
		if (previous->enabled && previous->db == &db) {
			LogError("quest_scripts could not be {}: keeping the last database index", operation);
			return;
		}
		LogError("quest_scripts could not be {}: quests load from disk", operation);
		m_state.Publish(std::move(st));
	};
	if (!EnsureTable(db)) {
		failed("created");
		return;
	}

	bool ok    = false;
	auto index = ReadIndex(db, ok);
	if (!ok) {
		failed("read");
		return;
	}
	for (auto& [k, v] : index) {
		st.index.emplace(k, v);
	}
	BuildTargets(st, LoadAttach(st, db));

	const auto source = EQEmuConfig::get() ? EQEmuConfig::get()->QuestSource : std::string();
	st.enabled        = !st.index.empty() && source != "files";

	if (st.enabled) {
		LogInfo("Quests load from the content database ([{}] scripts)", st.index.size());
	}
	else if (!st.index.empty()) {
		LogInfo("Quests load from disk (hailstorm.json quests.source is files; the database holds [{}])", st.index.size());
	}
	m_state.Publish(std::move(st));
}

std::string ScriptStore::Key(const std::string& path) const
{
	return KeyIn(*Current(), path);
}

std::string ScriptStore::KeyIn(const State& st, const std::string& path)
{
	const auto p = Normal(path);
	for (const auto& r : st.roots) {
		if (p.size() > r.dir.size() && p.compare(0, r.dir.size(), r.dir) == 0) {
			return r.prefix + p.substr(r.dir.size());
		}
	}
	return {};
}

bool ScriptStore::Exists(const std::string& path) const
{
	const auto st = Current();
	if (st->enabled) {
		const auto key = KeyIn(*st, path);
		if (!key.empty()) {
			return st->targets.count(key) > 0;
		}
	}
	return File::Exists(path);
}

std::string ScriptStore::Resolve(const std::string& key) const
{
	return ResolveIn(*Current(), key);
}

std::string ScriptStore::ResolveIn(const State& st, const std::string& key)
{
	auto it = st.targets.find(key);
	return it == st.targets.end() ? std::string() : it->second;
}

std::unordered_map<std::string, std::string> ScriptStore::LoadAttach(State& st, Database& db)
{
	std::unordered_map<std::string, std::string> attach;
	std::vector<std::string>                     stale;
	// the rows read from a current body go to attach and st.handlers, the others to stale
	auto scan = [&]() {
		attach.clear();
		stale.clear();
		st.handlers.clear();
		st.data_names.clear();
		auto r = db.QueryDatabase("SELECT path, checksum, attach, attach_sum, handlers, data_name FROM quest_scripts");
		for (auto row = r.begin(); row != r.end(); ++row) {
			if (ModuleKey(row[0])) {
				continue;
			}
			if (row[2] && !IsStale(row[1], row[3], row[4] == nullptr)) {
				if (row[2][0]) {
					attach[row[0]] = row[2];
				}
				const auto mask = static_cast<uint8_t>(std::strtoul(row[4], nullptr, 10));
				if (mask) {
					st.handlers[row[0]] = mask;
				}
				if (row[5] && row[5][0]) {
					st.data_names[row[0]] = row[5];
				}
			}
			else {
				stale.emplace_back(row[0]);
			}
		}
	};
	scan();
	if (stale.empty()) {
		return attach;
	}

	// After a deploy adds a column (every row stale) or a large import, every zone that boots finds the same stale
	// rows. One process fills them at a time: the others wait here, then read again and find the rows filled. When
	// the lock is not had (a wait over 60 s, an error) this process fills them on its own, as it would without it.
	// The wait is asked for in 1 s steps (60 at most), not as one 60 s statement: a host's content session has a 3 s
	// read timeout at Hailstorm:UnitMode 2 or more (slice DBT, zone-state.md 16.17), and one long wait would end in a
	// lost connection that holds the session, and every zone reading quest bodies through it, down. Each step answers
	// 0 within its second while another process fills; NULL (an error) or a failed statement ends the wait.
	bool locked = false;
	for (int step = 0; step < 60; ++step) {
		auto lock = db.QueryDatabase("SELECT GET_LOCK('hs_quest_scripts_fill', 1)");
		if (!lock.Success() || lock.RowCount() == 0 || !lock.begin()[0]) {
			break;
		}
		if (std::string(lock.begin()[0]) == "1") {
			locked = true;
			break;
		}
	}
	struct Unlock {
		Database& db;
		bool      held;
		~Unlock()
		{
			if (held) {
				db.QueryDatabase("SELECT RELEASE_LOCK('hs_quest_scripts_fill')");
			}
		}
	} unlock{db, locked};
	if (locked) {
		scan();
	}
	else {
		LogWarning("Quest scripts: lock hs_quest_scripts_fill not had; reading the stale rows without it");
	}
	if (!stale.empty()) {
		LogInfo("Quest scripts whose header and handlers are read again [{}]", stale.size());
	}

	// scripts added or changed since their header was last read (or never scanned for handlers): read them now
	// and keep the result for the next load
	for (size_t i = 0; i < stale.size(); i += 500) {
		std::string in;
		for (size_t j = i; j < std::min(stale.size(), i + 500); j++) {
			in += fmt::format("{}'{}'", in.empty() ? "" : ",", db.Escape(stale[j]));
		}
		auto b = db.QueryDatabase(
			fmt::format("SELECT path, checksum, LENGTH(body), body FROM quest_scripts WHERE path IN ({})", in)
		);
		std::string set_attach, set_sum, set_handlers, set_data;
		for (auto row = b.begin(); row != b.end(); ++row) {
			const std::string body(row[3] ? row[3] : "", row[3] ? std::stoul(row[2]) : 0);
			const auto        stem = AttachStem(body);
			const auto        mask = Handlers(body);
			const auto        data = DataName(body);
			if (!stem.empty()) {
				attach[row[0]] = stem;
			}
			if (mask) {
				st.handlers[row[0]] = mask;
			}
			if (!data.empty()) {
				st.data_names[row[0]] = data;
			}
			const auto key = db.Escape(row[0]);
			set_attach += fmt::format(" WHEN '{}' THEN '{}'", key, db.Escape(stem));
			set_sum += fmt::format(" WHEN '{}' THEN '{}'", key, row[1]);
			set_handlers += fmt::format(" WHEN '{}' THEN {}", key, mask);
			set_data += fmt::format(
				" WHEN '{}' THEN {}", key, data.empty() ? std::string("NULL") : fmt::format("'{}'", db.Escape(data))
			);
		}
		if (!set_attach.empty()) {
			// updated_at keeps its value: this is the server's note, not an edit. The checksum is matched too, so
			// a body changed since it was read here is not marked current.
			auto u = db.QueryDatabase(fmt::format(
				"UPDATE quest_scripts SET attach = CASE path{} END, attach_sum = CASE path{} END, "
				"handlers = CASE path{} END, data_name = CASE path{} END, updated_at = updated_at "
				"WHERE path IN ({}) AND checksum = CASE path{} END",
				set_attach, set_sum, set_handlers, set_data, in, set_sum
			));
			if (!u.Success()) {
				// the rows stay stale and are read again at the next load; this load uses what it computed
				LogWarning("Quest scripts: storing the header and handlers of [{}] scripts failed", b.RowCount());
			}
		}
	}
	return attach;
}

void ScriptStore::BuildTargets(State& st, const std::unordered_map<std::string, std::string>& attach)
{
	st.targets.clear();
	std::vector<std::string> keys;
	keys.reserve(st.index.size());
	for (const auto& [k, v] : st.index) {
		keys.push_back(k);
	}
	std::sort(keys.begin(), keys.end());

	// a header names the script's place; scripts without one keep their path, unless a header took it
	size_t headers = 0;
	for (const auto& key : keys) {
		auto a = attach.find(key);
		if (a == attach.end() || ModuleKey(key)) {
			continue;
		}
		const auto target = a->second + Extension(key);
		auto [it, added]  = st.targets.emplace(target, key);
		if (!added) {
			LogWarning("Quest scripts [{}] and [{}] both attach to [{}]: [{}] is used", it->second, key, target, it->second);
			continue;
		}
		headers++;
	}
	for (const auto& key : keys) {
		if (attach.count(key) && !ModuleKey(key)) {
			continue;
		}
		auto [it, added] = st.targets.emplace(key, key);
		if (!added) {
			LogInfo("Quest script [{}] is not used: [{}] attaches there", key, it->second);
		}
	}
	if (headers) {
		LogInfo("Quest scripts attached by their headers [{}]", headers);
	}
}

bool ScriptStore::ReadStored(const State& st, const std::string& key, std::string& out)
{
	if (!st.db) {
		return false;
	}
	auto r = st.db->QueryDatabase(
		fmt::format("SELECT LENGTH(body), body FROM quest_scripts WHERE path = '{}'", st.db->Escape(key))
	);
	if (!r.Success() || r.RowCount() == 0) {
		return false;
	}
	auto row = r.begin();
	// the length, not the first NUL, ends the body
	out.assign(row[1] ? row[1] : "", row[1] ? std::stoul(row[0]) : 0);
	return true;
}

bool ScriptStore::Read(const std::string& path, std::string& out) const
{
	const auto st = Current();
	if (st->enabled) {
		const auto key = KeyIn(*st, path);
		if (!key.empty()) {
			const auto stored = ResolveIn(*st, key);
			return !stored.empty() && ReadStored(*st, stored, out);
		}
	}
	return ReadFile(path, out);
}

std::vector<std::string> ScriptStore::List(const std::string& prefix) const
{
	const auto               st = Current();
	std::vector<std::string> keys;
	for (const auto& [k, v] : st->index) {
		if (k.compare(0, prefix.size(), prefix) == 0) {
			keys.push_back(k);
		}
	}
	std::sort(keys.begin(), keys.end());
	return keys;
}

bool ScriptStore::ReadFolder(const std::string& dir, Folder& out, std::string& error)
{
	out = {};
	std::error_code ec;
	if (!fs::is_directory(dir, ec)) {
		error = fmt::format("[{}] is not a folder", dir);
		return false;
	}
	const std::string data_folder = data::kFolder;
	for (auto it = fs::recursive_directory_iterator(dir, ec); !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
		const auto rel = fs::relative(it->path(), dir, ec);
		if (Hidden(rel)) {
			if (it->is_directory()) {
				it.disable_recursion_pending();
			}
			continue;
		}
		if (!it->is_regular_file()) {
			continue;
		}
		const auto key = rel.generic_string();
		if (!SafeKey(key) || key.size() > 255) {
			error = fmt::format("[{}] cannot be stored (path too long or not plain)", key);
			return false;
		}
		std::string body;
		if (!ReadFile(it->path().string(), body)) {
			error = fmt::format("[{}] could not be read", it->path().string());
			return false;
		}
		if (key.compare(0, data_folder.size(), data_folder) != 0) {
			out.scripts.emplace(key, std::move(body));
			continue;
		}

		// quest data: quest_data/<name>.json holding the document of quest <name>
		std::string name;
		if (!data::NameOfFileKey(key, name)) {
			error = fmt::format("[{}] is not a quest data file ({}<quest name>.json)", key, data_folder);
			return false;
		}
		data::Quest q;
		std::string why;
		if (!data::Parse(body, q, why)) {
			error = fmt::format("[{}]: {}", key, why);
			return false;
		}
		if (q.name != name) {
			error = fmt::format("[{}] holds quest [{}]: a quest's file is {}", key, q.name, data::FileKey(q.name));
			return false;
		}
		out.data.emplace(name, data::Canonical(q));
	}
	if (ec) {
		error = fmt::format("[{}] could not be listed: {}", dir, ec.message());
		return false;
	}
	return true;
}

std::vector<std::string> ScriptStore::Differences(const std::map<std::string, std::string>& index,
	const std::map<std::string, std::string>& drafts, const Folder& expect)
{
	std::set<std::string> out;
	for (const auto& [key, sum] : index) {
		auto e = expect.scripts.find(key);
		if (e == expect.scripts.end() || Checksum(e->second) != sum) {
			out.insert(key);
		}
	}
	for (const auto& [key, body] : expect.scripts) {
		if (!index.count(key)) {
			out.insert(key);
		}
	}
	for (const auto& [name, json] : drafts) {
		auto e = expect.data.find(name);
		if (e == expect.data.end() || e->second != json) {
			out.insert(data::FileKey(name));
		}
	}
	for (const auto& [name, json] : expect.data) {
		if (!drafts.count(name)) {
			out.insert(data::FileKey(name));
		}
	}
	return {out.begin(), out.end()};
}

hs::audit::Entry ScriptStore::DraftAudit(const std::string& name, const std::optional<std::string>& before,
	const std::optional<std::string>& after, const std::string& who, const std::string& dir)
{
	return data::ImportAuditEntry(
		name, before, after, who,
		fmt::format("{} by quests:import of {}", after ? (before ? "changed" : "added") : "removed", dir)
	);
}

bool ScriptStore::Import(Database& db, const std::string& dir, Report& report, std::string& error)
{
	return Import(db, dir, report, error, ImportOptions{});
}

bool ScriptStore::Import(Database& db, const std::string& dir, Report& report, std::string& error,
	const ImportOptions& options)
{
	report = {};

	// the whole folder is read and checked before the database is touched
	Folder folder;
	if (!ReadFolder(dir, folder, error)) {
		return false;
	}
	const auto& files = folder.scripts;

	if (!EnsureTable(db)) {
		error = "quest_scripts could not be created";
		return false;
	}
	if (!data::EnsureTables(db, error)) {
		return false;
	}
	// the audit rows go in the import's transaction; CREATE TABLE would commit it, so the table is made first, and an
	// import that cannot be audited does not run
	if (std::string why; !hs::audit::EnsureTable(db, &why)) {
		error = fmt::format("the audit log [{}] could not be made: {}", hs::audit::kTable, why);
		return false;
	}

	// drafts are content: no import while an apply or a publish reads them (docs/server/step4-plan.md, locks)
	auto lock = db.QueryDatabase("SELECT GET_LOCK('hs_content_publish', 10)");
	if (!lock.Success() || lock.RowCount() == 0 || !lock.begin()[0] || std::string(lock.begin()[0]) != "1") {
		error = "content is being published (lock hs_content_publish is held): try again";
		return false;
	}
	struct Unlock {
		Database& db;
		~Unlock() { db.QueryDatabase("SELECT RELEASE_LOCK('hs_content_publish')"); }
	} unlock{db};

	// One strict transaction (common/dbcore.h) covers the reads and every write: a statement that fails, or a lost
	// connection, latches the failure and stops all later statements, so a reconnect cannot commit the rest of the
	// import one statement at a time on a new session. The reads inside it see the state the writes replace.
	if (!db.TransactionBeginStrict().Success()) {
		error = "the import's transaction could not start";
		return false;
	}
	auto fail = [&](const std::string& what) {
		db.TransactionRollbackStrict();
		error = what;
		return false;
	};

	// GET_LOCK is held by the session that took it: a reconnect between it and START TRANSACTION would lose it
	{
		auto held = db.QueryDatabase(std::string("SELECT IS_USED_LOCK('hs_content_publish') = CONNECTION_ID()"), false);
		if (!held.Success() || held.RowCount() == 0 || !held.begin()[0] || std::string(held.begin()[0]) != "1") {
			return fail("the connection was lost after taking lock hs_content_publish: try again");
		}
	}

	bool ok       = false;
	auto existing = ReadIndex(db, ok);
	if (!ok) {
		return fail("quest_scripts could not be read");
	}

	std::map<std::string, std::string> drafts; // name -> canonical JSON
	std::set<std::string>              draft_names;
	{
		std::string why;
		if (!data::ReadDrafts(db, drafts, why)) {
			if (db.TransactionStrictFailed() || options.expect) {
				return fail("quest data drafts could not be read: " + why);
			}
			// rows no document can hold: the import replaces them all, rewriting every quest of the folder
			LogWarning("Quest data drafts could not be read ({}): every quest of the folder is rewritten", why);
			drafts.clear();
		}
		auto names = db.QueryDatabase(std::string("SELECT name FROM hs_quest"), false);
		if (!names.Success()) {
			return fail("hs_quest could not be read");
		}
		for (auto row = names.begin(); row != names.end(); ++row) {
			draft_names.insert(row[0] ? row[0] : "");
		}
	}

	// the state the caller converted from, read under the lock in this transaction: nothing can change it before
	// the commit
	if (options.expect) {
		const auto diff = Differences(existing, drafts, *options.expect);
		if (!diff.empty()) {
			std::string list;
			for (size_t i = 0; i < diff.size() && i < 20; i++) {
				list += (i ? ", " : "") + diff[i];
			}
			return fail(fmt::format(
				"the database is not the expected folder: {} file(s) differ ({}{}); nothing written", diff.size(), list,
				diff.size() > 20 ? ", ..." : ""
			));
		}
	}

	// write changed and new scripts, a few megabytes per statement
	std::string values;
	auto flush = [&]() {
		if (values.empty()) {
			return true;
		}
		auto r = db.QueryDatabase(
			"INSERT INTO quest_scripts (path, body, checksum, updated_by, attach, attach_sum, handlers, data_name) VALUES " +
			values +
			" ON DUPLICATE KEY UPDATE body = VALUES(body), checksum = VALUES(checksum), updated_by = VALUES(updated_by), "
			"attach = VALUES(attach), attach_sum = VALUES(attach_sum), handlers = VALUES(handlers), "
			"data_name = VALUES(data_name)"
		);
		values.clear();
		return r.Success();
	};
	for (const auto& [key, body] : files) {
		const auto sum = Checksum(body);
		auto e = existing.find(key);
		if (e != existing.end() && e->second == sum) {
			report.same++;
			continue;
		}
		(e == existing.end() ? report.added : report.changed)++;
		if (!values.empty()) {
			values += ",";
		}
		const bool module = ModuleKey(key);
		const auto stem   = module ? std::string() : AttachStem(body);
		const auto mask   = module ? std::string("NULL") : std::to_string(Handlers(body));
		const auto data   = module ? std::string() : DataName(body);
		values += fmt::format(
			"('{}','{}','{}','import','{}','{}',{},{})", db.Escape(key), db.Escape(body), sum, db.Escape(stem), sum, mask,
			data.empty() ? std::string("NULL") : fmt::format("'{}'", db.Escape(data))
		);
		if (values.size() > 4 * 1024 * 1024 && !flush()) {
			return fail("writing quest_scripts failed");
		}
	}
	if (!flush()) {
		return fail("writing quest_scripts failed");
	}

	// scripts the folder does not have (quest_data/ files stored as scripts by an older build go here too)
	for (const auto& [key, sum] : existing) {
		if (!files.count(key)) {
			auto r = db.QueryDatabase(fmt::format("DELETE FROM quest_scripts WHERE path = '{}'", db.Escape(key)));
			if (!r.Success()) {
				return fail("deleting from quest_scripts failed");
			}
			report.removed++;
		}
	}

	// quest data drafts, each with its audit row (DraftAudit; before: the draft as read)
	for (const auto& [name, json] : folder.data) {
		auto d = drafts.find(name);
		if (d != drafts.end() && d->second == json) {
			report.data_same++;
			continue;
		}
		const bool existed = draft_names.count(name) > 0;
		(existed ? report.data_changed : report.data_added)++;
		std::string why;
		if (!data::WriteDraft(db, json, "import", why)) {
			return fail(fmt::format("writing quest data [{}] failed: {}", name, why));
		}
		const auto before = d != drafts.end() ? std::optional<std::string>(d->second) : std::nullopt;
		if (!hs::audit::Write(db, DraftAudit(name, before, json, options.who, dir), &why)) {
			return fail(fmt::format("the audit row of quest data [{}] could not be written: {}", name, why));
		}
	}
	for (const auto& name : draft_names) {
		if (!folder.data.count(name)) {
			std::string why;
			if (!data::DeleteDraft(db, name, why)) {
				return fail(fmt::format("deleting quest data [{}] failed: {}", name, why));
			}
			report.data_removed++;
			auto d            = drafts.find(name);
			const auto before = d != drafts.end() ? std::optional<std::string>(d->second) : std::nullopt;
			if (!hs::audit::Write(db, DraftAudit(name, before, std::nullopt, options.who, dir), &why)) {
				return fail(fmt::format("the audit row of quest data [{}] could not be written: {}", name, why));
			}
		}
	}

	// one row for the import itself (management.md: one row per changed row, plus one per action)
	{
		hs::audit::Entry e;
		e.source      = "cli-local";
		e.admin_name  = options.who;
		e.action      = "quests.import";
		e.result      = "ok";
		e.target_type = "quest_scripts";
		e.target_key  = dir;
		e.message     = fmt::format(
			"scripts {} added, {} changed, {} removed, {} unchanged; quest data drafts {} added, {} changed, {} removed, "
			"{} unchanged",
			report.added, report.changed, report.removed, report.same, report.data_added, report.data_changed,
			report.data_removed, report.data_same
		);
		std::string why;
		if (!hs::audit::Write(db, e, &why)) {
			return fail("the import's audit row could not be written: " + why);
		}
	}

	if (db.TransactionStrictFailed()) {
		return fail("a statement in the import's transaction failed");
	}
	auto r = db.TransactionCommitStrict();
	if (!r.Success()) {
		db.TransactionRollbackStrict();
		error = "commit failed: " + r.ErrorMessage();
		return false;
	}
	return true;
}

bool ScriptStore::WriteFolder(const std::string& dir, const Folder& in, Report& report, std::string& error)
{
	std::error_code ec;
	fs::create_directories(dir, ec);
	if (!fs::is_directory(dir, ec)) {
		error = fmt::format("[{}] is not a folder", dir);
		return false;
	}

	std::unordered_set<std::string> keys;
	auto write = [&](const std::string& key, const std::string& body, size_t& same, size_t& added, size_t& changed) {
		keys.insert(key);
		const auto  path = fs::path{dir} / key;
		std::string current;
		const bool  had = ReadFile(path.string(), current);
		if (had && current == body) {
			same++;
			return true;
		}
		if (!WriteFileAtomic(path, body)) {
			error = fmt::format("[{}] could not be written", path.string());
			return false;
		}
		(had ? changed : added)++;
		return true;
	};
	for (const auto& [key, body] : in.scripts) {
		if (!write(key, body, report.same, report.added, report.changed)) {
			return false;
		}
	}
	for (const auto& [name, json] : in.data) {
		if (!write(data::FileKey(name), json, report.data_same, report.data_added, report.data_changed)) {
			return false;
		}
	}

	// files the table does not have, then folders left empty
	const std::string     data_folder = data::kFolder;
	std::vector<fs::path> stale, folders;
	std::vector<bool>     stale_data;
	for (auto it = fs::recursive_directory_iterator(dir, ec); !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
		const auto rel = fs::relative(it->path(), dir, ec);
		if (Hidden(rel)) {
			if (it->is_directory()) {
				it.disable_recursion_pending();
			}
			continue;
		}
		const auto key = rel.generic_string();
		if (it->is_directory()) {
			folders.push_back(it->path());
		}
		else if (!keys.count(key)) {
			stale.push_back(it->path());
			stale_data.push_back(key.compare(0, data_folder.size(), data_folder) == 0);
		}
	}
	for (size_t i = 0; i < stale.size(); i++) {
		fs::remove(stale[i], ec);
		(stale_data[i] ? report.data_removed : report.removed)++;
	}
	std::sort(folders.begin(), folders.end(), [](const fs::path& a, const fs::path& b) {
		return a.string().size() > b.string().size();
	});
	for (const auto& p : folders) {
		if (fs::is_empty(p, ec)) {
			fs::remove(p, ec);
		}
	}
	return true;
}

bool ScriptStore::Export(Database& db, const std::string& dir, Report& report, std::string& error)
{
	report = {};
	Folder folder;
	if (!ReadTable(db, folder, error)) {
		return false;
	}
	return WriteFolder(dir, folder, report, error);
}

bool ScriptStore::ReadTable(Database& db, Folder& folder, std::string& error,
	const std::function<bool(std::string& error)>& also)
{
	folder = {};

	// DDL commits: before the snapshot
	if (!data::EnsureTables(db, error)) {
		return false;
	}

	// One consistent snapshot for quest_scripts and the six draft tables, so an import, publish or restore that
	// commits while the export reads cannot give a folder that never existed. InnoDB's REPEATABLE READ takes the
	// snapshot at the first read; the strict transaction fails rather than reconnect and read outside it.
	db.QueryDatabase("SET TRANSACTION ISOLATION LEVEL REPEATABLE READ, READ ONLY");
	if (!db.TransactionBeginStrict().Success()) {
		error = "the export's snapshot could not start";
		return false;
	}
	struct EndSnapshot {
		Database& db;
		~EndSnapshot() { db.TransactionRollbackStrict(); } // read only: nothing to commit
	} end_snapshot{db};

	if (also && !also(error)) {
		return false;
	}

	auto r = db.QueryDatabase(std::string("SELECT path, LENGTH(body), body FROM quest_scripts ORDER BY path"), false);
	if (!r.Success()) {
		error = "quest_scripts could not be read";
		return false;
	}

	const std::string data_folder = data::kFolder;
	for (auto row = r.begin(); row != r.end(); ++row) {
		const std::string key = row[0];
		if (!SafeKey(key)) {
			LogWarning("quest_scripts path [{}] is not exported: it would leave the folder", key);
			continue;
		}
		if (key.compare(0, data_folder.size(), data_folder) == 0) {
			LogWarning("quest_scripts path [{}] is not exported: {} holds the quest data drafts", key, data_folder);
			continue;
		}
		folder.scripts.emplace(key, std::string(row[2] ? row[2] : "", row[2] ? std::stoul(row[1]) : 0));
	}

	if (!data::ReadDrafts(db, folder.data, error)) {
		return false;
	}
	if (db.TransactionStrictFailed()) {
		error = "the export's snapshot failed (a read failed or the connection was lost)";
		return false;
	}
	db.TransactionRollbackStrict(); // the reads are done: the folder is written outside the transaction
	return true;
}

} // namespace hs::quests
