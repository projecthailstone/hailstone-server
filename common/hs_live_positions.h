#pragma once

#include "common/json/json.hpp"

#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace hs::live_positions {

inline std::string Serialize(const nlohmann::json& value)
{
	return value.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace);
}

inline std::string SafeText(std::string_view value)
{
	return nlohmann::json::parse(Serialize(nlohmann::json(std::string(value)))).get<std::string>();
}

inline bool SameWireText(std::string_view source, std::string_view supplied)
{
	return SafeText(source) == supplied;
}

// One instance belongs to one zone thread. Call Update only after a complete, bounded successful capture.
class SnapshotCursor {
public:
	using Rows = std::map<uint32_t, nlohmann::json>;
	explicit SnapshotCursor(uint32_t initial_sequence = 0) : m_seq(initial_sequence) {}

	void Reset()
	{
		m_seq = 0;
		m_rows.clear();
		m_combat.reset();
		m_health.reset();
	}

	nlohmann::json Update(uint32_t since, bool combat, bool health, Rows next, size_t max_response_bytes = 0)
	{
		const auto old_seq = m_seq;
		const bool schema_changed = (m_combat && *m_combat != combat) || (m_health && *m_health != health);
		bool changed = schema_changed || next.size() != m_rows.size();
		if (!changed) {
			for (const auto& [id, row] : next) {
				auto old = m_rows.find(id);
				if (old == m_rows.end() || old->second != row) {
					changed = true;
					break;
				}
			}
		}
		const bool wrapped = old_seq == UINT32_MAX && changed;
		uint32_t next_seq = old_seq;
		if (old_seq == 0) next_seq = 1;
		else if (changed) next_seq = wrapped ? 1 : old_seq + 1;

		const bool full = old_seq == 0 || since != old_seq || schema_changed || wrapped;
		nlohmann::json changes = nlohmann::json::array();
		nlohmann::json removed = nlohmann::json::array();
		for (const auto& [id, row] : next) {
			auto old = m_rows.find(id);
			if (full || old == m_rows.end() || old->second != row) changes.push_back(row);
		}
		if (!full) {
			for (const auto& [id, row] : m_rows) {
				if (!next.count(id)) removed.push_back(id);
			}
		}
		auto frame = nlohmann::json{{"status", "ok"}, {"seq", next_seq}, {"full", full},
		                           {"changes", std::move(changes)}, {"removed", std::move(removed)}};
		if (max_response_bytes && Serialize(frame).size() > max_response_bytes) {
			return nlohmann::json{{"status", "too_large"}};
		}
		m_seq = next_seq;
		m_rows = std::move(next);
		m_combat = combat;
		m_health = health;
		return frame;
	}

private:
	uint32_t m_seq = 0;
	Rows m_rows;
	std::optional<bool> m_combat;
	std::optional<bool> m_health;
};

} // namespace hs::live_positions
