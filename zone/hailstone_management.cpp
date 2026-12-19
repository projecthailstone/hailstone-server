#include "zone/hailstone_management.h"

#include "common/eq_packet.h"
#include "common/eqemu_logsys.h"
#include "common/hailstone/server_management.h"
#include "common/hs_control_protocol.h"
#include "common/servertalk.h"
#include "common/timer.h"
#include "zone/client.h"
#include "zone/command.h"
#include "common/seperator.h"
#include "zone/entity.h"
#include "zone/worldserver.h"
#include "zone/zone.h"

#include <cstring>

#include "zone/zone_globals.h"

namespace HsManagement {

namespace {

namespace hm = hs::management;

void Reply(Client *client, hm::Action action, uint32 id, hm::Status status, uint32 revision, std::string_view text)
{
	const auto bytes = hm::EncodeReply(action, id, status, revision, text);
	EQApplicationPacket packet(OP_HailstoneManagement, static_cast<uint32>(bytes.size()));
	memcpy(packet.pBuffer, bytes.data(), bytes.size());
	client->QueuePacket(&packet);
}

} // namespace

void HandleRequest(Client *client, const EQApplicationPacket *app)
{
	if (!client || !app) {
		return;
	}
	// Counted before anything else, a bad request too: a flood is dropped, logged once a window.
	if (!client->HailstoneManagementWindow().Allow(Timer::GetCurrentTime())) {
		if (client->HailstoneManagementWindow().FirstOver()) {
			LogInfo(
				"[{}] sends Server Management requests too fast; the rest of [{}] s are dropped",
				client->GetCleanName(),
				hm::kWindowSeconds
			);
		}
		return;
	}
	hm::Request request;
	switch (hm::ParseRequest(app->pBuffer, app->size, request)) {
		case hm::Parse::Drop:
			LogInfo("[{}] sent a Server Management request of size [{}] that is not one", client->GetCleanName(), app->size);
			return;
		case hm::Parse::Malformed:
			Reply(
				client, request.action, request.id, hm::Status::Invalid, 0,
				request.action == hm::Action::Open ? "Malformed Server Management request." : "Malformed Server Management changes."
			);
			return;
		case hm::Parse::Ok:
			break;
	}
	if (client->Admin() < 1) {
		Reply(client, request.action, request.id, hm::Status::Denied, 0, hm::kDeniedMessage);
		return;
	}
	std::string text_error;
	if (!hm::CheckEditText(request.edits, text_error)) {
		Reply(client, request.action, request.id, hm::Status::Invalid, 0, text_error);
		return;
	}
	if (!worldserver.Connected()) {
		Reply(client, request.action, request.id, hm::Status::Unavailable, 0, "Server Management is unavailable: world is not connected.");
		return;
	}

	const std::string json = hs::control::protocol::Dump(hm::RequestJson(request));
	if (json.size() > kServerHailstoneManagementMaxJson) {
		Reply(client, request.action, request.id, hm::Status::Invalid, 0, "Malformed Server Management changes.");
		return;
	}
	ServerPacket pack(ServerOP_HailstoneManagement, sizeof(ServerHailstoneManagement_Struct) + json.size());
	auto s          = reinterpret_cast<ServerHailstoneManagement_Struct *>(pack.pBuffer);
	s->character_id = client->CharacterID();
	s->account_id   = client->AccountID();
	s->status       = client->Admin();
	strn0cpy(s->character, client->GetName(), sizeof(s->character));
	strn0cpy(s->zone, zone ? zone->GetShortName() : "", sizeof(s->zone));
	s->json_size = static_cast<uint32>(json.size());
	memcpy(pack.pBuffer + sizeof(ServerHailstoneManagement_Struct), json.data(), json.size());
	worldserver.SendPacket(&pack);
}

void HandleWorld(ServerPacket *pack)
{
	if (!pack || pack->size < sizeof(ServerHailstoneManagement_Struct)) {
		return;
	}
	const auto s = reinterpret_cast<const ServerHailstoneManagement_Struct *>(pack->pBuffer);
	if (s->json_size > kServerHailstoneManagementMaxJson || pack->size != sizeof(ServerHailstoneManagement_Struct) + s->json_size) {
		LogWarning("Server Management: an answer from world of size [{}] was dropped", pack->size);
		return;
	}
	Client *client = entity_list.GetClientByCharID(s->character_id);
	if (!client) {
		return; // gone or zoning: the window times out and asks again
	}
	const std::string_view text(reinterpret_cast<const char *>(pack->pBuffer + sizeof(ServerHailstoneManagement_Struct)), s->json_size);
	const auto j = nlohmann::json::parse(text, nullptr, false);
	hm::Reply  reply;
	std::string error;
	if (j.is_discarded() || !hm::ReplyFromJson(j, reply, error)) {
		LogWarning("Server Management: an answer for [{}] from world was dropped: {}", client->GetCleanName(), j.is_discarded() ? "not JSON" : error);
		return;
	}
	Reply(client, reply.action, reply.id, reply.status, reply.revision, reply.text);
}

} // namespace HsManagement


void command_hotpatch(Client* client, const Seperator* sep)
{
	if (!RuleB(Deploy, HotpatchInGame)) {
		client->Message(Chat::Red, "Hotpatch is disabled by Deploy:HotpatchInGame.");
		return;
	}
	if (client->Admin() < RuleI(Deploy, HotpatchMinStatus)) {
		client->Message(Chat::Red, "Hotpatch requires account status %d.", RuleI(Deploy, HotpatchMinStatus));
		return;
	}
	if (!worldserver.Connected() || !client->HailstoneManagementWindow().Allow(Timer::GetCurrentTime())) {
		client->Message(Chat::Red, "Hotpatch unavailable. Check the world link or retry later.");
		return;
	}
	const std::string command = sep->arg[1];
	const bool zones = !strcmp(sep->arg[2], "--zones-only");
	if (command.empty() || command.size() > 64 || (*sep->arg[2] && !zones) || *sep->arg[3]) {
		client->Message(Chat::Red, "Usage: #hotpatch status | <sha> [--zones-only] | pause | resume | rollback | commit");
		return;
	}
	// Only this server-side command emits deploy. The window re-encodes
	// its fixed policy fields and cannot supply this key.
	const auto body = hs::control::protocol::Dump({{"deploy", command}, {"zones_only", zones}});
	ServerPacket pack(ServerOP_HailstoneManagement, sizeof(ServerHailstoneManagement_Struct) + body.size());
	auto* s = reinterpret_cast<ServerHailstoneManagement_Struct*>(pack.pBuffer);
	s->character_id = client->CharacterID();
	s->account_id = client->AccountID();
	s->status = client->Admin();
	strn0cpy(s->character, client->GetName(), sizeof(s->character));
	strn0cpy(s->zone, zone->GetShortName(), sizeof(s->zone));
	s->json_size = static_cast<uint32>(body.size());
	memcpy(pack.pBuffer + sizeof(*s), body.data(), body.size());
	worldserver.SendPacket(&pack);
}
