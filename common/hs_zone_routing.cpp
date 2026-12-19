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
#include "common/hs_zone_routing.h"

#include "fmt/format.h"

#include <algorithm>
#include <limits>

namespace hs::zone_routing {

using nlohmann::json;

const char* RoleName(Role role)
{
	switch (role) {
		case Role::Owner: return "owner";
		case Role::Shadow: return "shadow";
		case Role::Held: return "held";
	}
	return "?";
}

bool ParseRole(const std::string& name, Role& out)
{
	if (name == "owner") {
		out = Role::Owner;
	} else if (name == "shadow") {
		out = Role::Shadow;
	} else if (name == "held") {
		out = Role::Held;
	} else {
		return false;
	}
	return true;
}

const char* StateName(State state)
{
	switch (state) {
		case State::Owner: return "owner";
		case State::Standby: return "standby";
		case State::Shadow: return "shadow";
		case State::Held: return "held";
		case State::Stale: return "stale";
	}
	return "?";
}

// --- Registry ---

bool Registry::Resolve(Key key, const std::string& reason, Change& change)
{
	uint64_t highest = 0;
	if (auto h = m_highest.find(key); h != m_highest.end()) {
		highest = h->second;
	}

	Registration* owner = nullptr;
	for (auto& [id, r] : m_regs) {
		if (!(r.key == key)) {
			continue;
		}
		switch (r.role) {
			case Role::Shadow: r.state = State::Shadow; break;
			case Role::Held: r.state = State::Held; break;
			case Role::Owner:
				if (r.epoch < highest) {
					r.state = State::Stale;
				} else {
					r.state = State::Standby;
					if (!owner || r.seq > owner->seq) {
						owner = &r;
					}
				}
				break;
		}
	}
	if (owner) {
		owner->state = State::Owner;
	}

	uint32_t previous = 0;
	if (auto o = m_owner.find(key); o != m_owner.end()) {
		previous = o->second;
	}
	// the zone's highest epoch is kept for the registry's (world's) life, also when nobody runs the zone: an older
	// epoch registering after the newer owner went is still stale (an unclaimed boot adopts it, RegisterUnclaimed)
	const uint32_t now = owner ? owner->server_id : 0;
	if (now) {
		m_owner[key] = now;
	} else {
		m_owner.erase(key);
	}
	if (now == previous) {
		return false;
	}
	change          = Change{};
	change.key      = key;
	change.previous = previous;
	change.owner    = now;
	change.epoch    = owner ? owner->epoch : highest;
	change.reason   = reason;
	return true;
}

Outcome Registry::Register(uint32_t server_id, Key key, uint64_t epoch, Role role)
{
	Outcome out;
	auto    it = m_regs.find(server_id);
	if (it != m_regs.end() && it->second.key == key && it->second.epoch == epoch && it->second.role == role) {
		// the same registration again: nothing moves, and it does not become newer
		out.state   = it->second.state;
		out.owner   = Owner(key);
		out.highest = HighestEpoch(key);
	} else {
		if (it != m_regs.end()) {
			const Key old = it->second.key;
			m_regs.erase(it);
			Change c;
			if (!(old == key) && Resolve(old, fmt::format("zone server [{}] now runs another zone", server_id), c)) {
				out.changes.push_back(c);
			}
		}
		if (role == Role::Owner) {
			auto& h = m_highest[key];
			h       = std::max(h, epoch);
		}
		Registration r;
		r.server_id = server_id;
		r.key       = key;
		r.epoch     = epoch;
		r.role      = role;
		r.seq       = ++m_seq;
		m_regs[server_id] = r;

		Change c;
		if (Resolve(key, fmt::format("zone server [{}] registered as [{}] at epoch [{}]", server_id, RoleName(role), epoch), c)) {
			out.changes.push_back(c);
		}
		out.state   = m_regs[server_id].state;
		out.owner   = Owner(key);
		out.highest = HighestEpoch(key);
	}

	switch (out.state) {
		case State::Owner: break;
		case State::Standby:
			out.reason = fmt::format("zone server [{}] registered later at epoch [{}] (the newest wins)", out.owner, epoch);
			break;
		case State::Shadow: out.reason = "a shadow is never routed to"; break;
		case State::Held: out.reason = "a held source is never routed to"; break;
		case State::Stale:
			out.reason = fmt::format("epoch [{}] is older than the zone's [{}]", epoch, out.highest);
			break;
	}
	return out;
}

Outcome Registry::RegisterUnclaimed(uint32_t server_id, Key key, bool adopt)
{
	if (const auto* r = Find(server_id); r && r->key == key) {
		// registered for this zone already (by a claim, or adopted): it stays as it is
		return Register(server_id, key, r->epoch, r->role);
	}
	if (Owner(key) != 0 || !adopt) {
		// the zone has an owner, or no adoption (UnitMode 2 or more): no claim is epoch 0 (stale once the zone has an
		// epoch; the newest wins among epoch 0)
		return Register(server_id, key, 0, Role::Owner);
	}
	const uint64_t highest = HighestEpoch(key);
	Outcome        out     = Register(server_id, key, highest, Role::Owner);
	if (highest != 0 && out.state == State::Owner) {
		for (auto& c : out.changes) {
			if (c.key == key) {
				c.reason = fmt::format(
					"zone server [{}] registered with no claim and adopted the zone's epoch [{}] (the zone had no owner)",
					server_id, highest
				);
			}
		}
	}
	return out;
}

std::vector<Change> Registry::Unregister(uint32_t server_id)
{
	std::vector<Change> changes;
	auto                it = m_regs.find(server_id);
	if (it == m_regs.end()) {
		return changes;
	}
	const Key key = it->second.key;
	m_regs.erase(it);
	Change c;
	if (Resolve(key, fmt::format("zone server [{}] left the zone", server_id), c)) {
		changes.push_back(c);
	}
	return changes;
}

uint32_t Registry::Owner(Key key) const
{
	auto o = m_owner.find(key);
	return o == m_owner.end() ? 0 : o->second;
}

uint32_t Registry::OwnerOfInstance(uint32_t instance_id) const
{
	if (instance_id == 0) {
		return 0;
	}
	for (const auto& [key, owner] : m_owner) {
		if (key.instance_id == instance_id) {
			return owner;
		}
	}
	return 0;
}

const Registration* Registry::Find(uint32_t server_id) const
{
	auto it = m_regs.find(server_id);
	return it == m_regs.end() ? nullptr : &it->second;
}

bool Registry::IsRoutable(uint32_t server_id) const
{
	const auto* r = Find(server_id);
	return !r || r->state == State::Owner;
}

uint32_t Registry::RouteFrom(uint32_t server_id) const
{
	const auto* r = Find(server_id);
	if (!r || r->state == State::Owner) {
		return server_id;
	}
	const uint32_t owner = Owner(r->key);
	return owner ? owner : server_id;
}

std::vector<Change> Registry::SeedHighest(Key key, uint64_t epoch)
{
	std::vector<Change> changes;
	m_seeded[key] = true;
	auto& h       = m_highest[key];
	if (epoch <= h) {
		return changes;
	}
	h = epoch;
	Change change;
	if (Resolve(key, "the zone's epoch in hs_zone_owner is higher", change)) {
		changes.push_back(std::move(change));
	}
	return changes;
}

uint64_t Registry::HighestEpoch(Key key) const
{
	auto h = m_highest.find(key);
	return h == m_highest.end() ? 0 : h->second;
}

std::vector<Registration> Registry::ForKey(Key key) const
{
	std::vector<Registration> out;
	for (const auto& [id, r] : m_regs) {
		if (r.key == key) {
			out.push_back(r);
		}
	}
	std::sort(out.begin(), out.end(), [](const Registration& a, const Registration& b) { return a.seq > b.seq; });
	return out;
}

// --- JSON ---

namespace {

bool GetUnsigned(const json& body, const char* key, uint64_t max, bool required, uint64_t& out, std::string& error)
{
	auto it = body.find(key);
	if (it == body.end() || it->is_null()) {
		if (required) {
			error = fmt::format("\"{}\" is missing", key);
			return false;
		}
		return true;
	}
	if (!it->is_number_unsigned() && !(it->is_number_integer() && it->get<int64_t>() >= 0)) {
		error = fmt::format("\"{}\" is not an unsigned integer", key);
		return false;
	}
	const auto v = it->get<uint64_t>();
	if (v > max) {
		error = fmt::format("\"{}\" is {}, over {}", key, v, max);
		return false;
	}
	out = v;
	return true;
}

template <typename T>
bool GetU(const json& body, const char* key, bool required, T& out, std::string& error)
{
	uint64_t v = out;
	if (!GetUnsigned(body, key, std::numeric_limits<T>::max(), required, v, error)) {
		return false;
	}
	out = static_cast<T>(v);
	return true;
}

bool GetString(const json& body, const char* key, std::string& out, std::string& error)
{
	auto it = body.find(key);
	if (it == body.end() || it->is_null()) {
		return true;
	}
	if (!it->is_string()) {
		error = fmt::format("\"{}\" is not a string", key);
		return false;
	}
	out = it->get<std::string>().substr(0, 256);
	return true;
}

} // namespace

json ZoneOwnerJson(const ZoneOwner& z)
{
	return json{
		{"op", op::kZoneOwner},
		{"zone_id", z.zone_id},
		{"instance_id", z.instance_id},
		{"epoch", z.epoch},
		{"role", RoleName(z.role)},
	};
}

bool ParseZoneOwner(const json& body, ZoneOwner& out, std::string& error)
{
	out = ZoneOwner{};
	std::string role = "owner";
	if (!GetU(body, "zone_id", true, out.zone_id, error) || !GetU(body, "instance_id", false, out.instance_id, error) ||
		!GetU(body, "epoch", true, out.epoch, error) || !GetString(body, "role", role, error)) {
		return false;
	}
	if (out.zone_id == 0) {
		error = "a zone_id of 0";
		return false;
	}
	if (!ParseRole(role, out.role)) {
		error = fmt::format("unknown role \"{}\"", role);
		return false;
	}
	return true;
}

json OwnerReplyJson(const OwnerReply& r)
{
	return json{
		{"op", op::kZoneOwner},
		{"accepted", r.accepted},
		{"state", StateName(r.state)},
		{"owner", r.owner},
		{"epoch", r.epoch},
		{"reason", r.reason},
	};
}

bool ParseOwnerReply(const json& body, OwnerReply& out, std::string& error)
{
	out = OwnerReply{};
	auto a = body.find("accepted");
	if (a == body.end() || !a->is_boolean()) {
		error = "\"accepted\" is missing or not a boolean";
		return false;
	}
	out.accepted      = a->get<bool>();
	std::string state = "owner";
	if (!GetString(body, "state", state, error) || !GetU(body, "owner", false, out.owner, error) ||
		!GetU(body, "epoch", false, out.epoch, error) || !GetString(body, "reason", out.reason, error)) {
		return false;
	}
	static const State states[] = {State::Owner, State::Standby, State::Shadow, State::Held, State::Stale};
	for (auto s : states) {
		if (state == StateName(s)) {
			out.state = s;
			return true;
		}
	}
	error = fmt::format("unknown state \"{}\"", state);
	return false;
}

json OwnerChangedJson(const Change& c)
{
	return json{
		{"op", op::kOwnerChanged},
		{"zone_id", c.key.zone_id},
		{"instance_id", c.key.instance_id},
		{"epoch", c.epoch},
		{"owner", c.owner},
		{"previous", c.previous},
		{"reason", c.reason},
	};
}

bool ParseOwnerChanged(const json& body, Change& out, std::string& error)
{
	out = Change{};
	return GetU(body, "zone_id", true, out.key.zone_id, error) &&
		GetU(body, "instance_id", false, out.key.instance_id, error) && GetU(body, "epoch", false, out.epoch, error) &&
		GetU(body, "owner", false, out.owner, error) && GetU(body, "previous", false, out.previous, error) &&
		GetString(body, "reason", out.reason, error);
}

} // namespace hs::zone_routing
