#include "common/hailstone/quest_npcs.h"

#include <algorithm>
#include <cstring>
#include <map>

namespace hs::questnpcs {

bool ValidRequest(const uint8* data, size_t size)
{
	if (data == nullptr || size < 6) {
		return false;
	}
	uint32 magic = 0;
	std::memcpy(&magic, data, sizeof(magic));
	return magic == kMagic;
}

std::vector<Npc> Merge(const std::vector<std::pair<std::string, uint8>>& found)
{
	std::map<std::string, uint8> by_name;
	for (const auto& [name, flags] : found) {
		const uint8 f = flags & (kFlagTrade | kFlagSay);
		if (name.empty() || f == 0) {
			continue;
		}
		by_name[name.substr(0, kMaxNameLen)] |= f;
	}
	std::vector<Npc> out;
	out.reserve(std::min(by_name.size(), kMaxNpcs));
	for (const auto& [name, flags] : by_name) {
		if (out.size() >= kMaxNpcs) {
			break;
		}
		out.push_back({name, flags});
	}
	return out;
}

std::vector<uint8> Encode(const std::vector<Npc>& npcs)
{
	const size_t count = std::min(npcs.size(), static_cast<size_t>(0xffff));
	std::vector<uint8> out;
	out.reserve(8 + count * 16);
	auto put = [&](uint32 v, int bytes) {
		for (int i = 0; i < bytes; ++i) {
			out.push_back(static_cast<uint8>(v >> (8 * i)));
		}
	};
	put(kMagic, 4);
	put(kVersion, 2);
	put(static_cast<uint32>(count), 2);
	for (size_t i = 0; i < count; ++i) {
		const auto& n   = npcs[i];
		const size_t len = std::min(n.name.size(), static_cast<size_t>(255));
		out.push_back(n.flags);
		out.push_back(static_cast<uint8>(len));
		out.insert(out.end(), n.name.begin(), n.name.begin() + static_cast<std::ptrdiff_t>(len));
	}
	return out;
}

std::vector<std::string> CandidateStems(const std::string& zone, uint32 version, uint32 npc_type_id, std::string name)
{
	std::replace(name.begin(), name.end(), '`', '-');
	const std::string id      = std::to_string(npc_type_id);
	const std::string id_name = name + "_" + id;
	const std::string folders[] = {zone + "/v" + std::to_string(version), zone, "global"};
	std::vector<std::string> out;
	out.reserve(9);
	for (const auto& f : folders) {
		out.push_back(f + "/" + id);
		out.push_back(f + "/" + name);
		out.push_back(f + "/" + id_name);
	}
	return out;
}

std::vector<std::string> DefaultStems(const std::string& zone, uint32 version)
{
	return {zone + "/v" + std::to_string(version) + "/default", zone + "/default", "global/default"};
}

std::optional<Script> FindScript(
	const std::vector<std::string>&                                   dirs,
	const std::vector<std::string>&                                   stems,
	const std::vector<std::string>&                                   defaults,
	const std::function<std::optional<Script>(const std::string&)>& find
)
{
	for (size_t d = 0; d < dirs.size(); ++d) {
		for (const auto& stem : stems) {
			if (auto script = find(dirs[d] + "/" + stem + ".lua")) {
				return script;
			}
		}
		if (d + 1 == dirs.size()) {
			break;
		}
		for (const auto& stem : defaults) {
			if (find(dirs[d] + "/" + stem + ".lua")) {
				return std::nullopt;
			}
		}
	}
	return std::nullopt;
}

uint8 ScriptFlags(
	const std::vector<std::string>&                                  dirs,
	const std::vector<std::string>&                                  stems,
	const std::vector<std::string>&                                  defaults,
	const std::function<std::optional<uint8>(const std::string&)>& find
)
{
	const auto script = FindScript(dirs, stems, defaults, [&](const std::string& path) -> std::optional<Script> {
		const auto flags = find(path);
		if (!flags) {
			return std::nullopt;
		}
		return Script{*flags, {}};
	});
	return script ? script->handlers : 0;
}

uint8 Flags(const Script& script, const std::map<std::string, uint8>& data)
{
	uint8 flags = script.handlers;
	if (!script.data_name.empty()) {
		const auto it = data.find(script.data_name);
		if (it != data.end()) {
			flags |= it->second;
		}
	}
	return static_cast<uint8>(flags & (kFlagTrade | kFlagSay));
}

std::string PublishedFlagsSql(
	const std::vector<std::string>& batch, const std::function<std::string(const std::string&)>& escape
)
{
	std::string in;
	for (const auto& name : batch) {
		in += in.empty() ? "'" : ",'";
		in += escape(name);
		in += "'";
	}
	return "SELECT name, has_trade, has_say FROM hs_quest_published WHERE deleted = 0 AND name IN (" + in + ")";
}

bool PublishedDataFlags(
	const std::vector<std::string>&                                                           names,
	const std::function<std::string(const std::string&)>&                                     escape,
	const std::function<bool(const std::string& sql, std::vector<PublishedFlagsRow>& rows)>& query,
	std::map<std::string, uint8>&                                                             out
)
{
	for (size_t i = 0; i < names.size(); i += kPublishedBatch) {
		const std::vector<std::string> batch(
			names.begin() + static_cast<std::ptrdiff_t>(i),
			names.begin() + static_cast<std::ptrdiff_t>(std::min(names.size(), i + kPublishedBatch))
		);
		std::vector<PublishedFlagsRow> rows;
		if (!query(PublishedFlagsSql(batch, escape), rows)) {
			return false;
		}
		for (const auto& r : rows) {
			if (!r.name.empty()) {
				out[r.name] = DataFlags(r.has_trade, r.has_say);
			}
		}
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
		++count_; // saturates two past the limit, so FirstOver() holds for the first refused request only
	}
	return count_ <= kMaxRequests;
}

} // namespace hs::questnpcs
