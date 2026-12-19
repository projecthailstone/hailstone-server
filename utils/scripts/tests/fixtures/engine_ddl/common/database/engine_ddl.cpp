// Fixture for engine_ddl_lint.py (hot-patch-ops.md 5.4): a registry with one statement per rule.
std::vector<EngineDdl> MakeList()
{
	using T = DdlTarget;
	std::vector<EngineDdl> v;
	// fine
	v.push_back(Ddl("good_table", T::Player, "CREATE TABLE IF NOT EXISTS good_table (id INT NOT NULL)"));
	// a content table needs no online ALTER
	v.push_back(Ddl("content_t.extra", T::Content, "ALTER TABLE content_t ADD COLUMN IF NOT EXISTS x INT NULL"));
	// a fmt template: the table's {} is the entry's table
	v.push_back(Ddl("templ_table", T::Content, fmt::format("CREATE TABLE IF NOT EXISTS `{}` (v VARCHAR({}) NULL)", kT, 5)));
	// replaced-table: the old build REPLACEs replaced_t
	v.push_back(Ddl("replaced_t.extra", T::Content, "ALTER TABLE replaced_t ADD COLUMN IF NOT EXISTS x INT NULL"));
	// online-alter: a player table
	v.push_back(Ddl("player_t.copy", T::Player, "ALTER TABLE player_t ADD COLUMN IF NOT EXISTS x INT NULL"));
	// after-first
	v.push_back(Ddl("player_t.after", T::Player, "ALTER TABLE player_t ADD COLUMN IF NOT EXISTS y INT NULL AFTER x, ALGORITHM=INSTANT"));
	// phase-statement: not an expand statement
	v.push_back(Ddl("player_t.drop", T::Player, "ALTER TABLE player_t DROP COLUMN z, ALGORITHM=INSTANT"));
	// not in the allowlist, and two statements in one entry
	v.push_back(Ddl("new_table", T::Player, "CREATE TABLE IF NOT EXISTS new_table (id INT NOT NULL); CREATE TABLE IF NOT EXISTS new_table2 (id INT NOT NULL)"));
	return v;
}
// the helper's own messages are prose, not DDL
const char* kWhy = "Cannot read it: no table name after CREATE TABLE";
