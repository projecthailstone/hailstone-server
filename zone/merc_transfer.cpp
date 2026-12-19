/*
	Mercenary ownership transfer and the shroud upgrade prompt for the RoF2 client.

	Transfer (RoF2 Merc_RequestSetOwner @0x564f20, Merc_HandleTransferRequest @0x565320,
	Merc_HandleTransferResult @0x565560; Hailstone src/game/mercenary.cpp merc_request_set_owner,
	src/net/mercenary_support_packets.cpp decode_merc_offer / encode_merc_offer_reply):
	  1. The owner's client sends 0x5df8 {own spawn id, target spawn id, 5 zero dwords}.
	  2. The server checks the transfer and forwards 0x5df8 to the recipient: the same 28 bytes,
	     {owner spawn id, recipient spawn id, coins, alternate currency, 8 unknown bytes, result}.
	  3. The recipient's client answers 0x4333, the offer with +0x18 = 0 (yes), 1 (no), or 4 when it
	     already has an offer open (it answers that one itself, without asking).
	  4. The server tells the owner with 0x4333 {.., +4 the recipient's spawn id, .., +0x18 result}.
	The result codes are RoF2's (the jump table at 0x565718 and its strings):
	  0 transferred, 1 denied, 2 not in your group, 3 recipient has the maximum number, 4 transfer
	  pending, 5 recipient does not meet the requirements, 6 membership level, 7 both parties must be
	  in fast regeneration mode, 8 cannot transfer.
	Every message is worded for the owner ("Your mercenary has been transferred to %s!"), so results
	go to the owner only; the recipient sees its mercenary list refreshed.

	Shroud upgrade (RoF2 Merc_HandleShroudUpgradePrompt @0x5662f0, Merc_FormatShroudUpgradePrompt
	@0x565740): 0x69ca, 120 bytes {u32 coins in gold, u32 alternate currency amount, u32 level from,
	u32 level to, u32 answer, char[100] text}; the client's prompt is "<text>\n(Your mercenary is a
	lower level than your unshrouded form. You may pay to upgrade your mercenary, dismiss the
	mercenary, or cancel and stay shrouded. ...)". The answer is 0x6e9f, the prompt with +0x10 = 0
	(Upgrade) or 1 (Dismiss); cancelling sends nothing. What starts the prompt (leaving a shroud) is
	not in this file: SendMercUpgradePrompt is for the shroud code and for quests.
*/
#include "common/eq_packet_structs.h"
#include "common/repositories/mercs_repository.h"
#include "common/rulesys.h"
#include "common/strings.h"
#include "zone/client.h"
#include "zone/entity.h"
#include "zone/groups.h"
#include "zone/merc.h"
#include "zone/zone.h"
#include "zone/zone_state_systems.h"
#include "zone/zonedb.h"

#include <cstring>
#include <map>
#include <memory>

#include "zone/zone_globals.h"

