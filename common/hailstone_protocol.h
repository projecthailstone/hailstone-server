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

// The Hailstone protocol handshake. Hailstone is the only client this server speaks to; a stock RoF2 client is
// turned away at character select.
//
// Client -> world, inside OP_SendLoginInfo (LoginInfo, 464 bytes), at offset 128: a HailstoneClientHello. The bytes
// before it (64-127) stay free for a stock EQEmu server's World:CustomFilesKey string, which Hailstone also sends.
//
// World -> client, OP_HailstoneHandshake (0x143f), right after the login is accepted and before the character list:
// a HailstoneServerHello. A reader ignores bytes past the fields it knows, so later versions append.
//
// A protocol change bumps HAILSTONE_PROTOCOL_VERSION. A client older than HAILSTONE_MIN_CLIENT_PROTOCOL is told to
// update. A feature either side may lack is a capability bit, not a version bump.

#include "common/types.h"

#include <cstddef>

constexpr uint32 HAILSTONE_HANDSHAKE_MAGIC     = 0x4b485348; // "HSHK" on the wire
constexpr uint16 HAILSTONE_PROTOCOL_VERSION    = 1;
constexpr uint16 HAILSTONE_MIN_CLIENT_PROTOCOL = 1;
constexpr size_t HAILSTONE_CLIENT_HELLO_OFFSET = 128;        // in LoginInfo

// Capability bits; a bit is added with the feature that needs it. A bit means the same thing in both directions.
constexpr uint32 HAILSTONE_CAP_CONTENT_FEED  = 1u << 0; // the content feed (docs/server/content-feed.md)
// The policy from the feed (domain 6) and OP_HailstoneSession instead of the 0x1432 answer (hailstone-native.md, N8c).
// World offers it exactly when it offers the feed: the policy travels in the feed.
constexpr uint32 HAILSTONE_CAP_POLICY        = 1u << 1;
constexpr uint32 HAILSTONE_CAP_LIVE_TABLES   = 1u << 2; // tables reset live: OP_HailstoneContent kind 5 (content-registry.md 10)
// Client resume (docs/server/client-resume.md, slice C5-1): offers, resume tokens and resyncs on the zone stream
// (common/hailstone_resume.h). World offers it when World:HailstoneResume is on.
constexpr uint32 HAILSTONE_CAP_RESUME        = 1u << 3;
// Character-select messages (docs/server/hailstone-native.md section 7, slice W5-4n): the client shows
// OP_HailstoneSelectMessage (0x1446) at character select. Every Hailstorm world offers it.
constexpr uint32 HAILSTONE_CAP_SELECT_MESSAGE = 1u << 4;
constexpr uint32 HAILSTONE_CLIENT_CAPS_KNOWN = HAILSTONE_CAP_CONTENT_FEED | HAILSTONE_CAP_POLICY | HAILSTONE_CAP_LIVE_TABLES | HAILSTONE_CAP_RESUME |
	HAILSTONE_CAP_SELECT_MESSAGE;
// bits every Hailstorm world sets; the feed's and resume's bits follow rules (world/client.cpp, HailstoneServerCaps)
constexpr uint32 HAILSTONE_SERVER_CAPS       = HAILSTONE_CAP_LIVE_TABLES | HAILSTONE_CAP_SELECT_MESSAGE;
// bits used only on the world stream at character select: never counted in hs-control's caps.held, so a hot patch
// to a release without one (a rollback, hot-patch-ops.md 7.6) is not refused for them (common/hailstone/caps.h Held)
constexpr uint32 HAILSTONE_CAPS_SELECT_ONLY  = HAILSTONE_CAP_SELECT_MESSAGE;

// OP_HailstoneSelectMessage (0x1446, world to client, world stream), only to a client that negotiated
// HAILSTONE_CAP_SELECT_MESSAGE: a HailstoneSelectMessageHeader, then text_length bytes of UTF-8 text (no NUL). Sent
// just before the stock refusal (OP_ZoneUnavail) of an OP_EnterWorld; the client shows the text at character select.
// Built in common/hailstone/select_message.h.
constexpr uint32 HAILSTONE_SELECT_MESSAGE_MAGIC    = 0x4d535348; // "HSSM" on the wire
constexpr uint16 HAILSTONE_SELECT_MESSAGE_FORMAT   = 1;
constexpr uint16 HAILSTONE_SELECT_MESSAGE_MAX_TEXT = 480;        // bytes of text, at most
// flags: an OP_ZoneUnavail follows on the same stream for the same refusal; show this in place of its popup
constexpr uint16 HAILSTONE_SELECT_MESSAGE_REPLACES_NEXT = 1u << 0;
// reasons; new ones are appended, and a client shows the text for one it does not know
constexpr uint16 HAILSTONE_SELECT_REASON_OTHER        = 0;
constexpr uint16 HAILSTONE_SELECT_REASON_STILL_ONLINE = 1; // the character's online lease is held elsewhere (W5-4b)

