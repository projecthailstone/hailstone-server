# Test host template

This template is for the existing local test infrastructure. Copy this directory to
a private `test-server` directory beside the `hailstone-server` checkout. It assumes
the existing Ubuntu builder image, test address and downloaded game data. The
Compose service names, ports and volumes are shared with the original test stack.
Never start both at once. Validate the private configuration with
`docker compose config --quiet` before any cutover.

Supply the environment variables named in the Compose file locally. Keep the
environment file, test accounts, runtime, backups and keys outside source control.
The image mounts the new checkout at `/src`. The build scripts produce the game
services and management tools in `build/bin`. See the [cluster harness](../cluster/README.md)
and [cutover runbook](../../docs/server/runbook-cutover.md) in the source tree.
