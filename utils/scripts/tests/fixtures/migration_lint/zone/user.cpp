// Fixture: callers of the repositories.
void Save(Database& db)
{
	GadgetRepository::ReplaceOne(db, g);
	UnknownRepository::ReplaceOne(db, u); // no such repository: nothing
	WidgetRepository::InsertOne(db, w);   // not a replace
}
