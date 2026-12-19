#pragma once

// Perl-style regular expressions on std::regex's ECMAScript grammar (docs/server/quests.md, quest-data.md
// section 6). Shared by the zone's perlre Lua library (zone/lua_regex.cpp: P.m, P.s, split) and world's quest data
// validation, so a keyword is checked with the code that runs it.
//
// Flags: i (case), x (whitespace and # comments ignored in the pattern); g, s and m are accepted and ignored here.
// Compiled patterns are cached per thread (thread_local), at most kCacheMax; the cache is cleared when full, so world's
// apply worker, the zone thread and step 5's zone threads never share one.
//
// Input cap: text longer than kMaxInput bytes matches no regex (Search; the zone's perlre.match and perlre.matchall).
// libstdc++'s std::regex recurses in proportion to the input on patterns like (.*), and the input is what players type.
// The server's RoF2 chat decode (common/patches/rof2.cpp, DECODE(OP_ChannelMessage)) puts no limit on a say, so the
// cap is the only bound. A stock RoF2 client sends a say from CEverQuest::ChatText, char[2112] at +0x17610
// (rof2decomp eq_types.h), typed into CWChatInput whose limit is 512 characters (170 with long names off;
// CChatWindow::CChatWindow @0x656100), item links adding hidden bytes: at most 2,111 bytes, under the cap.
// perlre.subst and perlre.split are not capped: they work on text the quest builds (popup markup, qglobal lists).

#include <memory>
#include <regex>
#include <string>

namespace hs::perlre {

constexpr size_t kCacheMax = 256;
constexpr size_t kMaxInput = 4096;

using Regex = std::shared_ptr<const std::regex>;

// The Perl spellings std::regex does not know (\A, \z, \Z, \h; /x whitespace and comments) made ECMAScript.
std::string Translate(const std::string& rx, bool extended);

// Compiles (or finds in this thread's cache) rx with flags. Null and `error` set when the pattern is bad.
Regex Compile(const std::string& rx, const std::string& flags, std::string& error);

// True when the text may be matched at all (not longer than kMaxInput).
inline bool Matchable(size_t length) { return length <= kMaxInput; }

// regex_search with the input cap applied.
bool Search(const char* begin, const char* end, const std::regex& re, std::cmatch* m = nullptr);

// This thread's cache size, and clearing it (tests).
size_t CacheSize();
void ClearCache();

} // namespace hs::perlre
