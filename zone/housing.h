/*
	Player housing (real estate) for the RoF2 client.

	Ported from The Second Calling community release (GPL-3), zone/housing.{h,cpp}, reduced to what
	the RoF2 client needs on a stock EQEmu server: neighborhood plots, buying and selling, escrow and
	upkeep, the access table, placing furniture in a yard and the yard's storage (the shed), housing
	anchors (0x7bb1), housing NPC items (0x21ea) and guild neighborhoods created from a writ (0x1d3c).
	Left out: house interiors and other child estates (crates, houses, guild halls), eviction and the
	ToB client. Fellowship access (the Owner's Clubs "_Fellowship" row) uses zone/fellowship.cpp.

	Wire layouts follow the Hailstone client's docs/protocol/rof2-packets.md "Real estate", which wins
	where the fork's comments disagree.
*/
#pragma once

#include "common/types.h"

#include <string>
#include <vector>

class Client;
class Mob;
namespace EQ { class ItemInstance; }

// One row of `house_cost`: one entry inside a cost block. A definition names two cost sets, f02
// for the price and f03 for the upkeep; each entry's id is what the client sends back when the
// player buys (0x45be +0xac / +0xb0). display_* is what the client draws, charge_* is what the
// server takes (copper when the currency is 0).
struct HousingCost {
	uint32 id{};
	uint32 set_id{};
	uint32 display_currency{};
	uint32 display_b{};
	uint64 display_amount{};
	uint32 charge_currency{};
	uint64 charge_amount{};
	uint32 period_days{};
};

struct HousingDefinition {
	uint32      id{};
	std::string name;
	uint32      capacity{};        // f04
	uint32      vault_capacity{};  // f05
	uint32      pet_capacity{};    // f12
	uint32      f01{}, f02{}, f03{}, f06{}, f07{}, f08{}, f09{}, f10{};
	uint32      f11{}, f13{}, f14{}, f15{}, f16{};
	std::vector<HousingCost> costs;

	uint32 PriceSetId() const { return f02; }
	uint32 UpkeepSetId() const { return f03; }
};

struct HousingPlot {
	uint32      id{};
	uint32      definition_id{};
	std::string address;
	uint8       owner_type{};      // 0 vacant, 4 player, 8 guild
	uint32      owner_id{};
	std::string owner_name;
	float       x{}, y{}, z{};     // server coordinates of the lot square
	uint64      escrow_balance{};  // copper
	uint32      neighborhood_id{};
	uint32      expired_at{};      // UNIX time the escrow ran out, 0 while funded
	uint8       opt_out{};          // client RealEstateOptOut toggle (0x6573); record's trailing byte
};

namespace Housing {
	// The 13 access permission bits, in wire order (Manage > Access).
	enum HousePermBit : uint32 {
		HousePerm_ReceiveBuffs   = 1u << 0,
		HousePerm_Enter          = 1u << 1,
		HousePerm_WithdrawUpkeep = 1u << 2,
		HousePerm_RemoveCrate    = 1u << 3,
		HousePerm_AddCrate       = 1u << 4,
		HousePerm_RemoveHouse    = 1u << 5,
		HousePerm_AddHouse       = 1u << 6,
		HousePerm_MailItem       = 1u << 7,
		HousePerm_RemoveItem     = 1u << 8,
		HousePerm_AddItem        = 1u << 9,
		HousePerm_MoveItem       = 1u << 10,
		HousePerm_InteractItem   = 1u << 11,
		HousePerm_Manage         = 1u << 12,
		HousePerm_All            = 0x1FFF,
	};

	// True when housing packets may go to this client (rule on and a RoF2 client).
	bool Enabled(Client *c);

	// Zone-in volley (CompleteConnect): drops a stale placement, then sends the catalog, the area
	// list, the placed objects and the neighborhood estate.
	void OnZoneIn(Client *c);

	// Once a second (Client::Process): which plot is the player standing on.
	void UpdateOccupancy(Client *c);

	// OBP_LOTSQUARE door (opentype 160) clicked: open the purchase window for its plot.
	bool HandleLotSquareClick(Client *c, const std::string &zone_short_name, uint32 door_id);

	void HandlePurchase(Client *c, const unsigned char *body, uint32 len);        // 0x45be
	void HandleMoveOut(Client *c, const unsigned char *body, uint32 len);         // 0x792c
	void HandleOptOut(Client *c, const unsigned char *body, uint32 len);         // 0x6573
	void HandleTransfer(Client *c, const unsigned char *body, uint32 len);       // 0x507f
	void HandleTransferAccept(Client *c, const unsigned char *body, uint32 len); // 0x5a63 (accept the offer)
	void OnClientDisconnect(Client *c);                                          // drop any pending offers to/from them
	void SendTransferResult(Client *c, uint32 code);                            // 0x68ba
	void HandleSaveAccess(Client *c, const unsigned char *body, uint32 len);      // 0x3146
	void HandleEscrow(Client *c, const unsigned char *body, uint32 len);          // 0x2aa6
	void HandleSearchRequest(Client *c, const unsigned char *body, uint32 len);   // 0x2691
	void SendNeighborhoodList(Client *c, const std::string &text, bool mine_only);  // 0x2691 kind 1
	void HandleTravel(Client *c, const unsigned char *body, uint32 len);          // 0x218c
	void HandleLeaveRealEstate(Client *c);                                         // 0x1da9
	void HandleObjectMenu(Client *c, const unsigned char *body, uint32 len);      // 0x21ec
	void HandlePlaceRequest(Client *c, const unsigned char *body, uint32 len);    // 0x626e
	void HandlePlaceConfirm(Client *c, const unsigned char *body, uint32 len);    // 0x711a
	void HandleItemMove(Client *c, const unsigned char *body, uint32 len);        // 0x3424
	void HandleMoveToInventory(Client *c, const unsigned char *body, uint32 len); // 0x2036
	void HandleStowPlaced(Client *c, const unsigned char *body, uint32 len);      // 0x6917
	void HandleSwapHouses(Client *c, const unsigned char *body, uint32 len);      // 0x21ba
	void HandlePackCrate(Client *c, const unsigned char *body, uint32 len);       // 0x613d
	void HandleInspect(Client *c, const unsigned char *body, uint32 len);         // 0x58c7

	// Forget cached plots after a GM edits the tables (#reload of the housing data).
	void InvalidateCaches();

	// Anchors (spell effects 437 TeleporttoAnchor / 438 TranslocatetoAnchor, base value = the anchor's
	// item id): the caster's placed anchor of that item, on a plot the caster or the caster's guild
	// owns, is offered to `target` on 0x7bb1; a yes (HandleAnchorAccept) moves them there.
	void CastAnchor(Mob *caster, Client *target, uint32 anchor_item_id);
	void HandleAnchorAccept(Client *c, const unsigned char *body, uint32 len);  // 0x7bb1

	// A click on a guild neighborhood writ (house_neighborhood_writ): true when it was one, handled.
	bool HandleWritClick(Client *c, const EQ::ItemInstance *inst, int16 slot);
}
