#pragma once

#include "common/emu_constants.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <utility>
#include <unicode/uchar.h>
#include <unicode/utf8.h>
#include <string>
#include <string_view>
#include <charconv>
#include <cstddef>

namespace hs::live {

struct Target {
	uint32_t account_id, character, zone, instance, server;
	uint64_t session;

	bool Complete() const
	{
		return account_id && character && zone && server && session;
	}

	bool Matches(const Target& current) const
	{
		if (!Complete())
			return false;
		return account_id == current.account_id && character == current.character &&
			zone == current.zone && instance == current.instance && server == current.server &&
			session == current.session;
	}
};

inline bool Number(std::string_view text, uint32_t& value)
{
	if (text.empty()) return false;
	const auto end = text.data() + text.size();
	auto parsed = std::from_chars(text.data(), end, value);
	return parsed.ec == std::errc{} && parsed.ptr == end;
}

inline bool Filter(std::string_view text)
{
	return text.size() <= 64 && text.find_first_not_of(
		"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789.-_: ") == std::string_view::npos;
}
inline constexpr uint64_t kPlayerActionDeadlineMs = 4000;
inline constexpr uint64_t kPlayerActionClockSkewMs = 1000; // tolerate a zone clock behind world's deadline clock
inline constexpr uint64_t kPlayerActionMaxFutureMs = kPlayerActionDeadlineMs + kPlayerActionClockSkewMs;
inline constexpr uint32_t kPlayerActionPendingMs = static_cast<uint32_t>(kPlayerActionMaxFutureMs + 250);
inline constexpr size_t kPlayerInspectMaxBytes = 64 * 1024;
inline constexpr size_t kPlayerInspectMaxItems = 256;

enum class PlayerInspectStatus : uint8_t { Invalid, Ok, Stale, Busy, TooLarge };

inline PlayerInspectStatus ParsePlayerInspectStatus(std::string_view status)
{
	if (status == "ok") return PlayerInspectStatus::Ok;
	if (status == "stale") return PlayerInspectStatus::Stale;
	if (status == "busy") return PlayerInspectStatus::Busy;
	if (status == "too_large") return PlayerInspectStatus::TooLarge;
	return PlayerInspectStatus::Invalid;
}
inline constexpr size_t kMaxRawLiveActorNameBytes = 63; // Mob::name is a 64-byte C buffer including its terminator.
inline constexpr size_t kMaxWireLiveActorNameBytes = kMaxRawLiveActorNameBytes * 3; // every invalid byte may become U+FFFD.

inline bool ValidLiveActorName(std::string_view name)
{
	return !name.empty() && name.size() <= kMaxWireLiveActorNameBytes &&
		std::all_of(name.begin(), name.end(), [](unsigned char c) { return c >= 0x20 && c != 0x7f; });
}

inline bool FinitePositionComponent(double value)
{
	return std::isfinite(value) && std::abs(value) <= 100000.0;
}

inline bool ValidLiveNpcAction(uint32_t id, uint32_t kind, uint32_t token, std::string_view name, std::string_view action)
{
	return id > 0 && id <= UINT16_MAX && token > 0 && ValidLiveActorName(name) &&
		((kind == 1 && (action == "heal" || action == "kill" || action == "depop" || action == "move")) ||
		 (kind == 2 && action == "heal") ||
		 (kind == 3 && (action == "move" || action == "remove")));
}

inline constexpr std::string_view NpcActionAuditName(std::string_view action, bool requested, uint32_t kind = 1)
{
	if (kind == 3) {
		if (action == "move") return requested ? "npc_corpse.move.request" : "npc_corpse.move";
		if (action == "remove") return requested ? "npc_corpse.remove.request" : "npc_corpse.remove";
		return "npc_corpse.action";
	}
	if (kind == 2 && action == "heal") return requested ? "pet.heal.request" : "pet.heal";
	if (action == "heal") return requested ? "npc.heal.request" : "npc.heal";
	if (action == "kill") return requested ? "npc.kill.request" : "npc.kill";
	if (action == "depop") return requested ? "npc.depop.request" : "npc.depop";
	if (action == "move") return requested ? "npc.move.request" : "npc.move";
	return "npc.action";
}

inline constexpr bool NpcActionOutcomeUnknown(bool answered, std::string_view reason)
{
	return !answered || reason == "timeout";
}

inline constexpr std::string_view NpcActionAuditMessage(std::string_view action, int status, std::string_view error_code, uint32_t kind = 1)
{
	if (kind == 3) {
		if (action == "move") {
			if (status == 200) return "Live NPC corpse moved to the validated ground position.";
			if (status == 409) return "Live NPC corpse move was refused.";
			if (error_code == "outcome_unknown") return "Live NPC corpse move outcome is unknown; inspect before retrying.";
			return "Live NPC corpse move failed; inspect before retrying.";
		}
		if (action == "remove") {
			if (status == 200) return "Live NPC corpse removed.";
			if (status == 409) return "Live NPC corpse removal was refused.";
			if (error_code == "outcome_unknown") return "Live NPC corpse removal outcome is unknown; inspect before retrying.";
			return "Live NPC corpse removal failed; inspect before retrying.";
		}
	}
	if (kind == 2 && action == "heal") {
		if (status == 200) return "Live pet healed.";
		if (status == 409) return "Live pet heal was refused.";
		if (error_code == "outcome_unknown") return "Live pet heal outcome is unknown; inspect before retrying.";
		return "Live pet heal failed; inspect before retrying.";
	}
	if (action == "heal") {
		if (status == 200) return "Live NPC healed.";
		if (status == 409) return "Live NPC heal was refused.";
		if (error_code == "outcome_unknown") return "Live NPC heal outcome is unknown; inspect before retrying.";
		return "Live NPC heal failed; inspect before retrying.";
	}
	if (action == "kill") {
		if (status == 200) return "Live NPC killed.";
		if (status == 409) return "Live NPC kill was refused.";
		if (error_code == "outcome_unknown") return "Live NPC kill outcome is unknown; inspect before retrying.";
		return "Live NPC kill failed; inspect before retrying.";
	}
	if (action == "depop") {
		if (status == 200) return "Live NPC depopped; its existing spawn timer will handle any respawn.";
		if (status == 409) return "Live NPC depop was refused.";
		if (error_code == "outcome_unknown") return "Live NPC depop outcome is unknown; inspect before retrying.";
		return "Live NPC depop failed; inspect before retrying.";
	}
	if (action == "move") {
		if (status == 200) return "Live NPC moved to the validated ground position.";
		if (status == 409) return "Live NPC move was refused.";
		if (error_code == "outcome_unknown") return "Live NPC move outcome is unknown; inspect before retrying.";
		return "Live NPC move failed; inspect before retrying.";
	}
	return "Live actor action failed.";
}

// Reject expired deadlines and unreasonable future values. Clocks must be synchronized; a zone that appears late fails closed.
inline bool FreshDeadline(uint64_t deadline_ms, uint64_t now_ms, uint64_t max_future_ms = kPlayerActionMaxFutureMs)
{
	return deadline_ms && now_ms && deadline_ms >= now_ms && deadline_ms - now_ms <= max_future_ms;
}
// Zone-thread replay cache for one-use player actions, scoped to a leader world epoch.
class RecentActions {
public:
	explicit RecentActions(size_t capacity = 4096) : m_capacity(capacity) {}

