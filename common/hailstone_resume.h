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
#pragma once

// Client resume on the wire (docs/server/client-resume.md sections 3-5, slice C5-1): the numbers, the packets of
// OP_HailstoneResume (0x1443, zone to client) and OP_HailstoneResumeRequest (0x1445, client to zone), and the 96-byte
// resume token. All fields little-endian and packed. Every packet starts with an 8-byte header; a reader ignores
// bytes past the fields it knows, so later formats append. An unknown format or kind is ignored by the client and
// refused with reason 8 by the server.
//
// Only a client that negotiated HAILSTONE_CAP_RESUME (common/hailstone_protocol.h, bit 3; world offers it when
// World:HailstoneResume is on) is ever sent one of these. The code that encodes, decodes, signs and checks them is
// common/hailstone/resume.h.

#include "common/types.h"

#include <cstddef>

constexpr uint32 HAILSTONE_RESUME_MAGIC         = 0x53525348; // "HSRS" on the wire: OP_HailstoneResume
constexpr uint32 HAILSTONE_RESUME_REQUEST_MAGIC = 0x51525348; // "HSRQ": OP_HailstoneResumeRequest (and the hello)
constexpr uint32 HAILSTONE_RESUME_TOKEN_MAGIC   = 0x54525348; // "HSRT": the token
constexpr uint16 HAILSTONE_RESUME_FORMAT        = 1;          // the packets' format
constexpr uint8  HAILSTONE_RESUME_TOKEN_FORMAT  = 1;

// OP_HailstoneResume kinds (section 4.1).
constexpr uint16 HAILSTONE_RESUME_KIND_OFFER        = 1;
constexpr uint16 HAILSTONE_RESUME_KIND_MOVE         = 2;
constexpr uint16 HAILSTONE_RESUME_KIND_ACCEPTED     = 3;
constexpr uint16 HAILSTONE_RESUME_KIND_REFUSED      = 4;
constexpr uint16 HAILSTONE_RESUME_KIND_RESYNC_BEGIN = 5;
constexpr uint16 HAILSTONE_RESUME_KIND_RESYNC_END   = 6;

// OP_HailstoneResumeRequest kinds (section 4.2).
constexpr uint16 HAILSTONE_RESUME_REQUEST_HELLO  = 1;
constexpr uint16 HAILSTONE_RESUME_REQUEST_FENCE  = 2;
constexpr uint16 HAILSTONE_RESUME_REQUEST_RESYNC = 3;

// A target's role.
constexpr uint8 HAILSTONE_RESUME_ROLE_OWNER  = 1; // the host running the zone now
constexpr uint8 HAILSTONE_RESUME_ROLE_BACKUP = 2;
constexpr uint8 HAILSTONE_RESUME_HOST_MAX    = 63; // a target's host, 1-63 bytes, no NUL
constexpr uint8 HAILSTONE_RESUME_TARGETS_MAX = 2;

// Refusal reasons (kind 4).
constexpr uint16 HAILSTONE_RESUME_REFUSED_BAD_TOKEN      = 1; // signature, key or format
constexpr uint16 HAILSTONE_RESUME_REFUSED_EXPIRED        = 2;
constexpr uint16 HAILSTONE_RESUME_REFUSED_NOT_OWNER      = 3;
constexpr uint16 HAILSTONE_RESUME_REFUSED_LOADING        = 4;
constexpr uint16 HAILSTONE_RESUME_REFUSED_NOT_HERE       = 5;
constexpr uint16 HAILSTONE_RESUME_REFUSED_SUPERSEDED     = 6;
constexpr uint16 HAILSTONE_RESUME_REFUSED_RATE_LIMITED   = 7;
constexpr uint16 HAILSTONE_RESUME_REFUSED_UNKNOWN_FORMAT = 8;

// Accepted flags (kind 3).
constexpr uint32 HAILSTONE_RESUME_ACCEPTED_FAILOVER  = 1u << 0;
constexpr uint32 HAILSTONE_RESUME_ACCEPTED_FRESH     = 1u << 1;
constexpr uint32 HAILSTONE_RESUME_ACCEPTED_PLACED    = 1u << 2;
constexpr uint32 HAILSTONE_RESUME_ACCEPTED_SAME_HOST = 1u << 3;

