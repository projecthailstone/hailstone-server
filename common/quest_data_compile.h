#pragma once

// Quest data compiler and validation (docs/server/quest-data.md sections 3.2-3.7 and 6).
//
// Compile() takes one quest document (the canonical JSON of 3.2, or any JSON with the same keys), checks its
// structure, limits, templates and keywords against the kind registry (common/quest_data_kinds.h), and writes the
// compiled form zones run: a Lua table constructor and nothing else (3.7, format below). It needs no database and no
// logging, so the quest test runner links it. Reference checks (items, factions, spells, tasks, NPC types exist; the
// non-stackable hand-in warning; quests no script names) need the content tables and are CheckReferences(), in
// common/quest_data_refs.cpp.
//
// The compiled form (format 1), one line, no spaces:
//   return {format=1,name="N",return_items="rule"|"always",hooks={"h1",...},say={RULE...},trade={RULE...}}
//   say rule:   {stop=true|false,kw={{"c",TEXT}|{"p",PATTERN}|{"r",REGEX}...},cond={COND...},act={ACT...}}
//               "c": contains, TEXT lower-cased (engine: plain find in the lower-cased message);
//               "p": the findi pattern already made case-free (engine: string.find(message, PATTERN));
//               "r": perlre with flag "i", as written. No kw entries: the rule matches any text.
//   trade rule: {stop=...,when="before"|"after",items={["ID"]=COUNT,...},money={PP,GP,SP,CP},cond={...},act={...}}
//               items sorted by id; money platinum, gold, silver, copper.
//   COND, ACT:  {"KIND",form="F",ARG=VALUE,...}: the kind first, then form (when the kind has forms), then the
//               arguments in kind registry order, absent optional ones left out; ["not"]=true on a negated condition.
//               A Text argument (say's text) is written as t={PIECE...}: a string, or a token table {"name"},
//               {"cleanname"}, {"race"}, {"class"}, {"npc"}, {"link",TEXT}, {"link",TEXT,LABEL},
//               {"silent",TEXT}, {"silent",TEXT,LABEL}. Target arguments are "self" or an integer.
//   A disabled quest (enabled = false) compiles with say={} and trade={}.
// Strings are written as Lua quoted strings: \" \\ \n \r escaped, other bytes below 0x20 and 0x7f as \ddd (three
// digits), everything else as it is.

#include "common/quest_data_kinds.h"
#include "common/types.h"

#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "common/quest_data_format.h"

namespace Json { class Value; }

namespace hs::quests::data {

// Limits (section 6)
constexpr size_t kMaxNameLength = 64;
constexpr size_t kMaxTitleLength = 128;
constexpr size_t kMaxNoteLength = 255;
constexpr size_t kMaxRulesPerEvent = 256;
constexpr size_t kMaxKeywordsPerRule = 32;
constexpr size_t kMaxHandinsPerRule = 4;   // TRADE_NPC_SIZE, common/patches/rof2_limits.h
constexpr size_t kMaxActionsPerRule = 64;
constexpr size_t kMaxConditionsPerRule = 16;
constexpr size_t kMaxKeywordLength = 255;
constexpr size_t kMaxSayLength = 999;      // Mob::Say/Emote/Shout format into char buf[1000]
constexpr size_t kMaxMessageLength = 4095; // Client::Message formats into 4096
constexpr int kMaxHandinCount = 65535;

// Lengths of template tokens, counted at their maximum (3.6)
constexpr size_t kTokenNameLength = 64;
constexpr size_t kTokenRaceLength = 32;
constexpr size_t kTokenLinkOverhead = 64;
// A {link:TEXT|LABEL} token: TEXT is stored in saylink.phrase, varchar(64) (utils/sql/svn/553_saylink_table.sql, never
// widened), counted in characters; the label (TEXT when there is none) is the link's shown text, at most
// EQ::constants::SAY_LINK_TEXT_SIZE bytes, or SayLinkEngine writes "<LINKER ERROR>".
constexpr size_t kMaxLinkPhraseChars = 64;
constexpr size_t kMaxLinkLabelLength = 256;

// A reference to content found in a quest, for CheckReferences.
struct RefUse {
	kinds::Ref ref;
	uint32 id;
	std::string where; // "trade rule 2 action 3"
	bool reward;       // handed out (an item given, a spell cast): a retired id counts as missing
};

// One trade rule's hand-in items, for the non-stackable warning.
struct HandinUse {
	std::string where; // "trade rule 2"
	std::vector<std::pair<uint32, uint32>> items; // item id, count
};

// One piece of a compiled reply template.
struct TemplatePiece {
	std::string token; // "" for literal text, else name, cleanname, race, class, npc, link, silent
	std::string text;  // literal text, or the link's TEXT
	std::string label; // link label ("" for none)
	bool has_label = false;
};

struct CompileResult {
	std::string name;      // from the document ("" when it had none)
	std::string body;      // the compiled form; empty (hash 0) when there are errors, also after CheckReferences
	uint64 hash = 0;       // FNV-1a of body (hs::content::Hash)
	bool has_say = false;  // the compiled quest has say / trade rules
	bool has_trade = false;
	std::vector<std::string> hooks;    // hook names its rules call, sorted, unique
	std::vector<std::string> errors;   // "quest NAME say rule 1 action 2: ..." ; any error refuses the quest
	std::vector<std::string> warnings; // reported, do not refuse
	std::vector<RefUse> refs;
	std::vector<HandinUse> handins;

	bool ok() const { return errors.empty(); }
	// hooks comma-separated (hs_quest_published.hooks)
	std::string HooksText() const;
};

// Compiles one document. `json_text` is parsed strictly (no comments, no duplicate keys, nothing after the value).
CompileResult Compile(std::string_view json_text);
CompileResult CompileDocument(const Json::Value& doc);

// Name rule of hs_quest.name: 1-64 bytes of [A-Za-z0-9_#./-], no "..", no leading "/". "" when valid, else why.
std::string NameProblem(std::string_view name);

// Reply templates (3.6). False and `error` set on a bad template.
bool ParseTemplate(std::string_view text, std::vector<TemplatePiece>& pieces, std::string& error);
// Length counted with each token at its maximum.
size_t TemplateMaxLength(const std::vector<TemplatePiece>& pieces);

// findi's transform (lua_modules/string_ext.lua case_insensitive_pattern): each letter not escaped by % becomes
// [lL]; exactly what `e.message:findi(kw)` runs.
std::string CaseFreePattern(std::string_view pattern);
// Lua pattern syntax, by lstrlib's rules: "" when the pattern would not raise an error, else lstrlib's message.
std::string LuaPatternProblem(std::string_view pattern);

// A Lua quoted string for `s` (the escaping above).
std::string LuaQuote(std::string_view s);

// FNV-1a 64 (the same function as hs::content::Hash, without linking the feed).
uint64 Fnv1a(std::string_view s);

} // namespace hs::quests::data