namespace {

constexpr uint32 kTransferSize      = 28;  // 0x5df8 and 0x4333
constexpr uint32 kTransferResultAt  = 0x18;
constexpr uint32 kUpgradeSize       = 0x78; // 0x69ca and 0x6e9f
constexpr uint32 kUpgradeAnswerAt   = 0x10;
constexpr uint32 kUpgradeTextAt     = 0x14;
// The client's offer dialog closes after 10 s (Merc_HandleTransferRequest) and the upgrade prompt's
// after 40 s (Hailstone game_connection_merc.cpp); a little grace on top for the trip back.
constexpr uint32 kTransferTimeoutMS = 15000;
constexpr uint32 kUpgradeTimeoutMS  = 60000;

enum MercTransferResult : uint32 {
	TransferDone         = 0,
	TransferDenied       = 1,
	TransferNotGrouped   = 2,
	TransferMaxMercs     = 3,
	TransferPending      = 4,
	TransferRequirements = 5,
	TransferMembership   = 6, // EQEmu has no membership levels: never sent
	TransferNotResting   = 7,
	TransferFailed       = 8,
};

// Open offers by the recipient's character id. Spawn ids are this zone's, so this is per zone.
struct PendingTransfer {
	uint32 owner_character_id;
	uint32 owner_entity_id;
	uint32 recipient_entity_id;
	uint32 merc_id;
	uint32 expires;
};
thread_local std::map<uint32, PendingTransfer> s_pending_transfers;

// Open upgrade prompts by character id: the first 16 bytes as sent (the answer must echo them).
struct PendingUpgrade {
	uint8  head[kUpgradeAnswerAt];
	uint32 alt_currency_id;
	uint32 merc_id;
	uint32 expires;
};
thread_local std::map<uint32, PendingUpgrade> s_pending_upgrades;

void ExpirePending()
{
	const uint32 now = Timer::GetCurrentTime();
	std::erase_if(s_pending_transfers, [now](const auto &p) { return now >= p.second.expires; });
	std::erase_if(s_pending_upgrades, [now](const auto &p) { return now >= p.second.expires; });
}

// 0x4333 to the owner. Merc_HandleTransferResult reads the target's spawn id at +4 and the result
// at +0x18 (Hailstone game_connection_merc.cpp:171 also accepts it with the sender at +0).
void SendTransferResult(Client *owner, uint32 recipient_entity_id, uint32 result)
{
	if (!owner) {
		return;
	}
	auto outapp = std::make_unique<EQApplicationPacket>(OP_MercenaryTransferResult, kTransferSize);
	memset(outapp->pBuffer, 0, kTransferSize);
	const uint32 owner_id = owner->GetID();
	memcpy(outapp->pBuffer, &owner_id, sizeof(owner_id));
	memcpy(outapp->pBuffer + 4, &recipient_entity_id, sizeof(recipient_entity_id));
	memcpy(outapp->pBuffer + kTransferResultAt, &result, sizeof(result));
	owner->QueuePacket(outapp.get());
}

void FillMercInfo(MercInfo &m, const MercsRepository::Mercs &e)
{
	m = MercInfo();
	strn0cpy(m.merc_name, e.Name.c_str(), sizeof(m.merc_name));
	m.mercid             = e.MercID;
	m.slot               = e.Slot;
	m.MercTemplateID     = e.TemplateID;
	m.SuspendedTime      = e.SuspendedTime;
	m.IsSuspended        = e.IsSuspended;
	m.MercTimerRemaining = e.TimerRemaining;
	m.Gender             = e.Gender;
	m.MercSize           = e.MercSize;
	m.State              = MERC_STATE_SUSPENDED;
	m.Stance             = e.StanceID;
	m.hp                 = e.HP;
	m.mana               = e.Mana;
	m.endurance          = e.Endurance;
	m.face               = e.Face;
	m.luclinHairStyle    = e.LuclinHairStyle;
	m.luclinHairColor    = e.LuclinHairColor;
	m.luclinEyeColor     = e.LuclinEyeColor;
	m.luclinEyeColor2    = e.LuclinEyeColor2;
	m.luclinBeardColor   = e.LuclinBeardColor;
	m.luclinBeard        = e.LuclinBeard;
	m.drakkinHeritage    = e.DrakkinHeritage;
	m.drakkinTattoo      = e.DrakkinTattoo;
	m.drakkinDetails     = e.DrakkinDetails;
}

bool TransferEnabled()
{
	return RuleB(Mercs, AllowMercs) && RuleB(Mercs, AllowOwnershipTransfer);
}

} // namespace

