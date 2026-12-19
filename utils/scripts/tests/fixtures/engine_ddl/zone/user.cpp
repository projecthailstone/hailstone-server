// Fixture: EnsureDdl outside the registry, with the statement inline or in a variable; EnsureEngineDdl is the way.
void Make()
{
	hs::db::EnsureDdl(database, "inline_table", "CREATE TABLE IF NOT EXISTS inline_table (id INT NOT NULL)");
	hs::db::EnsureDdl(database, "good_table", statement);
	hs::db::EnsureEngineDdl(database, "good_table");
}
