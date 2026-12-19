// Fixture: DDL outside the registry.
void Make(Database& db)
{
	db.QueryDatabase(
		"CREATE TABLE IF NOT EXISTS raw_t (id INT)");
	LogError("Cannot create table raw_t"); // prose: not DDL
}

void Alter(Database& db)
{
	db.QueryDatabase(
		R"(alter table raw_t add column c int)");
}
