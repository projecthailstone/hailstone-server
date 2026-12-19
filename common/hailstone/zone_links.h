#pragma once

// The zone links for the map's zone finder (docs/server/hailstone-native.md section 2), which hailstone.lua built
// before: OP_HsZoneLinksRequest 0x1438 {u32 'HSZL'; u16 1} is answered with OP_HsZoneLinks 0x1439, the zone_points
// pairs and the zones the server's expansion and content flags allow. The zone side (zone/hailstone_zone_links.h)
// reads the rows and keeps the bytes; what it decides is here, so it is tested without a zone.

#include "common/content/world_content_service.h"
#include "common/types.h"

#include <cstddef>
#include <string>
#include <utility>
#include <vector>

namespace hs::zonelinks {

constexpr uint32 kMagic         = 0x4c5a5348; // "HSZL" on the wire
constexpr uint16 kVersion       = 1;
constexpr size_t kMaxLinks      = 32768;      // the client's kZoneLinksMax: a longer list is a bad packet there
constexpr size_t kMaxZones      = 32768;      // the same bound on the zone list
constexpr uint32 kMaxRequests   = 2;          // answered per character in a window, as the script did
constexpr uint32 kWindowSeconds = 60;
constexpr uint32 kRetryMs       = 30000;      // a build whose query failed is tried again after this

// A zone_points row (version 0 or -1): the zone it is in, the zone it leads to, and its content columns.
struct PointRow {
	uint32       from_zone = 0;
	uint32       to_zone   = 0;
	ContentFlags filter{-1, -1, "", ""};
};

// A zone row (version 0): its id and content columns.
struct ZoneRow {
	uint32       id = 0;
	ContentFlags filter{-1, -1, "", ""};
};

struct Links {
	int16                                  expansion = -1; // Expansion:CurrentExpansion as the rule says it (-1 all)
	std::vector<std::pair<uint16, uint16>> links;          // from, to; sorted, one per pair
	std::vector<uint16>                    zones;          // the zones allowed; sorted, one each
};

// Whether a row's content columns pass `ctx`'s expansion and flags, as ContentFilterCriteria::apply (the SQL the
// zone loads its zone points with) and hailstone.lua decide it: the expansion range (-1: open) holds the current
// expansion (-1 all: 99); a row naming content_flags needs one of them enabled, one naming content_flags_disabled
// needs one of those disabled; names are compared without case, as the SQL's REGEXP on a case-insensitive column.
// (WorldContentService::DoesPassContentFiltering would need all of them; the zone does not load zone points that
// way, so the map must not either.)
bool Passes(const ContentFlags& f, WorldContentService& ctx);

// The links and zones the map shows: a point is kept when it, the zone it is in and the zone it leads to all pass
// (a zone passes when any of its rows does; a point whose zone has no row is dropped, as the script's join). Self
// links, zone 0 and ids above 65535 are dropped, pairs are kept once, both lists are sorted and each is capped
// (kMaxLinks, kMaxZones). `expansion` is ctx's current expansion.
Links Filter(const std::vector<PointRow>& points, const std::vector<ZoneRow>& zones, WorldContentService& ctx);

// The 0x1439 bytes, as hailstone.lua wrote them: u32 magic; u16 version 1; u16 flags 0; u32 count;
// count x {u16 from; u16 to}; i16 expansion; u32 zone count; count x u16 zone id.
std::string Encode(const Links& l);

// A request the zone answers: at least 6 bytes, starting with the magic (the version is not checked, as the script).
bool ValidRequest(const uint8* data, size_t size);

// Requests counted in a fixed window, as the script's limiter: two a minute. Allow() counts the request and says
// whether it is answered; FirstOver() is true for the first request refused in a window, so a flood is logged once.
class RequestWindow {
public:
	bool Allow(uint32 now_ms);
	bool FirstOver() const { return count_ == kMaxRequests + 1; }

private:
	bool   started_  = false;
	uint32 start_ms_ = 0;
	uint32 count_    = 0;
};

// The zone's built answer. Starts stale; MarkStale() after anything that can change the links; Set() takes newly
// built bytes and says whether they differ from the last ones (so the zone pushes only a real change). A build
// whose query failed is not an answer: Failed() keeps the last bytes (none before the first good build) and the
// stale mark, and MayBuild() holds the next try back kRetryMs, so a database error neither reaches the clients'
// maps nor makes the zone query on every tick.
class Cache {
public:
	void MarkStale() { stale_ = true; }
	bool Stale() const { return stale_; }
	bool Built() const { return built_; }
	const std::string& Bytes() const { return bytes_; }
	bool MayBuild(uint32 now_ms) const;
	void Failed(uint32 now_ms);
	bool Set(std::string bytes);

private:
	bool        stale_        = true;
	bool        built_        = false;
	bool        failed_       = false;
	uint32      failed_at_ms_ = 0;
	std::string bytes_;
};

} // namespace hs::zonelinks
