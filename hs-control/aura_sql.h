#pragma once

#include <string>

namespace hs::control {

// Fixed query aliases only. A casting spell must dispatch PersistentEffect
// (351), and its triggered spell must not create another aura.
enum class AuraSpell { Cast, Effect };

inline std::string HasPersistentEffect(AuraSpell spell)
{
	const char* alias = spell == AuraSpell::Cast ? "s" : "e";
	std::string sql = "COALESCE(351 IN (";
	for (int i = 1; i <= 12; ++i) {
		if (i != 1) sql += ',';
		sql += alias;
		sql += ".effectid" + std::to_string(i);
	}
	return sql + "),0)";
}

} // namespace hs::control
