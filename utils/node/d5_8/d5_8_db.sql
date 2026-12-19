-- Slice D5-8 live test, the split-DB check (step5-plan.md 1.6): hs_reload_generations is in the runtime schema
-- (@RUNTIME@) and not in the player schema (@PLAYER@); then the newest generation and its kind. One line:
-- "<in runtime> <in player> <rows> <newest generation> <newest kind> <newest kind_name>"
SELECT
	(SELECT COUNT(*) FROM information_schema.tables WHERE table_schema = '@RUNTIME@' AND table_name = 'hs_reload_generations'),
	(SELECT COUNT(*) FROM information_schema.tables WHERE table_schema = '@PLAYER@' AND table_name = 'hs_reload_generations'),
	(SELECT COUNT(*) FROM `@RUNTIME@`.hs_reload_generations),
	(SELECT COALESCE(MAX(generation), 0) FROM `@RUNTIME@`.hs_reload_generations),
	(SELECT kind FROM `@RUNTIME@`.hs_reload_generations ORDER BY generation DESC LIMIT 1),
	(SELECT kind_name FROM `@RUNTIME@`.hs_reload_generations ORDER BY generation DESC LIMIT 1);
