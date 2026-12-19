#pragma once

struct lua_State;

// perlre: Perl-style regular expressions for quests converted from Perl (docs/server/quests.md), on std::regex's
// ECMAScript grammar, which covers what the quests use. Opened with the 5.1 compatibility (zone/lua_compat.cpp).
//   perlre.match(s, rx, flags)            -> nil, or {[0] = whole match, captures...}
//   perlre.subst(s, rx, replacement, flags) -> new string, count   ($1 in the replacement is a capture; "g" for all)
//   perlre.split(rx, s, limit)            -> {fields...}, as Perl's split (trailing empty fields dropped)
// flags: i (case), g (all), x (whitespace and # comments ignored in rx), s and m (accepted).
// The translation, the per-thread compile cache and the 4,096-byte input cap (longer text matches nothing) are
// common/perl_regex.h, shared with world's quest data validation.
int luaopen_perlre(lua_State* L);
