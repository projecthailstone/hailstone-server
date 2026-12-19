#pragma once

#include "common/types.h"

class Client;
class EQApplicationPacket;

/**
 * Guild banner support for the RoF2 guild window (hailstone-client).
 *
 * Wire layouts follow hailstone-client src/net/guild_banner_packets.cpp. Every request handler sends a reply
 * (the client waits for one), including refusals.
 *
 * Opcode note: OP_GuildBannerKitList is 0x0001 in the client's opcode table and docs
 * (docs/protocol/rof2-packets.md, "Kit list | Z->C | 0x0001"). That value could not be confirmed against any other
 * source; it does not collide with any other RoF2 opcode in utils/patches/patch_RoF2.conf.
 *
 * Not implemented: the in-world banner actor (type-4 interactive spawn + OP_GuildBannerAppearance), kit item
 * consumption, banner expiry, kit category filtering, cross-zone pull-up notices.
 */
namespace GuildBanner {

constexpr uint32 NO_KIT          = 0xffffffffu;
constexpr uint32 KIT_ITEM_TYPE   = 58;   // client kGuildBannerKitItemType
constexpr uint32 MAX_KITS        = 1023; // client kMaxGuildBannerKits
constexpr uint32 MAX_OWNED_KITS  = 32;
constexpr uint32 STATUS_SIZE     = 188;
constexpr uint32 KIT_HEADER_SIZE = 16;
constexpr uint32 KIT_RECORD_SIZE = 137;
// Status modes: 1 is ignored by the client; 2 does not make it ask again (editor closed); anything else does.
constexpr uint32 STATUS_MODE_SETTLED = 2;
constexpr uint32 STATUS_MODE_REFRESH = 0;

bool Enabled();

void HandleOpenWindow(Client* c, const EQApplicationPacket* app);
void HandleKitRequest(Client* c, const EQApplicationPacket* app);
void HandleStatusRequest(Client* c, const EQApplicationPacket* app);
void HandleSave(Client* c, const EQApplicationPacket* app);
void HandlePlant(Client* c, const EQApplicationPacket* app);
void HandleRemove(Client* c, const EQApplicationPacket* app);

} // namespace GuildBanner