// Move flags (kind 2).
constexpr uint32 HAILSTONE_RESUME_MOVE_HOT_PATCH   = 1u << 0;
constexpr uint32 HAILSTONE_RESUME_MOVE_REBALANCE   = 1u << 1;
constexpr uint32 HAILSTONE_RESUME_MOVE_MAINTENANCE = 1u << 2;

// Resync scope bits (kind 5).
constexpr uint32 HAILSTONE_RESYNC_SCOPE_SPAWNS     = 1u << 0;
constexpr uint32 HAILSTONE_RESYNC_SCOPE_DOORS      = 1u << 1;
constexpr uint32 HAILSTONE_RESYNC_SCOPE_OBJECTS    = 1u << 2;
constexpr uint32 HAILSTONE_RESYNC_SCOPE_VITALS     = 1u << 3;
constexpr uint32 HAILSTONE_RESYNC_SCOPE_INVENTORY  = 1u << 4;
constexpr uint32 HAILSTONE_RESYNC_SCOPE_TIME       = 1u << 5;
constexpr uint32 HAILSTONE_RESYNC_SCOPE_XTARGET    = 1u << 6;
// Bits 7-9 (client-resume.md 10.1, slice C5-2): the stream lost what it was sent (a reconnect, a failover), so the
// group and raid window, the task journal and the pet window are sent again too.
constexpr uint32 HAILSTONE_RESYNC_SCOPE_GROUP      = 1u << 7;
constexpr uint32 HAILSTONE_RESYNC_SCOPE_TASKS      = 1u << 8;
constexpr uint32 HAILSTONE_RESYNC_SCOPE_PET        = 1u << 9;
constexpr uint32 HAILSTONE_RESYNC_SCOPE_ALL        = (1u << 10) - 1;

// Resync reasons (kind 5).
constexpr uint32 HAILSTONE_RESYNC_REASON_MOVE       = 1;
constexpr uint32 HAILSTONE_RESYNC_REASON_FAILOVER   = 2;
constexpr uint32 HAILSTONE_RESYNC_REASON_RECONNECT  = 3;
constexpr uint32 HAILSTONE_RESYNC_REASON_AFK        = 4;
constexpr uint32 HAILSTONE_RESYNC_REASON_CLIENT     = 5;
constexpr uint32 HAILSTONE_RESYNC_REASON_GM         = 6;

// Hello flags (request kind 1): why the client says hello.
constexpr uint32 HAILSTONE_RESUME_HELLO_MOVE           = 1u << 0;
constexpr uint32 HAILSTONE_RESUME_HELLO_SILENCE        = 1u << 1;
constexpr uint32 HAILSTONE_RESUME_HELLO_OUT_OF_SESSION = 1u << 2;
constexpr uint32 HAILSTONE_RESUME_HELLO_SOCKET_ERROR   = 1u << 3;

// Client-asked resync reasons (request kind 3).
constexpr uint32 HAILSTONE_RESUME_ASK_MINIMIZED     = 1;
constexpr uint32 HAILSTONE_RESUME_ASK_STALLED       = 2;
constexpr uint32 HAILSTONE_RESUME_ASK_INCONSISTENT  = 3;

// When a client asks (client-resume.md 11, CR5; the client mirrors these, hs::resume::ResyncAskFor decides): the
// window came back after being minimized at least this long, or one frame took at least this long (the machine slept,
// a debugger). The server answers whatever reason it is given; these only say when the client sends one.
constexpr uint64 HAILSTONE_RESUME_ASK_MINIMIZED_MS  = 5 * 60 * 1000;
constexpr uint64 HAILSTONE_RESUME_ASK_STALL_MS      = 10 * 1000;

// Token flags.
constexpr uint16 HAILSTONE_RESUME_TOKEN_FOR_MOVE = 1u << 0;

