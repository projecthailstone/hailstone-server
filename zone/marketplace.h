/*
	The RoF2 marketplace window (the in-game store), sold for an alternate currency.

	Ported from The Second Calling community release (GPL-3), zone/marketplace.cpp, reduced to the stock
	RoF2 window's own feed: the catalog, the rows' states, the wallet, a purchase and its result, and the
	window's item preview. Left out: the fork's own store window and its opcodes (0x1415-0x1417), the
	platinum exchange, the card game, event listings, the ToB cash shop and anything paid in real money.

	Wire layouts follow the Hailstone client's docs/protocol/rof2-packets.md "Marketplace".
*/
#pragma once

#include "common/types.h"

class Client;

namespace Marketplace {

// Rule Marketplace:MarketplaceEnabled and a RoF2 client.
bool EnabledFor(Client *c);

// 0x5148 arrives while the client is still connecting; it is answered once the alternate currencies
// are loaded (OnCurrenciesLoaded).
void ParkItemsRequest(Client *c);
void OnCurrenciesLoaded(Client *c);

void HandleRequestItems(Client *c);
void HandleReady(Client *c);
void HandlePurchase(Client *c, const uint8 *data, uint32 size);

} // namespace Marketplace
