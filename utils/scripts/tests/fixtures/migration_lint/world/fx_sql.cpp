// Fixture: a manifest entry's SQL held in a constant (as hs::counters::kCreateSql is).
namespace fx::seed {
const char* const kCreateSql = R"(
CREATE TABLE IF NOT EXISTS `fx_seeded` (
  `id` int NOT NULL,
  PRIMARY KEY (`id`)
) ENGINE=InnoDB;
INSERT IGNORE INTO `fx_seeded` (`id`) VALUES (1);
)";
}
namespace other {
const char* const kOtherSql = "DROP TABLE fx_seeded";
}
