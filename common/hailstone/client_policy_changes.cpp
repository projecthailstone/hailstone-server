/*	EQEmu: EQEmulator

	Copyright (C) 2001-2026 EQEmu Development Team

	This program is free software; you can redistribute it and/or modify
	it under the terms of the GNU General Public License as published by
	the Free Software Foundation; either version 3 of the License, or
	(at your option) any later version.

	This program is distributed in the hope that it will be useful,
	but WITHOUT ANY WARRANTY; without even the implied warranty of
	MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
	GNU General Public License for more details.

	You should have received a copy of the GNU General Public License
	along with this program. If not, see <http://www.gnu.org/licenses/>.
*/
#include "common/hailstone/client_policy_changes.h"

#include "fmt/format.h"

#include <algorithm>
#include <map>
#include <tuple>

namespace hs::policy {

namespace cc = hs::content::changes;

bool EntriesAfter(const std::vector<Entry>& table, const std::vector<cc::RowChange>& rows, std::vector<Entry>& out, std::string& error)
{
	std::map<std::pair<std::string, std::string>, std::string> keys;
	for (const auto& e : table) {
		keys[{e.section, e.name}] = e.value;
	}
	const auto text = [](const cc::RowValues& row, const char* column) -> const std::optional<std::string>* {
		const auto it = row.find(column);
		return it == row.end() || !it->second ? nullptr : &it->second;
	};
	for (const auto& c : rows) {
		if (c.table != kPolicyTable) {
			continue;
		}
		cc::RowValues key;
		if (!cc::ParseCanonical(c.key, key) || !text(key, "section") || !text(key, "name")) {
			error = fmt::format("{} row {} has no section and name", kPolicyTable, c.key);
			return false;
		}
		const std::pair<std::string, std::string> k{**text(key, "section"), **text(key, "name")};
		if (c.op == cc::Op::Delete) {
			keys.erase(k);
			continue;
		}
		cc::RowValues row;
		if (!c.new_row || !cc::ParseCanonical(*c.new_row, row) || !text(row, "value")) {
			error = fmt::format("{} row {} has no value", kPolicyTable, c.key);
			return false;
		}
		keys[k] = **text(row, "value");
	}
	out.clear();
	for (auto& [k, v] : keys) {
		out.push_back(Entry{k.first, k.second, v});
	}
	return true;
}

Judged Judge(std::vector<Entry> entries)
{
	std::sort(entries.begin(), entries.end(), [](const Entry& a, const Entry& b) {
		return std::tie(a.section, a.name) < std::tie(b.section, b.name);
	});
	Judged j;
	j.ok      = Validate(entries, j.report);
	j.client  = RenderForClient(entries);
	j.server  = RenderServer(entries);
	j.entries = std::move(entries);
	return j;
}

} // namespace hs::policy