// The content feed's packets (docs/server/content-feed.md), on the world stream and the zone stream alike:
// OP_HailstoneContentRequest (0x1440, client to server) and OP_HailstoneContent (0x1441, server to client).
constexpr uint32 HAILSTONE_CONTENT_REQUEST_MAGIC = 0x51435348; // "HSCQ" on the wire
constexpr uint32 HAILSTONE_CONTENT_MAGIC         = 0x46435348; // "HSCF"
constexpr uint32 HAILSTONE_CONTENT_BODY_MAGIC    = 0x42435348; // "HSCB"
constexpr uint16 HAILSTONE_CONTENT_FORMAT        = 1;
constexpr uint32 HAILSTONE_CONTENT_PIECE_SIZE    = 32768;      // bytes in a piece, except the last
constexpr uint32 HAILSTONE_CONTENT_MAX_PIECES    = 16;         // pieces one request may ask for
constexpr uint32 HAILSTONE_CONTENT_MAX_RAW       = 128u * 1024 * 1024; // an inflated transfer; a client refuses more
constexpr uint32 HAILSTONE_CONTENT_MAX_PAYLOAD   = 60000;      // one row's payload
constexpr uint32 HAILSTONE_CONTENT_MAX_SPELL_ID  = 45000;      // the client's spell table limit

constexpr uint16 HAILSTONE_CONTENT_KIND_PIECE   = 1; // part of a transfer
constexpr uint16 HAILSTONE_CONTENT_KIND_NOTICE  = 2; // "the content is now `set` at version `to`"
constexpr uint16 HAILSTONE_CONTENT_KIND_RESTART = 3; // the transfer asked for is gone, or the set differs
constexpr uint16 HAILSTONE_CONTENT_KIND_CURRENT = 4; // the client is already at `to`
// Only to a client with HAILSTONE_CAP_LIVE_TABLES, on the zone stream: the header (`set` and `to` the server's, the
// other fields 0), then a u32 of HAILSTONE_CONTENT_RESET_* bits. The client clears those tables (for AAs the table of
// abilities, not the owned list) and takes the packets that follow, which send them again in full.
constexpr uint16 HAILSTONE_CONTENT_KIND_RESET   = 5;

constexpr uint32 HAILSTONE_CONTENT_RESET_AA = 1u << 0; // the AA table (OP_SendAATable rows)

constexpr uint8 HAILSTONE_CONTENT_DOMAIN_STRINGS    = 1; // db_str
constexpr uint8 HAILSTONE_CONTENT_DOMAIN_SPELLS     = 2; // spells_new
constexpr uint8 HAILSTONE_CONTENT_DOMAIN_BASE_DATA  = 3; // base_data
constexpr uint8 HAILSTONE_CONTENT_DOMAIN_SKILL_CAPS = 4; // skill_caps
constexpr uint8 HAILSTONE_CONTENT_DOMAIN_ZONES      = 5; // zone (version 0 rows)
constexpr uint8 HAILSTONE_CONTENT_DOMAIN_POLICY         = 6; // hs_client_policy, the client's form
constexpr uint8 HAILSTONE_CONTENT_DOMAIN_KIT_CATEGORIES = 7; // hs_fellowship_kit_categories
// 8-15 are free for fed domains; 16-31 are the server's own and never sent (common/content_feed.h)

constexpr uint8 HAILSTONE_CONTENT_OP_UPSERT = 1;
constexpr uint8 HAILSTONE_CONTENT_OP_DELETE = 2;

// The server's settings for the client (docs/server/hailstone-native.md section 4), on the zone stream:
// OP_HailstoneSettingsRequest (0x1432, client to zone) {u32 magic; u16 version 1}, answered with
// OP_HailstoneSettings (0x1433, zone to client), a HailstoneSettingsReply. Built in common/hailstone/settings.h.
constexpr uint32 HAILSTONE_SETTINGS_MAGIC   = 0x50534d4e; // "NMSP" on the wire
constexpr uint16 HAILSTONE_SETTINGS_VERSION = 1;

constexpr uint32 HAILSTONE_SETTINGS_MANAGEMENT    = 1u << 1; // Server Management offered (status at least [management] min_status)
constexpr uint32 HAILSTONE_SETTINGS_STATUS        = 1u << 2; // account_status is present
constexpr uint32 HAILSTONE_SETTINGS_GROUP_VITALS  = 1u << 3; // group and pet vitals (0x143c) are answered

// OP_HailstoneSession (0x1442, world or zone to client), to clients with HAILSTONE_CAP_POLICY in place of the 0x1433
// answer (hailstone-native.md section 4, slice N8c): a HailstoneSession. Sent after the handshake, at zone-in, and when
// the account status or the flags change; the client keeps the status for the session. Built in
// common/hailstone/settings.h.
constexpr uint32 HAILSTONE_SESSION_MAGIC  = 0x53535348; // "HSSS" on the wire
constexpr uint16 HAILSTONE_SESSION_FORMAT = 1;

#pragma pack(push, 1)