	bool Seen(uint64_t epoch, uint32_t serial, uint64_t now_ms)
	{
		if (!epoch || !serial || !now_ms) return false;
		Prune(now_ms);
		return std::any_of(m_entries.begin(), m_entries.end(), [&](const Entry& entry) {
			return entry.epoch == epoch && entry.serial == serial;
		});
	}

	bool Remember(uint64_t epoch, uint32_t serial, uint64_t deadline_ms, uint64_t now_ms)
	{
		Prune(now_ms);
	if (!epoch || !serial || !deadline_ms || deadline_ms < now_ms || !now_ms ||
		    std::any_of(m_entries.begin(), m_entries.end(), [&](const Entry& entry) {
			    return entry.epoch == epoch && entry.serial == serial;
		    }) || m_entries.size() >= m_capacity) return false;
		m_entries.push_back({epoch, serial, deadline_ms});
		return true;
	}

	void Clear() { m_entries.clear(); }

private:
	struct Entry { uint64_t epoch; uint32_t serial; uint64_t deadline_ms; };
	void Prune(uint64_t now_ms)
	{
		m_entries.erase(std::remove_if(m_entries.begin(), m_entries.end(), [now_ms](const Entry& entry) {
			return entry.deadline_ms < now_ms;
		}), m_entries.end());
	}

