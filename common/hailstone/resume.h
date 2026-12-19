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

// Client resume, the code (docs/server/client-resume.md, slice C5-1): the play-session id world draws per login,
// encoding and decoding the packets of common/hailstone_resume.h, the resume keys in resume.key, and signing and
// checking the token.
//
// resume.key (section 5.3) sits beside hs-control's secret.key, mode 0600. hs-control makes it at first start and
// rotates it (`hsctl resume rotate`, POST resume/rotate, or when the current key is 7 days old): a new current key,
// the old current becomes the previous one. A token signed with a key that is neither is refused (reason 1); the
// 120 s token lifetime makes rotation harmless. The file is text:
//
//   # comment lines
//   format 1
//   current <id 1-255> <created, unix seconds> <64 hex digits>
//   previous <id> <created> <64 hex digits>          (absent until the first rotation)

#include "common/hailstone_resume.h"
#include "common/types.h"

#include <array>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace hs::resume {

// --- the play session (section 5.2) ---

// A random, non-zero 64-bit id (libsodium randombytes_buf). World draws one when a character enters the world from
// character select and keeps it across zoning; it is the token's `session` and the online lease's session_id.
uint64 NewSessionId();

// World's choice of a login's session (5.2; world/client.cpp TakeHailstoneSession). `kept_session` and
// `kept_character` are what the account's client-list entry holds (0 and 0 when none). The kept session is reused only
// on a zoning login for the same character (non-zero); every other case draws a new one with `draw`, and `store` says
// world must then put it in the client-list entry. `how` is the log's word.
struct SessionDecision {
	uint64      session = 0;
	bool        kept    = false;
	bool        store   = false;
	const char* how     = "new";
};
SessionDecision DecideSession(
	bool is_zoning, uint64 kept_session, uint32 kept_character, uint32 character_id, uint64 (*draw)() = &NewSessionId
);

// --- packets (section 4) ---

struct Target {
	uint8       role = HAILSTONE_RESUME_ROLE_OWNER;
	uint16      port = 0;
	std::string host; // 1-63 bytes, no NUL
};

bool ValidTarget(const Target& t);

// The encoders fill the header (magic, format, kind) and the target count; an empty result means invalid input (no
// target or more than two for offer and move, a bad target).
std::vector<uint8> EncodeOffer(const HailstoneResumeOffer& fields, const std::vector<Target>& targets);
std::vector<uint8> EncodeMove(const HailstoneResumeMove& fields, const std::vector<Target>& targets);
std::vector<uint8> EncodeAccepted(const HailstoneResumeAccepted& fields);
std::vector<uint8> EncodeRefused(const HailstoneResumeRefused& fields, const std::optional<Target>& target);
std::vector<uint8> EncodeResyncBegin(const HailstoneResumeResyncBegin& fields);
std::vector<uint8> EncodeResyncEnd(const HailstoneResumeResyncEnd& fields);
std::vector<uint8> EncodeHello(const HailstoneResumeHello& fields);
std::vector<uint8> EncodeFence(const HailstoneResumeFence& fields);
std::vector<uint8> EncodeResyncRequest(const HailstoneResumeResyncRequest& fields);

struct Offer {
	HailstoneResumeOffer fields{};
	std::vector<Target>  targets;
};
struct Move {
	HailstoneResumeMove fields{};
	std::vector<Target> targets;
};
struct Refused {
	HailstoneResumeRefused fields{};
	std::optional<Target>  target;
};

// The decoders check magic, format and kind and the sizes; nullopt otherwise. Bytes past the known fields are
// ignored, except for the hello, which is exactly 136 bytes (the stream identifier keys on the length).
std::optional<Offer>                        DecodeOffer(const uint8* data, size_t size);
std::optional<Move>                         DecodeMove(const uint8* data, size_t size);
std::optional<HailstoneResumeAccepted>      DecodeAccepted(const uint8* data, size_t size);
std::optional<Refused>                      DecodeRefused(const uint8* data, size_t size);
std::optional<HailstoneResumeResyncBegin>   DecodeResyncBegin(const uint8* data, size_t size);
std::optional<HailstoneResumeResyncEnd>     DecodeResyncEnd(const uint8* data, size_t size);
std::optional<HailstoneResumeHello>         DecodeHello(const uint8* data, size_t size);
std::optional<HailstoneResumeFence>         DecodeFence(const uint8* data, size_t size);
std::optional<HailstoneResumeResyncRequest> DecodeResyncRequest(const uint8* data, size_t size);

