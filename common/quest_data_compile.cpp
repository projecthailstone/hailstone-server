#include "common/quest_data_compile.h"

#include "common/json/json.h"
#include "common/perl_regex.h"

#include <algorithm>
#include <charconv>
#include <cstdio>
#include <cmath>
#include <map>
#include <memory>
#include <set>
#include <sstream>

namespace hs::quests::data {

using kinds::ArgSpec;
using kinds::ArgType;
using kinds::KindSpec;

namespace {

bool IsInt(const Json::Value& v) { return v.type() == Json::intValue || v.type() == Json::uintValue; }
bool IsNumber(const Json::Value& v) { return IsInt(v) || v.type() == Json::realValue; }

std::string Lower(std::string_view s)
{
	std::string out(s);
	for (auto& c : out) {
		if (c >= 'A' && c <= 'Z') {
			c = static_cast<char>(c - 'A' + 'a');
		}
	}
	return out;
}

bool LuaKeyword(std::string_view s)
{
	static const std::set<std::string_view> words = {
		"and", "break", "do", "else", "elseif", "end", "false", "for", "function", "global", "goto", "if", "in",
		"local", "nil", "not", "or", "repeat", "return", "then", "true", "until", "while",
	};
	return words.count(s) != 0;
}

std::string LuaKey(std::string_view name)
{
	if (LuaKeyword(name)) {
		return "[" + LuaQuote(name) + "]";
	}
	return std::string(name);
}

std::string Integer(int64 v) { return std::to_string(v); }

std::string Number(double v)
{
	if (std::floor(v) == v && std::fabs(v) < 1e15) {
		return std::to_string(static_cast<int64>(v));
	}
	char buf[64];
	auto res = std::to_chars(buf, buf + sizeof(buf), v);
	return std::string(buf, res.ptr);
}

// what a compile collects while it walks one document
struct Walk {
	CompileResult& r;
	std::string prefix;          // "quest NAME"
	std::set<std::string> hooks;

	struct Keyword {
		char match; // c, p, r
		std::string text; // as compiled
		std::string written;
		std::shared_ptr<const std::regex> re;
	};
	struct SayRule {
		std::vector<Keyword> keywords;
		bool stop = true;
		size_t conditions = 0;
	};
	std::vector<SayRule> say_rules;
	struct Link {
		std::string where;
		std::string phrase;
	};
	std::vector<Link> links;

	void Error(const std::string& where, const std::string& msg)
	{
		r.errors.push_back(prefix + (where.empty() ? "" : " " + where) + ": " + msg);
	}
	void Warn(const std::string& where, const std::string& msg)
	{
		r.warnings.push_back(prefix + (where.empty() ? "" : " " + where) + ": " + msg);
	}

	// keys of `obj` outside `allowed` are errors
	void Unknown(const Json::Value& obj, const std::vector<std::string>& allowed, const std::string& where)
	{
		for (const auto& key : obj.getMemberNames()) {
			if (std::find(allowed.begin(), allowed.end(), key) == allowed.end()) {
				Error(where, "unknown key \"" + key + "\"");
			}
		}
	}

	bool Bool(const Json::Value& obj, const char* key, bool def, const std::string& where)
	{
		if (!obj.isMember(key)) {
			return def;
		}
		const auto& v = obj[key];
		if (!v.isBool()) {
			Error(where, std::string(key) + " must be true or false");
			return def;
		}
		return v.asBool();
	}

	std::string String(const Json::Value& obj, const char* key, const std::string& def, size_t max,
		const std::string& where)
	{
		if (!obj.isMember(key)) {
			return def;
		}
		const auto& v = obj[key];
		if (!v.isString()) {
			Error(where, std::string(key) + " must be a string");
			return def;
		}
		auto s = v.asString();
		if (s.size() > max) {
			Error(where, std::string(key) + " is " + std::to_string(s.size()) + " bytes, more than " +
				std::to_string(max));
		}
		return s;
	}

	std::string Choice(const Json::Value& obj, const char* key, const char* list, const std::string& where)
	{
		const auto values = kinds::SplitList(list);
		if (!obj.isMember(key)) {
			return values.front();
		}
		const auto& v = obj[key];
		if (!v.isString() || !kinds::InList(list, v.asString())) {
			Error(where, std::string(key) + " must be one of " + std::string(list));
			return values.front();
		}
		return v.asString();
	}