// The checks before an offer and again before the move. 0 when the transfer may go ahead.
static uint32 CheckMercTransfer(Client *owner, Client *recipient, bool resting_owner, bool resting_recipient)
{
	if (!owner || !recipient || owner == recipient || !TransferEnabled()) {
		return TransferFailed;
	}
	if (recipient->IsDead() || owner->IsDead()) {
		return TransferFailed;
	}
	if (owner->GetMercInfo().mercid == 0) {
		return TransferFailed;
	}
	Group *group = owner->GetGroup();
	if (!group || !group->IsGroupMember(recipient)) {
		return TransferNotGrouped;
	}
	const int range = RuleI(Mercs, OwnershipTransferRange);
	if (range > 0 && DistanceSquared(owner->GetPosition(), recipient->GetPosition()) > static_cast<float>(range) * range) {
		return TransferFailed;
	}
	if (!resting_owner || !resting_recipient) {
		return TransferNotResting;
	}
	auto tmpl = zone->merc_templates.find(owner->GetMercInfo().MercTemplateID);
	if (tmpl == zone->merc_templates.end() ||
		static_cast<uint32>(recipient->ClientVersion()) < tmpl->second.ClientVersion) {
		return TransferRequirements;
	}
	if (recipient->GetFirstFreeMercSlot() < 0) {
		return TransferMaxMercs;
	}
	return TransferDone;
}

// "Fast regeneration mode": out of combat with the rest timer run out (the timer the client shows).
// Sitting is not required: RoF2's strings speak of the mode, not of resting.
#define MERC_TRANSFER_RESTING(c) ((c)->GetAggroCount() == 0 && (c)->rest_timer.Check(false))

// Hailstone src/game/mercenary.cpp:413 merc_request_set_owner: {own spawn id, target spawn id, 5 zero
// dwords}, 28 bytes, sent from the Manage window's Set Owner button with a player targeted.
void Client::Handle_OP_MercenaryTransfer(const EQApplicationPacket *app)
{
	if (app->size != kTransferSize) {
		LogDebug("Size mismatch in OP_MercenaryTransfer expected [{}] got [{}]", kTransferSize, app->size);
		return;
	}
	ExpirePending();

	uint32 sender_id    = 0;
	uint32 recipient_id = 0;
	memcpy(&sender_id, app->pBuffer, sizeof(sender_id));
	memcpy(&recipient_id, app->pBuffer + 4, sizeof(recipient_id));

	if (sender_id != GetID()) {
		LogMercenaries("Transfer request from [{}] names spawn [{}] as the owner, ignored", GetName(), sender_id);
		return;
	}

	// A new request replaces this owner's earlier offer.
	std::erase_if(s_pending_transfers, [this](const auto &p) { return p.second.owner_character_id == CharacterID(); });

	Client *recipient = entity_list.GetClientByID(static_cast<uint16>(recipient_id));
	if (!recipient || recipient == this || recipient_id > 0xFFFF) {
		SendTransferResult(this, recipient_id, TransferFailed);
		return;
	}

	uint32 result = CheckMercTransfer(this, recipient, MERC_TRANSFER_RESTING(this), MERC_TRANSFER_RESTING(recipient));
	if (result == TransferDone) {
		auto it = s_pending_transfers.find(recipient->CharacterID());
		if (it != s_pending_transfers.end()) {
			result = TransferPending;
		}
	}
	if (result != TransferDone) {
		LogMercenaries("Transfer from [{}] to [{}] refused, result [{}]", GetName(), recipient->GetName(), result);
		SendTransferResult(this, recipient->GetID(), result);
		return;
	}

	s_pending_transfers[recipient->CharacterID()] = PendingTransfer{
		.owner_character_id  = CharacterID(),
		.owner_entity_id     = GetID(),
		.recipient_entity_id = recipient->GetID(),
		.merc_id             = GetMercInfo().mercid,
		.expires             = Timer::GetCurrentTime() + kTransferTimeoutMS,
	};

	// The offer: Hailstone mercenary_support_packets.cpp:19 decode_merc_offer {sender, recipient, coins,
	// alternate, 8 bytes, result}. A transfer costs nothing here, so both costs are 0.
	auto outapp = std::make_unique<EQApplicationPacket>(OP_MercenaryTransfer, kTransferSize);
	memset(outapp->pBuffer, 0, kTransferSize);
	const uint32 owner_id = GetID();
	const uint32 to_id    = recipient->GetID();
	memcpy(outapp->pBuffer, &owner_id, sizeof(owner_id));
	memcpy(outapp->pBuffer + 4, &to_id, sizeof(to_id));
	recipient->QueuePacket(outapp.get());

	LogMercenaries("Transfer of mercenary [{}] offered by [{}] to [{}]", GetMercInfo().mercid, GetName(), recipient->GetName());
}

