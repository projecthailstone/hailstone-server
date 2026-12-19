/*	EQEmu: EQEmulator

	Copyright (C) 2001-2026 EQEmu Development Team

	This program is free software; you can redistribute it and/or modify
	it under the terms of the GNU General Public License as published by
	the Free Software Foundation; either version 3 of the License, or
	(at your option) any later version.

	This program is distributed in the hope that it will be useful,
	but WITHOUT ANY WARRANTY; without even the implied warranty of
	MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
	GNU General Public License for more details.

	You should have received a copy of the GNU General Public License
	along with this program. If not, see <http://www.gnu.org/licenses/>.
*/
#include "zone/zone_content_feed.h"

#include "common/content_domains.h"
#include "common/database/content_reads.h"
#include "common/content_feed.h"
#include "common/eqemu_logsys.h"
#include "common/hailstone_protocol.h"
#include "common/servertalk.h"
#include "common/skill_caps.h"
#include "common/timer.h"
#include "common/zone_store.h"
#include "zone/client.h"
#include "zone/entity.h"
#include "zone/worldserver.h"
#include "zone/zone.h"
#include "zone/zone_content_registry.h"
#include "zone/zonedb.h"

#include <cstring>
#include <string>
#include <string_view>
#include <vector>

#include "zone/zone_globals.h"

