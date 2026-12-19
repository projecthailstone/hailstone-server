#include "common/hs_save_policy.h"

#include "common/eq_constants.h"
#include "common/eqemu_logsys.h"
#include "common/inventory_profile.h"
#include "common/item_data.h"
#include "common/item_instance.h"

#include <algorithm>
#include <exception>
#include <set>
#include <utility>

namespace hs::save {

namespace {

struct Request_ {
	uint32      character_id = 0;
	std::string reasons;
};

struct Frame {
	std::vector<Request_> pending;
	bool                  now = false; // a SaveNowScope: requests are not queued here
};

thread_local std::vector<Frame> t_frames;
thread_local Saver               g_saver; // per zone thread, set at its boot (like the fence)

} // namespace

void SetSaver(Saver saver) { g_saver = std::move(saver); }

bool Request(uint32 character_id, std::string_view reason)
{
	if (t_frames.empty() || t_frames.back().now || !character_id) {
		return false;
	}
	auto& p  = t_frames.back().pending;
	auto  it = std::find_if(p.begin(), p.end(), [&](const Request_& r) { return r.character_id == character_id; });
	if (it == p.end()) {
		p.push_back(Request_{character_id, std::string(reason)});
	}
	else if (it->reasons.find(reason) == std::string::npos) {
		it->reasons += ", ";
		it->reasons += reason;
	}
	return true;
}

void NoteSaved(uint32 character_id)
{
	for (auto& f : t_frames) {
		std::erase_if(f.pending, [&](const Request_& r) { return r.character_id == character_id; });
	}
}

size_t Pending() { return t_frames.empty() ? 0 : t_frames.back().pending.size(); }
size_t Depth() { return t_frames.size(); }

SaveNowScope::SaveNowScope() { t_frames.push_back(Frame{.pending = {}, .now = true}); }

SaveNowScope::~SaveNowScope() { t_frames.pop_back(); }

BatchScope::BatchScope(bool own)
{
	if (own || t_frames.empty() || t_frames.back().now) {
		t_frames.emplace_back();
		owner_ = true;
	}
}

BatchScope::~BatchScope()
{
	if (!owner_) {
		return;
	}
	Flush();
	t_frames.pop_back();
}

size_t BatchScope::Flush()
{
	if (!owner_ || t_frames.empty()) {
		return 0;
	}
	// A save may ask for another (a quest event raised by the save): it lands in this frame and runs in the next pass.
	// Each character is saved at most once per flush, so a save that keeps asking cannot loop.
	std::set<uint32> done;
	size_t           ran = 0;
	while (!t_frames.back().pending.empty()) {
		auto batch = std::move(t_frames.back().pending);
		t_frames.back().pending.clear();
		for (auto& r : batch) {
			if (!done.insert(r.character_id).second || !g_saver) {
				continue;
			}
			try {
				g_saver(r.character_id, r.reasons);
				++ran;
			}
			catch (const std::exception& e) {
				LogError("[save] Save of character [{}] for [{}] failed: [{}]", r.character_id, r.reasons, e.what());
			}
		}
	}
	return ran;
}

ActionScope::ActionScope(DBcore& db, std::string_view label, uint32 character_id, bool units_on)
	: unit_(db, label, character_id, hs::db::UnitKind::Action, units_on), batch_(unit_.Owner())
{
}

FinalScope::FinalScope(DBcore& db, std::string_view label, uint32 character_id, bool units_on)
	: now_(), unit_(db, label, character_id, hs::db::UnitKind::Action, units_on)
{
}

uint32 FirstAutosaveDelayMs(uint32 interval_ms, double random_unit)
{
	if (interval_ms == 0) {
		return 0;
	}
	random_unit = std::clamp(random_unit, 0.0, 1.0);
	auto d      = static_cast<uint64>(random_unit * static_cast<double>(interval_ms)) + 1;
	return static_cast<uint32>(std::min<uint64>(d, interval_ms));
}

bool BuyHasRoom(const BuyRoom& r)
{
	if (r.stackable && r.stack_room > 0 && r.stack_room >= r.quantity) {
		return true;
	}
	if (!r.free_slot) {
		return false;
	}
	return !r.cursor_slot || r.cursor_empty;
}

uint32 BuyStackRoom(EQ::InventoryProfile& inv, const EQ::ItemInstance& item, const StackCompatible& compatible)
{
	const EQ::ItemData* data = item.GetItem();
	if (!data || !item.IsStackable() || item.GetCharges() >= data->StackSize) {
		return 0; // TryStacking would not stack it
	}
	const uint64 possessions = inv.GetLookup()->PossessionsBitmask;
	auto room = [&](int16 slot) -> uint32 {
		const EQ::ItemInstance* t = inv.GetItem(slot);
		if (t && t->GetItem() && t->GetItem()->ID == data->ID && t->GetCharges() < t->GetItem()->StackSize &&
			(!compatible || compatible(t, &item))) {
			return static_cast<uint32>(t->GetItem()->StackSize - t->GetCharges());
		}
		return 0;
	};
	for (int16 i = EQ::invslot::GENERAL_BEGIN; i <= EQ::invslot::GENERAL_END; i++) {
		if ((((uint64) 1 << i) & possessions) == 0) {
			continue;
		}
		if (uint32 r = room(i)) {
			return r;
		}
	}
	for (int16 i = EQ::invslot::GENERAL_BEGIN; i <= EQ::invslot::GENERAL_END; i++) {
		if ((((uint64) 1 << i) & possessions) == 0) {
			continue;
		}
		for (uint8 j = EQ::invbag::SLOT_BEGIN; j <= EQ::invbag::SLOT_END; j++) {
			if (uint32 r = room(EQ::InventoryProfile::CalcSlotId(i, j))) {
				return r;
			}
		}
	}
	return 0;
}

BuyRoom MeasureBuyRoom(EQ::InventoryProfile& inv, const EQ::ItemInstance& item, uint8 size,
                       const StackCompatible& compatible)
{
	BuyRoom r;
	r.stackable    = item.IsStackable();
	r.quantity     = item.GetCharges() > 0 ? static_cast<uint32>(item.GetCharges()) : 0;
	r.stack_room   = BuyStackRoom(inv, item, compatible);
	const int16 s  = inv.FindFreeSlot(false, true, size);
	r.free_slot    = s != INVALID_INDEX;
	r.cursor_slot  = s == EQ::invslot::slotCursor;
	r.cursor_empty = inv.GetItem(EQ::invslot::slotCursor) == nullptr;
	return r;
}

uint64 BuyRefund(uint64 price, int16 charges_before, int16 charges_after)
{
	return charges_before == charges_after ? price : 0;
}

bool IsQuestRewardSource(int exp_source)
{
	return exp_source == ExpSource::Quest || exp_source == ExpSource::Task;
}

} // namespace hs::save