// Hailstone mercenary_support_packets.cpp:48 encode_merc_offer_reply: the offer with +0x18 = 0 (yes) or
// 1 (no); RoF2 also answers 4 by itself when an offer is already open (Merc_HandleTransferRequest).
void Client::Handle_OP_MercenaryTransferResult(const EQApplicationPacket *app)
{
	if (app->size != kTransferSize) {
		LogDebug("Size mismatch in OP_MercenaryTransferResult expected [{}] got [{}]", kTransferSize, app->size);
		return;
	}
	ExpirePending();

	uint32 sender_id    = 0;
	uint32 recipient_id = 0;
	uint32 answer       = 0;
	memcpy(&sender_id, app->pBuffer, sizeof(sender_id));
	memcpy(&recipient_id, app->pBuffer + 4, sizeof(recipient_id));
	memcpy(&answer, app->pBuffer + kTransferResultAt, sizeof(answer));

	auto it = s_pending_transfers.find(CharacterID());
	if (it == s_pending_transfers.end()) {
		LogMercenaries("Transfer answer from [{}] with no open offer, ignored", GetName());
		return;
	}
	const PendingTransfer pending = it->second;
	if (recipient_id != GetID() || recipient_id != pending.recipient_entity_id || sender_id != pending.owner_entity_id) {
		// An answer to an older offer (RoF2 answers 4 with the second offer's bytes); keep the open one.
		LogMercenaries("Transfer answer from [{}] names [{}] -> [{}], not the open offer", GetName(), sender_id, recipient_id);
		return;
	}
	s_pending_transfers.erase(it);

	Client *owner = entity_list.GetClientByCharID(pending.owner_character_id);
	if (!owner || owner->GetID() != pending.owner_entity_id) {
		return;
	}

	if (answer == TransferDenied || answer == TransferPending) {
		SendTransferResult(owner, GetID(), answer);
		return;
	}
	if (answer != TransferDone) {
		SendTransferResult(owner, GetID(), TransferFailed);
		return;
	}

	uint32 result = CheckMercTransfer(owner, this, MERC_TRANSFER_RESTING(owner), MERC_TRANSFER_RESTING(this));
	if (result == TransferDone && owner->GetMercInfo().mercid != pending.merc_id) {
		result = TransferFailed; // the owner switched or dismissed meanwhile
	}
	if (result == TransferDone && !owner->TransferMercTo(this)) {
		result = TransferFailed;
	}
	SendTransferResult(owner, GetID(), result);
}

#undef MERC_TRANSFER_RESTING

