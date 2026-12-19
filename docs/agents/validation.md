# Validation guide

Run commands from the repository root. [BUILD.md](../../BUILD.md) lists prerequisites and the complete build sequence.

| Scope | Check | Limit |
| --- | --- | --- |
| C++ | Build with `EQEMU_BUILD_TESTS=ON`, then run `utils/scripts/hs_test_offline.sh` | The wrapper checks the final assertion summary and disables DB tests. |
| Zone threads | `python3 utils/scripts/hs_offthread.py --check` and `python3 utils/scripts/hs_globals.py --build build --check` | The globals scan needs a build. Static checks cannot establish race freedom. |
| Migrations and content | Run the migration, DDL and layout checks in [BUILD.md](../../BUILD.md) | Exercise real schema transitions separately. |
| Dashboard | `cmake --build build --target hs_control_web` on a GUI-enabled Linux build | Runs Svelte checks, Vitest and the production build. Browser interactions need separate coverage. |
| Cutover | `bash utils/node/cutover/tests/run_tests.sh` | Uses synthetic configuration and a simulated runtime. |
| World setup | `utils/world_ha/load_setup.sh self-test` and `utils/world_ha/w5_0_setup.sh self-test` | Mock setup and cleanup only. |
| Documentation | Check local links, example paths, command names and `git diff --check` | Avoid executing live commands just to verify examples. |

For a live test, record the build revisions, topology, rules, player count, workload, observation window and final state. Check each client's outcome alongside host counters. Confirm fixture cleanup and restoration of temporary settings. The [cluster harness](../../utils/cluster/README.md) stops the original server and shares its test database.
