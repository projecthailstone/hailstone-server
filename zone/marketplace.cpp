/*
	The RoF2 marketplace window (the in-game store), sold for an alternate currency.

	Ported from The Second Calling community release (GPL-3), zone/marketplace.cpp. See marketplace.h
	for what was kept and what was left out.

	Flow (Hailstone docs/protocol/rof2-packets.md "Marketplace"):
	  0x5148 RequestItems (the first zone-in of a session, the client's list empty)
	      -> 0x1e9f the catalog, 0x4b7f the wallet
	  0x356f Ready (every show of the window, and after a catalog arrives while it is shown)
	      -> 0x77a7 the rows' states, 0x4b7f the wallet. Every row starts in state 2, which keeps it out
	         of the category tree, so without the states the window shows nothing.
	  0x4a74 Purchase -> 0x0a37 the result. The window waits on its results page for it: every refusal
	         answers too.
	  0x7f80 ItemPreviewRequest with the u16 at +0x4c set -> 0xb07f (client_packet.cpp).
*/
#include "zone/marketplace.h"

#include "common/eq_packet.h"
#include "common/item_data.h"
#include "common/rulesys.h"
#include "common/serialize_buffer.h"
#include "common/strings.h"
#include "zone/client.h"
#include "zone/zone_state_systems.h"
#include "zone/zonedb.h"

#include <fmt/format.h>

#include <algorithm>
#include <cstring>
#include <memory>
#include <set>
#include <string>
#include <vector>

