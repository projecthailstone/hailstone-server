#pragma once

// The Find window's quest NPCs, zone side (docs/server/hailstone-native.md section 3): the answer to
// OP_HsQuestNpcsRequest (0x1436), which hailstone.lua gave before by grepping quest files on disk. The zone lists
// its NPC types (the spawn tables for this zone and version, and the NPCs alive), finds each one's own quest script
// where QuestParserCollection::GetQIByNPCQuest looks (no default scripts), and takes its handlers from the quest
// store's quest_scripts.handlers (hs::quests::ScriptStore::HandlersOf), or from the file when quests load from disk,
// ORed with the published quest data the script names (quest_scripts.data_name joined with hs_quest_published's
// has_trade and has_say, docs/server/quest-data.md 10, slice Q10), so a quest.data stub is listed.
// The pure parts (merge, cap, bytes, the candidate paths) are common/hailstone/quest_npcs.h.
//
// The list is built on the first request and kept for the zone process. It is dropped when the quest store reloads
// (#reloadquests), when the zone takes a new content version and when it swaps in new quest data; the zone then
// builds it again within a second and sends the new 0x1437 to every client that asked this zone-in, if it changed.

class Client;
class EQApplicationPacket;

namespace HsQuestNpcs {

// Registers the content version hooks. Once, at zone process start.
void Init();

// The request: counted against the client's window, checked, answered from the list (built when needed). Nothing
// is sent while rule Zone:HailstoneQuestNpcs is off.
void HandleRequest(Client *c, const EQApplicationPacket *app);

// The list may have changed: rebuilt at the next Process(), or at the next request when nobody asked.
void MarkStale();

// From Zone::Process: a rebuild waiting after MarkStale(), and the push of a changed list.
void Process();

} // namespace HsQuestNpcs