	bool Int(const Json::Value& v, const std::string& what, int64 min, int64 max, const std::string& where, int64& out)
	{
		if (!IsInt(v)) {
			Error(where, what + " must be an integer");
			return false;
		}
		if (v.type() == Json::uintValue && v.asUInt64() > static_cast<uint64>(INT64_MAX)) {
			Error(where, what + " is out of range " + Integer(min) + " to " + Integer(max));
			return false;
		}
		out = v.asInt64();
		if (out < min || out > max) {
			Error(where, what + " " + Integer(out) + " is out of range " + Integer(min) + " to " + Integer(max));
			return false;
		}
		return true;
	}
};

// Pieces as a Lua list: consecutive literals are joined
std::string TemplateLua(const std::vector<TemplatePiece>& pieces)
{
	std::string out = "{";
	bool first = true;
	for (const auto& p : pieces) {
		if (!first) {
			out += ',';
		}
		first = false;
		if (p.token.empty()) {
			out += LuaQuote(p.text);
			continue;
		}
		out += "{" + LuaQuote(p.token);
		if (p.token == "link" || p.token == "silent") {
			out += "," + LuaQuote(p.text);
			if (p.has_label) {
				out += "," + LuaQuote(p.label);
			}
		}
		out += "}";
	}
	return out + "}";
}

// [phrase] in literal text, and link tokens' text: what a player can click or is told to say
void CollectLinks(Walk& w, const std::vector<TemplatePiece>& pieces, const std::string& where)
{
	for (const auto& p : pieces) {
		if (p.token == "link" || p.token == "silent") {
			w.links.push_back({where, p.text});
			continue;
		}
		if (!p.token.empty()) {
			continue;
		}
		size_t pos = 0;
		while ((pos = p.text.find('[', pos)) != std::string::npos) {
			const auto close = p.text.find(']', pos + 1);
			if (close == std::string::npos) {
				break;
			}
			const auto open = p.text.rfind('[', close);
			const auto phrase = p.text.substr(open + 1, close - open - 1);
			if (!phrase.empty()) {
				w.links.push_back({where, phrase});
			}
			pos = close + 1;
		}
	}
}

// one condition or action: {"KIND",form=...,args...}; empty string on error
std::string CompileKind(Walk& w, const Json::Value& obj, bool condition, const std::string& where,
	const std::string& event_name)
{
	if (!obj.isObject()) {
		w.Error(where, "must be an object");
		return {};
	}
	const auto& kind_v = obj["kind"];
	if (!kind_v.isString()) {
		w.Error(where, "kind is missing");
		return {};
	}
	const auto kind = kind_v.asString();
	const KindSpec* spec = condition ? kinds::FindCondition(kind) : kinds::FindAction(kind);
	if (!spec) {
		w.Error(where, std::string("unknown ") + (condition ? "condition" : "action") + " kind \"" + kind + "\"");
		return {};
	}
	const auto errors_before = w.r.errors.size();

	std::vector<std::string> allowed = {"kind"};
	if (spec->forms) {
		allowed.push_back("form");
	}
	if (condition) {
		allowed.push_back("not");
	}
	for (const auto& a : spec->args) {
		allowed.push_back(a.name);
	}
	w.Unknown(obj, allowed, where);

	std::string form;
	if (spec->forms) {
		const auto& f = obj["form"];
		if (!obj.isMember("form")) {
			w.Error(where, "form is missing (one of " + std::string(spec->forms) + ")");
		}
		else if (!f.isString() || !kinds::InList(spec->forms, f.asString())) {
			w.Error(where, "form must be one of " + std::string(spec->forms));
		}
		else {
			form = f.asString();
		}
	}
	bool negate = condition && w.Bool(obj, "not", false, where);

	std::string out = "{" + LuaQuote(kind);
	if (!form.empty()) {
		out += ",form=" + LuaQuote(form);
	}

	std::string op;
	for (const auto& a : spec->args) {
		const bool present = obj.isMember(a.name);
		const std::string what = a.name;
		if (a.forms && !form.empty() && !kinds::InList(a.forms, form)) {
			if (present) {
				w.Error(where, what + " is only for form " + std::string(a.forms));
			}
			continue;
		}
		if (a.forms && form.empty()) {
			continue; // form already reported
		}
		bool required = a.required;
		if (condition && kind == "qglobal" && what == "value") {
			required = !(op == "set" || op == "unset");
			if (!required && present) {
				w.Error(where, "value is not used with op " + op);
				continue;
			}
		}
		if (!present) {
			if (required) {
				w.Error(where, what + " is missing");
			}
			continue;
		}
		const auto& v = obj[a.name];
		std::string lua;
		switch (a.type) {
		case ArgType::Int: {
			int64 n = 0;
			if (!w.Int(v, what, static_cast<int64>(a.min), static_cast<int64>(a.max), where, n)) {
				continue;
			}
			lua = Integer(n);
			if (a.ref != kinds::Ref::None) {
				w.r.refs.push_back({a.ref, static_cast<uint32>(n), where, !condition});
			}
			break;
		}
		case ArgType::Number: {
			if (!IsNumber(v)) {
				w.Error(where, what + " must be a number");
				continue;
			}
			const double d = v.asDouble();
			if (!(d >= a.min && d <= a.max)) {
				w.Error(where, what + " " + Number(d) + " is out of range " + Number(a.min) + " to " + Number(a.max));
				continue;
			}
			lua = Number(d);
			break;
		}
		case ArgType::Bool:
			if (!v.isBool()) {
				w.Error(where, what + " must be true or false");
				continue;
			}
			lua = v.asBool() ? "true" : "false";
			break;
		case ArgType::String: {
			if (!v.isString()) {
				w.Error(where, what + " must be a string");
				continue;
			}
			const auto s = v.asString();
			if (s.size() < a.min || s.size() > a.max) {
				w.Error(where, what + " must be " + Number(a.min) + " to " + Number(a.max) + " bytes");
				continue;
			}
			lua = LuaQuote(s);
			break;
		}
		case ArgType::Name: {
			const auto s = v.isString() ? v.asString() : std::string();
			bool good = v.isString() && !s.empty() && s.size() <= 64 && !(s[0] >= '0' && s[0] <= '9');
			for (char c : s) {
				good = good && ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_');
			}
			if (!good) {
				w.Error(where, what + " must be a Lua name ([A-Za-z_][A-Za-z0-9_]*, at most 64 bytes)");
				continue;
			}
			lua = LuaQuote(s);
			if (kind == "hook") {
				w.hooks.insert(s);
			}
			break;
		}
		case ArgType::Text: {
			if (!v.isString()) {
				w.Error(where, what + " must be a string");
				continue;
			}
			std::vector<TemplatePiece> pieces;
			std::string error;
			if (!ParseTemplate(v.asString(), pieces, error)) {
				w.Error(where, what + ": " + error);
				continue;
			}
			if (pieces.empty()) {
				w.Error(where, what + " is empty");
				continue;
			}
			const size_t limit = form == "message" ? kMaxMessageLength : kMaxSayLength;
			const size_t length = TemplateMaxLength(pieces);
			if (length > limit) {
				w.Error(where, what + " is up to " + std::to_string(length) + " bytes with its tokens, more than " +
					std::to_string(limit) + " for form " + form);
				continue;
			}
			CollectLinks(w, pieces, where);
			out += ",t=" + TemplateLua(pieces);
			continue;
		}
		case ArgType::Enum:
			if (!v.isString() || !kinds::InList(a.values, v.asString())) {
				w.Error(where, what + " must be one of " + std::string(a.values));
				continue;
			}
			lua = LuaQuote(v.asString());
			if (what == "op") {
				op = v.asString();
			}
			break;
		case ArgType::Scalar:
			if (v.isString()) {
				if (v.asString().size() > a.max) {
					w.Error(where, what + " is more than " + Number(a.max) + " bytes");
					continue;
				}
				lua = LuaQuote(v.asString());
			}
			else if (IsInt(v)) {
				int64 n = 0;
				if (!w.Int(v, what, INT32_MIN, INT32_MAX, where, n)) {
					continue;
				}
				lua = Integer(n);
			}
			else {
				w.Error(where, what + " must be a string or an integer");
				continue;
			}
			break;
		case ArgType::IntList: {
			if (!v.isArray()) {
				w.Error(where, what + " must be a list");
				continue;
			}
			if (v.size() < static_cast<unsigned>(a.count_min) || v.size() > static_cast<unsigned>(a.count_max)) {
				w.Error(where, what + " must have " + std::to_string(a.count_min) + " to " +
					std::to_string(a.count_max) + " entries");
				continue;
			}
			lua = "{";
			for (Json::ArrayIndex i = 0; i < v.size(); ++i) {
				int64 n = 0;
				if (!w.Int(v[i], what + " entry " + std::to_string(i + 1), static_cast<int64>(a.min),
					static_cast<int64>(a.max), where, n)) {
					continue;
				}
				if (a.ref != kinds::Ref::None) {
					w.r.refs.push_back({a.ref, static_cast<uint32>(n), where, !condition});
				}
				lua += (i ? "," : "") + Integer(n);
			}
			lua += "}";
			break;
		}
		case ArgType::Target:
			if (v.isString() && v.asString() == "self") {
				lua = LuaQuote("self");
			}
			else if (IsInt(v)) {
				int64 n = 0;
				if (!w.Int(v, what, static_cast<int64>(a.min), static_cast<int64>(a.max), where, n)) {
					continue;
				}
				lua = Integer(n);
			}
			else {
				w.Error(where, what + " must be \"self\" or an id");
				continue;
			}
			break;
		}
		out += "," + LuaKey(a.name) + "=" + lua;
	}
	if (negate) {
		out += ",[\"not\"]=true";
	}
	out += "}";
	(void) event_name;
	return w.r.errors.size() == errors_before ? out : std::string();
}

std::string CompileList(Walk& w, const Json::Value& rule, const char* key, bool condition, size_t max,
	const std::string& where, size_t* count = nullptr)
{
	std::string out = "{";
	if (!rule.isMember(key)) {
		return out + "}";
	}
	const auto& list = rule[key];
	if (!list.isArray()) {
		w.Error(where, std::string(key) + " must be a list");
		return out + "}";
	}
	if (list.size() > max) {
		w.Error(where, "has " + std::to_string(list.size()) + " " + key + ", more than " + std::to_string(max));
	}
	if (count) {
		*count = list.size();
	}
	for (Json::ArrayIndex i = 0; i < list.size(); ++i) {
		const auto item_where = where + " " + (condition ? "condition " : "action ") + std::to_string(i + 1);
		const auto lua = CompileKind(w, list[i], condition, item_where, where);
		out += (i ? "," : "") + lua;
	}
	return out + "}";
}

std::string CompileSayRule(Walk& w, const Json::Value& rule, const std::string& where)
{
	if (!rule.isObject()) {
		w.Error(where, "must be an object");
		return {};
	}
	w.Unknown(rule, {"keywords", "stop", "conditions", "actions", "note"}, where);
	Walk::SayRule info;
	info.stop = w.Bool(rule, "stop", true, where);
	w.String(rule, "note", "", kMaxNoteLength, where);

	std::string kw = "{";
	if (rule.isMember("keywords")) {
		const auto& list = rule["keywords"];
		if (!list.isArray()) {
			w.Error(where, "keywords must be a list");
		}
		else {
			if (list.size() > kMaxKeywordsPerRule) {
				w.Error(where, "has " + std::to_string(list.size()) + " keywords, more than " +
					std::to_string(kMaxKeywordsPerRule));
			}
			for (Json::ArrayIndex i = 0; i < list.size(); ++i) {
				const auto kw_where = where + " keyword " + std::to_string(i + 1);
				const auto& k = list[i];
				if (!k.isObject()) {
					w.Error(kw_where, "must be an object");
					continue;
				}
				w.Unknown(k, {"match", "text"}, kw_where);
				const auto match = w.Choice(k, "match", "contains,pattern,regex", kw_where);
				if (!k["text"].isString()) {
					w.Error(kw_where, "text is missing");
					continue;
				}
				const auto text = k["text"].asString();
				if (text.empty() || text.size() > kMaxKeywordLength) {
					w.Error(kw_where, "text must be 1 to " + std::to_string(kMaxKeywordLength) + " bytes");
					continue;
				}
				Walk::Keyword word;
				word.written = text;
				if (match == "contains") {
					word.match = 'c';
					word.text = Lower(text);
				}
				else if (match == "pattern") {
					word.match = 'p';
					word.text = CaseFreePattern(text);
					const auto problem = LuaPatternProblem(word.text);
					if (!problem.empty()) {
						w.Error(kw_where, "pattern " + LuaQuote(text) + ": " + problem);
						continue;
					}
				}
				else {
					word.match = 'r';
					word.text = text;
					std::string error;
					word.re = hs::perlre::Compile(text, "i", error);
					if (!word.re) {
						w.Error(kw_where, "regex " + LuaQuote(text) + ": " + error);
						continue;
					}
				}
				kw += std::string(info.keywords.empty() ? "" : ",") + "{\"" + word.match + "\"," + LuaQuote(word.text) + "}";
				info.keywords.push_back(std::move(word));
			}
		}
	}
	kw += "}";
	const auto cond = CompileList(w, rule, "conditions", true, kMaxConditionsPerRule, where, &info.conditions);
	const auto act = CompileList(w, rule, "actions", false, kMaxActionsPerRule, where);
	w.say_rules.push_back(std::move(info));
	return std::string("{stop=") + (w.say_rules.back().stop ? "true" : "false") + ",kw=" + kw + ",cond=" + cond +
		",act=" + act + "}";
}

std::string CompileTradeRule(Walk& w, const Json::Value& rule, const std::string& where)
{
	if (!rule.isObject()) {
		w.Error(where, "must be an object");
		return {};
	}
	w.Unknown(rule, {"items", "money", "stop", "conditions_when", "conditions", "actions", "note"}, where);
	const bool stop = w.Bool(rule, "stop", true, where);
	const auto when = w.Choice(rule, "conditions_when", "before,after", where);
	w.String(rule, "note", "", kMaxNoteLength, where);

	std::map<uint32, uint32> items;
	HandinUse handin{where, {}};
	if (rule.isMember("items")) {
		const auto& list = rule["items"];
		if (!list.isArray()) {
			w.Error(where, "items must be a list");
		}
		else {
			if (list.size() > kMaxHandinsPerRule) {
				w.Error(where, "has " + std::to_string(list.size()) + " hand-in items, more than the " +
					std::to_string(kMaxHandinsPerRule) + " slots of an NPC trade");
			}
			for (Json::ArrayIndex i = 0; i < list.size(); ++i) {
				const auto it_where = where + " item " + std::to_string(i + 1);
				const auto& h = list[i];
				if (!h.isObject()) {
					w.Error(it_where, "must be an object");
					continue;
				}
				w.Unknown(h, {"item", "count"}, it_where);
				int64 id = 0;
				int64 count = 1;
				if (!h.isMember("item")) {
					w.Error(it_where, "item is missing");
					continue;
				}
				if (!w.Int(h["item"], "item", 1, INT32_MAX, it_where, id)) {
					continue;
				}
				if (h.isMember("count") && !w.Int(h["count"], "count", 1, kMaxHandinCount, it_where, count)) {
					continue;
				}
				if (items.count(static_cast<uint32>(id))) {
					w.Error(it_where, "item " + Integer(id) + " is listed twice; give it one row with a count");
					continue;
				}
				items[static_cast<uint32>(id)] = static_cast<uint32>(count);
				handin.items.emplace_back(static_cast<uint32>(id), static_cast<uint32>(count));
				w.r.refs.push_back({kinds::Ref::Item, static_cast<uint32>(id), it_where, false});
			}
		}
	}
	int64 money[4] = {0, 0, 0, 0}; // platinum, gold, silver, copper
	if (rule.isMember("money")) {
		const auto& m = rule["money"];
		const auto m_where = where + " money";
		if (!m.isObject()) {
			w.Error(m_where, "must be an object");
		}
		else {
			w.Unknown(m, {"platinum", "gold", "silver", "copper"}, m_where);
			const char* coins[4] = {"platinum", "gold", "silver", "copper"};
			for (int i = 0; i < 4; ++i) {
				if (m.isMember(coins[i])) {
					w.Int(m[coins[i]], coins[i], 0, INT32_MAX, m_where, money[i]);
				}
			}
		}
	}
	if (items.empty() && money[0] == 0 && money[1] == 0 && money[2] == 0 && money[3] == 0) {
		w.Error(where, "has neither items nor money; it can never fire");
	}
	if (!handin.items.empty()) {
		w.r.handins.push_back(std::move(handin));
	}
	std::string items_lua = "{";
	bool first = true;
	for (const auto& [id, count] : items) {
		items_lua += std::string(first ? "" : ",") + "[\"" + std::to_string(id) + "\"]=" + std::to_string(count);
		first = false;
	}
	items_lua += "}";
	const auto cond = CompileList(w, rule, "conditions", true, kMaxConditionsPerRule, where);
	const auto act = CompileList(w, rule, "actions", false, kMaxActionsPerRule, where);
	return std::string("{stop=") + (stop ? "true" : "false") + ",when=" + LuaQuote(when) + ",items=" + items_lua +
		",money={" + Integer(money[0]) + "," + Integer(money[1]) + "," + Integer(money[2]) + "," + Integer(money[3]) +
		"},cond=" + cond + ",act=" + act + "}";
}

std::string CompileEvent(Walk& w, const Json::Value& doc, const char* event, size_t& count)
{
	std::string out = "{";
	count = 0;
	if (!doc.isMember(event)) {
		return out + "}";
	}
	const auto& list = doc[event];
	if (!list.isArray()) {
		w.Error("", std::string(event) + " must be a list");
		return out + "}";
	}
	if (list.size() > kMaxRulesPerEvent) {
		w.Error("", "has " + std::to_string(list.size()) + " " + event + " rules, more than " +
			std::to_string(kMaxRulesPerEvent));
	}
	count = list.size();
	const bool say = std::string_view(event) == "say";
	for (Json::ArrayIndex i = 0; i < list.size(); ++i) {
		const auto where = std::string(event) + " rule " + std::to_string(i + 1);
		const auto lua = say ? CompileSayRule(w, list[i], where) : CompileTradeRule(w, list[i], where);
		out += (i ? "," : "") + lua;
	}
	return out + "}";
}

bool KeywordMatches(const Walk::Keyword& k, const std::string& phrase)
{
	switch (k.match) {
	case 'c':
		return Lower(phrase).find(k.text) != std::string::npos;
	case 'r':
		return k.re && hs::perlre::Search(phrase.data(), phrase.data() + phrase.size(), *k.re);
	default:
		return true; // a Lua pattern is not run here: assume it may match (no warning rather than a false one)
	}
}

void Warnings(Walk& w)
{
	const auto& rules = w.say_rules;
	// say rules that can never fire: an earlier stopping rule without conditions matches all of their keywords
	for (size_t j = 0; j < rules.size(); ++j) {
		for (size_t i = 0; i < j; ++i) {
			const auto& a = rules[i];
			if (!a.stop || a.conditions != 0) {
				continue;
			}
			bool covered = a.keywords.empty();
			if (!covered && !rules[j].keywords.empty()) {
				covered = true;
				for (const auto& k : rules[j].keywords) {
					const bool same = std::any_of(a.keywords.begin(), a.keywords.end(), [&](const auto& x) {
						return x.match == k.match && x.text == k.text;
					});
					covered = covered && same;
				}
			}
			if (covered) {
				w.Warn("say rule " + std::to_string(j + 1), "can never fire: say rule " + std::to_string(i + 1) +
					" matches the same text first and stops");
				break;
			}
		}
	}
	// dead links: only when the say handler is data (otherwise the script's Lua may answer them)
	if (rules.empty()) {
		return;
	}
	std::set<std::pair<std::string, std::string>> seen;
	for (const auto& link : w.links) {
		if (!seen.insert({link.where, link.phrase}).second) {
			continue;
		}
		const bool answered = std::any_of(rules.begin(), rules.end(), [&](const auto& rule) {
			return rule.keywords.empty() || std::any_of(rule.keywords.begin(), rule.keywords.end(), [&](const auto& k) {
				return KeywordMatches(k, link.phrase);
			});
		});
		if (!answered) {
			w.Warn(link.where, "[" + link.phrase + "] matches no say rule (a dead link)");
		}
	}
}

} // namespace

std::string CompileResult::HooksText() const
{
	std::string out;
	for (const auto& h : hooks) {
		out += (out.empty() ? "" : ",") + h;
	}
	return out;
}

uint64 Fnv1a(std::string_view s)
{
	uint64 h = 14695981039346656037ull;
	for (const unsigned char c : s) {
		h ^= c;
		h *= 1099511628211ull;
	}
	return h;
}

std::string LuaQuote(std::string_view s)
{
	std::string out;
	out.reserve(s.size() + 2);
	out += '"';
	for (const unsigned char c : s) {
		switch (c) {
		case '"': out += "\\\""; break;
		case '\\': out += "\\\\"; break;
		case '\n': out += "\\n"; break;
		case '\r': out += "\\r"; break;
		default:
			if (c < 0x20 || c == 0x7f) {
				char buf[8];
				snprintf(buf, sizeof(buf), "\\%03u", static_cast<unsigned>(c));
				out += buf;
			}
			else {
				out += static_cast<char>(c);
			}
		}
	}
	out += '"';
	return out;
}

std::string NameProblem(std::string_view name)
{
	if (name.empty()) {
		return "the name is empty";
	}
	if (name.size() > kMaxNameLength) {
		return "the name is longer than " + std::to_string(kMaxNameLength) + " bytes";
	}
	for (char c : name) {
		const bool good = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' ||
			c == '#' || c == '.' || c == '/' || c == '-';
		if (!good) {
			return "the name may hold only A-Z a-z 0-9 _ # . / -";
		}
	}
	if (name.find("..") != std::string_view::npos) {
		return "the name may not contain ..";
	}
	if (name.front() == '/') {
		return "the name may not start with /";
	}
	return {};
}

bool ParseTemplate(std::string_view text, std::vector<TemplatePiece>& pieces, std::string& error)
{
	pieces.clear();
	std::string literal;
	auto flush = [&]() {
		if (!literal.empty()) {
			pieces.push_back({"", literal, "", false});
			literal.clear();
		}
	};
	size_t i = 0;
	while (i < text.size()) {
		const char c = text[i];
		if (c == '}') {
			if (i + 1 < text.size() && text[i + 1] == '}') {
				literal += '}';
				i += 2;
				continue;
			}
			error = "a lone } at byte " + std::to_string(i + 1) + " (write }} for a brace)";
			return false;
		}
		if (c != '{') {
			literal += c;
			++i;
			continue;
		}
		if (i + 1 < text.size() && text[i + 1] == '{') {
			literal += '{';
			i += 2;
			continue;
		}
		// a token
		const size_t start = i;
		size_t j = i + 1;
		std::string name;
		while (j < text.size() && text[j] != '}' && text[j] != ':' && text[j] != '{') {
			name += text[j++];
		}
		if (j >= text.size()) {
			error = "an unclosed { at byte " + std::to_string(start + 1);
			return false;
		}
		if (text[j] == '}') {
			if (name == "name" || name == "cleanname" || name == "race" || name == "class" || name == "npc") {
				flush();
				pieces.push_back({name, "", "", false});
				i = j + 1;
				continue;
			}
			error = "unknown token {" + name + "}";
			return false;
		}
		if (text[j] == '{' || (name != "link" && name != "silent")) {
			error = "unknown token {" + name + (text[j] == ':' ? ":" : "") + "...}";
			return false;
		}
		// {link:TEXT[|LABEL]} or {silent:...}: }} || {{ are escapes inside
		++j;
		std::string parts[2];
		int part = 0;
		bool closed = false;
		while (j < text.size()) {
			const char d = text[j];
			const bool doubled = j + 1 < text.size() && text[j + 1] == d;
			if ((d == '}' || d == '|' || d == '{') && doubled) {
				parts[part] += d;
				j += 2;
				continue;
			}
			if (d == '}') {
				closed = true;
				++j;
				break;
			}
			if (d == '{') {
				error = "a { inside {" + name + ":...} at byte " + std::to_string(j + 1) + " (write {{)";
				return false;
			}
			if (d == '|') {
				if (part == 1) {
					error = "a second | inside {" + name + ":...} at byte " + std::to_string(j + 1) + " (write ||)";
					return false;
				}
				part = 1;
				++j;
				continue;
			}
			parts[part] += d;
			++j;
		}
		if (!closed) {
			error = "an unclosed {" + name + ": at byte " + std::to_string(start + 1);
			return false;
		}
		if (parts[0].empty()) {
			error = "{" + name + ":} has no text";
			return false;
		}
		if (part == 1 && parts[1].empty()) {
			error = "{" + name + ":" + parts[0] + "|} has an empty label";
			return false;
		}
		size_t phrase_chars = 0;
		for (unsigned char c : parts[0]) {
			phrase_chars += (c & 0xC0) != 0x80; // UTF-8 lead bytes: the column counts characters
		}
		if (phrase_chars > kMaxLinkPhraseChars) {
			error = "{" + name + ":...} at byte " + std::to_string(start + 1) + ": the link text is " +
				std::to_string(phrase_chars) + " characters, more than the " + std::to_string(kMaxLinkPhraseChars) +
				" a saylink phrase holds";
			return false;
		}
		const size_t shown = part == 1 ? parts[1].size() : parts[0].size();
		if (shown > kMaxLinkLabelLength) {
			error = "{" + name + ":...} at byte " + std::to_string(start + 1) + ": the link label is " +
				std::to_string(shown) + " bytes, more than " + std::to_string(kMaxLinkLabelLength);
			return false;
		}
		flush();
		pieces.push_back({name, parts[0], parts[1], part == 1});
		i = j;
	}
	flush();
	return true;
}

size_t TemplateMaxLength(const std::vector<TemplatePiece>& pieces)
{
	size_t n = 0;
	for (const auto& p : pieces) {
		if (p.token.empty()) {
			n += p.text.size();
		}
		else if (p.token == "name" || p.token == "cleanname" || p.token == "npc") {
			n += kTokenNameLength;
		}
		else if (p.token == "race" || p.token == "class") {
			n += kTokenRaceLength;
		}
		else if (p.has_label) {
			n += p.text.size() + p.label.size() + kTokenLinkOverhead;
		}
		else {
			n += 2 * p.text.size() + kTokenLinkOverhead;
		}
	}
	return n;
}

std::string CaseFreePattern(std::string_view pattern)
{
	// string.gsub(p, "(%%?)(.)", ...): an escaped character is kept; a letter becomes [lL]
	std::string out;
	size_t i = 0;
	while (i < pattern.size()) {
		const char c = pattern[i];
		if (c == '%' && i + 1 < pattern.size()) {
			out += c;
			out += pattern[i + 1];
			i += 2;
			continue;
		}
		if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')) {
			const char lo = static_cast<char>(c | 0x20);
			const char up = static_cast<char>(lo - 'a' + 'A');
			out += '[';
			out += lo;
			out += up;
			out += ']';
		}
		else {
			out += c;
		}
		++i;
	}
	return out;
}