constexpr size_t HAILSTONE_RESUME_TOKEN_SIZE   = 96;
constexpr size_t HAILSTONE_RESUME_TOKEN_SIGNED = 64; // the MAC covers bytes 0-63
constexpr size_t HAILSTONE_RESUME_OFFER_MAX    = 250;
constexpr size_t HAILSTONE_RESUME_MOVE_MAX     = 250;
constexpr size_t HAILSTONE_RESUME_REFUSED_MAX  = 83;

#pragma pack(push, 1)

struct HailstoneResumeHeader {
/*000*/	uint32	magic;   // HAILSTONE_RESUME_MAGIC or HAILSTONE_RESUME_REQUEST_MAGIC
/*004*/	uint16	format;  // HAILSTONE_RESUME_FORMAT
/*006*/	uint16	kind;
/*008*/
};
static_assert(sizeof(HailstoneResumeHeader) == 8);

// A target, 4 + host_len bytes: the host follows, a name or an IPv4/IPv6 literal, no NUL.
struct HailstoneResumeTargetHead {
/*000*/	uint8	role;      // HAILSTONE_RESUME_ROLE_*
/*001*/	uint8	host_len;  // 1-63
/*002*/	uint16	port;
/*004*/
};
static_assert(sizeof(HailstoneResumeTargetHead) == 4);

// The token (section 5.1). Opaque to the client: it stores it and sends it back.
struct HailstoneResumeToken {
/*000*/	uint32	magic;         // HAILSTONE_RESUME_TOKEN_MAGIC
/*004*/	uint8	format;        // HAILSTONE_RESUME_TOKEN_FORMAT
/*005*/	uint8	key_id;        // which resume key signed it
/*006*/	uint16	flags;         // HAILSTONE_RESUME_TOKEN_*
/*008*/	uint64	session;       // world's play-session id (hailstone_session)
/*016*/	uint32	character_id;
/*020*/	uint32	account_id;
/*024*/	uint32	zone_id;
/*028*/	uint16	instance_id;
/*030*/	uint16	entity_id;     // the player's spawn id
/*032*/	uint32	generation;    // counts up per issued token for this character in this session
/*036*/	uint32	issued_at;     // unix seconds
/*040*/	uint32	expires_at;    // issued + Zone:ResumeTokenLifetimeS
/*044*/	uint32	caps;          // the Hailstone caps world granted
/*048*/	uint16	protocol;      // the client's Hailstone protocol
/*050*/	uint16	reserved1;
/*052*/	uint32	issuer;        // the host id that issued it (logs)
/*056*/	uint64	reserved2;     // 0
/*064*/	uint8	mac[32];       // HMAC-SHA256 over bytes 0-63
/*096*/
};
static_assert(sizeof(HailstoneResumeToken) == HAILSTONE_RESUME_TOKEN_SIZE);

// Kind 1, offer: these 116 bytes, then target_count targets (owner first). At most 250 bytes.
struct HailstoneResumeOffer {
/*000*/	HailstoneResumeHeader	header;
/*008*/	uint32	flags;         // 0
/*012*/	uint16	silence_ms;    // Zone:ResumeSilenceMS
/*014*/	uint16	window_s;      // the resume window (Zone:ClientLinkdeadMS / 1000)
/*016*/	uint16	refresh_s;     // Zone:ResumeRefreshS
/*018*/	uint8	target_count;  // 1 or 2
/*019*/	uint8	reserved;
/*020*/	uint8	token[96];
/*116*/
};
static_assert(sizeof(HailstoneResumeOffer) == 116);

// Kind 2, move: these 116 bytes, then target_count targets (the target first). At most 250 bytes.
struct HailstoneResumeMove {
/*000*/	HailstoneResumeHeader	header;
/*008*/	uint32	move_id;
/*012*/	uint32	flags;         // HAILSTONE_RESUME_MOVE_*
/*016*/	uint16	deadline_s;    // ZoneState:ResumeWaitSeconds
/*018*/	uint8	target_count;
/*019*/	uint8	reserved;
/*020*/	uint8	token[96];
/*116*/
};
static_assert(sizeof(HailstoneResumeMove) == 116);