	size_t m_capacity;
	std::deque<Entry> m_entries;
};

inline bool ValidPlayerResultMessage(std::string_view text)
{
	return text == "Player session unavailable or changed." ||
		text == "Invalid teleport position." ||
		text == "Live actions are disabled in this zone." ||
		text == "Zone map is unavailable." ||
		text == "Teleport destination is not safe." ||
		text == "Invalid ban reason." ||
		text == "Account changed or is protected." ||
		text == "Unsupported player action." ||
		text == "Action request expired or was already handled." ||
		text == "Inventory move request is invalid." ||
		text == "Inventory changed or stale; refresh before moving items." ||
		text == "Inventory move could not start; refresh before retrying." ||
		text == "Inventory move outcome unknown; inspect before retrying." ||
		text == "Inventory move was refused; inspect before retrying." ||
		text == "Inventory move is incompatible with the selected slots." ||
		text == "Inventory removal request is invalid." ||
		text == "Bag contains items; confirm removal of contents." ||
		text == "Inventory item removed." ||
		text == "Inventory removal was refused; inspect before retrying." ||
		text == "Inventory changed or stale; refresh before removing items." ||
		text == "Inventory removal could not start; refresh before retrying." ||
		text == "Inventory removal outcome unknown; inspect before retrying." ||
		text == "Player coin request is invalid." ||
		text == "Player coin transaction could not start; refresh before retrying." ||
		text == "Player coin was not changed; refresh before retrying." ||
		text == "Player coin update outcome unknown; inspect before retrying." ||
		text == "Player coin updated." ||
		text == "Inventory item request is invalid." ||
		text == "Inventory item is incompatible with the destination slot." ||
		text == "Inventory changed or stale; refresh before editing items." ||
		text == "Inventory item edit could not start; refresh before retrying." ||
		text == "Inventory item edit outcome unknown; inspect before retrying." ||
		text == "Inventory item edit was refused; inspect before retrying." ||
		text == "Inventory item updated.";
}

// Live moves use the shared edit-slot set: equipment 0-22, general 23-32, the cursor front (33) and
// general-bag children 251-350. Cursor-bag, bank, shared-bank, trade and world-container slots are excluded.
inline bool ValidPlayerInventoryEditSlot(uint32_t slot);
inline constexpr uint32_t kPlayerInventoryMoveSlotBegin = 0;
inline constexpr uint32_t kPlayerInventoryMoveSlotEnd = 32;
inline bool ValidPlayerInventoryMove(uint32_t from_slot, uint32_t to_slot,
									 uint32_t expected_from_item_id, bool expected_to_present)
{
	return ValidPlayerInventoryEditSlot(from_slot) && ValidPlayerInventoryEditSlot(to_slot) && from_slot != to_slot &&
		expected_from_item_id != 0 && expected_to_present;
}

inline bool PlayerInventoryMoveMatches(uint32_t actual_from_item_id, uint32_t actual_to_item_id,
										   uint32_t expected_from_item_id, uint32_t expected_to_item_id)
{
	return expected_from_item_id != 0 && actual_from_item_id == expected_from_item_id &&
		actual_to_item_id == expected_to_item_id;
}

// Public live-operation slots use Spire's RoF2-facing IDs. EQEmu's native
// inventory profile stores the same general-bag children in the 4010 range.
inline constexpr uint32_t kPlayerInventoryGeneralBagSlotBegin = 251;
inline constexpr uint32_t kPlayerInventoryGeneralBagSlotEnd = 350;
inline constexpr uint32_t kPlayerInventoryBagSlotCount = 10;

inline bool ValidPlayerInventoryEditSlot(uint32_t slot)
{
	return slot <= static_cast<uint32_t>(EQ::invslot::GENERAL_END) ||
		slot == static_cast<uint32_t>(EQ::invslot::slotCursor) ||
		(slot >= kPlayerInventoryGeneralBagSlotBegin && slot <= kPlayerInventoryGeneralBagSlotEnd);
}

inline bool PlayerInventorySlotEnabled(uint32_t slot, uint64_t possessions_mask)
{
	if (!ValidPlayerInventoryEditSlot(slot)) return false;
	uint32_t parent_slot = slot;
	if (slot >= kPlayerInventoryGeneralBagSlotBegin) {
		parent_slot = static_cast<uint32_t>(EQ::invslot::GENERAL_BEGIN) +
			(slot - kPlayerInventoryGeneralBagSlotBegin) /
			kPlayerInventoryBagSlotCount;
	}
	return (possessions_mask & (uint64_t{1} << parent_slot)) != 0;
}

inline uint32_t PlayerInventoryNativeSlot(uint32_t slot)
{
	if (slot < kPlayerInventoryGeneralBagSlotBegin || slot > kPlayerInventoryGeneralBagSlotEnd) return slot;
	const uint32_t child_offset = slot - kPlayerInventoryGeneralBagSlotBegin;
	const uint32_t parent_index = child_offset / kPlayerInventoryBagSlotCount;
	const uint32_t child_index = child_offset % kPlayerInventoryBagSlotCount;
	return static_cast<uint32_t>(EQ::invbag::GENERAL_BAGS_BEGIN) +
		parent_index * static_cast<uint32_t>(EQ::invbag::SLOT_COUNT) + child_index;
}

inline bool PlayerInventoryBagChildEnabled(uint32_t slot, uint32_t bag_slots)
{
	if (slot < kPlayerInventoryGeneralBagSlotBegin || slot > kPlayerInventoryGeneralBagSlotEnd) return false;
	const uint32_t bag_index = (slot - kPlayerInventoryGeneralBagSlotBegin) % kPlayerInventoryBagSlotCount;
	return bag_index < std::min(bag_slots, kPlayerInventoryBagSlotCount);
}

inline bool ValidPlayerUnsignedField(uint64_t value, uint32_t max)
{
	return value <= max;
}

inline bool ValidPlayerPossessionsMask(std::string_view text)
{
	if (text.empty() || text.size() > 20) return false;
	uint64_t mask = 0;
	const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), mask);
	return error == std::errc{} && end == text.data() + text.size();
}