std::string LuaPatternProblem(std::string_view p)
{
	constexpr int kMaxCaptures = 32; // LUA_MAXCAPTURES
	std::vector<bool> closed;        // per capture
	const size_t n = p.size();
	std::string problem;

	// end of a [set] starting at i (p[i] == '['), or npos with `problem` set
	auto class_end = [&](size_t i) -> size_t {
		size_t j = i + 1;
		if (j < n && p[j] == '^') {
			++j;
		}
		while (true) {
			if (j >= n) {
				problem = "malformed pattern (missing ']')";
				return std::string_view::npos;
			}
			const char c = p[j++];
			if (c == '%' && j < n) {
				++j; // an escape such as %]
			}
			if (j < n && p[j] == ']') {
				return j + 1;
			}
		}
	};

	size_t i = (n > 0 && p[0] == '^') ? 1 : 0;
	while (i < n) {
		const char c = p[i];
		if (c == '(') {
			if (static_cast<int>(closed.size()) >= kMaxCaptures) {
				return "too many captures";
			}
			if (i + 1 < n && p[i + 1] == ')') {
				closed.push_back(true); // position capture
				i += 2;
				continue;
			}
			closed.push_back(false);
			++i;
			continue;
		}
		if (c == ')') {
			int l = static_cast<int>(closed.size()) - 1;
			while (l >= 0 && closed[l]) {
				--l;
			}
			if (l < 0) {
				return "invalid pattern capture";
			}
			closed[l] = true;
			++i;
			continue;
		}
		if (c == '$' && i + 1 == n) {
			++i;
			continue;
		}
		size_t end;
		if (c == '%') {
			if (i + 1 >= n) {
				return "malformed pattern (ends with '%')";
			}
			const char e = p[i + 1];
			if (e == 'b') {
				if (i + 3 >= n) {
					return "malformed pattern (missing arguments to '%b')";
				}
				i += 4;
				continue;
			}
			if (e == 'f') {
				i += 2;
				if (i >= n || p[i] != '[') {
					return "missing '[' after '%f' in pattern";
				}
				const auto j = class_end(i);
				if (j == std::string_view::npos) {
					return problem;
				}
				i = j;
				continue;
			}
			if (e >= '0' && e <= '9') {
				const int l = e - '1';
				if (l < 0 || l >= static_cast<int>(closed.size()) || !closed[l]) {
					return "invalid capture index %" + std::to_string(l + 1);
				}
				i += 2;
				continue;
			}
			end = i + 2;
		}
		else if (c == '[') {
			end = class_end(i);
			if (end == std::string_view::npos) {
				return problem;
			}
		}
		else {
			end = i + 1;
		}
		if (end < n && (p[end] == '?' || p[end] == '*' || p[end] == '+' || p[end] == '-')) {
			++end;
		}
		i = end;
	}
	for (const bool c : closed) {
		if (!c) {
			return "unfinished capture";
		}
	}
	return {};
}

