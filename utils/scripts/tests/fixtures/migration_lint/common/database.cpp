// Fixture for migration_lint.py's replaced-table scan (hot-patch-ops.md 5.3): the raid_leaders statement as
// common/database.cpp writes it, a multi-line SQL(...) macro a one-line grep for "REPLACE INTO misses.
#define SQL(...) #__VA_ARGS__

void Database::SetRaidGroupLeaderInfo(uint32 group_id, uint32 raid_id)
{
	query = fmt::format(
		SQL(
			REPLACE INTO `raid_leaders` (`gid`, `rid`, `marknpc`, `leadershipaa`, `maintank`, `assist`, `puller`, `mentoree`, `mentor_percent`) VALUES
			({}, {}, '', '', '', '', '', '', 0)
		),
		group_id,
		raid_id
	);
	QueryDatabase(query);
}

// a raw string over several lines, lower case, with the schema named
const char* kRaw = R"sql(
	replace
	  into peq.`raw_table` (a) VALUES (1)
)sql";

// adjacent literals joined as the compiler joins them: the table name is in the second
const char* kJoined = "REPLACE INTO "
	"joined_table (a) VALUES (1)";

// not code: neither a comment nor a REPLACE() SQL function names a replaced table
// REPLACE INTO commented_out (a) VALUES (1)
/* REPLACE INTO block_commented (a) VALUES (1) */
const char* kFunction = "UPDATE t SET name = REPLACE(name, '_', ' ')";
const char* kFormat = "REPLACE INTO {} (a) VALUES (1)";