static_assert(EQ::invbag::GENERAL_BAGS_BEGIN == EQ::invslot::WORLD_END + 1 &&
	EQ::invbag::SLOT_COUNT >= kPlayerInventoryBagSlotCount &&
	kPlayerInventoryGeneralBagSlotEnd - kPlayerInventoryGeneralBagSlotBegin + 1 ==
		(EQ::invslot::GENERAL_END - EQ::invslot::GENERAL_BEGIN + 1) * kPlayerInventoryBagSlotCount,
	"update HS Control's RoF2 general-bag slot mapping");

inline bool ValidPlayerInventoryRemove(uint32_t slot, uint32_t expected_item_id)
{
	return ValidPlayerInventoryEditSlot(slot) && expected_item_id != 0;
}

// Public general-bag child slot -> its public general parent slot, or UINT32_MAX when slot is not a child.
inline uint32_t PlayerInventoryBagParentSlot(uint32_t slot)
{
	if (slot < kPlayerInventoryGeneralBagSlotBegin || slot > kPlayerInventoryGeneralBagSlotEnd) return UINT32_MAX;
	return static_cast<uint32_t>(EQ::invslot::GENERAL_BEGIN) +
		(slot - kPlayerInventoryGeneralBagSlotBegin) / kPlayerInventoryBagSlotCount;
}

// A bag may never move into itself or one of its own children, in either direction of a swap.
inline bool PlayerInventoryMoveTouchesOwnBag(uint32_t from_slot, uint32_t to_slot)
{
	return PlayerInventoryBagParentSlot(to_slot) == from_slot || PlayerInventoryBagParentSlot(from_slot) == to_slot;
}

// Slot-pair rules for one live move/swap (the item always starts at from_slot):
// - a move to or from the cursor needs an empty destination, so no inventory item is ever swapped onto the cursor;
// - a swap may not send the destination item into equipment from a non-equipment slot, because Client::SwapItem only
//   attunes and updates appearance for the item landing on to_slot. Move that item onto the equipment slot instead.
inline bool ValidPlayerInventoryMoveRequest(uint32_t from_slot, uint32_t to_slot,
											uint32_t expected_from_item_id, uint32_t expected_to_item_id)
{
	return ValidPlayerInventoryMove(from_slot, to_slot, expected_from_item_id, true) &&
		!PlayerInventoryMoveTouchesOwnBag(from_slot, to_slot) &&
		(expected_to_item_id == 0 ||
			(from_slot != static_cast<uint32_t>(EQ::invslot::slotCursor) &&
			 to_slot != static_cast<uint32_t>(EQ::invslot::slotCursor) &&
			 !(from_slot <= static_cast<uint32_t>(EQ::invslot::EQUIPMENT_END) &&
			   to_slot > static_cast<uint32_t>(EQ::invslot::EQUIPMENT_END))));
}