struct HailstoneClientHello {
/*000*/	uint32	magic;            // HAILSTONE_HANDSHAKE_MAGIC
/*004*/	uint16	protocol;         // the client's HAILSTONE_PROTOCOL_VERSION
/*006*/	uint16	reserved;
/*008*/	uint32	caps;             // client capability bits
/*012*/	uint32	content_version;  // the content the client has (0 = none known yet)
/*016*/	char	build[32];        // the client's build, NUL-terminated ("0.9.0-beta (f6a07d7)"), for logs
/*048*/
};
static_assert(sizeof(HailstoneClientHello) == 48);

struct HailstoneServerHello {
/*000*/	uint32	magic;                // HAILSTONE_HANDSHAKE_MAGIC
/*004*/	uint16	protocol;             // HAILSTONE_PROTOCOL_VERSION
/*006*/	uint16	min_client_protocol;  // HAILSTONE_MIN_CLIENT_PROTOCOL
/*008*/	uint32	caps;                 // HAILSTONE_SERVER_CAPS, and HAILSTONE_CAP_CONTENT_FEED when the feed is on
/*012*/	uint32	content_version;      // the content feed's version (0 = no feed)
/*016*/	uint32	reserved;
/*020*/	uint64	content_set_id;       // the content set the version counts in
/*028*/
};
static_assert(sizeof(HailstoneServerHello) == 28);

struct HailstoneSelectMessageHeader {
/*000*/	uint32	magic;        // HAILSTONE_SELECT_MESSAGE_MAGIC
/*004*/	uint16	format;       // HAILSTONE_SELECT_MESSAGE_FORMAT
/*006*/	uint16	reason;       // HAILSTONE_SELECT_REASON_*
/*008*/	uint16	flags;        // HAILSTONE_SELECT_MESSAGE_REPLACES_NEXT
/*010*/	uint16	text_length;  // bytes of UTF-8 text after the header
/*012*/
};
static_assert(sizeof(HailstoneSelectMessageHeader) == 12);

struct HailstoneContentRequest {
/*000*/	uint32	magic;         // HAILSTONE_CONTENT_REQUEST_MAGIC
/*004*/	uint16	format;        // HAILSTONE_CONTENT_FORMAT
/*006*/	uint16	flags;
/*008*/	uint64	have_set;      // the set id of the client's cache, 0 if none
/*016*/	uint32	have_version;  // the version the client holds; 0 if none or the set differs
/*020*/	uint32	want_version;  // 0 on the first request of a transfer, then the `to` of the transfer being fetched
/*024*/	uint32	first_piece;
/*028*/	uint32	piece_count;   // 1 to HAILSTONE_CONTENT_MAX_PIECES
/*032*/	uint32	reserved;
/*036*/
};
static_assert(sizeof(HailstoneContentRequest) == 36);

struct HailstoneContentHeader {
/*000*/	uint32	magic;       // HAILSTONE_CONTENT_MAGIC
/*004*/	uint16	format;      // HAILSTONE_CONTENT_FORMAT
/*006*/	uint16	kind;        // HAILSTONE_CONTENT_KIND_*
/*008*/	uint64	set;         // the server's content set id
/*016*/	uint32	from;        // the version this transfer starts from
/*020*/	uint32	to;          // the version it reaches
/*024*/	uint32	piece;       // this piece's index
/*028*/	uint32	pieces;      // pieces in the transfer
/*032*/	uint32	total_size;  // bytes of the compressed transfer
/*036*/	uint32	raw_size;    // bytes after inflating
/*040*/	                     // the piece's bytes (kind 1 only)
};
static_assert(sizeof(HailstoneContentHeader) == 40);

// The head of an inflated transfer; `count` records follow (u8 domain, u8 op, u16 key_len, key, u32 payload_len,
// payload), sorted by domain.
struct HailstoneContentBodyHeader {
/*000*/	uint32	magic;     // HAILSTONE_CONTENT_BODY_MAGIC
/*004*/	uint16	format;    // HAILSTONE_CONTENT_FORMAT
/*006*/	uint16	reserved;
/*008*/	uint64	set;
/*016*/	uint32	from;
/*020*/	uint32	to;
/*024*/	uint32	count;
/*028*/
};
static_assert(sizeof(HailstoneContentBodyHeader) == 28);

struct HailstoneSettingsReply {
/*000*/	uint32	magic;           // HAILSTONE_SETTINGS_MAGIC
/*004*/	uint16	version;         // HAILSTONE_SETTINGS_VERSION
/*006*/	uint32	flags;           // HAILSTONE_SETTINGS_*
/*010*/	uint16	account_status;  // with HAILSTONE_SETTINGS_STATUS: the account status, 0 to 32767
/*012*/
};
static_assert(sizeof(HailstoneSettingsReply) == 12);

struct HailstoneSession {
/*000*/	uint32	magic;           // HAILSTONE_SESSION_MAGIC
/*004*/	uint16	format;          // HAILSTONE_SESSION_FORMAT
/*006*/	uint16	reserved1;       // 0
/*008*/	uint32	flags;           // HAILSTONE_SETTINGS_*
/*012*/	uint16	account_status;  // with HAILSTONE_SETTINGS_STATUS: the account status, 0 to 32767
/*014*/	uint16	reserved2;       // 0
/*016*/
};
static_assert(sizeof(HailstoneSession) == 16);

#pragma pack(pop)
