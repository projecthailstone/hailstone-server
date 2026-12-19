// Fixture: a generated base repository (its TableName is the table its ReplaceOne rewrites).
class BaseWidgetRepository {
public:
	template <class Archive>
	void serialize(Archive& ar) {}

	static std::string TableName()
	{
		return std::string("widgets");
	}

	static int ReplaceOne(Database& db, const Widget& e)
	{
		return db.QueryDatabase(fmt::format("REPLACE INTO {} VALUES ({})", TableName(), e.id)).RowsAffected();
	}
};
