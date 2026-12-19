#pragma once

// Slice R7 of the content registry (docs/server/content-registry.md 9.2): a running buff reads its spell through
// BuffSpell (zone/common.h), which gives the record the buff was cast with when the spell changed since. This lint
// reads zone/*.cpp and zone/*.h and fails on a buff site that bypasses it, so new sites cannot slip in:
//
//   - spells[<buff>.spellid] where <buff> names a Buffs_Struct (buffs[i], buff, curbuf, my_buffs[i], npc_buffs[i],
//     shield_target->buffs[spellbonuses.ShieldTargetSpa[0]] ...);
//   - a spell-data helper that has a record overload (common/spdat.h: IsEffectInSpell, IsDetrimentalSpell, the
//     counters, GetProcID ...) called with <buff>.spellid instead of BuffSpell(<buff>);
//   - a buff gate IsValidSpell(<buff>.spellid) instead of IsValidBuff(<buff>) (zone/common.h);
//   - a call to a function whose last parameter is the buff's record and defaults to null (ApplySpellsBonuses,
//     NegateSpellEffectBonuses, CalcSpellEffectValue(_formula), CalcFocusEffect, CheckStackConflict, CastOnCure,
//     CastOnCurer, CastOnNumHitFade) that passes <buff>.spellid but no record as its last argument.
//
// Not covered (content-registry.md, slice 7 "Built"): a buff's spell id copied into a local first, and helpers with no
// record overload (they act on the spell id as a new cast would: quest events, packets, resist checks).

#include "cppunit/cpptest.h"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <regex>
#include <sstream>
#include <string>
#include <vector>

#ifndef HS_SOURCE_DIR
#define HS_SOURCE_DIR "."
#endif

class BuffSpellLintTest : public Test::Suite {
public:
	BuffSpellLintTest()
	{
		TEST_ADD(BuffSpellLintTest::PatternTest);
		TEST_ADD(BuffSpellLintTest::ZoneSourcesTest);
	}

