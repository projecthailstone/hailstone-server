# Test host templates

Copy this directory to a private `test-server` directory beside a dedicated
`hailstone-server` checkout. Keep environment files, runtime data, keys and
backups outside source control. The default templates use fixed game ports and
build paths. Do not run two stacks with the same source checkout or
`SERVER_ADDRESS` at once. The isolated HS Control procedure below gives the
stack its own project, containers, database volume, runtime and checkout.

## Fresh installation with HS Control

Use `docker-compose.control.yml` **by itself**. It creates a separate Compose
project, database volume and `control-runtime/` directory. It runs HS Control
without Spire. It does not migrate an existing server, its administrators,
schedules or data. Leave the original runtime and backups intact.

### Prepare the host

- Use Linux x86-64, Docker Compose v2, curl, jq and the existing Ubuntu 24.04 builder
  image `hailstorm-server:24.04`. The image runs as `ubuntu` (UID 1000) in
  `/server`. Give that user write access to `control-runtime/` and the dedicated
  checkout. Start with a fresh build directory and initialize the checkout's
  submodules as described in [BUILD.md](../../BUILD.md).
- Place a private copy of the authorized quest checkout in
  `control-runtime/quests/` with its own `.git/` directory. Supply
  `downloads/maps.zip` and `downloads/peq-dump.zip` under `HTS_DIR`. Setup
  expects `maps/base/` after extraction and `peq-dump/create_all_tables.sql`
  in the database archive. The downloads mount is read-only.
- From the private `test-server` directory, create a restricted `.env.control`
  file. Set `HTS_DIR` to an absolute path. Set `DB_ROOT_PASSWORD`, `DB_NAME`,
  `DB_USER`, `DB_PASSWORD`, `WORLD_KEY`, `SERVER_ADDRESS`, `SERVER_LONGNAME`,
  `SERVER_SHORTNAME`, `MIN_ZONE_PROCESSES=0`, `TEST_ACCOUNT` and `TEST_PASSWORD`.
  Use new credentials and a synthetic test account of 1–30 letters, digits
  or underscores. Choose a host address on an isolated test network for the
  published game ports. The database and dashboard bind to host loopback.

### Run beside an existing stack

Use this only after host-level inspection confirms the selected container
names, loopback database/dashboard ports and game address are free. Create a
private `.env.control.isolated` with the same required server/database settings
as `.env.control`, plus unique values for:

```dotenv
CONTROL_PROJECT_NAME=hailstorm-control-parity
CONTROL_DB_CONTAINER=hailstorm-control-parity-db
CONTROL_SERVER_CONTAINER=hailstorm-control-parity-server
CONTROL_SOURCE_DIR=/absolute/path/to/hailstone-server
CONTROL_RUNTIME_DIR=/absolute/path/to/control-runtime
CONTROL_DB_HOST_PORT=13312
CONTROL_WEB_HOST_PORT=13005
CONTROL_GAME_SUBNET=<unused-private-CIDR>
SERVER_ADDRESS=<gateway-address-inside-that-CIDR>
```

The database volume is scoped to the project name. Builds write to the
selected checkout's `build/` directory, so do not use a checkout whose build
directory is shared with another running stack. Database and dashboard bind
to loopback. Choose unused host ports. `CONTROL_GAME_SUBNET` must be a private
CIDR that overlaps neither a host route nor any Docker network. `SERVER_ADDRESS`
must be an unused address within it, normally the `.1` gateway. The isolated
overlay gives this project a dedicated bridge; the published game ports bind
only to that bridge gateway instead of a LAN address. The client under test
must run on this host and connect to the gateway address. Login, zoning and camp
must pass before treating this path as verified. The RoF2 login client uses UDP
5999; TCP 5998 is the internal world-to-login connection and stays inside the
bridge. Game UDP ports remain 5998, 5999, 9000, 7000–7099 and 7778, with TCP
7778 for the Hailstone client tunnel. Check Docker mappings and TCP/UDP
listeners for the gateway before starting. If routing through the gateway is
not supported by the client setup, keep both stacks stopped and choose another
isolated test method.

Use this environment file for every Compose command. Set the two shell
variables used by the build and browser checks to the same values:

```bash
CONTROL_ENV_FILE=.env.control.isolated
CONTROL_ISOLATED_STACK=1
export CONTROL_ISOLATED_STACK
export CONTROL_SOURCE_DIR=/absolute/path/to/hailstone-server
export CONTROL_WEB_HOST_PORT=13005
control_compose() {
    docker compose --env-file "$CONTROL_ENV_FILE" \
        -f docker-compose.control.yml \
        -f docker-compose.control.isolated.yml "$@"
}
control_compose config --quiet
control_compose up -d
```