bool Client::TransferMercTo(Client *recipient)
{
	if (!recipient || recipient == this) {
		return false;
	}
	const uint32 merc_id = GetMercInfo().mercid;
	const int    slot    = recipient->GetFirstFreeMercSlot();
	if (!merc_id || slot < 0) {
		return false;
	}
	auto row = MercsRepository::FindOne(database, merc_id);
	if (row.MercID != merc_id || row.OwnerCharacterID != CharacterID()) {
		LogMercenaries("TransferMercTo: mercenary [{}] is not [{}]'s in the database", merc_id, GetName());
		return false;
	}

	// The owner's side: save a spawned mercenary as it is, then forget it as a dismissal does.
	if (Merc *merc = GetMerc()) {
		GetMercInfo().MercTimerRemaining = GetMercTimer()->GetRemainingTime();
		GetMercInfo().Stance             = merc->GetStance();
		merc->Save();
		merc->Depop();
	}
	GetMercTimer()->Disable();
	SetMerc(nullptr);
	GetMercInfo() = MercInfo();

	row = MercsRepository::FindOne(database, merc_id); // as just saved
	if (row.MercID != merc_id) {
		return false;
	}
	row.OwnerCharacterID = recipient->CharacterID();
	row.Slot             = static_cast<uint8>(slot);
	row.IsSuspended      = 1;
	row.SuspendedTime    = 0;
	if (!MercsRepository::UpdateOne(database, row)) {
		LogMercenaries("TransferMercTo: database update failed for mercenary [{}]", merc_id);
		return false;
	}

	// The owner's client: OP_MercenaryDismiss (Merc_HandleDismiss @0x567c00, no payload) clears its
	// mercenary, then the list without it.
	auto dismiss = std::make_unique<EQApplicationPacket>(OP_MercenaryDismiss, 0);
	QueuePacket(dismiss.get());
	if (GetNumberOfMercenaries() > 0) {
		SendMercPersonalInfo();
	} else {
		SendClearMercInfo();
	}

	// The recipient's side: the mercenary arrives suspended in a free slot. It becomes the current
	// one only when the recipient has none.
	FillMercInfo(recipient->GetMercInfo(static_cast<uint8>(slot)), row);
	if (recipient->GetMercInfo().mercid == 0) {
		recipient->SetMercSlot(static_cast<uint8>(slot));
		recipient->SendMercTimer(nullptr);
	}
	recipient->SendMercPersonalInfo();

	LogMercenaries("Mercenary [{}] transferred from [{}] to [{}] slot [{}]", merc_id, GetName(), recipient->GetName(), slot);
	return true;
}

// RoF2 Merc_HandleShroudUpgradePrompt @0x5662f0; Hailstone mercenary_support_packets.cpp:34
// decode_merc_upgrade {coins, alternate, current level, new level}, 120 bytes.
bool Client::SendMercUpgradePrompt(uint32 coins, uint32 alt_amount, uint32 alt_currency_id, uint32 from_level,
	uint32 to_level, const std::string &text)
{
	if (!RuleB(Mercs, AllowMercs) || GetMercInfo().mercid == 0) {
		return false;
	}
	ExpirePending();

	auto outapp = std::make_unique<EQApplicationPacket>(OP_MercenaryUpgradePrompt, kUpgradeSize);
	memset(outapp->pBuffer, 0, kUpgradeSize);
	const uint32 head[4] = { coins, alt_amount, from_level, to_level };
	memcpy(outapp->pBuffer, head, sizeof(head));
	strn0cpy(reinterpret_cast<char *>(outapp->pBuffer + kUpgradeTextAt), text.c_str(), kUpgradeSize - kUpgradeTextAt);

	PendingUpgrade pending{};
	memcpy(pending.head, outapp->pBuffer, sizeof(pending.head));
	pending.alt_currency_id = alt_currency_id;
	pending.merc_id         = GetMercInfo().mercid;
	pending.expires         = Timer::GetCurrentTime() + kUpgradeTimeoutMS;
	s_pending_upgrades[CharacterID()] = pending;

	QueuePacket(outapp.get());
	return true;
}