CompileResult Compile(std::string_view json_text)
{
	Json::CharReaderBuilder b;
	Json::CharReaderBuilder::strictMode(&b.settings_);
	b["allowSpecialFloats"] = false;
	std::unique_ptr<Json::CharReader> reader(b.newCharReader());
	Json::Value doc;
	std::string error;
	if (!reader->parse(json_text.data(), json_text.data() + json_text.size(), &doc, &error)) {
		CompileResult r;
		while (!error.empty() && (error.back() == '\n' || error.back() == ' ')) {
			error.pop_back();
		}
		r.errors.push_back("quest: the JSON does not parse: " + error);
		return r;
	}
	return CompileDocument(doc);
}

CompileResult CompileDocument(const Json::Value& doc)
{
	CompileResult r;
	Walk w{r, "quest", {}, {}, {}};
	if (!doc.isObject()) {
		w.Error("", "the document is not a JSON object");
		return r;
	}
	if (doc["name"].isString()) {
		r.name = doc["name"].asString();
		w.prefix = "quest " + r.name;
		const auto problem = NameProblem(r.name);
		if (!problem.empty()) {
			w.Error("", problem);
		}
	}
	else {
		w.Error("", "name is missing");
	}
	w.Unknown(doc, {"format", "name", "title", "return_items", "enabled", "notes", "say", "trade"}, "");
	int64 format = 0;
	if (!doc.isMember("format")) {
		w.Error("", "format is missing");
	}
	else if (w.Int(doc["format"], "format", kFormat, kFormat, "", format)) {
		// only format 1 exists
	}
	w.String(doc, "title", "", kMaxTitleLength, "");
	w.String(doc, "notes", "", 65535, "");
	const auto return_items = w.Choice(doc, "return_items", "rule,always", "");
	const bool enabled = w.Bool(doc, "enabled", true, "");

	size_t say_count = 0;
	size_t trade_count = 0;
	const auto say = CompileEvent(w, doc, "say", say_count);
	const auto trade = CompileEvent(w, doc, "trade", trade_count);
	Warnings(w);

	r.hooks.assign(w.hooks.begin(), w.hooks.end());
	if (!r.ok()) {
		return r;
	}
	r.has_say = enabled && say_count > 0;
	r.has_trade = enabled && trade_count > 0;
	if (!enabled) {
		r.hooks.clear();
	}
	std::string hooks = "{";
	for (size_t i = 0; i < r.hooks.size(); ++i) {
		hooks += (i ? "," : "") + LuaQuote(r.hooks[i]);
	}
	hooks += "}";
	r.body = "return {format=" + std::to_string(kFormat) + ",name=" + LuaQuote(r.name) + ",return_items=" +
		LuaQuote(return_items) + ",hooks=" + hooks + ",say=" + (enabled ? say : "{}") + ",trade=" +
		(enabled ? trade : "{}") + "}";
	r.hash = Fnv1a(r.body);
	return r;
}

} // namespace hs::quests::data
