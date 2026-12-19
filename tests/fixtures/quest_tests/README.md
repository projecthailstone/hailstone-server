Recorded `qtest.py check|smoke ROOT --json test/M5_Probe.lua` output for `tests/quest_test_runner_test.h` (slice M5):
the probe script of `utils/control/smoke/quest_test.sh` (v1 recorded with `record-lua`; v2 changes the "runner"
reply; v3 indexes nil in it), run with the shipped runner (`build/tools/quest-runner`, `build/bin/quest_runner_lua`).
`traceback.txt` is `qtest.py cases ROOT test/Missing.lua` (a Python traceback).

`quests/` is a quests folder for the end-to-end case (RunJob with the shipped runner): v1 of the probe, its recorded
cases in `.tests/`, and a `global/script_init.lua` giving `string:findi` (the quests' `lua_modules/string_ext.lua`
does on a server).
