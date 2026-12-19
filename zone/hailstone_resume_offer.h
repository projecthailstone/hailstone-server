#pragma once

// Resume offers and the keepalive in a zone (docs/server/client-resume.md 2, 4.1 kind 1 and 6; slice C5-3). A
// client with capability bit 3 (World:HailstoneResume on at its world login, and still on) gets an offer after
// CompleteConnect, every Zone:ResumeRefreshS, at once when the zone's backup changes (zone hosts; one owner target
// until then) and after an accepted resume (C5-4b calls Send). With each offer its stream's keepalive becomes
// Network:ZoneKeepaliveMS (capped at half the silence), so an idle client hears a datagram well inside the silence it
// waits before resuming. Stock RoF2 clients and Hailstone clients without the bit see nothing new: no offer, the stock
// 9 s keepalive.
//
// The token is signed with resume.key (5.3), read beside hailstorm.json's control.secret_key_file and read again when
// hs-control rotates it (hs::resume::KeyRingFile). Without the file no offer is sent (logged once a minute).
// The pure parts are common/hailstone/resume_offer.h.

#include "common/hailstone/resume_offer.h"
#include "common/types.h"

#include <string>

class Client;

namespace HsResumeOffer {

// CompleteConnect: arms the client's offers and sends the first one (reason zone-in).
void OnConnected(Client* client);

// Client::Process: sends the offer that is due (refresh, a request), if any.
void Tick(Client* client);
void Tick(Client* client, uint64 now_ms);

// Makes an offer due at once for every client of this zone that has offers armed (the backup changed). Returns how
// many were asked.
int ReofferAll(hs::resume::OfferWhy why);

struct Result {
	bool        sent         = false;
	std::string why_not;          // when not sent
	uint32      generation   = 0;
	uint8       key_id       = 0;
	uint32      keepalive_ms = 0; // the stream's keepalive now (0: the stream manager's)
	size_t      bytes        = 0;
};

// Sends an offer now for `why`, if the client may have one: bit 3, World:HailstoneResume on, connected, a real stream
// (not a placeholder), offers armed by CompleteConnect (an Accepted offer arms them), a play session, a resume key and
// a target. A refusal leaves the stream's keepalive alone: a stream once sent an offer keeps the short keepalive for
// its life, also after World:HailstoneResume is turned off, since its client stays armed by the offer it holds. The
// schedule records the outcome.
Result Send(Client* client, hs::resume::OfferWhy why, uint64 now_ms);
Result Send(Client* client, hs::resume::OfferWhy why);

// The zone's resume key ring as of now (read again when hs-control rotates the file; looked at once a second at most);
// null without a usable resume.key. The hello's token check (C5-4a) uses the same ring the offers are signed with.
const hs::resume::KeyRing* KeyRingNow();

// The resume.key path this zone reads (tests point it at their own file; "" restores the default).
void SetKeyFileForTest(const std::string& path);
std::string KeyFile();
// The zone's addresses the owner target is made from (eqemu_config.json's localaddress and address); `set` false
// goes back to the config. Tests only.
void SetAddressesForTest(bool set, const std::string& local_address = "", const std::string& world_address = "");

} // namespace HsResumeOffer
