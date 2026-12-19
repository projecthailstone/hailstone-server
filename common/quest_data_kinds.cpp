#include "common/quest_data_kinds.h"

#include "common/json/json.h"

#include <cmath>
#include <cstdint>
#include <sstream>

namespace hs::quests::data::kinds {

namespace {

constexpr double kInt32Max = 2147483647.0;
constexpr double kMaxSpell = 45000.0;      // the client's spell table (quest-data.md section 6)
constexpr const char* kOps = "eq,ne,lt,le,gt,ge";

ArgSpec Arg(const char* name, ArgType type, bool required, double min, double max, const char* label,
	Ref ref = Ref::None, const char* values = nullptr, const char* forms = nullptr)
{
	return ArgSpec{name, type, required, min, max, ref, values, forms, label};
}

ArgSpec IdArg(const char* name, Ref ref, const char* label, double max = kInt32Max, bool required = true)
{
	return Arg(name, ArgType::Int, required, 1, max, label, ref);
}

ArgSpec Op(const char* values = kOps) { return Arg("op", ArgType::Enum, true, 0, 0, "Compare", Ref::None, values); }

ArgSpec Coin(const char* name, double max, bool required, const char* label)
{
	return Arg(name, ArgType::Int, required, 0, max, label);
}

std::vector<KindSpec> MakeConditions()
{
	return {
		{"faction", true, "Faction level with this NPC", "quest,client", {
			Op(),
			Arg("level", ArgType::Int, true, 1, 9, "Level (1 ally .. 9 scowls)"),
		}},
		{"level", true, "Player level", nullptr, {
			Op(),
			Arg("value", ArgType::Int, true, 1, 255, "Level"),
		}},
		{"class", true, "Player class", nullptr, {
			Op("eq,ne"),
			Arg("class", ArgType::Int, true, 1, 16, "Class"),
		}},
		{"race", true, "Player race", "race,base", {
			Op(),
			Arg("race", ArgType::Int, true, 0, 65535, "Race"),
		}},
		{"deity", true, "Player deity", nullptr, {
			Op(),
			Arg("deity", ArgType::Int, true, 0, 65535, "Deity"),
		}},
		{"gm", true, "Player is a GM", nullptr, {
			Arg("value", ArgType::Bool, true, 0, 0, "GM"),
		}},
		{"qglobal", true, "Quest global", nullptr, {
			Arg("name", ArgType::String, true, 1, 64, "Name"),
			Op("set,unset,eq,ne,lt,le,gt,ge"),
			// required unless op is set or unset, and refused then (checked by the compiler)
			Arg("value", ArgType::Scalar, false, 0, 255, "Value"),
		}},
		{"bucket", true, "Data bucket of the player", nullptr, {
			Arg("key", ArgType::String, true, 1, 255, "Key"),
			Op(),
			Arg("value", ArgType::Scalar, true, 0, 255, "Value"),
		}},
		{"task_active", true, "Task is active", nullptr, {
			IdArg("task", Ref::Task, "Task"),
		}},
		{"task_activity", true, "Task activity is active", nullptr, {
			IdArg("task", Ref::Task, "Task"),
			Arg("activity", ArgType::Int, true, 0, 65535, "Activity"),
		}},
		{"spell_scribed", true, "Spell is scribed", nullptr, {
			IdArg("spell", Ref::Spell, "Spell", kMaxSpell),
		}},
		{"hook", true, "Lua hook returns true", nullptr, {
			Arg("name", ArgType::Name, true, 1, 64, "Hook"),
		}},
	};
}

std::vector<KindSpec> MakeActions()
{
	ArgSpec item_list = Arg("items", ArgType::IntList, true, 1, kInt32Max, "Items", Ref::Item);
	item_list.count_min = 2;
	item_list.count_max = 32;
	return {
		{"say", false, "Say, emote or message", "quest_say,say,emote,quest_emote,shout,message,me", {
			Arg("text", ArgType::Text, true, 1, 0, "Text"),
			Arg("color", ArgType::Int, true, 0, 65535, "Color", Ref::None, nullptr, "message"),
		}},
		{"item", false, "Give an item", "quest,client", {
			IdArg("item", Ref::Item, "Item"),
			Arg("charges", ArgType::Int, false, 0, 32767, "Charges"),
		}},
		{"item_random", false, "Give one item at random", nullptr, {
			item_list,
		}},
		{"exp", false, "Experience", nullptr, {
			Arg("amount", ArgType::Int, true, 0, kInt32Max, "Amount"),
		}},
		{"cash", false, "Money", "quest,client", {
			Coin("copper", kInt32Max, true, "Copper"),
			Coin("silver", kInt32Max, true, "Silver"),
			Coin("gold", kInt32Max, true, "Gold"),
			Coin("platinum", kInt32Max, true, "Platinum"),
		}},
		{"cash_random", false, "Random money (each coin 1 to its maximum)", "quest,client", {
			Coin("copper", 1000000, true, "Copper at most"),
			Coin("silver", 1000000, true, "Silver at most"),
			Coin("gold", 1000000, true, "Gold at most"),
			Coin("platinum", 1000000, true, "Platinum at most"),
		}},
		{"faction", false, "Faction change", "quest,client", {
			IdArg("faction", Ref::Faction, "Faction"),
			Arg("value", ArgType::Int, true, -2000, 2000, "Value"),
			Arg("temp", ArgType::Int, true, 0, 2, "Temporary"),
		}},
		{"ding", false, "Ding sound", nullptr, {}},
		{"quest_reward", false, "Quest reward", nullptr, {
			Coin("copper", kInt32Max, false, "Copper"),
			Coin("silver", kInt32Max, false, "Silver"),
			Coin("gold", kInt32Max, false, "Gold"),
			Coin("platinum", kInt32Max, false, "Platinum"),
			IdArg("item", Ref::Item, "Item", kInt32Max, false),
			Arg("exp", ArgType::Int, false, 0, kInt32Max, "Experience"),
		}},
		{"spell", false, "Cast a spell", "npc_cast,selfcast", {
			IdArg("spell", Ref::Spell, "Spell", kMaxSpell),
		}},
		{"qglobal_set", false, "Set a quest global", "set,tar", {
			Arg("name", ArgType::String, true, 1, 64, "Name"),
			Arg("value", ArgType::Scalar, true, 0, 255, "Value"),
			Arg("options", ArgType::Int, true, 0, 7, "Options", Ref::None, nullptr, "set"),
			Arg("duration", ArgType::String, true, 1, 16, "Duration"),
			Arg("npc", ArgType::Target, true, 0, kInt32Max, "NPC type (or self)", Ref::None, nullptr, "tar"),
			Arg("char", ArgType::Target, true, 0, kInt32Max, "Character (or self)", Ref::None, nullptr, "tar"),
			Arg("zone", ArgType::Target, true, 0, 65535, "Zone (or self)", Ref::None, nullptr, "tar"),
		}},
		{"qglobal_delete", false, "Delete a quest global", nullptr, {
			Arg("name", ArgType::String, true, 1, 64, "Name"),
		}},
		{"bucket_set", false, "Set a data bucket", nullptr, {
			Arg("key", ArgType::String, true, 1, 255, "Key"),
			Arg("value", ArgType::Scalar, true, 0, 4096, "Value"),
			Arg("expires", ArgType::String, false, 1, 32, "Expires"),
		}},
		{"bucket_delete", false, "Delete a data bucket", nullptr, {
			Arg("key", ArgType::String, true, 1, 255, "Key"),
		}},
		{"task_assign", false, "Assign a task", nullptr, {
			IdArg("task", Ref::Task, "Task"),
		}},
		{"task_update", false, "Update a task activity", nullptr, {
			IdArg("task", Ref::Task, "Task"),
			Arg("activity", ArgType::Int, true, 0, 65535, "Activity"),
			Arg("count", ArgType::Int, true, 1, kInt32Max, "Count"),
		}},
		{"signal", false, "Signal NPCs of a type", nullptr, {
			IdArg("npc_type", Ref::NpcType, "NPC type"),
			Arg("signal", ArgType::Int, true, 0, kInt32Max, "Signal"),
			Arg("delay", ArgType::Int, false, 0, kInt32Max, "Delay (ms)"),
		}},
		{"depop", false, "Depop this NPC", "now,timer", {}},
		{"spawn", false, "Spawn an NPC", "spawn2,unique", {
			IdArg("npc_type", Ref::NpcType, "NPC type"),
			Arg("grid", ArgType::Int, true, 0, kInt32Max, "Grid"),
			Arg("x", ArgType::Number, true, -1000000, 1000000, "X"),
			Arg("y", ArgType::Number, true, -1000000, 1000000, "Y"),
			Arg("z", ArgType::Number, true, -1000000, 1000000, "Z"),
			Arg("heading", ArgType::Number, true, 0, 512, "Heading"),
		}},
		{"timer", false, "Start a timer (its handler is Lua)", nullptr, {
			Arg("name", ArgType::String, true, 1, 64, "Name"),
			Arg("seconds", ArgType::Number, true, 0.001, 2147483.0, "Seconds"),
		}},
		{"hook", false, "Run a Lua hook", nullptr, {
			Arg("name", ArgType::Name, true, 1, 64, "Hook"),
		}},
	};
}

const KindSpec* Find(const std::vector<KindSpec>& list, std::string_view name)
{
	for (const auto& k : list) {
		if (name == k.name) {
			return &k;
		}
	}
	return nullptr;
}

bool Integral(const ArgSpec& a) { return a.type == ArgType::Int || a.type == ArgType::IntList || a.type == ArgType::Target; }

Json::Value Bound(const ArgSpec& a, double v)
{
	if (Integral(a) || std::floor(v) == v) {
		return Json::Value(static_cast<Json::Int64>(v));
	}
	return Json::Value(v);
}

Json::Value Strings(const std::vector<std::string>& list)
{
	Json::Value out(Json::arrayValue);
	for (const auto& s : list) {
		out.append(s);
	}
	return out;
}

Json::Value ArgSchema(const ArgSpec& a)
{
	Json::Value s(Json::objectValue);
	switch (a.type) {
	case ArgType::Int:
		s["type"] = "integer";
		s["minimum"] = Bound(a, a.min);
		s["maximum"] = Bound(a, a.max);
		break;
	case ArgType::Number:
		s["type"] = "number";
		s["minimum"] = Bound(a, a.min);
		s["maximum"] = Bound(a, a.max);
		break;
	case ArgType::Bool:
		s["type"] = "boolean";
		break;
	case ArgType::String:
		s["type"] = "string";
		s["minLength"] = Bound(a, a.min);
		s["maxLength"] = Bound(a, a.max);
		break;
	case ArgType::Name:
		s["type"] = "string";
		s["pattern"] = "^[A-Za-z_][A-Za-z0-9_]{0,63}$";
		break;
	case ArgType::Text:
		s["$ref"] = "#/$defs/template";
		break;
	case ArgType::Enum:
		s["enum"] = Strings(SplitList(a.values));
		break;
	case ArgType::Scalar: {
		// what the compiler takes: a string of at most max bytes, or a 32-bit integer
		Json::Value str(Json::objectValue);
		str["type"] = "string";
		str["maxLength"] = Bound(a, a.max);
		Json::Value integer(Json::objectValue);
		integer["type"] = "integer";
		integer["minimum"] = static_cast<Json::Int64>(INT32_MIN);
		integer["maximum"] = static_cast<Json::Int64>(INT32_MAX);
		Json::Value one(Json::arrayValue);
		one.append(str);
		one.append(integer);
		s["oneOf"] = one;
		break;
	}
	case ArgType::IntList: {
		s["type"] = "array";
		s["minItems"] = a.count_min;
		s["maxItems"] = a.count_max;
		Json::Value item(Json::objectValue);
		item["type"] = "integer";
		item["minimum"] = Bound(a, a.min);
		item["maximum"] = Bound(a, a.max);
		s["items"] = item;
		break;
	}
	case ArgType::Target: {
		Json::Value self(Json::objectValue);
		self["const"] = "self";
		Json::Value id(Json::objectValue);
		id["type"] = "integer";
		id["minimum"] = Bound(a, a.min);
		id["maximum"] = Bound(a, a.max);
		Json::Value one(Json::arrayValue);
		one.append(self);
		one.append(id);
		s["oneOf"] = one;
		break;
	}
	}
	s["x-label"] = a.label;
	if (a.ref != Ref::None) {
		s["x-ref"] = RefName(a.ref);
	}
	if (a.forms) {
		s["x-forms"] = Strings(SplitList(a.forms));
	}
	return s;
}

Json::Value KindSchema(const KindSpec& k)
{
	Json::Value s(Json::objectValue);
	s["type"] = "object";
	s["additionalProperties"] = false;
	s["x-label"] = k.label;
	Json::Value props(Json::objectValue);
	Json::Value required(Json::arrayValue);
	Json::Value kind(Json::objectValue);
	kind["const"] = k.name;
	props["kind"] = kind;
	required.append("kind");
	if (k.forms) {
		Json::Value form(Json::objectValue);
		const auto forms = SplitList(k.forms);
		form["enum"] = Strings(forms);
		form["default"] = forms.front();
		form["x-label"] = "Form";
		props["form"] = form;
		required.append("form");
	}
	if (k.condition) {
		Json::Value n(Json::objectValue);
		n["type"] = "boolean";
		n["default"] = false;
		n["x-label"] = "Not";
		props["not"] = n;
	}
	Json::Value all(Json::arrayValue);
	for (const auto& a : k.args) {
		props[a.name] = ArgSchema(a);
		if (a.required && !a.forms) {
			required.append(a.name);
		}
		if (a.forms) {
			// required in its forms, refused in the others
			Json::Value in(Json::objectValue);
			in["enum"] = Strings(SplitList(a.forms));
			Json::Value cond(Json::objectValue);
			cond["properties"]["form"] = in;
			Json::Value rule(Json::objectValue);
			rule["if"] = cond;
			Json::Value names(Json::arrayValue);
			names.append(a.name);
			if (a.required) {
				rule["then"]["required"] = names;
			}
			rule["else"]["not"]["required"] = names;
			all.append(rule);
		}
	}
	if (std::string_view(k.name) == "qglobal" && k.condition) {
		// value: required unless op is set or unset, refused then
		Json::Value ops(Json::objectValue);
		ops["enum"] = Strings({"set", "unset"});
		Json::Value cond(Json::objectValue);
		cond["properties"]["op"] = ops;
		Json::Value names(Json::arrayValue);
		names.append("value");
		Json::Value rule(Json::objectValue);
		rule["if"] = cond;
		rule["then"]["not"]["required"] = names;
		rule["else"]["required"] = names;
		all.append(rule);
	}
	if (!all.empty()) {
		s["allOf"] = all;
	}
	s["properties"] = props;
	s["required"] = required;
	return s;
}

Json::Value DefRef(const std::string& def)
{
	Json::Value r(Json::objectValue);
	r["$ref"] = "#/$defs/" + def;
	return r;
}

Json::Value IntRange(double min, double max, double def)
{
	Json::Value s(Json::objectValue);
	s["type"] = "integer";
	s["minimum"] = static_cast<Json::Int64>(min);
	s["maximum"] = static_cast<Json::Int64>(max);
	s["default"] = static_cast<Json::Int64>(def);
	return s;
}

Json::Value Typed(const char* type)
{
	Json::Value s(Json::objectValue);
	s["type"] = type;
	return s;
}

Json::Value ArrayOf(const Json::Value& items, int max)
{
	Json::Value s(Json::objectValue);
	s["type"] = "array";
	s["items"] = items;
	s["maxItems"] = max;
	return s;
}

Json::Value Object(Json::Value props, std::vector<std::string> required)
{
	Json::Value s(Json::objectValue);
	s["type"] = "object";
	s["additionalProperties"] = false;
	s["properties"] = std::move(props);
	if (!required.empty()) {
		s["required"] = Strings(required);
	}
	return s;
}

} // namespace

const std::vector<KindSpec>& Conditions()
{
	static const std::vector<KindSpec> list = MakeConditions();
	return list;
}

const std::vector<KindSpec>& Actions()
{
	static const std::vector<KindSpec> list = MakeActions();
	return list;
}

const KindSpec* FindCondition(std::string_view name) { return Find(Conditions(), name); }
const KindSpec* FindAction(std::string_view name) { return Find(Actions(), name); }

const char* RefName(Ref ref)
{
	switch (ref) {
	case Ref::Item: return "item";
	case Ref::Faction: return "faction";
	case Ref::Spell: return "spell";
	case Ref::Task: return "task";
	case Ref::NpcType: return "npc_type";
	case Ref::None: break;
	}
	return "";
}

std::vector<std::string> SplitList(const char* list)
{
	std::vector<std::string> out;
	if (!list) {
		return out;
	}
	std::string cur;
	for (const char* p = list; ; ++p) {
		if (*p == ',' || *p == '\0') {
			out.push_back(cur);
			cur.clear();
			if (*p == '\0') {
				break;
			}
			continue;
		}
		cur += *p;
	}
	return out;
}

bool InList(const char* list, std::string_view value)
{
	for (const auto& v : SplitList(list)) {
		if (v == value) {
			return true;
		}
	}
	return false;
}

std::string SchemaJson()
{
	Json::Value defs(Json::objectValue);

	// reply template (3.6)
	Json::Value tmpl(Json::objectValue);
	tmpl["type"] = "string";
	tmpl["minLength"] = 1;
	tmpl["x-template"] = true;
	tmpl["x-label"] = "Reply: {name} {cleanname} {race} {class} {npc} {link:TEXT} {link:TEXT|LABEL} "
		"{silent:TEXT|LABEL}; {{ and }} for braces, || for | inside a link";
	defs["template"] = tmpl;

	Json::Value kw_props(Json::objectValue);
	Json::Value match(Json::objectValue);
	match["enum"] = Strings({"contains", "pattern", "regex"});
	match["default"] = "contains";
	kw_props["match"] = match;
	Json::Value kw_text(Json::objectValue);
	kw_text["type"] = "string";
	kw_text["minLength"] = 1;
	kw_text["maxLength"] = 255;
	kw_props["text"] = kw_text;
	defs["keyword"] = Object(kw_props, {"text"});

	Json::Value hi_props(Json::objectValue);
	Json::Value hi_item = IntRange(1, kInt32Max, 1);
	hi_item.removeMember("default");
	hi_item["x-ref"] = "item";
	hi_props["item"] = hi_item;
	hi_props["count"] = IntRange(1, 65535, 1);
	defs["handin"] = Object(hi_props, {"item"});

	Json::Value money_props(Json::objectValue);
	for (const char* coin : {"platinum", "gold", "silver", "copper"}) {
		money_props[coin] = IntRange(0, kInt32Max, 0);
	}
	defs["money"] = Object(money_props, {});

	Json::Value conds(Json::arrayValue);
	for (const auto& k : Conditions()) {
		const std::string id = std::string("condition.") + k.name;
		defs[id] = KindSchema(k);
		conds.append(DefRef(id));
	}
	Json::Value cond(Json::objectValue);
	cond["oneOf"] = conds;
	defs["condition"] = cond;

	Json::Value acts(Json::arrayValue);
	for (const auto& k : Actions()) {
		const std::string id = std::string("action.") + k.name;
		defs[id] = KindSchema(k);
		acts.append(DefRef(id));
	}
	Json::Value act(Json::objectValue);
	act["oneOf"] = acts;
	defs["action"] = act;

	Json::Value stop = Typed("boolean");
	stop["default"] = true;
	Json::Value note = Typed("string");
	note["maxLength"] = 255;

	Json::Value say_props(Json::objectValue);
	say_props["keywords"] = ArrayOf(DefRef("keyword"), 32);
	say_props["stop"] = stop;
	say_props["conditions"] = ArrayOf(DefRef("condition"), 16);
	say_props["actions"] = ArrayOf(DefRef("action"), 64);
	say_props["note"] = note;
	defs["say_rule"] = Object(say_props, {});

	Json::Value when(Json::objectValue);
	when["enum"] = Strings({"before", "after"});
	when["default"] = "before";
	Json::Value trade_props(Json::objectValue);
	trade_props["items"] = ArrayOf(DefRef("handin"), 4);
	trade_props["money"] = DefRef("money");
	trade_props["stop"] = stop;
	trade_props["conditions_when"] = when;
	trade_props["conditions"] = ArrayOf(DefRef("condition"), 16);
	trade_props["actions"] = ArrayOf(DefRef("action"), 64);
	trade_props["note"] = note;
	defs["trade_rule"] = Object(trade_props, {});

	Json::Value props(Json::objectValue);
	Json::Value format(Json::objectValue);
	format["const"] = 1;
	props["format"] = format;
	Json::Value name = Typed("string");
	name["pattern"] = "^[A-Za-z0-9_#./-]{1,64}$";
	name["maxLength"] = 64;
	name["x-label"] = "Name (no '..', no leading '/')";
	{
		// NameProblem: no ".." anywhere, no leading "/"
		Json::Value dots(Json::objectValue);
		dots["pattern"] = "\\.\\.";
		Json::Value slash(Json::objectValue);
		slash["pattern"] = "^/";
		Json::Value any(Json::arrayValue);
		any.append(dots);
		any.append(slash);
		name["not"]["anyOf"] = any;
	}
	props["name"] = name;
	Json::Value title = Typed("string");
	title["maxLength"] = 128;
	props["title"] = title;
	Json::Value ret(Json::objectValue);
	ret["enum"] = Strings({"rule", "always"});
	ret["default"] = "rule";
	props["return_items"] = ret;
	Json::Value enabled = Typed("boolean");
	enabled["default"] = true;
	props["enabled"] = enabled;
	Json::Value notes = Typed("string");
	notes["maxLength"] = 65535;
	props["notes"] = notes;
	props["say"] = ArrayOf(DefRef("say_rule"), 256);
	props["trade"] = ArrayOf(DefRef("trade_rule"), 256);

	Json::Value root = Object(props, {"format", "name"});
	root["$schema"] = "https://json-schema.org/draft/2020-12/schema";
	root["$id"] = "hailstorm:quest-data/1";
	root["title"] = "Hailstone Server quest data";
	root["$defs"] = defs;

	Json::StreamWriterBuilder b;
	b["indentation"] = "\t";
	b["enableYAMLCompatibility"] = false;
	b["dropNullPlaceholders"] = false;
	return Json::writeString(b, root) + "\n";
}

} // namespace hs::quests::data::kinds