// Kind 3, accepted.
struct HailstoneResumeAccepted {
/*000*/	HailstoneResumeHeader	header;
/*008*/	uint32	flags;         // HAILSTONE_RESUME_ACCEPTED_*
/*012*/	uint32	player_id;     // the own spawn id
/*016*/	uint32	resync_id;     // the resync that follows at once
/*020*/	uint32	reserved;
/*024*/
};
static_assert(sizeof(HailstoneResumeAccepted) == 24);

// Kind 4, refused: these 16 bytes, then a target when has_target. At most 83 bytes.
struct HailstoneResumeRefused {
/*000*/	HailstoneResumeHeader	header;
/*008*/	uint16	reason;        // HAILSTONE_RESUME_REFUSED_*
/*010*/	uint16	retry_ms;      // for 3, 4, 7; 0 = do not retry this host
/*012*/	uint8	has_target;    // 1: the owner's endpoint follows (reason 3)
/*013*/	uint8	reserved[3];
/*016*/
};
static_assert(sizeof(HailstoneResumeRefused) == 16);

// Kind 5, resync begin.
struct HailstoneResumeResyncBegin {
/*000*/	HailstoneResumeHeader	header;
/*008*/	uint32	resync_id;
/*012*/	uint32	scope;         // HAILSTONE_RESYNC_SCOPE_*
/*016*/	uint32	reason;        // HAILSTONE_RESYNC_REASON_*
/*020*/	uint32	spawn_count;   // a hint for progress
/*024*/
};
static_assert(sizeof(HailstoneResumeResyncBegin) == 24);

// Kind 6, resync end.
struct HailstoneResumeResyncEnd {
/*000*/	HailstoneResumeHeader	header;
/*008*/	uint32	resync_id;
/*012*/	uint32	spawns_sent;
/*016*/	uint32	id_hash;       // FNV-1a of the sorted spawn ids alive for this client at the end
/*020*/
};
static_assert(sizeof(HailstoneResumeResyncEnd) == 20);

// Request kind 1, hello: exactly 136 bytes, the first application packet on a new session.
struct HailstoneResumeHello {
/*000*/	HailstoneResumeHeader	header;  // HAILSTONE_RESUME_REQUEST_MAGIC
/*008*/	uint32	flags;         // HAILSTONE_RESUME_HELLO_*
/*012*/	uint16	attempt;
/*014*/	uint16	reserved;
/*016*/	uint32	move_id;       // from the move, else 0
/*020*/	float	x;
/*024*/	float	y;
/*028*/	float	z;
/*032*/	float	heading;
/*036*/	uint32	target_id;
/*040*/	uint8	token[96];
/*136*/
};
static_assert(sizeof(HailstoneResumeHello) == 136);

// Request kind 2, fence: on the old session after a move; nothing else follows on it.
struct HailstoneResumeFence {
/*000*/	HailstoneResumeHeader	header;
/*008*/	uint32	move_id;
/*012*/
};
static_assert(sizeof(HailstoneResumeFence) == 12);

// Request kind 3, resync request.
struct HailstoneResumeResyncRequest {
/*000*/	HailstoneResumeHeader	header;
/*008*/	uint32	reason;        // HAILSTONE_RESUME_ASK_*
/*012*/
};
static_assert(sizeof(HailstoneResumeResyncRequest) == 12);

#pragma pack(pop)

static_assert(sizeof(HailstoneResumeOffer) + HAILSTONE_RESUME_TARGETS_MAX * (sizeof(HailstoneResumeTargetHead) + HAILSTONE_RESUME_HOST_MAX) == HAILSTONE_RESUME_OFFER_MAX);
static_assert(sizeof(HailstoneResumeMove) + HAILSTONE_RESUME_TARGETS_MAX * (sizeof(HailstoneResumeTargetHead) + HAILSTONE_RESUME_HOST_MAX) == HAILSTONE_RESUME_MOVE_MAX);
static_assert(sizeof(HailstoneResumeRefused) + sizeof(HailstoneResumeTargetHead) + HAILSTONE_RESUME_HOST_MAX == HAILSTONE_RESUME_REFUSED_MAX);