	// The violations in one source text, as "line: text".
	static std::vector<std::string> Violations(const std::string& source)
	{
		// a Buffs_Struct: a name holding "buf" (buffs, buff, curbuf, my_buffs, npc_buffs), maybe behind "x->"
		// (shield_target->buffs), maybe indexed with one level of nesting (buffs[spellbonuses.Root[0]]), right after the
		// bracket or parenthesis (m_pp.buffs, a member of another struct, is a SpellBuff_Struct and does not match)
		static const std::string buf =
			R"((?:\w+->)?[A-Za-z_]*buf\w*\s*(?:\[(?:[^\]\[]|\[[^\]\[]*\])*\])?\s*\.\s*spellid)";
		static const std::regex  direct(R"(spells\s*\[\s*)" + buf + R"(\s*\])");
		// IsValidSpell: a buff gate reads IsValidBuff (the id may be gone from the current version, its record not)
		static const std::regex  helper(
			R"(\b(?:IsValidSpell|IsEffectInSpell|IsGroupSpell|IsBeneficialSpell|IsDetrimentalSpell|IsBlankSpellEffect|)"
			R"(IsBardSong|IsDiscipline|IsSuspendableSpell|IsRestAllowedSpell|GetSpellNimbusEffect|)"
			R"(GetSpellViralMinimumSpreadTime|GetSpellViralMaximumSpreadTime|GetSpellViralSpreadRange|IsVirusSpell|)"
			R"(GetSpellProcLimitTimer|CalculatePoisonCounters|CalculateDiseaseCounters|CalculateCurseCounters|)"
			R"(CalculateCorruptionCounters|AegolismStackingIsSymbolSpell|AegolismStackingIsArmorClassSpell|GetProcID|)"
			R"(IsInstrumentModifierAppliedToSpellEffect|GetDamageShieldType)\s*\(\s*)" + buf + R"(\b)"
		);
		// the functions whose last parameter is the buff's record and defaults to null (spells[id]): a call that passes
		// a buff's spell id must pass the record too, as BuffSpell(...) or &<a record> in the last argument
		static const std::regex  record_call(
			R"(\b(?:ApplySpellsBonuses|NegateSpellEffectBonuses|CalcSpellEffectValue|CalcSpellEffectValue_formula|)"
			R"(CalcFocusEffect|CheckStackConflict|CastOnCure|CastOnCurer|CastOnNumHitFade)\s*\()"
		);
		static const std::regex  buf_id(buf);

		// the text with line comments blanked (a commented-out call is no site), and where each line starts
		std::string         text;
		std::vector<size_t> line_start;
		{
			std::istringstream in(source);
			std::string        line;
			while (std::getline(in, line)) {
				const auto c = line.find("//");
				if (c != std::string::npos) {
					line.erase(c);
				}
				line_start.push_back(text.size());
				text += line;
				text += '\n';
			}
		}
		auto line_of = [&](size_t pos) {
			return size_t(std::upper_bound(line_start.begin(), line_start.end(), pos) - line_start.begin());
		};
		auto line_text = [&](size_t n) {
			const size_t b = line_start[n - 1];
			return text.substr(b, text.find('\n', b) - b);
		};

		std::vector<std::string> out;
		std::vector<size_t>      flagged;
		auto flag = [&](size_t n) {
			if (std::find(flagged.begin(), flagged.end(), n) == flagged.end()) {
				flagged.push_back(n);
				out.push_back(std::to_string(n) + ": " + line_text(n));
			}
		};

		for (size_t n = 1; n <= line_start.size(); ++n) {
			const std::string l = line_text(n);
			if (std::regex_search(l, direct) || std::regex_search(l, helper)) {
				flag(n);
			}
			for (std::sregex_iterator it(l.begin(), l.end(), record_call), e; it != e; ++it) {
				// the call's text, to its closing parenthesis (it may span lines)
				const size_t open = line_start[n - 1] + it->position() + it->length() - 1;
				size_t       i = open + 1, depth = 1, last_arg = open + 1;
				int          nest = 0; // brackets and braces inside the arguments
				for (; i < text.size() && depth > 0; ++i) {
					const char c = text[i];
					if (c == '(') {
						++depth;
					} else if (c == ')') {
						--depth;
					} else if (c == '[' || c == '{') {
						++nest;
					} else if (c == ']' || c == '}') {
						--nest;
					} else if (c == ',' && depth == 1 && nest == 0) {
						last_arg = i + 1;
					}
				}
				if (depth != 0) {
					continue;
				}
				const std::string args = text.substr(open + 1, i - 1 - (open + 1));
				if (!std::regex_search(args, buf_id)) {
					continue;
				}
				std::string last = text.substr(last_arg, i - 1 - last_arg);
				last.erase(0, last.find_first_not_of(" \t\r\n"));
				if (last.rfind("&", 0) != 0 && last.find("BuffSpell(") == std::string::npos) {
					flag(line_of(open));
				}
			}
		}
		std::sort(out.begin(), out.end(), [](const std::string& a, const std::string& b) {
			return std::stoul(a) < std::stoul(b);
		});
		return out;
	}

private:
	// The lint itself: what it must catch and what it must let through.
	void PatternTest()
	{
		const char* bad[] = {
			"x = spells[buffs[i].spellid].name;",
			"if (spells[ buffs[slot].spellid ].effect_id[i] == 3)",
			"const auto& s = spells[buff.spellid];",
			"return spells[curbuf.spellid].name;",
			"MakePet(id, spells[my_buffs[index].spellid].teleport_zone);",
			"if (IsEffectInSpell(buffs[i].spellid, SpellEffect::Charm))",
			"if (IsDetrimentalSpell(npc_buffs[i].spellid))",
			"auto c = CalculatePoisonCounters(buffs[j].spellid);",
			"uint16 p = GetProcID(buffs[slot].spellid, i);",
			"if (IsBlankSpellEffect(buff.spellid, i))",
			// one level of nested index, a buff behind a pointer
			"if (IsDetrimentalSpell(buffs[spellbonuses.Root[SBIndex::ROOT_BUFFSLOT]].spellid) && x)",
			"float r = spells[shield_target->buffs[slot].spellid].range;",
			// a buff gate on the current version
			"if (!IsValidSpell(buffs[slot].spellid)) {",
			// a record-taking function given the buff's id but not its record
			"ApplySpellsBonuses(buffs[i].spellid, buffs[i].casterlevel, newbon, buffs[i].casterid, 0);",
			"CalcFocusEffect(type, buffs[b].spellid, spell_id, false, 0, nullptr);",
			"CastOnNumHitFade(buffs[d].spellid);",
			"x = CheckStackConflict(curbuf.spellid, curbuf.casterlevel, spellid, caster_level, nullptr, nullptr, i);",
		};
		for (const char* b : bad) {
			TEST_ASSERT_MSG(Violations(b).size() == 1, b);
		}
		const char* good[] = {
			"x = BuffSpell(buffs[i]).name;",
			"if (IsEffectInSpell(BuffSpell(buffs[i]), SpellEffect::Charm))",
			"if (IsValidSpell(spell_id))",
			"SpellOnTarget(buffs[slot].spellid, this);",
			"m_pp.buffs[i].spellid = buffs[i].spellid;",
			"x = spells[m_pp.buffs[i].spellid].name;",
			"x = spells[spell_id].name;",
			"if (IsEffectInSpell(spell_id, SpellEffect::Charm))",
			"if (IsValidBuff(buffs[slot])) {",
			"if (IsValidSpell(m_pp.buffs[i].spellid))",
			"if (IsDetrimentalSpell(BuffSpell(buffs[spellbonuses.Root[SBIndex::ROOT_BUFFSLOT]])))",
			"ApplySpellsBonuses(buffs[i].spellid, buffs[i].casterlevel, newbon, 0, 0, 0, i, 10, false, 0, 0, 0, 0, &BuffSpell(buffs[i]));",
			"v = CalcSpellEffectValue(buff.spellid, i, buff.casterlevel, buff.instrument_mod, nullptr, 0, 0, &spell);",
			"CastOnCure(buffs[j].spellid, &BuffSpell(buffs[j]));",
			"total = CalcFocusEffect(type, item->Focus.Effect, spell_id);",
			"// CalcSpellEffectValue(buffs[i].spellid, j, buffs[i].casterlevel)",
		};
		// a call spread over lines is read to its closing parenthesis
		TEST_ASSERT(Violations("NegateSpellEffectBonuses(\n\tbuffs[i].spellid\n);").size() == 1);
		TEST_ASSERT(Violations("CalcFocusEffect(t, buffs[i].spellid, s, false, 0, nullptr,\n\t&BuffSpell(buffs[i]));").empty());
		for (const char* g : good) {
			TEST_ASSERT_MSG(Violations(g).empty(), g);
		}
	}

	void ZoneSourcesTest()
	{
		namespace fs = std::filesystem;
		const fs::path zone = fs::path(HS_SOURCE_DIR) / "zone";
		TEST_ASSERT_MSG(fs::is_directory(zone), "zone/ not found under HS_SOURCE_DIR");
		if (!fs::is_directory(zone)) {
			return;
		}

		size_t                   files = 0;
		std::vector<std::string> found;
		for (const auto& e : fs::directory_iterator(zone)) {
			const auto ext = e.path().extension().string();
			if (!e.is_regular_file() || (ext != ".cpp" && ext != ".h")) {
				continue;
			}
			std::ifstream      f(e.path(), std::ios::binary);
			std::ostringstream ss;
			ss << f.rdbuf();
			++files;
			for (const auto& v : Violations(ss.str())) {
				found.push_back(e.path().filename().string() + ":" + v);
			}
		}
		TEST_ASSERT(files > 100); // the zone's sources were read
		std::string msg = "buff sites reading spells[] without BuffSpell:";
		for (const auto& v : found) {
			msg += "\n  " + v;
		}
		TEST_ASSERT_MSG(found.empty(), msg.c_str());
	}
};
