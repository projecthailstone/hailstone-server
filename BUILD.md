# Building Hailstone Server

Run these commands from the repository root. Use Linux with a C++20 toolchain,
CMake 3.20 or newer, Ninja, Git, UUID development headers, Python 3 and the
standard vcpkg prerequisites. Node.js 22.12 or newer and npm build the dashboard.
The first vcpkg install may download packages. The dashboard uses vendored npm
packages for Linux x64 with glibc. Other host platforms default to building without the
dashboard. The server runtime requires Linux facilities including eventfd and pthreads.
Use the pinned static libuv for zone hosts. The retained-loop cleanup uses its Linux
platform cleanup routine, so rerun the descriptor regression on an io_uring-enabled
kernel when changing libuv.

```sh
git submodule update --init --recursive
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo -DEQEMU_BUILD_TESTS=ON
cmake --build build --parallel 6
utils/scripts/hs_test_offline.sh
```

The two pinned submodules are vcpkg and websocketpp. Leave `VCPKG_ROOT` unset
to use the pinned toolchain. To omit the dashboard, configure with
`-DHAILSTORM_BUILD_ADMIN_GUI=OFF`. Build flags retain their established names.
Use a fresh build directory when moving between checkouts. The offline test script creates a temporary runtime with opcode files and
writable log and shared directories. It disables database integration tests.
Run those separately with a disposable schema. See [the test host template](utils/test-server/README.md) and [the cluster harness](utils/cluster/README.md).

The default build writes server programs to `build/bin`. A running installation
also needs its own database, configuration, game data, maps and quests.
See [database setup](docs/server/databases.md) and the
[cutover runbook](docs/server/runbook-cutover.md) before deploying.

## Architecture coverage

CI builds the full server on Linux and Windows for x86-64 and ARM64.
Linux x86-64 is the validated deployment target. The other builds track porting
work. A passing build alone does not certify a platform for live player data.

Each job starts the native zone host with an invalid port range and checks
that it rejects the command before connecting to a database.
The Windows jobs also run the portable resume and resync suites independently
of the full build. From a Visual Studio developer PowerShell, select `x64` or
`ARM64` to match your host.

```powershell
cmake -S tests/portable -B build-protocol -A x64 `
  "-DCMAKE_TOOLCHAIN_FILE=$PWD/submodules/vcpkg/scripts/buildsystems/vcpkg.cmake"
cmake --build build-protocol --config Release
ctest --test-dir build-protocol -C Release --output-on-failure --no-tests=error
```

## Source checks

```sh
python3 -m unittest discover -s utils/scripts/tests
python3 utils/scripts/hs_offthread.py --check
python3 utils/scripts/migration_lint.py replaced --check
python3 utils/scripts/migration_lint.py --track all
python3 utils/scripts/engine_ddl_lint.py
python3 utils/scripts/struct_abi.py content-layout --check common/content_layout_hash.h
```

### Windows supervision and runtime checks

Build the server with the Visual Studio CMake generator for the target CPU.
Install to a separate staging directory. The Windows build places a copy of
the zone program at `zonehost.exe`. Zone threads inherit the executable's
8 MiB stack reserve. Set the process paths in the node configuration to
the installed binaries and provide native alternatives for external commands
that normally invoke a shell script.

On Windows, hs-node starts a suspended child, assigns it to a dedicated job
and then resumes it. A private stop event requests shutdown on the child's
main loop. A separate event reports progress. When the timeout expires, the
supervisor ends the job. The node CLI uses the same local command files as
Linux and checks for them every 250 ms. Use a full node restart to update
the supervisor on Windows. In-place re-execution is Linux-specific.

The dashboard can prepare a quest test overlay on Windows. The dashboard's
Git subprocess and Python quest test launcher still require a Unix host.

Run the worker and tick page tests alongside the protocol tests with CTest.
Before using a new host for player data, exercise the complete server with a
disposable database, including startup, watchdog recovery, zoning, reconnect,
camp and shutdown. The Windows build still retains busy libuv loops until
process exit. Monitor handle counts during repeated zone starts and stops.

### Isolating a failed suite

From the same runtime directory as the full tests, pass `--list-suites` to
the test executable, then select a name with `--suite PerlRegexTest`.
Unknown names return a nonzero status. After a native Windows process fault,
CI also runs the registered suites individually for diagnostics. The original
failure still fails the job.