// Hailstone mercenary_support_packets.cpp:57 encode_merc_upgrade_reply: the prompt with +0x10 = 0
// (Upgrade) or 1 (Dismiss).
void Client::Handle_OP_MercenaryUpgradeReply(const EQApplicationPacket *app)
{
	if (app->size != kUpgradeSize) {
		LogDebug("Size mismatch in OP_MercenaryUpgradeReply expected [{}] got [{}]", kUpgradeSize, app->size);
		return;
	}
	ExpirePending();

	auto it = s_pending_upgrades.find(CharacterID());
	if (it == s_pending_upgrades.end()) {
		LogMercenaries("Upgrade answer from [{}] with no open prompt, ignored", GetName());
		return;
	}
	const PendingUpgrade pending = it->second;
	s_pending_upgrades.erase(it);

	if (memcmp(pending.head, app->pBuffer, sizeof(pending.head)) != 0 || GetMercInfo().mercid != pending.merc_id) {
		LogMercenaries("Upgrade answer from [{}] does not match the prompt, ignored", GetName());
		return;
	}

	uint32 answer = 0;
	memcpy(&answer, app->pBuffer + kUpgradeAnswerAt, sizeof(answer));
	uint32 head[4];
	memcpy(head, pending.head, sizeof(head));
	const uint32 coins = head[0];
	const uint32 alt   = head[1];

	if (answer == 1) {
		auto dismiss = std::make_unique<EQApplicationPacket>(OP_MercenaryDismiss, 0);
		QueuePacket(dismiss.get());
		DismissMerc(GetMercInfo().mercid);
		LogMercenaries("Upgrade prompt: [{}] dismissed mercenary [{}]", GetName(), pending.merc_id);
		return;
	}
	if (answer != 0) {
		return;
	}

	// Coins first, else the alternate currency, as the prompt offers them ("... plat and gold or ...").
	const uint64 copper = static_cast<uint64>(coins) * 100;
	if (coins > 0 && HasMoney(copper)) {
		TakeMoneyFromPP(copper, true);
	} else if (alt > 0 && pending.alt_currency_id && GetAlternateCurrencyValue(pending.alt_currency_id) >= alt) {
		RemoveAlternateCurrencyValue(pending.alt_currency_id, alt);
	} else if (coins > 0 || alt > 0) {
		Message(Chat::Red, "You cannot afford to upgrade your mercenary.");
		return;
	}
	UpdateMercLevel();
	LogMercenaries("Upgrade prompt: [{}] upgraded mercenary [{}] ([{}] gold, [{}] alternate)", GetName(), pending.merc_id, coins, alt);
}

// Zone state (docs/server/zone-state.md 2.5, slice S5-10): open transfer offers and upgrade prompts. Their
// deadlines are carried as remaining ms. The entity ids are the players' (a move keeps them); a player who is here
// under another id now gets that id.
namespace hs::zone_state {

void GatherMercTransfers(SystemsState &out)
{
	const uint32 now = Timer::GetCurrentTime();
	for (const auto &[recipient, t] : s_pending_transfers) {
		MercTransferRecord r;
		r.owner_character_id  = t.owner_character_id;
		r.owner_entity_id     = t.owner_entity_id;
		r.recipient_entity_id = t.recipient_entity_id;
		r.merc_id             = t.merc_id;
		r.remaining_ms        = RemainingMs(t.expires, now);
		out.merc_transfers[recipient] = r;
	}
	for (const auto &[cid, u] : s_pending_upgrades) {
		MercUpgradeRecord r;
		std::memcpy(r.head.data(), u.head, r.head.size());
		r.alt_currency_id = u.alt_currency_id;
		r.merc_id         = u.merc_id;
		r.remaining_ms    = RemainingMs(u.expires, now);
		out.merc_upgrades[cid] = r;
	}
}

void ApplyMercTransfers(const SystemsState &in, Notes &)
{
	static_assert(sizeof(PendingUpgrade::head) == kMercUpgradeHeadSize);
	const uint32 now = Timer::GetCurrentTime();
	s_pending_transfers.clear();
	for (const auto &[recipient, r] : in.merc_transfers) {
		PendingTransfer t{};
		t.owner_character_id  = r.owner_character_id;
		t.owner_entity_id     = r.owner_entity_id;
		t.recipient_entity_id = r.recipient_entity_id;
		t.merc_id             = r.merc_id;
		t.expires             = DeadlineFromRemaining(r.remaining_ms, now);
		if (Client *c = entity_list.GetClientByCharID(r.owner_character_id)) {
			t.owner_entity_id = c->GetID();
		}
		if (Client *c = entity_list.GetClientByCharID(recipient)) {
			t.recipient_entity_id = c->GetID();
		}
		s_pending_transfers[recipient] = t;
	}
	s_pending_upgrades.clear();
	for (const auto &[cid, r] : in.merc_upgrades) {
		PendingUpgrade u{};
		std::memcpy(u.head, r.head.data(), r.head.size());
		u.alt_currency_id = r.alt_currency_id;
		u.merc_id         = r.merc_id;
		u.expires         = DeadlineFromRemaining(r.remaining_ms, now);
		s_pending_upgrades[cid] = u;
	}
}

} // namespace hs::zone_state
