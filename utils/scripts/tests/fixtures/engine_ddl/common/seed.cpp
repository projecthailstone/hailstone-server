// Fixture: a custom migration's SQL held in a constant is the migration's, not engine DDL.
namespace seed {
const char* const kSeedSql = "CREATE TABLE IF NOT EXISTS seeded (id INT NOT NULL)";
}