// An OP_HailstoneResumeRequest as the zone first sees it: not ours (too short, another magic, or a hello that is not
// format 1 at exactly 136 bytes: drop it, no answer, 5.4 step 1), a format or kind it does not know on a fence, a
// resync request or an unknown kind (answer reason 8, section 4), or one of the three kinds.
enum class RequestClass { NotOurs, Unknown, Hello, Fence, ResyncRequest };
RequestClass ClassifyRequest(const uint8* data, size_t size);

// FNV-1a 32 over the ids sorted ascending, each as 4 little-endian bytes (resync end's id_hash).
uint32 SpawnIdHash(std::vector<uint32> ids);

// --- keys (section 5.3) ---

constexpr uint32 kKeyRotateSeconds = 7 * 24 * 3600; // a current key this old is rotated

struct Key {
	uint8                  id      = 0; // 1-255; 0 = none
	uint32                 created = 0; // unix seconds
	std::array<uint8, 32>  bytes{};
};

struct KeyRing {
	std::optional<Key> current;
	std::optional<Key> previous;

	// The current or the previous key with this id; null for any other (and for id 0).
	const Key* Find(uint8 id) const;
};

// The file's text, and back. Parse is strict: a ring without a current key, a bad line, an id 0, a previous key with
// the current's id, or a format other than 1 is an error.
std::string FormatKeyRing(const KeyRing& ring);
bool        ParseKeyRing(std::string_view text, KeyRing& ring, std::string& error);

// A new random current key; the old current becomes the previous; the old previous is dropped. Its id is the old
// current's + 1, wrapping 255 to 1 (1 for a ring without a current key).
KeyRing Rotated(const KeyRing& ring, uint32 now);
bool    RotationDue(const KeyRing& ring, uint32 now, uint32 max_age = kKeyRotateSeconds);

// resume.key's path: beside hs-control's secret key file (hailstorm.json control.secret_key_file, default
// "hs-control/secret.key", so "hs-control/resume.key"); relative paths stay relative (to the server folder).
std::string KeyFileBeside(const std::string& secret_key_file);

// Reads the file. `missing` is set when it does not exist (and false is returned).
bool LoadKeyRing(const std::string& path, KeyRing& ring, std::string& error, bool* missing = nullptr);
// Writes the file whole: a temporary file of mode 0600 beside it, renamed over it (readers never see half a file).
bool SaveKeyRing(const std::string& path, const KeyRing& ring, std::string& error);
// Reads the file, or makes it (a first key, parent folders made) when it does not exist; `created` says which.
bool LoadOrCreateKeyRing(const std::string& path, uint32 now, KeyRing& ring, std::string& error, bool* created = nullptr);

// The ring a zone holds: loaded from the file, and read again when the file's modification time, size or inode
// changed (hs-control's rotation renames a new file into place). Slice C5-3 calls Refresh before it signs an offer.
class KeyRingFile {
public:
	explicit KeyRingFile(std::string path) : m_path(std::move(path)) {}

	// Reads the file when it changed since the last read (or was never read). True when the ring it holds is usable
	// (it has a current key); a failed read keeps the ring read before.
	bool Refresh(std::string* error = nullptr);
	const KeyRing&     Ring() const { return m_ring; }
	const std::string& Path() const { return m_path; }

private:
	std::string m_path;
	KeyRing     m_ring;
	long long   m_mtime = -1;
	long long   m_size  = -1;
	long long   m_inode = -1;
};

// --- the token (section 5) ---

enum class TokenStatus : uint8 { Ok, BadSize, BadMagic, BadFormat, UnknownKey, BadMac, Expired };

// Sets magic, format and key_id and the MAC over bytes 0-63.
void SignToken(HailstoneResumeToken& token, const Key& key);

// Fills issued_at, expires_at (now + lifetime) and signs with the ring's current key. False when the ring has none.
bool IssueToken(HailstoneResumeToken& token, const KeyRing& ring, uint32 now, uint32 lifetime_s);

// The checks of section 5.4 step 3 (magic, format, key, MAC; constant time) and the expiry of step 4: expired when
// now is past expires_at. `out` gets the token only when its MAC verified (Ok or Expired); for every other status it
// is left untouched, so nothing unverified (a forged character_id) can reach a limiter or a lookup.
TokenStatus VerifyToken(
	const uint8* bytes, size_t size, const KeyRing& ring, uint32 now, HailstoneResumeToken* out = nullptr
);

// The refusal reason a token status answers with: 0 for Ok, 2 for Expired, 1 for the rest.
uint16 RefusalFor(TokenStatus status);

const char* TokenStatusName(TokenStatus status);

} // namespace hs::resume
