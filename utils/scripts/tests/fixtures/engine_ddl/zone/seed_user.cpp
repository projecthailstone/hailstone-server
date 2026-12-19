// Fixture: a migration constant read by a parser, run by a query, and copied into a literal.
void Read(Kits& kits)
{
	ParseSeed(seed::kSeedSql, kits);
}

void Run(Database& db)
{
	db.QueryDatabase(seed::kSeedSql);
	db.QueryDatabase("CREATE TABLE IF NOT EXISTS seeded (id INT NOT NULL)");
}