struct PlayerInventoryHandItem {
	bool present = false;
	bool weapon = false;
	bool two_hander = false;
};

// Hand and augment rules the RoF2 client normally enforces. primary/secondary are the two hands as they would be
// after the whole move.
inline bool PlayerInventoryEquipmentAllowed(uint32_t dest_slot, bool is_augment, const PlayerInventoryHandItem& primary,
											const PlayerInventoryHandItem& secondary, bool can_dual_wield)
{
	if (dest_slot > static_cast<uint32_t>(EQ::invslot::EQUIPMENT_END)) return true;
	if (is_augment) return false;
	const bool hand = dest_slot == static_cast<uint32_t>(EQ::invslot::slotPrimary) ||
		dest_slot == static_cast<uint32_t>(EQ::invslot::slotSecondary);
	if (hand && primary.present && primary.two_hander && secondary.present) return false;
	return dest_slot != static_cast<uint32_t>(EQ::invslot::slotSecondary) || !secondary.weapon || can_dual_wield;
}

// Only the visible cursor item may move; a queued cursor is refused like live remove/set refuse it.
inline bool PlayerInventoryMoveCursorQueueAllowed(uint32_t from_slot, uint32_t to_slot, size_t cursor_size)
{
	const auto cursor = static_cast<uint32_t>(EQ::invslot::slotCursor);
	return (from_slot != cursor && to_slot != cursor) || cursor_size <= 1;
}

struct PlayerInventoryMoveItem {
	bool is_bag = false;
	uint32_t size = 0;
};

struct PlayerInventoryMoveParent {
	bool present = false;
	bool is_container = false;
	uint32_t slots = 0;
	uint32_t capacity = 0;
};

// May this item be placed in dest_slot? Bags never go on the cursor or inside a bag; a bag child needs an existing
// container parent with that many slots whose size capacity holds the item. Other slots have no container rule here
// (equipment class/race/slot rules are checked by the zone against the item instance).
inline bool PlayerInventoryPlacementAllowed(uint32_t dest_slot, const PlayerInventoryMoveItem& item,
											 const PlayerInventoryMoveParent& parent)
{
	if (dest_slot == static_cast<uint32_t>(EQ::invslot::slotCursor)) return !item.is_bag;
	if (PlayerInventoryBagParentSlot(dest_slot) == UINT32_MAX) return true;
	return !item.is_bag && parent.present && parent.is_container &&
		PlayerInventoryBagChildEnabled(dest_slot, parent.slots) && item.size <= parent.capacity;
}

inline constexpr uint32_t kPlayerCoinDenominationMax = 2000000000;
inline bool ValidPlayerCoin(uint32_t platinum, uint32_t gold, uint32_t silver, uint32_t copper)
{
	return platinum <= kPlayerCoinDenominationMax && gold <= kPlayerCoinDenominationMax &&
		silver <= kPlayerCoinDenominationMax && copper <= kPlayerCoinDenominationMax;
}

inline bool PlayerInventoryRemoveMatches(uint32_t actual_item_id, uint32_t expected_item_id)
{
	return expected_item_id != 0 && actual_item_id == expected_item_id;
}

inline constexpr int32_t kPlayerInventoryMaxFiniteCharges = 32766;
inline constexpr uint32_t kPlayerInventoryAugmentSlots = 6;
inline bool ValidPlayerInventoryItemCharges(bool stackable, int32_t stack_size, int32_t max_charges, int32_t charges)
{
	if (stackable) return stack_size > 0 && charges >= 1 && charges <= stack_size;
	if (max_charges == -1) return charges == -1;
	if (max_charges == 0) return charges == 0 || charges == 1;
	return max_charges > 0 && max_charges <= kPlayerInventoryMaxFiniteCharges && charges >= 0 && charges <= max_charges;
}

inline constexpr int16_t DefaultPlayerInventoryItemCharges(bool stackable, int32_t max_charges)
{
	if (stackable) return 1;
	if (max_charges == -1) return -1;
	return max_charges > 0 && max_charges <= kPlayerInventoryMaxFiniteCharges
		? static_cast<int16_t>(max_charges) : 1;
}

