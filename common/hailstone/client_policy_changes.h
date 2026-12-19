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
#pragma once

// The client policy as change sets edit it (docs/server/management.md "Client policy", slice M6b): the table with
// a change set's hs_client_policy rows on top, judged and rendered as the publish would judge it. GET policy shows
// both sides; the publish itself judges through the domain handler (client_policy_store.h) inside RunApply. Pure.

#include "common/content_changes.h"
#include "common/hailstone/client_policy.h"

#include <string>
#include <vector>

namespace hs::policy {

constexpr const char* kPolicyTable = "hs_client_policy";

// The entries `table` holds with the change set's hs_client_policy rows applied (an insert or update sets its key's
// value, a delete removes the key; rows of other tables are skipped), sorted by section and name. False with `error`
// when a row cannot be read back (its key or new row is not canonical, or lacks section, name or value).
bool EntriesAfter(
	const std::vector<Entry>&                              table,
	const std::vector<hs::content::changes::RowChange>&    rows,
	std::vector<Entry>&                                    out,
	std::string&                                           error
);

// A policy as the publish judges it: Validate, and the forms it renders.
struct Judged {
	std::vector<Entry> entries;
	Report             report;
	bool               ok = false;
	std::string        client; // RenderForClient: content domain 6's payload
	std::string        server; // RenderServer: content domain 24's payload
};
Judged Judge(std::vector<Entry> entries);

} // namespace hs::policy
