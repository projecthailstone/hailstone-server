#pragma once

// The in-game Server Management window answered natively (docs/server/hailstone-native.md "Server Management",
// slice N8c; owner's answer 6 in step4-plan.md section 5). Hailstone's window sends 0x143a and takes 0x143b in the
// format hailstone.lua answered (hailstone-client src/net/server_management_packets.h), so the client is unchanged:
//
//   request  {u32 'HSAM'; u16 version 1; u16 action (1 open, 2 save); u32 id}
//            save adds {u32 revision; u16 count; count x {u8 section size; u8 key size; u16 value size; section;
//            key; value}}
//   reply    {u32 'HSAM'; u16 version 1; u16 action; u32 id; u16 status; u32 revision; u16 size; text}
//            text: the whole policy (hailstone.cfg form) when the status is ok, else a short message
//
// On Hailstorm the policy is hs_client_policy, not a file: the zone decodes the request and forwards it through
// world to hs-control (zone/hailstone_management.h, world/world_control_link.cpp, hs-control/ingame.h), which reads
// the table, checks the GM's account status against [management] min_status and the admin account linked to the game
// account (its role), and turns a save into a change set on hs_client_policy that it publishes (owner, admin) or
// submits for review (content developer), with the same rules and audit rows as the GUI. Everything here is pure.

#include "common/hailstone/client_policy.h"
#include "common/json/json.hpp"
#include "common/types.h"

#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace hs::management {

constexpr uint32 kMagic            = 0x4d415348; // "HSAM" on the wire
constexpr uint16 kVersion          = 1;
constexpr size_t kOpenSize         = 12;    // an open is the header alone
constexpr size_t kSaveHeaderSize   = 18;    // header, revision, count
constexpr size_t kReplyHeaderSize  = 20;
constexpr size_t kMaxText          = 16384; // a reply's text, and a save's edits (the client's limits)
constexpr size_t kMaxEdits         = 64;
constexpr size_t kMaxName          = 48;
constexpr size_t kMaxValue         = 8192;
constexpr size_t kMaxMessage       = 240;   // an error text is cut to this
constexpr int    kDefaultMinStatus = 200;   // [management] min_status when the policy does not set it (the script's)

// Requests a client may send in a window, as the script's limiter: twelve in 10 s; the rest are dropped.
constexpr uint32 kMaxRequests   = 12;
constexpr uint32 kWindowSeconds = 10;

enum class Action : uint16 { Open = 1, Save = 2, Draft = 4 };
enum class Status : uint16 { Ok = 0, Denied = 1, Invalid = 2, Conflict = 3, Unavailable = 4, Busy = 5 };

const char*           ActionName(Action a); // "open", "save"
std::optional<Action> ParseAction(std::string_view name);

struct Edit {
	std::string section, name, value; // as sent
	bool operator==(const Edit& o) const { return section == o.section && name == o.name && value == o.value; }
};

struct Request {
	Action            action   = Action::Open;
	uint32            id       = 0;
	uint32            revision = 0; // save: the revision the editor was opened at
	std::vector<Edit> edits;        // save
};

// What the zone does with a request packet:
//   Drop      no answer (wrong magic or version, id 0, an unknown action, more than the limits allow): as the script
//   Malformed answered Invalid (an open with a body, a save whose edits do not parse)
//   Ok        forwarded
enum class Parse { Drop, Malformed, Ok };
Parse ParseRequest(const uint8* data, size_t size, Request& out);

// The bytes of a reply. Non-ok texts are made printable (bytes below 32 and 127 become '?', which the client
// requires) and cut to kMaxMessage; an ok text longer than kMaxText is not sent (Unavailable instead).
std::string EncodeReply(Action action, uint32 id, Status status, uint32 revision, std::string_view text);

// The editor's revision of a policy: FNV-1a 32 over RenderAll, never 0 (the client refuses an ok with revision 0). A
// save names the revision it was opened at; another means the table changed meanwhile (Conflict).
uint32 Revision(const std::vector<hs::policy::Entry>& entries);

// [management] min_status of these entries: kDefaultMinStatus when the key is not set, nullopt (nobody) when its value
// is not a whole number from 1 to 32767 (the script: an unreadable min_status admits no one).
std::optional<int> MinStatus(const std::vector<hs::policy::Entry>& entries);
// The same read from a client form (content domain 6's payload, or "" for none).
std::optional<int> MinStatusOfClientForm(std::string_view client_form);

// A save's edits as policy entries, as the script read them: names lower-cased; only keys the policy knows
// (hs::policy::KeyKind); no key twice; no control character in a value; a value trimmed of blanks, except
// [commands] blocked_message, which is stored in quotes as the script wrote it; each value judged alone
// (hs::policy::Validate). False with `error` (the message the window shows) at the first bad edit.
bool PrepareEdits(const std::vector<Edit>& edits, std::vector<hs::policy::Entry>& out, std::string& error);