inline bool ValidPlayerInventorySet(uint32_t slot, uint32_t item_id,
									bool charges_present, int32_t charges, uint32_t augment_count)
{
	return ValidPlayerInventoryEditSlot(slot) &&
		item_id != 0 && augment_count <= kPlayerInventoryAugmentSlots &&
		(!charges_present || (charges >= -1 && charges <= kPlayerInventoryMaxFiniteCharges));
}

inline bool PlayerInventorySetMatches(uint32_t actual_item_id, uint32_t expected_item_id)
{
	return actual_item_id == expected_item_id;
}

inline bool ValidPlayerInventoryUpdate(uint32_t slot, uint32_t expected_item_id,
									  bool charges_present, int32_t charges, uint32_t augment_count)
{
	return ValidPlayerInventoryEditSlot(slot) &&
		expected_item_id != 0 && augment_count <= kPlayerInventoryAugmentSlots &&
		(!charges_present || (charges >= -1 && charges <= kPlayerInventoryMaxFiniteCharges));
}

inline bool ValidPlayerBanReason(std::string_view text)
{
	if (text.empty() || text.size() > 200) return false;
	bool visible = false;
	int32_t i = 0;
	const auto* bytes = reinterpret_cast<const uint8_t*>(text.data());
	while (i < static_cast<int32_t>(text.size())) {
		UChar32 cp = 0;
		U8_NEXT(bytes, i, static_cast<int32_t>(text.size()), cp);
		if (cp < 0 || u_iscntrl(cp) || cp == 0x2028 || cp == 0x2029) return false;
		if (!u_isUWhiteSpace(cp)) visible = true;
	}
	return visible;
}

// Per-operator and global admission limits for live player commands. Keep
// these aligned with Spire's liveCommands budget. A shared lease holds the
// concurrency slots through request, dispatch and outcome audit completion.
class PlayerCommandLimits {
public:
	using Clock = std::chrono::steady_clock;

	class Lease {
	public:
		~Lease() { if (m_owner) m_owner->Release(m_operator); }
		Lease(const Lease&) = delete;
		Lease& operator=(const Lease&) = delete;

	private:
		friend class PlayerCommandLimits;
		Lease(PlayerCommandLimits& owner, uint64_t operator_id) : m_owner(&owner), m_operator(operator_id) {}
		PlayerCommandLimits* m_owner;
		uint64_t m_operator;
	};

	std::shared_ptr<Lease> Acquire(uint64_t operator_id, Clock::time_point now = Clock::now())
	{
		if (!operator_id) return {};
		std::lock_guard lock(m_mutex);
		Sweep(now);
		auto it = m_operators.find(operator_id);
		if (m_operators.size() >= kMaxOperators && it == m_operators.end()) return {};
		if (m_global.active >= kGlobalConcurrent || !CanStart(m_global, kGlobalRate, kGlobalBurst, now)) return {};
		if (it != m_operators.end() &&
		    (it->second.active >= kOperatorConcurrent || !CanStart(it->second, kOperatorRate, kOperatorBurst, now))) return {};
		if (it == m_operators.end()) it = m_operators.emplace(operator_id, Quota{}).first;
		Start(it->second, kOperatorRate, kOperatorBurst, now);
		Start(m_global, kGlobalRate, kGlobalBurst, now);
		return std::shared_ptr<Lease>(new Lease(*this, operator_id));
	}

private:
	struct Quota {
		uint32_t active = 0;
		double tokens = 0.0;
		Clock::time_point updated{};
		Clock::time_point last{};
		bool initialized = false;
	};
	static constexpr uint32_t kOperatorConcurrent = 2;
	static constexpr uint32_t kGlobalConcurrent = 16;
	static constexpr uint32_t kOperatorBurst = 8;
	static constexpr uint32_t kGlobalBurst = 24;
	static constexpr double kOperatorRate = 5.0;
	static constexpr double kGlobalRate = 16.0;
	static constexpr size_t kMaxOperators = 4096;
	static constexpr auto kOperatorIdle = std::chrono::seconds(30);

