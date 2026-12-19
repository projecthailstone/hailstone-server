#pragma once

// MariaDB GTID positions (docs/server/hot-patch-ops.md 12.7, slice D5-13).
//
// A position is what @@gtid_binlog_pos, @@gtid_slave_pos and MASTER_GTID_WAIT use: a comma separated list of
// "domain-server-sequence" triples, at most one per replication domain ("0-1-4711,1-2-9"). The empty text is the empty
// position (no binary log, or nothing written yet). A content publish's position travels from hs-control
// (content.published "gtid") through world (ServerOP_HsContentInvalidate format 2) to the zones, which wait for their
// replica to reach it before they re-read content. Pure code, unit tested (tests/content_reads_test.h).

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace hs::db::gtid {

constexpr size_t kMaxText    = 1024; // longer texts are refused (a position names one entry per domain)
constexpr size_t kMaxDomains = 64;

struct Gtid {
	uint32_t domain = 0;
	uint32_t server = 0;
	uint64_t seq    = 0;
};

// Reads a position. True for "" (no entries). False for anything else that is not 1 to kMaxDomains triples of
// unsigned decimals (spaces around the commas allowed), or that names a domain twice, or is longer than kMaxText.
bool Parse(std::string_view text, std::vector<Gtid>& out);
bool Valid(std::string_view text);
// The canonical text: entries sorted by domain, no spaces.
std::string Format(std::vector<Gtid> entries);
// A position at or after both: per domain, the entry with the higher sequence. An invalid side counts as empty.
std::string Merge(std::string_view a, std::string_view b);

} // namespace hs::db::gtid
