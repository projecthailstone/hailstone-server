// Fixture: the custom manifest names the constant.
std::vector<ManifestEntry> manifest_entries_custom = {
	ManifestEntry{
		.version = 1,
		.description = "seeded",
		.sql = seed::kSeedSql,
		.phase = MigrationPhase::Expand,
	},
};