namespace {

// The client cuts strings to its node's buffers (name 127, the rest 1023) but skips the whole string.
constexpr size_t kMaxName        = 127;
constexpr size_t kMaxCategory    = 1023;
constexpr size_t kMaxDescription = 1023;

constexpr uint32 kWalletSize = 0x54;
constexpr uint32 kResultSize = 0x8f0; // through the 1024-byte string at +0x4f0

// Purchase result codes (+0xec when +0xc8 is clear): 2 duplicate lore (eqstr 7623), 3 inventory full
// (7624), 5 any other failure (7626), 6 insufficient funds (7632).
constexpr uint32 kResultLore  = 2;
constexpr uint32 kResultFull  = 3;
constexpr uint32 kResultFault = 5;
constexpr uint32 kResultFunds = 6;
constexpr uint32 kResultOk    = 0;

// Characters whose 0x5148 arrived before their currencies were loaded.
thread_local std::set<uint32> s_parked;

std::string Clamp(const char *s, size_t max)
{
	std::string v = s ? s : "";
	return v.size() <= max ? v : v.substr(0, max);
}

uint32 CurrencyId()
{
	return static_cast<uint32>(std::max(0, RuleI(Marketplace, MarketplaceCurrencyID)));
}

uint32 Balance(Client *c)
{
	return c->GetAlternateCurrencyValue(CurrencyId());
}

// The listings the window may show, in the order its tree is built (it adds categories in first-seen
// order).
const char *kListed =
	"FROM `market_item` i JOIN `market_category` c ON c.`id` = i.`category_id` "
	"WHERE i.`enabled` = 1 AND c.`enabled` = 1";

// 0x1e9f: u32 count, then per entry (docs "Marketplace" note 1): u32 id, u32 price, u32 icon, u32 max
// quantity, name, category path, description, cstr (64), u8, u8 new, cstr, cstr (the purchase's success
// text), u8 item of the week, u32 its rank, u32 kind (0 in-game), u32, 4 x cstr, u32, u32, u8 featured,
// u32 was-price, u32 available for, u32 on sale for, u32, u32 money type (0 an integer price), u32, u8.
void SendCatalog(Client *c)
{
	auto results = database.QueryDatabase(fmt::format(
		"SELECT i.`id`, i.`price`, i.`price_was`, i.`icon`, i.`max_qty`, i.`is_new`, i.`is_featured`, "
		"i.`name`, c.`path`, i.`description`, i.`is_item_of_week`, i.`item_of_week_rank`, i.`item_id` {} "
		"ORDER BY c.`sort_order`, c.`path`, i.`name`", kListed));
	if (!results.Success()) {
		LogError("Marketplace: the catalog query failed for [{}]", c->GetCleanName());
		return;
	}

	SerializeBuffer buf(64 * 1024);
	buf.WriteUInt32(static_cast<uint32>(results.RowCount()));
	for (auto row : results) {
		uint32 icon = Strings::ToUnsignedInt(row[3]);
		if (icon == 0) {
			if (const EQ::ItemData *item = database.GetItem(Strings::ToUnsignedInt(row[12]))) {
				icon = item->Icon;
			}
		}
		buf.WriteUInt32(Strings::ToUnsignedInt(row[0]));  // entry id, echoed by a purchase
		buf.WriteUInt32(Strings::ToUnsignedInt(row[1]));  // price
		buf.WriteUInt32(icon);
		buf.WriteUInt32(Strings::ToUnsignedInt(row[4]));  // most per purchase, 0 none (the client stops at 10)
		buf.WriteString(Clamp(row[7], kMaxName));
		buf.WriteString(Clamp(row[8], kMaxCategory));
		buf.WriteString(Clamp(row[9], kMaxDescription));
		buf.WriteString("");
		buf.WriteUInt8(0);
		buf.WriteUInt8(static_cast<uint8>(Strings::ToUnsignedInt(row[5]) != 0));
		buf.WriteString("");
		buf.WriteString("");                               // success text: the result's own line is enough
		buf.WriteUInt8(static_cast<uint8>(Strings::ToUnsignedInt(row[10]) != 0));
		buf.WriteUInt32(Strings::ToUnsignedInt(row[11])); // item of the week: the highest rank wins
		buf.WriteUInt32(0);                                // kind 0: in-game, priced against the wallet
		buf.WriteUInt32(0);
		buf.WriteString("");
		buf.WriteString("");
		buf.WriteString("");
		buf.WriteString("");
		buf.WriteUInt32(0);
		buf.WriteUInt32(0);
		buf.WriteUInt8(static_cast<uint8>(Strings::ToUnsignedInt(row[6]) != 0));
		buf.WriteUInt32(Strings::ToUnsignedInt(row[2]));  // struck through when above the price
		buf.WriteUInt32(0);                                // available for (seconds), 0 always
		buf.WriteUInt32(0);                                // on sale for (seconds)
		buf.WriteUInt32(0);
		buf.WriteUInt32(0);                                // money type 0: an integer price
		buf.WriteUInt32(0);
		buf.WriteUInt8(0);
	}

	auto outapp = std::make_unique<EQApplicationPacket>(OP_MarketplaceItems, buf.buffer(), static_cast<uint32>(buf.size()));
	c->QueuePacket(outapp.get());
	LogInfo("Marketplace: sent [{}] catalog entries ([{}] bytes) to [{}]", results.RowCount(), buf.size(), c->GetCleanName());
}

// 0x77a7: u32 count, then {u32 entry id, u32 state, u32 item id (the preview's), u32, u32 length + a
// second category}. State 0 lets a row be counted, shown and bought.
void SendStates(Client *c)
{
	auto results = database.QueryDatabase(fmt::format(
		"SELECT i.`id`, i.`item_id` {} ORDER BY c.`sort_order`, c.`path`, i.`name`", kListed));
	if (!results.Success()) {
		LogError("Marketplace: the state query failed for [{}]", c->GetCleanName());
		return;
	}

	SerializeBuffer buf(results.RowCount() * 20 + 4);
	buf.WriteUInt32(static_cast<uint32>(results.RowCount()));
	for (auto row : results) {
		buf.WriteUInt32(Strings::ToUnsignedInt(row[0]));
		buf.WriteUInt32(0);
		buf.WriteUInt32(Strings::ToUnsignedInt(row[1]));
		buf.WriteUInt32(0);
		buf.WriteUInt32(0);
	}

	auto outapp = std::make_unique<EQApplicationPacket>(OP_MarketplaceItemStates, buf.buffer(), static_cast<uint32>(buf.size()));
	c->QueuePacket(outapp.get());
}

// 0x4b7f, 0x54 bytes: u32 +0x44 status (0), u32 +0x48 balance, u8 +0x4c zip code on file (1: no zip
// page before the confirmation), u32 +0x50 type (1 the marketplace's).
void SendWallet(Client *c)
{
	std::vector<uint8> b(kWalletSize, 0);
	const uint32 balance = Balance(c);
	const uint32 type    = 1;
	memcpy(b.data() + 0x48, &balance, sizeof(balance));
	b[0x4c] = 1;
	memcpy(b.data() + 0x50, &type, sizeof(type));
	auto outapp = std::make_unique<EQApplicationPacket>(OP_MarketplaceWallet, static_cast<uint32>(b.size()));
	memcpy(outapp->pBuffer, b.data(), b.size());
	c->QueuePacket(outapp.get());
}

// 0x0a37, 0x8f0 bytes: u32 +0x40 entry id, u8 +0xc8 success, u32 +0xdc new balance, u32 +0xe0 where the
// item went (1 inventory), u32 +0xec the failure code, and two strings at +0xf0 and +0x4f0 left empty.
// The fork left +0xc8 clear and sent code 0 for a success; the Hailstone client reads both the same way,
// and its docs name +0xc8 the success byte, so it is set.
void SendResult(Client *c, uint32 entry_id, uint32 code)
{
	std::vector<uint8> b(kResultSize, 0);
	const uint32 balance = Balance(c);
	memcpy(b.data() + 0x40, &entry_id, sizeof(entry_id));
	memcpy(b.data() + 0xdc, &balance, sizeof(balance));
	if (code == kResultOk) {
		const uint32 placed = 1;
		b[0xc8] = 1;
		memcpy(b.data() + 0xe0, &placed, sizeof(placed));
	} else {
		memcpy(b.data() + 0xec, &code, sizeof(code));
	}
	auto outapp = std::make_unique<EQApplicationPacket>(OP_MarketplacePurchaseResult, static_cast<uint32>(b.size()));
	memcpy(outapp->pBuffer, b.data(), b.size());
	c->QueuePacket(outapp.get());
}

// Decides a sale, takes the currency and delivers the item. Returns a result code.
uint32 Buy(Client *c, uint32 entry_id, uint32 quantity)
{
	auto results = database.QueryDatabase(fmt::format(
		"SELECT i.`item_id`, i.`price`, i.`max_qty`, i.`name` {} AND i.`id` = {}", kListed, entry_id));
	if (!results.Success() || results.RowCount() == 0) {
		c->Message(Chat::Red, "That Marketplace item is no longer available.");
		return kResultFault;
	}

	auto         row     = results.begin();
	const uint32 item_id = Strings::ToUnsignedInt(row[0]);
	const uint32 price   = Strings::ToUnsignedInt(row[1]);
	const uint32 max_qty = Strings::ToUnsignedInt(row[2]);
	const std::string name = row[3] ? row[3] : "";

	// The client caps the quantity itself; a hand-made packet need not.
	quantity = std::max<uint32>(1, quantity);
	if (max_qty > 0) {
		quantity = std::min(quantity, max_qty);
	}
	quantity = std::min<uint32>(quantity, 10);

	const EQ::ItemData *item = database.GetItem(item_id);
	if (!item) {
		LogError("Marketplace: entry [{}] names missing item [{}]", entry_id, item_id);
		c->Message(Chat::Red, "That Marketplace item is misconfigured.");
		return kResultFault;
	}

	const uint64 total = static_cast<uint64>(price) * quantity;
	if (total > Balance(c)) {
		return kResultFunds;
	}
	// Lore before the currency moves; a lore item is bought one at a time.
	if (item->LoreFlag && (quantity > 1 || c->CheckLoreConflict(item))) {
		return kResultLore;
	}
	// Room before the currency moves, and into a bag slot rather than onto the cursor.
	if (c->GetInv().FindFirstFreeSlotThatFitsItem(item) == INVALID_INDEX) {
		return kResultFull;
	}

	c->AddAlternateCurrencyValue(CurrencyId(), -static_cast<int>(total));

	const bool stacks    = item->Stackable && item->StackSize > 1;
	uint32     delivered = 0;
	while (delivered < quantity) {
		const int16 dest = c->GetInv().FindFirstFreeSlotThatFitsItem(item);
		if (dest == INVALID_INDEX) {
			break;
		}
		const uint32 chunk   = stacks ? std::min<uint32>(quantity - delivered, static_cast<uint32>(item->StackSize)) : 1;
		const int16  charges = stacks ? static_cast<int16>(chunk) : -1;
		if (!c->SummonItem(item_id, charges, 0, 0, 0, 0, 0, 0, false, static_cast<uint16>(dest))) {
			break;
		}
		delivered += chunk;
	}

	if (delivered < quantity) {
		const uint64 refund = static_cast<uint64>(price) * (quantity - delivered);
		c->AddAlternateCurrencyValue(CurrencyId(), static_cast<int>(refund));
		c->Message(Chat::Red, "Only %u of %u could be delivered; the rest was refunded.", delivered, quantity);
	}
	if (delivered == 0) {
		return kResultFull;
	}

	database.QueryDatabase(fmt::format(
		"INSERT INTO `market_purchase_log` (`character_id`, `market_id`, `item_id`, `quantity`, `price_paid`) "
		"VALUES ({}, {}, {}, {}, {})", c->CharacterID(), entry_id, item_id, delivered, static_cast<uint64>(price) * delivered));
	LogInfo("Marketplace: [{}] bought entry [{}] item [{}] x[{}] for [{}]; balance [{}]",
		c->GetCleanName(), entry_id, item_id, delivered, static_cast<uint64>(price) * delivered, Balance(c));
	c->Message(Chat::White, "You purchased %s x%u.", name.c_str(), delivered);
	return kResultOk;
}

} // namespace