	static double Available(const Quota& q, double rate, double burst, Clock::time_point now)
	{
		if (!q.initialized) return burst;
		const double seconds = std::max(0.0, std::chrono::duration<double>(now - q.updated).count());
		return std::min(burst, q.tokens + seconds * rate);
	}
	static bool CanStart(const Quota& q, double rate, double burst, Clock::time_point now)
	{
		return Available(q, rate, burst, now) >= 1.0;
	}
	static void Start(Quota& q, double rate, double burst, Clock::time_point now)
	{
		q.tokens = Available(q, rate, burst, now) - 1.0;
		q.updated = now;
		q.last = now;
		q.initialized = true;
		++q.active;
	}
	void Release(uint64_t operator_id)
	{
		std::lock_guard lock(m_mutex);
		auto it = m_operators.find(operator_id);
		if (it != m_operators.end() && it->second.active) --it->second.active;
		if (m_global.active) --m_global.active;
	}
	void Sweep(Clock::time_point now)
	{
		if (now < m_sweep_at) return;
		for (auto it = m_operators.begin(); it != m_operators.end();) {
			if (!it->second.active && now >= it->second.last && now - it->second.last >= kOperatorIdle) it = m_operators.erase(it);
			else ++it;
		}
		m_sweep_at = now + kOperatorIdle / 2;
	}

	std::mutex m_mutex;
	std::map<uint64_t, Quota> m_operators;
	Quota m_global;
	Clock::time_point m_sweep_at{};
};

// Spire v6 serializes zone starts and restarts through one World-wide slot.
// A restart holds the control slot across stop and its single replacement boot.
class ZoneOperationLimits {
public:
	using Clock = std::chrono::steady_clock;
	enum class Kind : uint8_t { Start = 0, Control = 1 };

	class Lease {
	public:
		~Lease() { if (m_owner) m_owner->Release(m_operator); }
		Lease(const Lease&) = delete;
		Lease& operator=(const Lease&) = delete;

	private:
		friend class ZoneOperationLimits;
		Lease(ZoneOperationLimits& owner, uint64_t operator_id) : m_owner(&owner), m_operator(operator_id) {}
		ZoneOperationLimits* m_owner;
		uint64_t m_operator;
	};

	std::shared_ptr<Lease> Acquire(uint64_t operator_id, Kind kind, Clock::time_point now = Clock::now())
	{
		if (!operator_id) return {};
		std::lock_guard lock(m_mutex);
		Sweep(now);
		auto it = m_operators.find(operator_id);
		if (m_operators.size() >= kMaxOperators && it == m_operators.end()) return {};
		if (m_global.active || !CanStart(m_global.buckets[Index(kind)], kind, true, now)) return {};
		if (it != m_operators.end() &&
		    (it->second.active || !CanStart(it->second.buckets[Index(kind)], kind, false, now))) return {};
		if (it == m_operators.end()) it = m_operators.emplace(operator_id, Quota{}).first;
		Start(it->second.buckets[Index(kind)], kind, false, now);
		Start(m_global.buckets[Index(kind)], kind, true, now);
		++it->second.active;
		it->second.last = now;
		++m_global.active;
		return std::shared_ptr<Lease>(new Lease(*this, operator_id));
	}

private:
	struct Bucket {
		double tokens = 0.0;
		Clock::time_point updated{};
		bool initialized = false;
	};
	struct Quota {
		uint32_t active = 0;
		Bucket buckets[2];
		Clock::time_point last{};
	};
	static constexpr size_t kMaxOperators = 4096;
	static constexpr auto kOperatorIdle = std::chrono::seconds(30);
	static constexpr size_t Index(Kind kind) { return static_cast<size_t>(kind); }
	static double Rate(Kind kind, bool global)
	{
		if (kind == Kind::Start) return global ? 1.0 : 0.2;
		return global ? 2.0 : 1.0;
	}
	static double Burst(Kind kind, bool global)
	{
		if (kind == Kind::Start) return global ? 2.0 : 1.0;
		return global ? 4.0 : 2.0;
	}
	static double Available(const Bucket& bucket, Kind kind, bool global, Clock::time_point now)
	{
		const double burst = Burst(kind, global);
		if (!bucket.initialized) return burst;
		const double seconds = std::max(0.0, std::chrono::duration<double>(now - bucket.updated).count());
		return std::min(burst, bucket.tokens + seconds * Rate(kind, global));
	}
	static bool CanStart(const Bucket& bucket, Kind kind, bool global, Clock::time_point now)
	{
		return Available(bucket, kind, global, now) >= 1.0;
	}
	static void Start(Bucket& bucket, Kind kind, bool global, Clock::time_point now)
	{
		bucket.tokens = Available(bucket, kind, global, now) - 1.0;
		bucket.updated = now;
		bucket.initialized = true;
	}
	void Release(uint64_t operator_id)
	{
		std::lock_guard lock(m_mutex);
		auto it = m_operators.find(operator_id);
		if (it != m_operators.end() && it->second.active) --it->second.active;
		if (m_global.active) --m_global.active;
	}
	void Sweep(Clock::time_point now)
	{
		if (now < m_sweep_at) return;
		for (auto it = m_operators.begin(); it != m_operators.end();) {
			if (!it->second.active && now >= it->second.last && now - it->second.last >= kOperatorIdle) it = m_operators.erase(it);
			else ++it;
		}
		m_sweep_at = now + kOperatorIdle / 2;
	}

