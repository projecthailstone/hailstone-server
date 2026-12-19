// Fixture: a manifest's own REPLACE INTO is a migration, not code the old build runs: left out.
std::vector<ManifestEntry> manifest_entries = {
	ManifestEntry{
		.version = 9001,
		.description = "seed",
		.sql = R"(REPLACE INTO `manifest_only` VALUES (1);)",
	},
};
