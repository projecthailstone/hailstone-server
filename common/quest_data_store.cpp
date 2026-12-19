#include "common/quest_data_store.h"

#include "common/database.h"
#include "common/database/engine_ddl.h"
#include "common/json/json.h"

#include "fmt/format.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <memory>
#include <set>
#include <unordered_map>

namespace hs::quests::data {

namespace {

// --- text checks ---

// Whether s is valid UTF-8 (no overlong forms, no surrogates, nothing above U+10FFFF); chars gets its length in
// code points, which is what a VARCHAR(n) of utf8mb4 counts.
bool Utf8(std::string_view s, size_t& chars)
{
	chars = 0;
	for (size_t i = 0; i < s.size(); chars++) {
		const auto c = static_cast<unsigned char>(s[i]);
		size_t     n  = 0;
		uint32     cp = 0;
		if (c < 0x80) {
			i++;
			continue;
		}
		if ((c & 0xE0) == 0xC0) {
			n = 1, cp = c & 0x1F;
		}
		else if ((c & 0xF0) == 0xE0) {
			n = 2, cp = c & 0x0F;
		}
		else if ((c & 0xF8) == 0xF0) {
			n = 3, cp = c & 0x07;
		}
		else {
			return false;
		}
		if (n >= s.size() - i) {
			return false; // cut short
		}
		for (size_t k = 1; k <= n; k++) {
			const auto cc = static_cast<unsigned char>(s[i + k]);
			if ((cc & 0xC0) != 0x80) {
				return false;
			}
			cp = (cp << 6) | (cc & 0x3F);
		}
		static constexpr uint32 kMin[] = {0, 0x80, 0x800, 0x10000};
		if (cp < kMin[n] || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) {
			return false;
		}
		i += n + 1;
	}
	return true;
}

size_t Chars(std::string_view s)
{
	size_t n = 0;
	Utf8(s, n);
	return n;
}

bool KindName(const std::string& k)
{
	if (k.empty() || k.size() > 24 || k[0] < 'a' || k[0] > 'z') {
		return false;
	}
	return std::all_of(k.begin(), k.end(), [](char c) { return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_'; });
}

// --- JSON ---

bool ParseJson(std::string_view text, Json::Value& out, std::string& error)
{
	// jsoncpp's strict mode still lets a comment through after a value: refuse any '/' outside a string
	bool in_string = false;
	for (size_t i = 0; i < text.size(); i++) {
		const char c = text[i];
		if (in_string) {
			if (c == '\\') {
				i++;
			}
			else if (c == '"') {
				in_string = false;
			}
		}
		else if (c == '"') {
			in_string = true;
		}
		else if (c == '/') {
			error = "not valid JSON: comments are not allowed";
			return false;
		}
	}
	Json::CharReaderBuilder b;
	Json::CharReaderBuilder::strictMode(&b.settings_);
	b.settings_["allowSpecialFloats"] = false;
	b.settings_["skipBom"]            = false;
	std::unique_ptr<Json::CharReader> reader(b.newCharReader());
	std::string                       errs;
	if (!reader->parse(text.data(), text.data() + text.size(), &out, &errs)) {
		while (!errs.empty() && (errs.back() == '\n' || errs.back() == ' ')) {
			errs.pop_back();
		}
		for (auto& c : errs) {
			if (c == '\n') {
				c = ' ';
			}
		}
		error = "not valid JSON: " + errs;
		return false;
	}
	return true;
}

// strings (keys too) valid UTF-8, numbers finite
bool CheckValue(const Json::Value& v, const std::string& path, std::string& error)
{
	size_t n = 0;
	switch (v.type()) {
		case Json::stringValue:
			if (!Utf8(v.asString(), n)) {
				error = fmt::format("{}: not valid UTF-8", path);
				return false;
			}
			return true;
		case Json::realValue:
			if (!std::isfinite(v.asDouble())) {
				error = fmt::format("{}: number out of range", path);
				return false;
			}
			return true;
		case Json::arrayValue:
			for (Json::ArrayIndex i = 0; i < v.size(); i++) {
				if (!CheckValue(v[i], fmt::format("{}[{}]", path, i), error)) {
					return false;
				}
			}
			return true;
		case Json::objectValue:
			for (const auto& k : v.getMemberNames()) {
				if (!Utf8(k, n)) {
					error = fmt::format("{}: a key is not valid UTF-8", path);
					return false;
				}
				if (!CheckValue(v[k], path + "." + k, error)) {
					return false;
				}
			}
			return true;
		default:
			return true;
	}
}

void Str(std::string& o, std::string_view s)
{
	o += '"';
	for (const char ch : s) {
		const auto c = static_cast<unsigned char>(ch);
		switch (c) {
			case '"': o += "\\\""; break;
			case '\\': o += "\\\\"; break;
			case '\b': o += "\\b"; break;
			case '\f': o += "\\f"; break;
			case '\n': o += "\\n"; break;
			case '\r': o += "\\r"; break;
			case '\t': o += "\\t"; break;
			default:
				if (c < 0x20) {
					o += fmt::format("\\u{:04x}", c);
				}
				else {
					o += ch;
				}
		}
	}
	o += '"';
}

size_t KeyRank(const std::string& k)
{
	static const auto ranks = [] {
		std::unordered_map<std::string, size_t> m;
		const auto&                             order = ArgKeyOrder();
		for (size_t i = 0; i < order.size(); i++) {
			m.emplace(order[i], i);
		}
		return m;
	}();
	auto it = ranks.find(k);
	return it == ranks.end() ? ranks.size() : it->second;
}

std::vector<std::string> SortedKeys(const Json::Value& obj)
{
	auto keys = obj.getMemberNames();
	std::sort(keys.begin(), keys.end(), [](const std::string& a, const std::string& b) {
		const auto ra = KeyRank(a), rb = KeyRank(b);
		return ra != rb ? ra < rb : a < b;
	});
	return keys;
}

// One value on one line; spaced puts a space after ',' and ':' (the git file), otherwise none (the args column).
void Value(std::string& o, const Json::Value& v, bool spaced)
{
	switch (v.type()) {
		case Json::nullValue: o += "null"; return;
		case Json::booleanValue: o += v.asBool() ? "true" : "false"; return;
		case Json::intValue: o += fmt::format("{}", v.asLargestInt()); return;
		case Json::uintValue: o += fmt::format("{}", v.asLargestUInt()); return;
		case Json::realValue: {
			const double d = v.asDouble();
			if (std::trunc(d) == d && std::fabs(d) < 9007199254740992.0) {
				o += fmt::format("{}", static_cast<int64_t>(d)); // 4.0 is 4, so 4 and 4.0 are one document
			}
			else {
				o += fmt::format("{}", d); // shortest form that reads back as the same double
			}
			return;
		}
		case Json::stringValue: Str(o, v.asString()); return;
		case Json::arrayValue:
			o += '[';
			for (Json::ArrayIndex i = 0; i < v.size(); i++) {
				o += i ? (spaced ? ", " : ",") : "";
				Value(o, v[i], spaced);
			}
			o += ']';
			return;
		case Json::objectValue: {
			o += '{';
			bool first = true;
			for (const auto& k : SortedKeys(v)) {
				o += first ? "" : (spaced ? ", " : ",");
				first = false;
				Str(o, k);
				o += spaced ? ": " : ":";
				Value(o, v[k], spaced);
			}
			o += '}';
			return;
		}
	}
}

// --- reading a document ---

class Reader {
public:
	explicit Reader(std::string& error) : m_error(error) {}

	bool Fail(const std::string& path, const std::string& what)
	{
		m_error = path.empty() ? what : fmt::format("{}: {}", path, what);
		return false;
	}

	bool Keys(const Json::Value& v, const std::string& path, const std::set<std::string>& allowed)
	{
		if (!v.isObject()) {
			return Fail(path, "must be an object");
		}
		for (const auto& k : v.getMemberNames()) {
			if (!allowed.count(k)) {
				return Fail(path, fmt::format("unknown key \"{}\"", k));
			}
		}
		return true;
	}

	bool Text(const Json::Value& obj, const char* key, const std::string& path, std::string& out, size_t max_chars, size_t max_bytes, bool required = false)
	{
		if (!obj.isMember(key)) {
			return required ? Fail(path, fmt::format("\"{}\" is missing", key)) : true;
		}
		const auto& v = obj[key];
		const auto  p = path.empty() ? std::string(key) : path + "." + key;
		if (!v.isString()) {
			return Fail(p, "must be a string");
		}
		out = v.asString();
		if (max_chars && Chars(out) > max_chars) {
			return Fail(p, fmt::format("longer than {} characters", max_chars));
		}
		if (max_bytes && out.size() > max_bytes) {
			return Fail(p, fmt::format("longer than {} bytes", max_bytes));
		}
		return true;
	}

	bool OneOf(const Json::Value& obj, const char* key, const std::string& path, std::string& out, const std::set<std::string>& values)
	{
		if (!Text(obj, key, path, out, 0, 0)) {
			return false;
		}
		if (!values.count(out)) {
			std::string list;
			for (const auto& s : values) {
				list += (list.empty() ? "" : ", ") + s;
			}
			return Fail(path.empty() ? key : path + "." + key, fmt::format("\"{}\" is not one of {}", out, list));
		}
		return true;
	}

	bool Bool(const Json::Value& obj, const char* key, const std::string& path, bool& out)
	{
		if (!obj.isMember(key)) {
			return true;
		}
		if (!obj[key].isBool()) {
			return Fail(path.empty() ? key : path + "." + key, "must be true or false");
		}
		out = obj[key].asBool();
		return true;
	}

	bool Number(const Json::Value& obj, const char* key, const std::string& path, uint32& out, uint64 min, uint64 max, bool required = false)
	{
		const auto p = path.empty() ? std::string(key) : path + "." + key;
		if (!obj.isMember(key)) {
			return required ? Fail(path, fmt::format("\"{}\" is missing", key)) : true;
		}
		const auto& v = obj[key];
		if (!v.isNumeric() || !v.isUInt64() || v.asUInt64() < min || v.asUInt64() > max) {
			return Fail(p, fmt::format("must be a whole number from {} to {}", min, max));
		}
		out = static_cast<uint32>(v.asUInt64());
		return true;
	}

	bool Array(const Json::Value& obj, const char* key, const std::string& path, size_t max, const Json::Value*& out)
	{
		static const Json::Value empty(Json::arrayValue);
		out = &empty;
		if (!obj.isMember(key)) {
			return true;
		}
		const auto& v = obj[key];
		const auto  p = path.empty() ? std::string(key) : path + "." + key;
		if (!v.isArray()) {
			return Fail(p, "must be an array");
		}
		if (v.size() > max) {
			return Fail(p, fmt::format("more than {} entries", max));
		}
		out = &v;
		return true;
	}

	bool Steps(const Json::Value& rule, const char* key, const std::string& path, size_t max, std::vector<Step>& out)
	{
		const Json::Value* list = nullptr;
		if (!Array(rule, key, path, max, list)) {
			return false;
		}
		for (Json::ArrayIndex i = 0; i < list->size(); i++) {
			const auto& v = (*list)[i];
			const auto  p = fmt::format("{}.{}[{}]", path, key, i);
			if (!v.isObject()) {
				return Fail(p, "must be an object");
			}
			Step s;
			if (!Text(v, "kind", p, s.kind, 0, 0, true)) {
				return false;
			}
			if (!KindName(s.kind)) {
				return Fail(p + ".kind", fmt::format("\"{}\" is not a kind name ([a-z][a-z0-9_]*, at most 24)", s.kind));
			}
			Json::Value args(Json::objectValue);
			for (const auto& k : v.getMemberNames()) {
				if (k != "kind") {
					args[k] = v[k];
				}
			}
			s.args.clear();
			Value(s.args, args, false);
			if (s.args.size() > kMaxArgsBytes) {
				return Fail(p, fmt::format("arguments are {} bytes, more than {} (the args column)", s.args.size(), kMaxArgsBytes));
			}
			out.push_back(std::move(s));
		}
		return true;
	}

	bool RuleOf(const Json::Value& v, const std::string& path, bool trade, Rule& r)
	{
		static const std::set<std::string> say_keys   = {"keywords", "stop", "note", "conditions", "actions"};
		static const std::set<std::string> trade_keys = {"items", "money", "stop", "conditions_when", "note", "conditions", "actions"};
		if (!Keys(v, path, trade ? trade_keys : say_keys) ||
		    !Bool(v, "stop", path, r.stop) ||
		    !Text(v, "note", path, r.note, 255, 0)) {
			return false;
		}
		if (!trade) {
			const Json::Value* list = nullptr;
			if (!Array(v, "keywords", path, 255, list)) {
				return false;
			}
			for (Json::ArrayIndex i = 0; i < list->size(); i++) {
				const auto p = fmt::format("{}.keywords[{}]", path, i);
				Keyword    k;
				if (!Keys((*list)[i], p, {"match", "text"}) ||
				    !OneOf((*list)[i], "match", p, k.match, {"contains", "pattern", "regex"}) ||
				    !Text((*list)[i], "text", p, k.text, 255, 0, true)) {
					return false;
				}
				if (k.text.empty()) {
					return Fail(p + ".text", "is empty");
				}
				r.keywords.push_back(std::move(k));
			}
		}
		else {
			const Json::Value* list = nullptr;
			if (!Array(v, "items", path, 255, list)) {
				return false;
			}
			for (Json::ArrayIndex i = 0; i < list->size(); i++) {
				const auto p = fmt::format("{}.items[{}]", path, i);
				HandinItem h;
				if (!Keys((*list)[i], p, {"item", "count"}) ||
				    !Number((*list)[i], "item", p, h.item, 1, 0xFFFFFFFFu, true) ||
				    !Number((*list)[i], "count", p, h.count, 1, 65535)) {
					return false;
				}
				for (const auto& o : r.items) {
					if (o.item == h.item) {
						return Fail(p, fmt::format("item {} is listed twice (give one entry its count)", h.item));
					}
				}
				r.items.push_back(h);
			}
			std::sort(r.items.begin(), r.items.end(), [](const HandinItem& a, const HandinItem& b) { return a.item < b.item; });
			if (v.isMember("money")) {
				const auto& m = v["money"];
				const auto  p = path + ".money";
				if (!Keys(m, p, {"platinum", "gold", "silver", "copper"}) ||
				    !Number(m, "platinum", p, r.platinum, 0, 0xFFFFFFFFu) ||
				    !Number(m, "gold", p, r.gold, 0, 0xFFFFFFFFu) ||
				    !Number(m, "silver", p, r.silver, 0, 0xFFFFFFFFu) ||
				    !Number(m, "copper", p, r.copper, 0, 0xFFFFFFFFu)) {
					return false;
				}
			}
			if (!OneOf(v, "conditions_when", path, r.conditions_when, {"before", "after"})) {
				return false;
			}
		}
		return Steps(v, "conditions", path, 255, r.conditions) && Steps(v, "actions", path, 65535, r.actions);
	}

	bool QuestOf(const Json::Value& root, Quest& q)
	{
		if (!Keys(root, "", {"format", "name", "title", "return_items", "enabled", "notes", "say", "trade"})) {
			return false;
		}
		uint32 format = 0;
		if (!Number(root, "format", "", format, 0, 0xFFFFFFFFu, true)) {
			return false;
		}
		if (format != kFormat) {
			return Fail("format", fmt::format("{} is not a known format (this server reads {})", format, kFormat));
		}
		if (!Text(root, "name", "", q.name, 0, 0, true)) {
			return false;
		}
		if (!ValidName(q.name)) {
			return Fail("name", fmt::format("\"{}\" is not a quest name ([A-Za-z0-9_#./-], at most 64, parts not empty or hidden)", q.name));
		}
		if (!Text(root, "title", "", q.title, 128, 0) ||
		    !OneOf(root, "return_items", "", q.return_items, {"rule", "always"}) ||
		    !Bool(root, "enabled", "", q.enabled) ||
		    !Text(root, "notes", "", q.notes, 0, 65535)) {
			return false;
		}
		for (const bool trade : {false, true}) {
			const char*        key  = trade ? "trade" : "say";
			const Json::Value* list = nullptr;
			if (!Array(root, key, "", 65535, list)) {
				return false;
			}
			auto& rules = trade ? q.trade : q.say;
			for (Json::ArrayIndex i = 0; i < list->size(); i++) {
				Rule r;
				if (!RuleOf((*list)[i], fmt::format("{}[{}]", key, i), trade, r)) {
					return false;
				}
				rules.push_back(std::move(r));
			}
		}
		return true;
	}

private:
	std::string& m_error;
};

// --- writing a document ---

void StepLine(std::string& o, const Step& s)
{
	Json::Value args;
	std::string ignored;
	if (!ParseJson(s.args, args, ignored) || !args.isObject()) {
		args = Json::Value(Json::objectValue); // a Step built by Parse or FromRows always holds an object
	}
	o += "{\"kind\": ";
	Str(o, s.kind);
	for (const auto& k : SortedKeys(args)) {
		o += ", ";
		Str(o, k);
		o += ": ";
		Value(o, args[k], true);
	}
	o += '}';
}

void StepList(std::string& o, const char* key, const std::vector<Step>& steps)
{
	o += fmt::format("\t\t\t\"{}\": ", key);
	if (steps.empty()) {
		o += "[]";
		return;
	}
	o += "[\n";
	for (size_t i = 0; i < steps.size(); i++) {
		o += "\t\t\t\t";
		StepLine(o, steps[i]);
		o += i + 1 < steps.size() ? ",\n" : "\n";
	}
	o += "\t\t\t]";
}

void RuleBlock(std::string& o, const Rule& r, bool trade)
{
	o += "\t\t{\n";
	if (!trade) {
		o += "\t\t\t\"keywords\": [";
		for (size_t i = 0; i < r.keywords.size(); i++) {
			o += i ? ", " : "";
			o += "{\"match\": ";
			Str(o, r.keywords[i].match);
			o += ", \"text\": ";
			Str(o, r.keywords[i].text);
			o += '}';
		}
		o += "],\n";
	}
	else {
		o += "\t\t\t\"items\": [";
		for (size_t i = 0; i < r.items.size(); i++) {
			o += fmt::format("{}{{\"item\": {}, \"count\": {}}}", i ? ", " : "", r.items[i].item, r.items[i].count);
		}
		o += "],\n";
		o += fmt::format(
			"\t\t\t\"money\": {{\"platinum\": {}, \"gold\": {}, \"silver\": {}, \"copper\": {}}},\n",
			r.platinum, r.gold, r.silver, r.copper
		);
	}
	o += fmt::format("\t\t\t\"stop\": {},\n", r.stop ? "true" : "false");
	if (trade) {
		o += "\t\t\t\"conditions_when\": ";
		Str(o, r.conditions_when);
		o += ",\n";
	}
	if (!r.note.empty()) {
		o += "\t\t\t\"note\": ";
		Str(o, r.note);
		o += ",\n";
	}
	StepList(o, "conditions", r.conditions);
	o += ",\n";
	StepList(o, "actions", r.actions);
	o += "\n\t\t}";
}

void RuleList(std::string& o, const char* key, const std::vector<Rule>& rules, bool trade)
{
	o += fmt::format("\t\"{}\": ", key);
	if (rules.empty()) {
		o += "[]";
		return;
	}
	o += "[\n";
	for (size_t i = 0; i < rules.size(); i++) {
		RuleBlock(o, rules[i], trade);
		o += i + 1 < rules.size() ? ",\n" : "\n";
	}
	o += "\t]";
}

// --- database helpers ---

// a text column read with its length, so a NUL inside does not end it
std::string Col(MySQLRequestRow& row, int len_index, int value_index)
{
	const char* v = row[value_index];
	const char* n = row[len_index];
	if (!v) {
		return {};
	}
	return std::string(v, n ? std::stoul(n) : std::strlen(v));
}

uint32 U32(const char* s)
{
	return s ? static_cast<uint32>(std::stoul(s)) : 0;
}

// Reads the tables; quest_where selects hs_quest rows ("" for all).
bool ReadTables(DBcore& db, const std::string& quest_where, bool for_update, Tables& t, std::string& error)
{
	auto q = db.QueryDatabase(fmt::format(
		"SELECT id, name, LENGTH(title), title, return_items, enabled, LENGTH(notes), notes FROM hs_quest{}{}",
		quest_where.empty() ? "" : " WHERE " + quest_where, for_update ? " FOR UPDATE" : ""
	));
	if (!q.Success()) {
		error = "hs_quest could not be read: " + q.ErrorMessage();
		return false;
	}
	std::string ids;
	for (auto row = q.begin(); row != q.end(); ++row) {
		Tables::QuestRow r;
		r.id           = U32(row[0]);
		r.name         = row[1] ? row[1] : "";
		r.title        = Col(row, 2, 3);
		r.return_items = row[4] ? row[4] : "";
		r.enabled      = U32(row[5]) != 0;
		r.notes        = Col(row, 6, 7);
		ids += fmt::format("{}{}", ids.empty() ? "" : ",", r.id);
		t.quests.push_back(std::move(r));
	}
	if (t.quests.empty()) {
		return true;
	}
	const auto rule_where  = quest_where.empty() ? std::string() : fmt::format(" WHERE quest_id IN ({})", ids);
	const auto child_where = quest_where.empty() ? std::string()
		: fmt::format(" WHERE rule_id IN (SELECT id FROM hs_quest_rule WHERE quest_id IN ({}))", ids);

	auto r = db.QueryDatabase(
		"SELECT id, quest_id, `event`, seq, `stop`, cond_when, platinum, gold, silver, copper, LENGTH(note), note "
		"FROM hs_quest_rule" + rule_where
	);
	if (!r.Success()) {
		error = "hs_quest_rule could not be read: " + r.ErrorMessage();
		return false;
	}
	for (auto row = r.begin(); row != r.end(); ++row) {
		Tables::RuleRow x;
		x.id        = U32(row[0]);
		x.quest_id  = U32(row[1]);
		x.event     = row[2] ? row[2] : "";
		x.seq       = U32(row[3]);
		x.stop      = U32(row[4]) != 0;
		x.cond_when = row[5] ? row[5] : "";
		x.platinum  = U32(row[6]);
		x.gold      = U32(row[7]);
		x.silver    = U32(row[8]);
		x.copper    = U32(row[9]);
		x.note      = Col(row, 10, 11);
		t.rules.push_back(std::move(x));
	}

	auto k = db.QueryDatabase("SELECT rule_id, seq, `match`, LENGTH(`text`), `text` FROM hs_quest_keyword" + child_where);
	if (!k.Success()) {
		error = "hs_quest_keyword could not be read: " + k.ErrorMessage();
		return false;
	}
	for (auto row = k.begin(); row != k.end(); ++row) {
		t.keywords.push_back({U32(row[0]), U32(row[1]), row[2] ? row[2] : "", Col(row, 3, 4)});
	}

	auto h = db.QueryDatabase("SELECT rule_id, item_id, `count` FROM hs_quest_handin" + child_where);
	if (!h.Success()) {
		error = "hs_quest_handin could not be read: " + h.ErrorMessage();
		return false;
	}
	for (auto row = h.begin(); row != h.end(); ++row) {
		t.handins.push_back({U32(row[0]), U32(row[1]), U32(row[2])});
	}

	for (const bool action : {false, true}) {
		const char* table = action ? "hs_quest_action" : "hs_quest_cond";
		auto        s     = db.QueryDatabase(fmt::format("SELECT rule_id, seq, kind, LENGTH(args), args FROM {}{}", table, child_where));
		if (!s.Success()) {
			error = fmt::format("{} could not be read: {}", table, s.ErrorMessage());
			return false;
		}
		for (auto row = s.begin(); row != s.end(); ++row) {
			(action ? t.actions : t.conds).push_back({U32(row[0]), U32(row[1]), row[2] ? row[2] : "", Col(row, 3, 4)});
		}
	}
	return true;
}

bool Run(DBcore& db, const std::string& sql, std::string& error, uint32* insert_id = nullptr)
{
	auto r = db.QueryDatabase(sql);
	if (!r.Success()) {
		error = r.ErrorMessage().empty() ? "a statement failed" : r.ErrorMessage();
		return false;
	}
	if (insert_id) {
		*insert_id = r.LastInsertedID();
	}
	return true;
}

// the quest's hs_quest id, locked for the transaction; 0 when there is none
bool LockQuest(DBcore& db, const std::string& name, uint32& id, std::string& error)
{
	id     = 0;
	auto r = db.QueryDatabase(fmt::format("SELECT id FROM hs_quest WHERE name = '{}' FOR UPDATE", db.Escape(name)));
	if (!r.Success()) {
		error = "hs_quest could not be read: " + r.ErrorMessage();
		return false;
	}
	if (r.RowCount()) {
		id = U32(r.begin()[0]);
	}
	return true;
}

bool DeleteRules(DBcore& db, uint32 quest_id, std::string& error)
{
	for (const char* table : {"hs_quest_keyword", "hs_quest_handin", "hs_quest_cond", "hs_quest_action"}) {
		if (!Run(db, fmt::format(
			"DELETE c FROM {} c JOIN hs_quest_rule r ON r.id = c.rule_id WHERE r.quest_id = {}", table, quest_id
		), error)) {
			return false;
		}
	}
	return Run(db, fmt::format("DELETE FROM hs_quest_rule WHERE quest_id = {}", quest_id), error);
}

} // namespace

const std::vector<std::string>& ArgKeyOrder()
{
	// One order for every kind: a kind's own arguments then read in the order of quest-data.md's tables 3.4 and
	// 3.5 ("faction, value, temp"; "copper, silver, gold, platinum"; "x, y, z, heading").
	static const std::vector<std::string> order = {
		"not", "form", "name", "key", "op", "level", "class", "race", "deity", "task", "activity", "count", "spell",
		"npc_type", "signal", "grid", "x", "y", "z", "heading", "delay", "item", "items", "charges", "faction",
		"value", "temp", "options", "duration", "expires", "npc", "char", "zone", "amount", "copper", "silver",
		"gold", "platinum", "exp", "seconds", "color", "text",
	};
	return order;
}

bool ValidName(const std::string& name)
{
	if (name.empty() || name.size() > 64) {
		return false;
	}
	for (const char c : name) {
		const bool ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
		                c == '_' || c == '#' || c == '.' || c == '/' || c == '-';
		if (!ok) {
			return false;
		}
	}
	size_t start = 0;
	while (true) {
		const auto slash = name.find('/', start);
		const auto part  = name.substr(start, slash == std::string::npos ? std::string::npos : slash - start);
		if (part.empty() || part[0] == '.') {
			return false;
		}
		if (slash == std::string::npos) {
			return true;
		}
		// a folder of quest_data/ named like a quest's file: "a.json/b" and "a" cannot both be exported
		if (part.size() >= 5 && part.compare(part.size() - 5, 5, ".json") == 0) {
			return false;
		}
		start = slash + 1;
	}
}

std::string FileKey(const std::string& name)
{
	return std::string(kFolder) + name + ".json";
}

bool NameOfFileKey(const std::string& key, std::string& name)
{
	const std::string folder = kFolder;
	const std::string ext    = ".json";
	if (key.size() <= folder.size() + ext.size() || key.compare(0, folder.size(), folder) != 0 ||
	    key.compare(key.size() - ext.size(), ext.size(), ext) != 0) {
		return false;
	}
	name = key.substr(folder.size(), key.size() - folder.size() - ext.size());
	return ValidName(name);
}

bool Parse(std::string_view json, Quest& out, std::string& error)
{
	out = Quest{};
	Json::Value root;
	if (!ParseJson(json, root, error) || !CheckValue(root, "document", error)) {
		return false;
	}
	Reader r(error);
	return r.QuestOf(root, out);
}

std::string Canonical(const Quest& q)
{
	std::string o = "{\n";
	o += fmt::format("\t\"format\": {},\n", kFormat);
	o += "\t\"name\": ";
	Str(o, q.name);
	o += ",\n\t\"title\": ";
	Str(o, q.title);
	o += ",\n\t\"return_items\": ";
	Str(o, q.return_items);
	o += fmt::format(",\n\t\"enabled\": {},\n", q.enabled ? "true" : "false");
	o += "\t\"notes\": ";
	Str(o, q.notes);
	o += ",\n";
	RuleList(o, "say", q.say, false);
	o += ",\n";
	RuleList(o, "trade", q.trade, true);
	o += "\n}\n";
	return o;
}

bool Canonicalize(std::string_view json, std::string& out, std::string& error)
{
	Quest q;
	if (!Parse(json, q, error)) {
		return false;
	}
	out = Canonical(q);
	return true;
}

void ToRows(const Quest& q, uint32 quest_id, uint32& next_rule_id, Tables& t)
{
	t.quests.push_back({quest_id, q.name, q.title, q.return_items, q.enabled, q.notes});
	for (const bool trade : {false, true}) {
		const auto& rules = trade ? q.trade : q.say;
		for (size_t i = 0; i < rules.size(); i++) {
			const auto& r  = rules[i];
			const auto  id = next_rule_id++;
			Tables::RuleRow row;
			row.id        = id;
			row.quest_id  = quest_id;
			row.event     = trade ? "trade" : "say";
			row.seq       = static_cast<uint32>(i + 1);
			row.stop      = r.stop;
			row.note      = r.note;
			if (trade) {
				row.cond_when = r.conditions_when;
				row.platinum  = r.platinum;
				row.gold      = r.gold;
				row.silver    = r.silver;
				row.copper    = r.copper;
			}
			t.rules.push_back(std::move(row));
			for (size_t k = 0; k < r.keywords.size(); k++) {
				t.keywords.push_back({id, static_cast<uint32>(k + 1), r.keywords[k].match, r.keywords[k].text});
			}
			for (const auto& h : r.items) {
				t.handins.push_back({id, h.item, h.count});
			}
			for (size_t k = 0; k < r.conditions.size(); k++) {
				t.conds.push_back({id, static_cast<uint32>(k + 1), r.conditions[k].kind, r.conditions[k].args});
			}
			for (size_t k = 0; k < r.actions.size(); k++) {
				t.actions.push_back({id, static_cast<uint32>(k + 1), r.actions[k].kind, r.actions[k].args});
			}
		}
	}
}

bool FromRows(const Tables& t, std::map<std::string, Quest>& out, std::string& error)
{
	out.clear();
	std::unordered_map<uint32, const Tables::QuestRow*> quests;
	for (const auto& q : t.quests) {
		quests.emplace(q.id, &q);
	}
	struct RuleAt {
		const Tables::RuleRow*                     row = nullptr;
		std::vector<const Tables::KeywordRow*>     keywords;
		std::vector<const Tables::HandinRow*>      handins;
		std::vector<const Tables::StepRow*>        conds;
		std::vector<const Tables::StepRow*>        actions;
	};
	std::unordered_map<uint32, RuleAt> rules;
	for (const auto& r : t.rules) {
		if (!quests.count(r.quest_id)) {
			error = fmt::format("hs_quest_rule {} belongs to no quest ({})", r.id, r.quest_id);
			return false;
		}
		if (r.event != "say" && r.event != "trade") {
			error = fmt::format("hs_quest_rule {} has event \"{}\"", r.id, r.event);
			return false;
		}
		rules[r.id].row = &r;
	}
	auto owner = [&](uint32 rule_id, const char* table) -> RuleAt* {
		auto it = rules.find(rule_id);
		if (it == rules.end()) {
			error = fmt::format("{} has a row for rule {}, which does not exist", table, rule_id);
			return nullptr;
		}
		return &it->second;
	};
	for (const auto& k : t.keywords) {
		auto r = owner(k.rule_id, "hs_quest_keyword");
		if (!r) {
			return false;
		}
		r->keywords.push_back(&k);
	}
	for (const auto& h : t.handins) {
		auto r = owner(h.rule_id, "hs_quest_handin");
		if (!r) {
			return false;
		}
		r->handins.push_back(&h);
	}
	for (const auto& c : t.conds) {
		auto r = owner(c.rule_id, "hs_quest_cond");
		if (!r) {
			return false;
		}
		r->conds.push_back(&c);
	}
	for (const auto& a : t.actions) {
		auto r = owner(a.rule_id, "hs_quest_action");
		if (!r) {
			return false;
		}
		r->actions.push_back(&a);
	}

	auto by_seq = [](auto& v) {
		std::sort(v.begin(), v.end(), [](const auto* a, const auto* b) { return a->seq < b->seq; });
	};
	auto steps = [&](std::vector<const Tables::StepRow*>& rows, const char* table, std::vector<Step>& out_steps) {
		by_seq(rows);
		for (const auto* s : rows) {
			Json::Value args;
			std::string why;
			if (!ParseJson(s->args, args, why) || !args.isObject() || args.isMember("kind") ||
			    !CheckValue(args, "args", why)) {
				error = fmt::format("{} rule {} seq {}: args is not a JSON object of arguments", table, s->rule_id, s->seq);
				return false;
			}
			Step st;
			st.kind = s->kind;
			st.args.clear();
			Value(st.args, args, false);
			out_steps.push_back(std::move(st));
		}
		return true;
	};

	// quests in id order, rules in (event, seq) order
	std::vector<RuleAt*> ordered;
	for (auto& [id, r] : rules) {
		ordered.push_back(&r);
	}
	std::sort(ordered.begin(), ordered.end(), [](const RuleAt* a, const RuleAt* b) {
		if (a->row->quest_id != b->row->quest_id) {
			return a->row->quest_id < b->row->quest_id;
		}
		if (a->row->event != b->row->event) {
			return a->row->event < b->row->event;
		}
		return a->row->seq < b->row->seq;
	});

	std::unordered_map<uint32, Quest> built;
	for (const auto& q : t.quests) {
		auto& b        = built[q.id];
		b.name         = q.name;
		b.title        = q.title;
		b.return_items = q.return_items;
		b.enabled      = q.enabled;
		b.notes        = q.notes;
	}
	for (auto* r : ordered) {
		const auto& row   = *r->row;
		const bool  trade = row.event == "trade";
		Rule        rule;
		rule.stop = row.stop;
		rule.note = row.note;
		if (trade) {
			if (!r->keywords.empty()) {
				error = fmt::format("trade rule {} has keywords", row.id);
				return false;
			}
			rule.conditions_when = row.cond_when;
			rule.platinum        = row.platinum;
			rule.gold            = row.gold;
			rule.silver          = row.silver;
			rule.copper          = row.copper;
			std::sort(r->handins.begin(), r->handins.end(), [](const auto* a, const auto* b) { return a->item_id < b->item_id; });
			for (const auto* h : r->handins) {
				rule.items.push_back({h->item_id, h->count});
			}
		}
		else {
			if (!r->handins.empty() || row.platinum || row.gold || row.silver || row.copper || row.cond_when != "before") {
				error = fmt::format("say rule {} has hand-in items, money or conditions_when", row.id);
				return false;
			}
			by_seq(r->keywords);
			for (const auto* k : r->keywords) {
				rule.keywords.push_back({k->match, k->text});
			}
		}
		if (!steps(r->conds, "hs_quest_cond", rule.conditions) || !steps(r->actions, "hs_quest_action", rule.actions)) {
			return false;
		}
		(trade ? built[row.quest_id].trade : built[row.quest_id].say).push_back(std::move(rule));
	}

	for (auto& [id, q] : built) {
		// what the tables hold must be a document Parse accepts, or export, import and the hash would disagree
		Quest       check;
		std::string why;
		if (!Parse(Canonical(q), check, why)) {
			error = fmt::format("quest [{}] in the draft tables is not a valid document: {}", q.name, why);
			return false;
		}
		const auto name = check.name;
		out.emplace(name, std::move(check));
	}
	return true;
}

bool EnsureTables(DBcore& db, std::string& error)
{
	// the statements are in the engine DDL registry (common/database/engine_ddl.cpp, hot-patch-ops.md 5.4); hs_quest
	// first (the others' foreign keys name it)
	for (const char* name :
		{"hs_quest", "hs_quest_rule", "hs_quest_keyword", "hs_quest_handin", "hs_quest_cond", "hs_quest_action"}) {
		if (std::string why; !hs::db::EnsureEngineDdl(db, name, &why)) {
			error = "the quest data tables could not be created: " + why;
			return false;
		}
	}
	return true;
}

bool ReadDrafts(DBcore& db, std::map<std::string, std::string>& out, std::string& error)
{
	out.clear();
	Tables                       t;
	std::map<std::string, Quest> quests;
	if (!ReadTables(db, "", false, t, error) || !FromRows(t, quests, error)) {
		return false;
	}
	for (const auto& [name, q] : quests) {
		out.emplace(name, Canonical(q));
	}
	return true;
}

bool ReadDraftsEach(
	DBcore& db, std::map<std::string, std::string>& out, std::map<std::string, std::string>& broken, std::string& error
)
{
	out.clear();
	broken.clear();
	Tables t;
	if (!ReadTables(db, "", false, t, error)) {
		return false;
	}

	// each quest's rows on their own; a row of no quest (the foreign keys forbid it) belongs to nothing read here
	std::unordered_map<uint32, Tables>  by_quest;
	std::unordered_map<uint32, uint32> quest_of_rule;
	for (auto& q : t.quests) {
		by_quest[q.id].quests.push_back(q);
	}
	for (auto& r : t.rules) {
		auto it = by_quest.find(r.quest_id);
		if (it == by_quest.end()) {
			continue;
		}
		quest_of_rule[r.id] = r.quest_id;
		it->second.rules.push_back(r);
	}
	const auto owner = [&](uint32 rule_id) -> Tables* {
		auto it = quest_of_rule.find(rule_id);
		return it == quest_of_rule.end() ? nullptr : &by_quest[it->second];
	};
	for (auto& k : t.keywords) {
		if (auto q = owner(k.rule_id)) {
			q->keywords.push_back(k);
		}
	}
	for (auto& h : t.handins) {
		if (auto q = owner(h.rule_id)) {
			q->handins.push_back(h);
		}
	}
	for (auto& c : t.conds) {
		if (auto q = owner(c.rule_id)) {
			q->conds.push_back(c);
		}
	}
	for (auto& a : t.actions) {
		if (auto q = owner(a.rule_id)) {
			q->actions.push_back(a);
		}
	}

	for (const auto& [id, sub] : by_quest) {
		const auto&                  name = sub.quests.front().name;
		std::map<std::string, Quest> quests;
		std::string                  why;
		if (!FromRows(sub, quests, why)) {
			broken[name] = why;
			continue;
		}
		if (quests.size() != 1 || quests.begin()->first != name) {
			broken[name] = "the draft rows do not make one quest of that name";
			continue;
		}
		out[name] = Canonical(quests.begin()->second);
	}
	return true;
}

bool GetDraft(
	DBcore& db, const std::string& name, std::string& json, bool& found, std::string& error, bool for_update,
	std::string* broken
)
{
	found = false;
	json.clear();
	if (broken) {
		broken->clear();
	}
	Tables                       t;
	std::map<std::string, Quest> quests;
	if (!ReadTables(db, fmt::format("name = '{}'", db.Escape(name)), for_update, t, error)) {
		return false;
	}
	std::string why;
	if (!FromRows(t, quests, why)) {
		if (!broken || t.quests.empty()) {
			error = why;
			return false;
		}
		// the quest exists, but its rows make no document: the caller may still replace or remove it
		found   = true;
		*broken = why.empty() ? std::string("the draft rows make no document") : why;
		return true;
	}
	auto it = quests.find(name);
	if (it != quests.end()) {
		found = true;
		json  = Canonical(it->second);
	}
	else if (broken && !t.quests.empty()) {
		found   = true;
		*broken = "the draft rows do not make one quest of that name";
	}
	return true;
}

bool WriteDraft(DBcore& db, std::string_view json, const std::string& by, std::string& error)
{
	Quest q;
	if (!Parse(json, q, error)) {
		return false;
	}
	return WriteDraft(db, q, by, error);
}

bool WriteDraft(DBcore& db, const Quest& in, const std::string& by, std::string& error)
{
	// the rows written are those of the canonical document, so a Quest built by hand is checked like a file
	Quest q;
	if (!Parse(Canonical(in), q, error)) {
		error = fmt::format("quest [{}]: {}", in.name, error);
		return false;
	}

	uint32 id = 0;
	if (!LockQuest(db, q.name, id, error)) {
		return false;
	}
	const auto who = db.Escape(by.substr(0, 64));
	if (id) {
		if (!Run(db, fmt::format(
			"UPDATE hs_quest SET title = '{}', return_items = '{}', enabled = {}, notes = '{}', updated_by = '{}' WHERE id = {}",
			db.Escape(q.title), q.return_items, q.enabled ? 1 : 0, db.Escape(q.notes), who, id
		), error) || !DeleteRules(db, id, error)) {
			return false;
		}
	}
	else if (!Run(db, fmt::format(
		"INSERT INTO hs_quest (name, title, return_items, enabled, notes, updated_by) VALUES ('{}', '{}', '{}', {}, '{}', '{}')",
		db.Escape(q.name), db.Escape(q.title), q.return_items, q.enabled ? 1 : 0, db.Escape(q.notes), who
	), error, &id)) {
		return false;
	}
	if (!id) {
		error = fmt::format("quest [{}]: hs_quest gave no id", q.name);
		return false;
	}

	Tables t;
	uint32 next = 1; // placeholder rule ids, replaced by the ones the inserts give
	ToRows(q, id, next, t);
	std::unordered_map<uint32, uint32> rule_ids;
	for (const auto& r : t.rules) {
		uint32 real = 0;
		if (!Run(db, fmt::format(
			"INSERT INTO hs_quest_rule (quest_id, `event`, seq, `stop`, cond_when, platinum, gold, silver, copper, note) "
			"VALUES ({}, '{}', {}, {}, '{}', {}, {}, {}, {}, '{}')",
			id, r.event, r.seq, r.stop ? 1 : 0, r.cond_when, r.platinum, r.gold, r.silver, r.copper, db.Escape(r.note)
		), error, &real)) {
			return false;
		}
		rule_ids[r.id] = real;
	}

	std::string values;
	for (const auto& k : t.keywords) {
		values += fmt::format("{}({}, {}, '{}', '{}')", values.empty() ? "" : ",", rule_ids[k.rule_id], k.seq, k.match, db.Escape(k.text));
	}
	if (!values.empty() && !Run(db, "INSERT INTO hs_quest_keyword (rule_id, seq, `match`, `text`) VALUES " + values, error)) {
		return false;
	}
	values.clear();
	for (const auto& h : t.handins) {
		values += fmt::format("{}({}, {}, {})", values.empty() ? "" : ",", rule_ids[h.rule_id], h.item_id, h.count);
	}
	if (!values.empty() && !Run(db, "INSERT INTO hs_quest_handin (rule_id, item_id, `count`) VALUES " + values, error)) {
		return false;
	}
	for (const bool action : {false, true}) {
		values.clear();
		for (const auto& s : action ? t.actions : t.conds) {
			values += fmt::format(
				"{}({}, {}, '{}', '{}')", values.empty() ? "" : ",", rule_ids[s.rule_id], s.seq, db.Escape(s.kind), db.Escape(s.args)
			);
		}
		if (!values.empty() && !Run(db, fmt::format(
			"INSERT INTO {} (rule_id, seq, kind, args) VALUES {}", action ? "hs_quest_action" : "hs_quest_cond", values
		), error)) {
			return false;
		}
	}
	return true;
}

bool DeleteDraft(DBcore& db, const std::string& name, std::string& error, bool* existed)
{
	uint32 id = 0;
	if (!LockQuest(db, name, id, error)) {
		return false;
	}
	if (existed) {
		*existed = id != 0;
	}
	if (!id) {
		return true;
	}
	return DeleteRules(db, id, error) && Run(db, fmt::format("DELETE FROM hs_quest WHERE id = {}", id), error);
}

} // namespace hs::quests::data