	std::mutex m_mutex;
	std::map<uint64_t, Quota> m_operators;
	Quota m_global;
	Clock::time_point m_sweep_at{};
};

// Validate a bounded UTF-8 player message using ICU Unicode properties. Format characters, including ZWJ and variation selectors, are rejected.
inline bool ValidPlayerMessage(std::string_view text, std::string& reason)
{
	reason.clear();

	if (text.empty()) {
		reason = "Message must not be empty.";
		return false;
	}
	if (text.size() > 200) {
		reason = "Message too long.";
		return false;
	}

	bool has_visible = false;
	int mark_count = 0;

	for (size_t i = 0; i < text.size();) {
		auto b = static_cast<unsigned char>(text[i]);
		uint32_t cp;
		size_t len;

		if (b < 0x80) {
			cp = b;
			len = 1;
		} else if ((b & 0xE0) == 0xC0) {
			cp = b & 0x1F;
			len = 2;
		} else if ((b & 0xF0) == 0xE0) {
			cp = b & 0x0F;
			len = 3;
		} else if ((b & 0xF8) == 0xF0) {
			cp = b & 0x07;
			len = 4;
		} else {
			reason = "Message contains invalid characters.";
			return false;
		}

		if (i + len > text.size()) {
			reason = "Message contains invalid characters.";
			return false;
		}

		for (size_t j = 1; j < len; ++j) {
			auto cb = static_cast<unsigned char>(text[i + j]);
			if ((cb & 0xC0) != 0x80) {
				reason = "Message contains invalid characters.";
				return false;
			}
			cp = (cp << 6) | (cb & 0x3F);
		}

		if (len == 2 && cp < 0x80) {
			reason = "Message contains invalid characters.";
			return false;
		}
		if (len == 3 && (cp < 0x800 || (cp >= 0xD800 && cp <= 0xDFFF))) {
			reason = "Message contains invalid characters.";
			return false;
		}
		if (len == 4 && (cp < 0x10000 || cp > 0x10FFFF)) {
			reason = "Message contains invalid characters.";
			return false;
		}

		if (cp == 0x2800 || cp == 0xFFFC) {
			reason = "Message contains invalid characters.";
			return false;
		}

		UCharCategory cat = static_cast<UCharCategory>(u_charType(cp));

		if (cat == U_UNASSIGNED) {
			reason = "Message contains invalid characters.";
			return false;
		}

		if (u_hasBinaryProperty(cp, UCHAR_DEFAULT_IGNORABLE_CODE_POINT)) {
			reason = "Message contains invalid characters.";
			return false;
		}

		if (cat == U_PRIVATE_USE_CHAR || cat == U_SURROGATE) {
			reason = "Message contains invalid characters.";
			return false;
		}

		if (cat == U_CONTROL_CHAR || cat == U_FORMAT_CHAR ||
		    cat == U_LINE_SEPARATOR || cat == U_PARAGRAPH_SEPARATOR) {
			reason = "Message contains control characters.";
			return false;
		}

		if (cat == U_NON_SPACING_MARK || cat == U_ENCLOSING_MARK ||
		    cat == U_COMBINING_SPACING_MARK) {
			if (++mark_count > 8) {
				reason = "Message contains too many combining marks.";
				return false;
			}
			i += len;
			continue;
		}

		mark_count = 0;

		if (!u_isUWhiteSpace(cp)) {
			has_visible = true;
		}

		i += len;
	}

	if (!has_visible) {
		reason = "Message must not be empty.";
		return false;
	}

	return true;
}

} // namespace hs::live