Keep the function in the same Bash session. Stop only this project with
`control_compose stop`; keep its runtime and project-scoped DB
volume together for the rollback rehearsal. `HTS_DIR` may refer to the
authorized read-only downloads.

### Build and initialize

Run these blocks from the same Bash session. Check each step before continuing.
The server container waits for setup while MariaDB initializes.

```bash
control_compose() {
    if [ "${CONTROL_ISOLATED_STACK:-0}" = 1 ]; then
        docker compose --env-file "${CONTROL_ENV_FILE:-.env.control}" \
            -f docker-compose.control.yml \
            -f docker-compose.control.isolated.yml "$@"
    else
        docker compose --env-file "${CONTROL_ENV_FILE:-.env.control}" \
            -f docker-compose.control.yml "$@"
    fi
}
control_compose config --quiet
control_compose up -d
control_compose exec server sh -c 'command -v xz && command -v curl'
```

The dashboard build needs Node.js 22.12 or later and npm before the first
CMake configure. If the image lacks `xz`, install `xz-utils` in the builder
first. The pinned installer downloads and verifies Node.js. Skip it if the
image already supplies compatible tools. Repeat it after container recreation
if necessary. The first vcpkg build can also require network access.

```bash
control_compose exec -u 0 server bash /src/hs-control/web/tools/install-node.sh
source_dir=${CONTROL_SOURCE_DIR:-../hailstone-server}
build_id=$(git -C "$source_dir" rev-parse --short=12 HEAD)
if [ -n "$(git -C "$source_dir" status --porcelain)" ]; then
    build_id="${build_id}-dirty"
fi
control_compose exec -e HAILSTORM_BUILD_ID="$build_id" -e BUILD_JOBS=4 server hst-build
control_compose exec server hst-setup
```

The template sets `HST_CONTROL_ONLY=1`. The default build includes
`hs_control_web` and generates `zonehost` with `zone`. Setup links the binaries,
selects `bin/hs-control-web` as the dashboard root, seeds an empty database,
runs migrations, builds shared memory and creates the game login. It refuses
existing legacy configurations. Never fabricate the `.hst-control-only`
or `.setup-done` markers to bypass these checks.

Create the first dashboard owner once, in a private terminal. Choose a name
distinct from the game account. Enroll the printed TOTP secret and store the
recovery codes offline. Keep the terminal output private.

```bash
read -r -p 'First HS Control owner name: ' owner_name
control_compose exec server bin/hs-control admin:create-owner "$owner_name"
control_compose restart server
```

### Verify readiness

Wait for startup, then check the supervisor, HTTP API and dashboard separately.
The supervisor's HS Control TCP check covers its internal listener on 3011.
The browser uses `CONTROL_WEB_HOST_PORT` (default 3005) forwarded to container
port 3010.

```bash
control_compose exec -T server bin/hs-node status | jq -e '
    .processes |
    (map(.spec.name) | sort) ==
        ["hs-control","login","ucs","world","zonehost-1","zonehost-2"] and
    all(.[]; .state == "running" and .ready and
             (.spec.kind != "zonehost" or .host_ready))'
curl -fsS "http://127.0.0.1:${CONTROL_WEB_HOST_PORT:-3005}/api/v1/health" |
    jq -e --arg id "$build_id" '.ok == true and .build == $id'
curl -fsS -o /dev/null "http://127.0.0.1:${CONTROL_WEB_HOST_PORT:-3005}/"
```

Expect two `true` results and a successful dashboard response.
If health works but the dashboard returns 503, check that
`bin/hs-control-web/manifest.json` and the running binary share the same build
ID. An `unknown` build cannot serve the dashboard. Rebuild both together.

Open HS Control at `http://127.0.0.1:${CONTROL_WEB_HOST_PORT:-3005}/` locally or
through an SSH tunnel.
Sign in and check that world is connected, both zone hosts are ready, and
login, world, UCS and HS Control are running. Test a game login, zoning,
camp and login again with the synthetic account. Stop this stack with
`control_compose stop` before returning to another stack. Keep the database
volume and runtime together for recovery.

## Existing Spire installation

The original `docker-compose.yml` retains the Spire UI and its environment
requirements. Use its own private environment, `runtime/` and
`docker compose config --quiet`. See the [cluster harness](../cluster/README.md)
and [legacy cutover runbook](../../docs/server/runbook-cutover.md) in the source
tree. That cutover moves process supervision to hs-node and keeps Spire.
