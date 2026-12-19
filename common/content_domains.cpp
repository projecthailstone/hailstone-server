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
#include "common/content_domains.h"

#include "common/eqemu_logsys.h"

#include "fmt/format.h"

#include <algorithm>
#include <map>

namespace hs::content {

namespace {

std::map<uint8, DomainHandler>& Registry()
{
	static std::map<uint8, DomainHandler> handlers; // by domain: the order every hook runs in
	return handlers;
}

bool g_frozen = false; // FreezeDomainHandlers: the apply worker iterates the registry from now on

} // namespace

void FreezeDomainHandlers(bool frozen)
{
	g_frozen = frozen;
}

bool DomainHandlersFrozen()
{
	return g_frozen;
}

bool RegisterDomainHandler(const DomainHandler& handler, std::string* error)
{
	const auto refuse = [&](std::string why) {
		if (error) {
			*error = std::move(why);
		}
		return false;
	};
	if (g_frozen) {
		return refuse(fmt::format(
			"domain {}: handlers are registered at startup, before the apply worker starts (FreezeDomainHandlers)",
			handler.domain
		));
	}
	if (!KnownDomain(handler.domain)) {
		return refuse(fmt::format("domain {} is not in the content domain table", handler.domain));
	}
	if (handler.read && handler.domain <= kDomainZones) {
		return refuse(fmt::format("domain {} ({}) is read by the feed itself", handler.domain, DomainName(handler.domain)));
	}
	Registry()[handler.domain] = handler;
	return true;
}

void UnregisterDomainHandler(uint8 domain)
{
	if (g_frozen) {
		return; // the worker may be iterating the registry
	}
	Registry().erase(domain);
}

const DomainHandler* FindDomainHandler(uint8 domain)
{
	const auto it = Registry().find(domain);
	return it == Registry().end() ? nullptr : &it->second;
}

std::vector<DomainHandler> DomainHandlers()
{
	std::vector<DomainHandler> out;
	for (const auto& [domain, h] : Registry()) {
		out.push_back(h);
	}
	return out;
}

bool ReadHandlerRows(Database& db, Rows& rows, std::string& error)
{
	for (const auto& [domain, h] : Registry()) {
		if (!h.read) {
			continue;
		}
		Rows        got;
		std::string why;
		if (!h.read(db, got, why)) {
			error = fmt::format("{} could not be read: {}", DomainName(domain), why.empty() ? "no reason given" : why);
			return false;
		}
		for (auto& row : got) {
			if (row.domain != domain) {
				error = fmt::format(
					"the {} handler gave a row of domain {} [{}]",
					DomainName(domain),
					row.domain,
					row.key
				);
				return false;
			}
			rows.push_back(std::move(row));
		}
	}
	return true;
}

bool HandlerDrift(Database& db, const Rows& source, uint32& domains, std::string& error)
{
	domains = 0;
	for (const auto& [domain, h] : Registry()) {
		if (!h.drift) {
			continue;
		}
		bool        differs = false;
		std::string why;
		if (!h.drift(db, source, differs, why)) {
			error = fmt::format("{} could not be read: {}", DomainName(domain), why.empty() ? "no reason given" : why);
			return false;
		}
		if (differs) {
			domains |= DomainBit(domain);
		}
	}
	return true;
}

uint32 HandlerMovedSince(Database& db, uint32 since)
{
	uint32 domains = 0;
	for (const auto& [domain, h] : Registry()) {
		if (!h.moved) {
			continue;
		}
		bool        moved = false;
		std::string why;
		if (!h.moved(db, since, moved, why)) {
			LogWarning(
				"Content domain {} ({}): what it wrote since version [{}] could not be read, so zones reload it: {}",
				domain,
				DomainName(domain),
				since,
				why
			);
			moved = true;
		}
		if (moved) {
			domains |= DomainBit(domain);
		}
	}
	return domains;
}

bool ValidateHandlers(ApplyContext& ctx)
{
	for (const auto& [domain, h] : Registry()) {
		if (h.validate) {
			h.validate(ctx);
		}
	}
	return ctx.errors.empty();
}

std::string ErrorText(const std::vector<std::string>& errors)
{
	std::string text;
	size_t      shown = 0;
	for (const auto& e : errors) {
		if (shown == kMaxApplyErrorLines) {
			break;
		}
		const size_t sep = shown ? 2 : 0;
		if (text.size() + sep + e.size() > kMaxApplyErrorBytes) {
			if (shown == 0) {
				text  = e.substr(0, kMaxApplyErrorBytes - 3) + "...";
				shown = 1;
			}
			break;
		}
		if (sep) {
			text += "; ";
		}
		text += e;
		++shown;
	}
	if (errors.size() > shown) {
		text += fmt::format("; and {} more (see the world log)", errors.size() - shown);
	}
	return text;
}

bool WriteHandlers(ApplyContext& ctx, std::string& error)
{
	for (const auto& [domain, h] : Registry()) {
		if (!h.write) {
			continue;
		}
		std::string why;
		if (!h.write(ctx, why)) {
			error = fmt::format("{}: {}", DomainName(domain), why.empty() ? "the handler's write failed" : why);
			return false;
		}
	}
	return true;
}

bool RestoreRow(Database& db, uint8 domain, const std::string& key, const std::string* row_data, std::string& error)
{
	const auto h = FindDomainHandler(domain);
	if (!h || !h->restore) {
		error = fmt::format("{} [{}]: the domain has no restore", DomainName(domain), key);
		return false;
	}
	return h->restore(db, key, row_data, error);
}

void HandlerStatus(Database& db, const State& journal, std::string& out)
{
	for (const auto& [domain, h] : Registry()) {
		if (h.status) {
			h.status(db, journal, out);
		}
	}
}

bool CheckApply(
	Database&                 db,
	const State&              journal,
	const Rows&               source,
	uint64                    new_set_id,
	State&                    next,
	Changes&                  changes,
	std::vector<std::string>& warnings,
	std::string&              error
)
{
	State   planned;
	Changes diff;
	if (!Plan(journal, source, new_set_id, planned, diff, error)) {
		return false;
	}

	ApplyContext ctx{db, journal, planned, diff, planned.version, {}, {}};
	if (!ValidateHandlers(ctx)) {
		for (const auto& e : ctx.errors) {
			LogError("Content apply refused: {}", e); // all of them: the GM's answer holds only the first
		}
		error = ErrorText(ctx.errors);
		return false;
	}

	next     = std::move(planned);
	changes  = std::move(diff);
	warnings = std::move(ctx.warnings);
	return true;
}

void DomainHooks::Add(uint8 domain, std::function<void()> hook)
{
	if (hook && domain <= kLastDomain) {
		m_hooks.emplace_back(domain, std::move(hook));
	}
}

size_t DomainHooks::Run(uint32 domains) const
{
	size_t called = 0;
	for (uint8 d = 0; d <= kLastDomain; ++d) {
		if (!(domains & DomainBit(d))) {
			continue;
		}
		for (const auto& [domain, hook] : m_hooks) {
			if (domain == d) {
				hook();
				++called;
			}
		}
	}
	return called;
}

size_t DomainHooks::Count() const
{
	return m_hooks.size();
}

} // namespace hs::content
