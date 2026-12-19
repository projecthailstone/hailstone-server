#include "common/hailstone/server_management.h"

#include "fmt/format.h"

#include <algorithm>
#include <cstring>
#include <map>
#include <set>

namespace hs::management {

namespace {

using hs::policy::Entry;

uint16 U16(const uint8* p)
{
	uint16 v = 0;
	std::memcpy(&v, p, sizeof(v));
	return v;
}

uint32 U32(const uint8* p)
{
	uint32 v = 0;
	std::memcpy(&v, p, sizeof(v));
	return v;
}

void Put16(std::string& out, uint16 v)
{
	out.append(reinterpret_cast<const char*>(&v), sizeof(v));
}

void Put32(std::string& out, uint32 v)
{
	out.append(reinterpret_cast<const char*>(&v), sizeof(v));
}

std::string Lower(std::string s)
{
	for (auto& c : s) {
		if (c >= 'A' && c <= 'Z') {
			c = static_cast<char>(c - 'A' + 'a');
		}
	}
	return s;
}

// Well-formed UTF-8 (no overlong form, no surrogate, nothing above U+10FFFF), as hailstone.lua's valid_utf8 less its
// control-byte rule (PrepareEdits checks those).
bool WellFormedUtf8(std::string_view text)
{
	size_t pos = 0;
	while (pos < text.size()) {
		const auto a = static_cast<uint8>(text[pos]);
		if (a < 128) {
			++pos;
			continue;
		}
		const size_t n = (a >= 194 && a <= 223) ? 2 : (a >= 224 && a <= 239) ? 3 : (a >= 240 && a <= 244) ? 4 : 0;
		if (!n || pos + n > text.size()) {
			return false;
		}
		const auto b = static_cast<uint8>(text[pos + 1]);
		if ((a == 224 && b < 160) || (a == 237 && b >= 160) || (a == 240 && b < 144) || (a == 244 && b >= 144)) {
			return false;
		}
		for (size_t i = pos + 1; i < pos + n; ++i) {
			const auto c = static_cast<uint8>(text[i]);
			if (c < 128 || c > 191) {
				return false;
			}
		}
		pos += n;
	}
	return true;
}

bool Control(unsigned char c)
{
	return c < 32 || c == 127;
}

std::string Trim(const std::string& s)
{
	const auto blank = [](char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; };
	size_t b = 0, e = s.size();
	while (b < e && blank(s[b])) {
		++b;
	}
	while (e > b && blank(s[e - 1])) {
		--e;
	}
	return s.substr(b, e - b);
}

std::optional<int> ReadMinStatus(const std::string* value)
{
	if (!value) {
		return kDefaultMinStatus;
	}
	if (value->empty() || value->size() > 9 || value->find_first_not_of("0123456789") != std::string::npos) {
		return std::nullopt;
	}
	const int n = std::stoi(*value);
	if (n < 1 || n > 32767) {
		return std::nullopt;
	}
	return n;
}

// A JSON whole number from 0 to max (signed or unsigned in the JSON).
bool Whole(const nlohmann::json& j, const char* name, uint64 max, uint64& out)
{
	if (!j.contains(name) || !j[name].is_number_integer() || j[name].get<int64_t>() < 0 || j[name].get<uint64>() > max) {
		return false;
	}
	out = j[name].get<uint64>();
	return true;
}

} // namespace

const char* ActionName(Action a)
{
	return a == Action::Draft ? "draft" : a == Action::Save ? "save" : "open";
}

std::optional<Action> ParseAction(std::string_view name)
{
	if (name == "draft") return Action::Draft;
	if (name == "open") {
		return Action::Open;
	}
	if (name == "save") {
		return Action::Save;
	}
	return std::nullopt;
}

Parse ParseRequest(const uint8* data, size_t size, Request& out)
{
	out = Request{};
	if (!data || size < kOpenSize || size > kMaxText + kSaveHeaderSize || U32(data) != kMagic ||
		U16(data + 4) != kVersion) {
		return Parse::Drop;
	}
	const uint16 action = U16(data + 6);
	out.id              = U32(data + 8);
	if (out.id == 0 || (action != static_cast<uint16>(Action::Open) && action != static_cast<uint16>(Action::Save) && action != static_cast<uint16>(Action::Draft))) {
		return Parse::Drop;
	}
	out.action = static_cast<Action>(action);
	if (out.action == Action::Open) {
		return size == kOpenSize ? Parse::Ok : Parse::Malformed;
	}
	if (size < kSaveHeaderSize) {
		return Parse::Malformed;
	}
	out.revision       = U32(data + 12);
	const uint16 count = U16(data + 16);
	if (count < 1 || count > kMaxEdits) {
		return Parse::Malformed;
	}
	size_t pos = kSaveHeaderSize;
	for (uint16 n = 0; n < count; ++n) {
		if (pos + 4 > size) {
			return Parse::Malformed;
		}
		const size_t a = data[pos];
		const size_t b = data[pos + 1];
		const size_t c = U16(data + pos + 2);
		pos += 4;
		if (a < 1 || a > kMaxName || b < 1 || b > kMaxName || c > kMaxValue || pos + a + b + c > size) {
			return Parse::Malformed;
		}
		Edit e;
		e.section.assign(reinterpret_cast<const char*>(data + pos), a);
		e.name.assign(reinterpret_cast<const char*>(data + pos + a), b);
		e.value.assign(reinterpret_cast<const char*>(data + pos + a + b), c);
		pos += a + b + c;
		out.edits.push_back(std::move(e));
	}
	return pos == size ? Parse::Ok : Parse::Malformed;
}

std::string EncodeReply(Action action, uint32 id, Status status, uint32 revision, std::string_view text)
{
	std::string body;
	if (status == Status::Ok) {
		if (text.size() > kMaxText) {
			return EncodeReply(action, id, Status::Unavailable, 0, "The server policy is larger than 16 KiB.");
		}
		body.assign(text);
		if (revision == 0) {
			revision = 1; // the client refuses an ok without a revision
		}
	}
	else {
		body.assign(text.substr(0, kMaxMessage));
		for (auto& c : body) {
			if (Control(static_cast<unsigned char>(c))) {
				c = '?';
			}
		}
		revision = 0;
	}
	std::string out;
	out.reserve(kReplyHeaderSize + body.size());
	Put32(out, kMagic);
	Put16(out, kVersion);
	Put16(out, static_cast<uint16>(action));
	Put32(out, id);
	Put16(out, static_cast<uint16>(status));
	Put32(out, revision);
	Put16(out, static_cast<uint16>(body.size()));
	out += body;
	return out;
}

uint32 Revision(const std::vector<Entry>& entries)
{
	const std::string text = hs::policy::RenderAll(entries);
	uint32            h    = 2166136261u;
	for (unsigned char c : text) {
		h ^= c;
		h *= 16777619u;
	}
	return h ? h : 1;
}

std::optional<int> MinStatus(const std::vector<Entry>& entries)
{
	for (const auto& e : entries) {
		if (e.section == "management" && e.name == "min_status") {
			return ReadMinStatus(&e.value);
		}
	}
	return ReadMinStatus(nullptr);
}

std::optional<int> MinStatusOfClientForm(std::string_view client_form)
{
	std::vector<Entry> entries;
	std::string        error;
	if (!hs::policy::ParseCfg(client_form, entries, error)) {
		return std::nullopt;
	}
	return MinStatus(entries);
}

bool CheckEditText(const std::vector<Edit>& edits, std::string& error)
{
	for (const auto& edit : edits) {
		if (!WellFormedUtf8(edit.section) || !WellFormedUtf8(edit.name) || !WellFormedUtf8(edit.value)) {
			const auto section = Lower(edit.section);
			error = fmt::format("Invalid or duplicate setting: [{}]", hs::policy::KnownSection(section) ? section : "unknown");
			return false;
		}
	}
	return true;
}

bool SameAsSeen(const std::optional<std::string>& seen_value, const std::optional<std::string>& now_value)
{
	return seen_value == now_value;
}

bool PrepareEdits(const std::vector<Edit>& edits, std::vector<Entry>& out, std::string& error)
{
	out.clear();
	if (!CheckEditText(edits, error)) {
		return false;
	}
	std::set<std::pair<std::string, std::string>> seen;
	for (const auto& edit : edits) {
		Entry e{Lower(edit.section), Lower(edit.name), ""};
		const auto kind = hs::policy::KeyKind(e.section, e.name);
		const bool known_section = hs::policy::KnownSection(e.section);
		const auto refused = [&] {
			error = fmt::format("Invalid or duplicate setting: [{}]", known_section ? e.section : "unknown");
			return false;
		};
		if (kind.empty() || !seen.insert({e.section, e.name}).second) {
			return refused();
		}
		if (std::any_of(edit.value.begin(), edit.value.end(), [](char c) { return Control(static_cast<unsigned char>(c)); })) {
			return refused();
		}
		e.value = kind == "message" ? "\"" + edit.value + "\"" : Trim(edit.value);
		hs::policy::Report report;
		hs::policy::Validate({e}, report);
		if (!report.errors.empty()) {
			error = fmt::format("Invalid setting: {}", report.errors.front());
			return false;
		}
		out.push_back(std::move(e));
	}
	return true;
}

std::vector<Entry> ApplyEdits(const std::vector<Entry>& table, const std::vector<Entry>& edits, std::vector<Entry>& changed)
{
	changed.clear();
	std::map<std::pair<std::string, std::string>, std::string> rows;
	for (const auto& e : table) {
		rows[{e.section, e.name}] = e.value;
	}
	for (const auto& e : edits) {
		auto it = rows.find({e.section, e.name});
		if (it == rows.end() || it->second != e.value) {
			changed.push_back(e);
			rows[{e.section, e.name}] = e.value;
		}
	}
	std::vector<Entry> out;
	out.reserve(rows.size());
	for (auto& [k, v] : rows) {
		out.push_back(Entry{k.first, k.second, v});
	}
	return out;
}

bool ReplaceOnce(std::string& value, const std::string& before, const std::string& after, bool substring)
{
	if (before.empty() || after.empty() || before == after || (!substring && before != value) ||
		before.find_first_of("\r\n") != std::string::npos || after.find_first_of("\r\n") != std::string::npos)
		return false;
	const auto at = value.find(before);
	if (at == std::string::npos || value.find(before, at + 1) != std::string::npos) return false;
	value.replace(at, before.size(), after);
	return true;
}

Route Authorize(Action action, int status, std::optional<int> min_status, const Linked& linked, std::string& message)
{
	message.clear();
	if (status < 1 || !min_status || status < *min_status) {
		message = kDeniedMessage;
		return Route::Denied;
	}
	if (!linked.found) {
		message = kNotLinkedMessage;
		return Route::Denied;
	}
	if (action == Action::Open) {
		if (!linked.read) {
			message = kDeniedMessage;
			return Route::Denied;
		}
		return Route::Read;
	}
	if (!linked.edit) {
		message = fmt::format("Server Management: the {} role cannot change the policy.", linked.role.empty() ? "linked" : linked.role);
		return Route::Denied;
	}
	return action != Action::Draft && linked.publish ? Route::Publish : Route::Submit;
}

std::string SubmittedMessage(uint64 changeset)
{
	return fmt::format(
		"Submitted for review as change set #{}: an admin or owner approves and publishes it. Reload to see the live policy.",
		changeset
	);
}

nlohmann::json RequestJson(const Request& r)
{
	nlohmann::json edits = nlohmann::json::array();
	for (const auto& e : r.edits) {
		edits.push_back({{"section", e.section}, {"name", e.name}, {"value", e.value}});
	}
	return {{"action", ActionName(r.action)}, {"id", r.id}, {"revision", r.revision}, {"edits", std::move(edits)}};
}

bool RequestFromJson(const nlohmann::json& j, Request& out, std::string& error)
{
	out = Request{};
	if (!j.is_object() || !j.contains("action") || !j["action"].is_string()) {
		error = "action is open, save or draft";
		return false;
	}
	const auto action = ParseAction(j["action"].get<std::string>());
	if (!action) {
		error = "action is open, save or draft";
		return false;
	}
	out.action = *action;
	uint64 v = 0;
	if (!Whole(j, "id", 0xFFFFFFFFull, v) || v == 0) {
		error = "id is a whole number from 1";
		return false;
	}
	out.id = static_cast<uint32>(v);
	if (j.contains("revision")) {
		if (!Whole(j, "revision", 0xFFFFFFFFull, v)) {
			error = "revision is a 32-bit whole number";
			return false;
		}
		out.revision = static_cast<uint32>(v);
	}
	if (j.contains("edits")) {
		if (!j["edits"].is_array() || j["edits"].size() > kMaxEdits) {
			error = fmt::format("edits is a list of at most {}", kMaxEdits);
			return false;
		}
		for (const auto& e : j["edits"]) {
			if (!e.is_object() || !e.contains("section") || !e["section"].is_string() || !e.contains("name") ||
				!e["name"].is_string() || !e.contains("value") || !e["value"].is_string()) {
				error = "an edit is {section, name, value}, all strings";
				return false;
			}
			out.edits.push_back(Edit{e["section"].get<std::string>(), e["name"].get<std::string>(), e["value"].get<std::string>()});
		}
	}
	if (out.action != Action::Open && out.edits.empty()) {
		error = "a save has edits";
		return false;
	}
	return true;
}

nlohmann::json ReplyJson(const Reply& r)
{
	return {
		{"action", ActionName(r.action)},
		{"id", r.id},
		{"status", static_cast<uint16>(r.status)},
		{"revision", r.revision},
		{"text", r.text},
	};
}

bool ReplyFromJson(const nlohmann::json& j, Reply& out, std::string& error)
{
	out = Reply{};
	if (!j.is_object() || !j.contains("action") || !j["action"].is_string() || !ParseAction(j["action"].get<std::string>())) {
		error = "action is open, save or draft";
		return false;
	}
	out.action = *ParseAction(j["action"].get<std::string>());
	uint64 v = 0;
	if (!Whole(j, "id", 0xFFFFFFFFull, v) || v == 0) {
		error = "id is a whole number from 1";
		return false;
	}
	out.id = static_cast<uint32>(v);
	if (!Whole(j, "status", static_cast<uint64>(Status::Busy), v)) {
		error = "status is 0 to 5";
		return false;
	}
	out.status = static_cast<Status>(v);
	if (j.contains("revision")) {
		if (!Whole(j, "revision", 0xFFFFFFFFull, v)) {
			error = "revision is a 32-bit whole number";
			return false;
		}
		out.revision = static_cast<uint32>(v);
	}
	if (j.contains("text")) {
		if (!j["text"].is_string()) {
			error = "text is a string";
			return false;
		}
		out.text = j["text"].get<std::string>();
	}
	return true;
}

bool RequestWindow::Allow(uint32 now_ms)
{
	if (!started_ || now_ms - start_ms_ >= kWindowSeconds * 1000) {
		started_  = true;
		start_ms_ = now_ms;
		count_    = 0;
	}
	if (count_ <= kMaxRequests + 1) {
		++count_;
	}
	return count_ <= kMaxRequests;
}

} // namespace hs::management