namespace ZoneContentFeed {

namespace {

// Where the content stands, as world last said.
thread_local uint64 g_set_id  = 0;
thread_local uint32 g_version = 0;
thread_local bool   g_feed_on = false;

constexpr uint32 Bit(uint8 domain) { return hs::content::DomainBit(domain); }

// hs::content::zone::OnDomainChanged's hooks
hs::content::DomainHooks& Hooks()
{
	thread_local static hs::content::DomainHooks hooks; // per zone thread (H5-3b)
	return hooks;
}

// hs::content::zone::OnVersion's hooks
std::vector<std::function<void()>>& VersionHooks()
{
	thread_local static std::vector<std::function<void()>> hooks; // per zone thread (H5-3b)
	return hooks;
}

void SendPacket(Client *client, const char *data, uint32 size)
{
	EQApplicationPacket out(OP_HailstoneContent, reinterpret_cast<const uchar *>(data), size);
	client->QueuePacket(&out);
}

// This process's copy of each changed domain. Strings are not here: the server does not keep them. Spells, items
// and spell server data come with the registry's segments (swapped just before this runs).
void Reload(uint32 domains)
{
	if (domains & Bit(HAILSTONE_CONTENT_DOMAIN_SKILL_CAPS)) {
		SkillCaps::Instance()->ReloadSkillCaps();
	}
	if (domains & Bit(HAILSTONE_CONTENT_DOMAIN_ZONES)) {
		// The zone list only. A running zone keeps its header: reading it again would undo what quests and GMs set
		// in it at runtime, in every zone, for a change to one zone's name.
		ZoneStore::Instance()->LoadZones(content_db);
	}
	if ((domains & Bit(HAILSTONE_CONTENT_DOMAIN_BASE_DATA)) && zone) {
		zone->ReloadBaseData(); // a zone not booted yet loads it when it boots
	}

	// every other domain's owner, after the built-in reloads above (their data may name spells)
	const auto called = Hooks().Run(domains);
	if (called) {
		LogInfo("Content feed: ran [{}] domain hooks", called);
	}
}

void ToWorld(Client *client, std::string_view request)
{
	ServerPacket pack(ServerOP_HailstoneContentRequest, sizeof(ServerHailstoneContentRequest_Struct));
	auto s     = reinterpret_cast<ServerHailstoneContentRequest_Struct *>(pack.pBuffer);
	s->char_id = client->CharacterID();
	s->token   = client->ContentFeedToken();
	memcpy(s->request, request.data(), sizeof(s->request));
	worldserver.SendPacket(&pack);
}

} // namespace

bool On()
{
	return g_feed_on && g_set_id != 0 && g_version != 0;
}

uint32 Version()
{
	return g_version;
}

uint64 SetId()
{
	return g_set_id;
}

void SendNotice(Client *client)
{
	if (!client || !On() || !client->HasHailstoneCap(HAILSTONE_CAP_CONTENT_FEED)) {
		return;
	}

	HailstoneContentHeader h{};
	h.magic  = HAILSTONE_CONTENT_MAGIC;
	h.format = HAILSTONE_CONTENT_FORMAT;
	h.kind   = HAILSTONE_CONTENT_KIND_NOTICE;
	h.set    = g_set_id;
	h.to     = g_version;
	SendPacket(client, reinterpret_cast<const char *>(&h), sizeof(h));
}

bool SendReset(Client *client, uint32 tables)
{
	if (!client || !client->HasHailstoneCap(HAILSTONE_CAP_LIVE_TABLES)) {
		return false;
	}
	const auto packet = hs::content::Feed::Reset(g_set_id, g_version, tables);
	SendPacket(client, packet.data(), static_cast<uint32>(packet.size()));
	return true;
}

void ForwardRequest(Client *client, const EQApplicationPacket *app)
{
	if (!client || !app || !On() || !client->HasHailstoneCap(HAILSTONE_CAP_CONTENT_FEED)) {
		return;
	}
	if (app->size != sizeof(HailstoneContentRequest)) {
		LogInfo("Ignoring a content request of [{}] bytes from [{}]", app->size, client->GetCleanName());
		return;
	}

	const std::string_view request(reinterpret_cast<const char *>(app->pBuffer), app->size);
	switch (client->ContentFeedGate().Offer(request, Timer::GetCurrentTime())) {
		case hs::content::RequestGate::Verdict::Now:
			ToWorld(client, request);
			break;
		case hs::content::RequestGate::Verdict::Later:
			break;
		case hs::content::RequestGate::Verdict::Dropped:
			LogInfo("Dropping a content request from [{}]: it asks for more than it may", client->GetCleanName());
			break;
	}
}

void SendWaitingRequests(Client *client)
{
	if (!client || !client->ContentFeedGate().Waiting()) {
		return;
	}
	std::string request;
	while (client->ContentFeedGate().Next(request, Timer::GetCurrentTime())) {
		if (On()) {
			ToWorld(client, request);
		}
	}
}

void RequestApply(
	Client *gm, uint8 action, const std::string& note, uint32 target_version, uint8 domain, const std::string& key,
	const std::string& only)
{
	if (!gm) {
		return;
	}
	ServerPacket pack(ServerOP_HailstoneContentApply, sizeof(ServerHailstoneContentApply_Struct));
	auto s = reinterpret_cast<ServerHailstoneContentApply_Struct *>(pack.pBuffer);
	strn0cpy(s->gm_name, gm->GetName(), sizeof(s->gm_name));
	strn0cpy(s->note, note.c_str(), sizeof(s->note));
	strn0cpy(s->key, key.c_str(), sizeof(s->key));
	strn0cpy(s->only, only.c_str(), sizeof(s->only));
	s->action         = action;
	s->target_version = target_version;
	s->domain         = domain;
	worldserver.SendPacket(&pack);
}

void HandleVersion(ServerPacket *pack)
{
	if (pack->size < sizeof(ServerHailstoneContentVersion_Struct)) {
		return;
	}
	auto s = reinterpret_cast<const ServerHailstoneContentVersion_Struct *>(pack->pBuffer);

	VersionNotice n;
	n.set_id           = s->set_id;
	n.version          = s->version;
	n.feed_on          = s->feed_on != 0;
	n.domains          = s->domains;
	n.registry_set     = s->registry_set;
	n.registry_version = s->registry_version;
	n.build_hash       = s->build_hash;
	// D5-13 (hot-patch-ops.md 12.7.1): reading content from a replica, hold content_db's reads on the primary until
	// the replica has what this notice is about; the feed's reloads below, or later in the registry, read the change
	hs::db::content_reads::HoldForFeedNotice(content_db, Timer::GetCurrentTime());
	ZoneContentRegistry::Offer(n);
}

uint32 Take(const VersionNotice& n)
{
	const bool known   = g_set_id != 0 && g_version != 0;
	const bool moved   = g_set_id != n.set_id || g_version != n.version;
	uint32     domains = n.domains;

	// World names what an apply changed. When the version moved and it names nothing (world restarted and applied
	// while this zone kept running, or a resend to a zone that missed the message), anything may have changed.
	if (known && moved && domains == 0 && n.version != 0) {
		domains = hs::content::kEveryDomain;
	}

	g_set_id  = n.set_id;
	g_version = n.version;
	g_feed_on = n.feed_on;

	if (domains) {
		LogInfo("Content feed: version [{}], reloading changed domains [{:#x}]", g_version, domains);
		Reload(domains);
	}
	else {
		LogInfo("Content feed: {} at version [{}]", g_feed_on ? "on" : "off", g_version);
	}

	// every notice, the first one (domains 0) too: an owner whose last read was not clean reads again
	for (const auto& hook : VersionHooks()) {
		hook();
	}

	// after this zone's own reload: a client that asks now gets what the zone already plays by
	if (moved && On()) {
		for (const auto& [id, client] : entity_list.GetClientList()) {
			if (client && client->ClientFinishedLoading()) {
				SendNotice(client); // a client still zoning in gets its notice when it is in
			}
		}
	}
	return domains;
}

void HandleReply(ServerPacket *pack)
{
	if (pack->size < sizeof(ServerHailstoneContentReply_Struct)) {
		return;
	}
	auto s = reinterpret_cast<const ServerHailstoneContentReply_Struct *>(pack->pBuffer);
	if (s->length != pack->size - sizeof(ServerHailstoneContentReply_Struct) || s->length < sizeof(HailstoneContentHeader)) {
		return;
	}

	// the client may have left, or come back as a new connection, since it asked
	auto client = entity_list.GetClientByCharID(s->char_id);
	if (!client || client->ContentFeedToken() != s->token || !client->HasHailstoneCap(HAILSTONE_CAP_CONTENT_FEED)) {
		return;
	}
	SendPacket(client, s->payload, s->length);
}

} // namespace ZoneContentFeed

namespace hs::content::zone {

void OnDomainChanged(uint8 domain, std::function<void()> hook)
{
	ZoneContentFeed::Hooks().Add(domain, std::move(hook));
}

void OnVersion(std::function<void()> hook)
{
	if (hook) {
		ZoneContentFeed::VersionHooks().push_back(std::move(hook));
	}
}

} // namespace hs::content::zone