// The table with the edits applied (sorted by section and name), and the edits that change something (a new key or
// another value), in edit order.
std::vector<hs::policy::Entry> ApplyEdits(
	const std::vector<hs::policy::Entry>& table,
	const std::vector<hs::policy::Entry>& edits,
	std::vector<hs::policy::Entry>&       changed
);

// The admin account linked to the sender's game account (hs_admin_accounts.game_account_id) and what its role may do
// with change sets (hs-control/auth/roles.h).
bool ReplaceOnce(std::string& value, const std::string& before, const std::string& after, bool substring);

struct Linked {
	bool        found   = false; // an enabled admin account is linked
	uint32      id      = 0;
	std::string name;
	std::string role;
	bool        read    = false; // content.read
	bool        edit    = false; // changes.edit and changes.submit
	bool        publish = false; // changes.publish
	bool        approve = false; // changes.approve (the change set rules judge it apart from publish, as the GUI does)
	bool quests_edit = false;
};

enum class Route {
	Denied,  // answered Denied with `message`
	Read,    // an open
	Submit,  // a save made a change set submitted for review (content developer)
	Publish, // a save made a change set and published it (owner, admin)
};
// A changed key's row now against the row the window's revision was checked on (nullopt: no row): a save drafts a
// key only when they are the same, else it is a Conflict (another publish came between the check and the draft).
bool SameAsSeen(const std::optional<std::string>& seen_value, const std::optional<std::string>& now_value);

// A save's sections, names and values are well-formed UTF-8. The zone refuses one that is not (Invalid, with the
// script's "Invalid or duplicate setting: [section]" in `error`) before the request is put into JSON, which would
// replace the bytes and so store a changed value; PrepareEdits checks it again.
bool CheckEditText(const std::vector<Edit>& edits, std::string& error);

// Who may do what (owner's answer 6 and 33): an account status of at least 1 and at least min_status (GM status,
// checked on the server), then a linked admin account whose role reads (open) or edits (save); a role that edits
// but may not publish submits. `message` is set for Denied.
Route Authorize(Action action, int status, std::optional<int> min_status, const Linked& linked, std::string& message);

constexpr const char* kDeniedMessage    = "Server Management access denied.";
constexpr const char* kNotLinkedMessage = "Server Management access denied: no admin account is linked to this game account.";
constexpr const char* kConflictMessage  = "The server configuration changed. Reload before saving.";
constexpr const char* kBusyMessage      = "The server policy is being published. Try again.";
constexpr const char* kUnavailableMessage = "Server Management is unavailable: hs-control is not connected.";
// A content developer's save: answered Conflict, so the window asks for a reload (the live policy is unchanged
// until an admin or owner approves the change set) and the draft cannot be sent twice by accident.
std::string SubmittedMessage(uint64 changeset);

// ---- The messages between zone, world and hs-control (JSON in ServerOP_HailstoneManagement and the hs-control
// envelope, op "ingame.policy") ----

// {"action": "open"|"save", "id": N, "revision": N, "edits": [{"section", "name", "value"}]}
nlohmann::json RequestJson(const Request& r);
bool           RequestFromJson(const nlohmann::json& j, Request& out, std::string& error);

struct Reply {
	Action      action   = Action::Open;
	uint32      id       = 0;
	Status      status   = Status::Unavailable;
	uint32      revision = 0;
	std::string text;
};
// {"action", "id", "status": N, "revision": N, "text"}
nlohmann::json ReplyJson(const Reply& r);
bool           ReplyFromJson(const nlohmann::json& j, Reply& out, std::string& error);

// World's view of whether the hs-control on its link answers ingame.policy. An hs-control built before N8c drops the
// request without a word; world learns that from a request that timed out on a connection that never answered one,
// and from then on answers Unavailable at once (kOldControlMessage) instead of letting every window wait out its
// 10 s. Any answer, and a new connection, clear it.
class ControlAnswers {
public:
	void Connected() { answered_ = false; silent_ = false; }
	void Answered() { answered_ = true; silent_ = false; }
	// A request timed out; true the first time it marks this connection silent (log it once).
	bool TimedOut()
	{
		if (answered_ || silent_) {
			return false;
		}
		silent_ = true;
		return true;
	}
	bool Silent() const { return silent_; }

private:
	bool answered_ = false;
	bool silent_   = false;
};
constexpr const char* kOldControlMessage =
	"Server Management is unavailable: hs-control does not answer it (is it older than world?).";

// Requests counted in a fixed window, as hs::settings::RequestWindow with this window's limit.
class RequestWindow {
public:
	bool Allow(uint32 now_ms);
	bool FirstOver() const { return count_ == kMaxRequests + 1; }

private:
	bool   started_  = false;
	uint32 start_ms_ = 0;
	uint32 count_    = 0;
};

} // namespace hs::management
