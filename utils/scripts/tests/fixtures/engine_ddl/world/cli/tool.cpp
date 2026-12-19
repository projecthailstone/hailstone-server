// Fixture: an offline tool, listed as outside.
void Drop(Database& db, const std::string& t)
{
	db.QueryDatabase(fmt::format("DROP TABLE IF EXISTS {}", t));
}
