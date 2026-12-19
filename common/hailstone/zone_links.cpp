#include "common/hailstone/zone_links.h"

#include <algorithm>
#include <cstring>
#include <unordered_map>
#include <unordered_set>

namespace hs::zonelinks {

namespace {

bool SameName(const std::string& a, const std::string& b)
{
	if (a.size() != b.size()) {
		return false;
	}
	for (size_t i = 0; i < a.size(); ++i) {
		const auto lower = [](char c) { return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c; };
		if (lower(a[i]) != lower(b[i])) {
			return false;
		}
	}
	return true;
}

// Whether one of `list`'s comma-separated names is in `set` (the SQL's CONCAT(',', list, ',') REGEXP ',(a|b),'),
// ignoring case as that REGEXP does on the content tables' case-insensitive text columns. (The SQL puts the names
// into its pattern unescaped, so a name holding regex characters could match more there; flag names are plain
// identifiers, and here they are compared as names.)
bool NamesOne(const std::string& list, const std::vector<std::string>& set)
{
	size_t start = 0;
	while (start <= list.size()) {
		size_t end = list.find(',', start);
		if (end == std::string::npos) {
			end = list.size();
		}
		if (end > start) {
			const std::string name = list.substr(start, end - start);
			if (std::any_of(set.begin(), set.end(), [&](const std::string& s) { return SameName(s, name); })) {
				return true;
			}
		}
		start = end + 1;
	}
	return false;
}

void PutU16(std::string& out, uint16 v)
{
	out.push_back(static_cast<char>(v & 0xff));
	out.push_back(static_cast<char>(v >> 8));
}

void PutU32(std::string& out, uint32 v)
{
	for (int i = 0; i < 4; ++i) {
		out.push_back(static_cast<char>((v >> (8 * i)) & 0xff));
	}
}

} // namespace

bool Passes(const ContentFlags& f, WorldContentService& ctx)
{
	int expansion = ctx.GetCurrentExpansion();
	if (expansion == Expansion::EXPANSION_ALL) {
		expansion = Expansion::EXPANSION_FILTER_MAX;
	}
	if (!(f.min_expansion <= expansion || f.min_expansion == -1)) {
		return false;
	}
	if (!(f.max_expansion >= expansion || f.max_expansion == -1)) {
		return false;
	}
	if (!f.content_flags.empty() && !NamesOne(f.content_flags, ctx.GetContentFlagsEnabled())) {
		return false;
	}
	if (!f.content_flags_disabled.empty() && !NamesOne(f.content_flags_disabled, ctx.GetContentFlagsDisabled())) {
		return false;
	}
	return true;
}

Links Filter(const std::vector<PointRow>& points, const std::vector<ZoneRow>& zones, WorldContentService& ctx)
{
	Links out;
	out.expansion = static_cast<int16>(ctx.GetCurrentExpansion());

	// A zone passes when any of its rows does (the script's join gave one result row per matching zone row).
	std::unordered_map<uint32, bool> zone_passes;
	for (const auto& z : zones) {
		auto& p = zone_passes[z.id];
		p = p || Passes(z.filter, ctx);
	}
	const auto allowed = [&](uint32 id) {
		const auto it = zone_passes.find(id);
		return it != zone_passes.end() && it->second;
	};

	std::unordered_set<uint32> seen;
	for (const auto& p : points) {
		if (p.from_zone == 0 || p.to_zone == 0 || p.from_zone > 0xffff || p.to_zone > 0xffff ||
			p.from_zone == p.to_zone) {
			continue;
		}
		const uint32 key = (p.from_zone << 16) | p.to_zone;
		if (seen.count(key) || !allowed(p.from_zone) || !allowed(p.to_zone) || !Passes(p.filter, ctx)) {
			continue;
		}
		seen.insert(key);
		out.links.emplace_back(static_cast<uint16>(p.from_zone), static_cast<uint16>(p.to_zone));
	}
	std::sort(out.links.begin(), out.links.end());
	if (out.links.size() > kMaxLinks) {
		out.links.resize(kMaxLinks);
	}

	for (const auto& [id, passes] : zone_passes) {
		if (passes && id != 0 && id <= 0xffff) {
			out.zones.push_back(static_cast<uint16>(id));
		}
	}
	std::sort(out.zones.begin(), out.zones.end());
	if (out.zones.size() > kMaxZones) {
		out.zones.resize(kMaxZones);
	}
	return out;
}

std::string Encode(const Links& l)
{
	const size_t links = std::min(l.links.size(), kMaxLinks);
	const size_t zones = std::min(l.zones.size(), kMaxZones);
	std::string out;
	out.reserve(12 + 4 * links + 6 + 2 * zones);
	PutU32(out, kMagic);
	PutU16(out, kVersion);
	PutU16(out, 0);
	PutU32(out, static_cast<uint32>(links));
	for (size_t i = 0; i < links; ++i) {
		PutU16(out, l.links[i].first);
		PutU16(out, l.links[i].second);
	}
	PutU16(out, static_cast<uint16>(l.expansion));
	PutU32(out, static_cast<uint32>(zones));
	for (size_t i = 0; i < zones; ++i) {
		PutU16(out, l.zones[i]);
	}
	return out;
}

bool ValidRequest(const uint8* data, size_t size)
{
	if (data == nullptr || size < 6) {
		return false;
	}
	uint32 magic = 0;
	std::memcpy(&magic, data, sizeof(magic));
	return magic == kMagic;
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

bool Cache::MayBuild(uint32 now_ms) const
{
	return stale_ && (!failed_ || now_ms - failed_at_ms_ >= kRetryMs);
}

void Cache::Failed(uint32 now_ms)
{
	failed_       = true;
	failed_at_ms_ = now_ms;
}

bool Cache::Set(std::string bytes)
{
	stale_  = false;
	failed_ = false;
	const bool changed = !built_ || bytes != bytes_;
	built_ = true;
	bytes_ = std::move(bytes);
	return changed;
}

} // namespace hs::zonelinks
