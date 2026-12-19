<p align="center">
  <img src="https://raw.githubusercontent.com/projecthailstone/hailstone-client/main/docs/images/logo.jpg" alt="Project Hailstone" width="520">
</p>

# Hailstone Server

Hailstone Server is a C++20 game server for the [Hailstone client](https://github.com/projecthailstone/hailstone-client). Built on [EQEmu](https://github.com/EQEmu/Server), it speaks RoF2 and adds support for live content updates, in-game editing and reconnecting to a running zone.

[Build from source](BUILD.md) · [Write a quest](docs/server/quests.md) · [Manage a server](docs/server/management.md) · [Contribute](CONTRIBUTING.md)

> [!IMPORTANT]
> **Development status** — Ready for controlled playtesting. Large-scale reconnects, world leadership under database stalls and snapshot performance still need work. See the [test results and open checks](docs/server/step5-closeout.md#remaining-verification) before planning a deployment.

## What you can do

- **Write quests in Lua 5.5.** Run a script against a [mock world](docs/server/quest-tests.md) and compare dialogue, rewards and hand-ins before trying it in game.
- **Review content changes.** Submit an NPC name or quest text change from a compatible client. A second reviewer can inspect the diff in the [dashboard](docs/server/step6-plan.md) before publication.
- **Update connected clients.** The [content feed](docs/server/content-feed.md) sends versioned changes to clients that support them.
- **Move a populated zone.** [Zone hosts](docs/server/zone-hosts.md) can transfer state to another host. With [session resume](docs/server/client-resume.md) enabled, compatible clients can reattach without a full zone reload.
- **Operate the server.** Inspect players, accounts, rules and process events in the dashboard. Use the [deployment tools](docs/server/hot-patch-ops.md) to stage a signed build and roll it back.

## Build and test on Linux

Install the [build prerequisites](BUILD.md), including a C++20 compiler, CMake, Ninja and Node.js 22.12 or newer for the dashboard.

```sh
git clone --recurse-submodules https://github.com/projecthailstone/hailstone-server.git
cd hailstone-server
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo -DEQEMU_BUILD_TESTS=ON
cmake --build build --parallel 6
utils/scripts/hs_test_offline.sh
```

The binaries land in `build/bin`. The offline suite creates a temporary runtime and skips database integration tests. To host a world, supply your own configuration, databases, game data, maps and quests. The [test host template](utils/test-server/README.md) assumes an existing lab environment. Check its addresses, mounts and service names before use. Addresses in `192.0.2.0/24` are documentation examples. Supply your own test settings privately.

## How the server fits together

| Component | Responsibility | Further reading |
| --- | --- | --- |
| `loginserver`, `world`, `ucs` | Sign-in, character selection, zone routing and chat | [World leadership](docs/server/world-ha.md) |
| `zonehost` | Runs multiple zones and handles player simulation, quests and handovers | [Zone state](docs/server/zone-state.md) · [Server add-ons](docs/server/addons.md) |
| `hs-node` | Starts and supervises processes on a host | [Supervisor runbook](docs/server/runbook-cutover.md) |
| `hs-control`, `hsctl` | Management API, web dashboard and command-line operations | [Management](docs/server/management.md) · [Restore runbook](docs/server/runbook-restore.md) |
| Database layer | Separates player records, content, runtime state and logs | [Database layout](docs/server/databases.md) · [Content registry](docs/server/content-registry.md) |

### Upgrading an existing installation

This repository begins with the source snapshot through Step 6. Earlier branch names, build IDs and test environments in the design notes belong to the predecessor project. Existing installations still use `hailstorm.json`, `eqemu_config.json`, the `Hailstorm:` rules and the original database and protocol identifiers. Preserve those names when upgrading.

## Contributing

See the [contributor guide](CONTRIBUTING.md) for bug reports, local checks and pull requests. The [agent handbook](docs/agents/README.md) maps common tasks to source files and tests. Report sensitive issues [privately](SECURITY.md).

## Credits and license

Hailstone Server builds on the work of the [EQEmu community](https://github.com/EQEmu/Server). It is distributed under the [GNU General Public License v3](LICENSE.md). Bundled dependencies retain their own licenses.