namespace Marketplace {

bool EnabledFor(Client *c)
{
	return c && RuleB(Marketplace, MarketplaceEnabled);
}

void ParkItemsRequest(Client *c)
{
	if (EnabledFor(c)) {
		s_parked.insert(c->CharacterID());
	}
}

void OnCurrenciesLoaded(Client *c)
{
	if (c && s_parked.erase(c->CharacterID()) && EnabledFor(c)) {
		SendCatalog(c);
		SendWallet(c);
	}
}

void HandleRequestItems(Client *c)
{
	if (!EnabledFor(c)) {
		return;
	}
	SendCatalog(c);
	SendWallet(c);
}

// Every show of the window: the states (only rows of a window that has its catalog take them, so every
// Ready is answered) and the wallet, which a reopen gets no other way.
void HandleReady(Client *c)
{
	if (!EnabledFor(c)) {
		// No body: the client prints eqstr 7631 and closes the window. Sent on Ready only, as RequestItems
		// comes with it at the same moments and would print the message twice.
		if (c) {
			EQApplicationPacket outapp(OP_MarketplaceUnavailable, 0);
			c->QueuePacket(&outapp);
		}
		return;
	}
	SendStates(c);
	SendWallet(c);
}

// 0x4a74, 80 bytes: u32 entry id at +0x48, u32 quantity at +0x4c (+0x40..+0x47 is residue).
void HandlePurchase(Client *c, const uint8 *data, uint32 size)
{
	if (!EnabledFor(c)) {
		return;
	}
	if (size < 0x50) {
		SendResult(c, 0, kResultFault);
		return;
	}
	uint32 entry_id = 0;
	uint32 quantity = 0;
	memcpy(&entry_id, data + 0x48, sizeof(entry_id));
	memcpy(&quantity, data + 0x4c, sizeof(quantity));

	const uint32 code = Buy(c, entry_id, quantity);
	SendResult(c, code == kResultOk ? entry_id : 0, code);
	SendWallet(c);
}

} // namespace Marketplace

// Zone state (docs/server/zone-state.md 2.5, slice S5-10): characters whose marketplace request waits for their
// currencies.
namespace hs::zone_state {

void GatherMarketplace(SystemsState &out)
{
	out.market_parked = s_parked;
}

void ApplyMarketplace(const SystemsState &in, Notes &)
{
	s_parked = in.market_parked;
}

} // namespace hs::zone_state
