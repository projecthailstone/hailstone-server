# Runbook: the server release signing key

Slice D5-1 (hot-patch-ops.md 3.5). Every release's `SHA256SUMS` is signed with Ed25519, and a supervisor runs a
release only when the signature checks against the public key in its config (`deploy.release_key` in
`hailstorm.json`, default `release.pub` next to it). This key is **only** for server releases: never the Hailstone
client's update key or an add-on key.

Keep the signing key on a separate signing machine. Anyone with that key can sign a release.
Keep it out of the repository, server hosts, containers, build images and shared volumes.
Only the public key, `release.pub`, belongs on a server.

## Making the key (once, by hand, on another machine)

Use a machine that is not a server: a laptop, a desktop that runs no Hailstone Server containers, or an offline machine.
Either tool makes the same files (the secret key is 128 hex digits, Monocypher's 64-byte Ed25519 secret key; the
public key 64):

- the Hailstone client's `hailstone_sign` (`tools/hailstone_sign.cpp`, built with the client's tools, also on
  Windows), or
- the server's `hs-release-tool` (`utils/release/hs_release_tool.cpp`), copied from a server build
  (`build/bin/hs-release-tool`) or built on that machine.

```sh
# on the signing machine, not the server
mkdir -p ~/.config/hailstorm && chmod 700 ~/.config/hailstorm
hailstone_sign keygen ~/.config/hailstorm/release-signing.key        # or: hs-release-tool keygen <same file>
hailstone_sign public ~/.config/hailstorm/release-signing.key > release.pub
```

`keygen` refuses to overwrite a file and makes it 0600. Use a new file: this key is never the client's update key or
an add-on key. Keep a second copy of `release-signing.key` offline (a password manager or an encrypted USB stick).

`release.pub` is public: copy it to every server's runtime folder (the test server's is
`test-server/runtime/release.pub`, seen as `/server/release.pub`), or put it elsewhere and name it in `hailstorm.json`
as `deploy.release_key` (relative to the runtime folder). `hs-release` checks against the same key the supervisors use:
`deploy.release_key`, else `release.pub`.

## Signing a release

The secret key goes in on standard input from the signing machine, over ssh, so it is never written on the server; it
lives only in `hs-release`'s memory while it signs:

```sh
# on the signing machine
ssh <server-host> docker exec -i hailstorm-server /src/.worktrees/<wt>/utils/release/hs-release --key - <ref> \
    < ~/.config/hailstorm/release-signing.key
```

A long build can run without the key first: `hs-release <ref>` (on the server) leaves the release complete but unsigned
in `releases/<name>.partial`; sign and place it later from the signing machine with
`ssh <server-host> docker exec -i hailstorm-server .../hs-release --finish <name> --key - < ~/.config/hailstorm/release-signing.key`.
`hs-release` refuses to put in place a release signed with any key but the configured public key.

Check a release by hand: `hs-release-tool verify /server/release.pub /server/releases/<sha>`.

## Losing or leaking the key

It signs only release checksums. Make a new key as above, put the new `release.pub` on every server, and rebuild the
releases still wanted from git (`hs-release <sha> --key -`): a release is a commit, so nothing is lost. Releases signed
with the old key stop verifying as soon as the new `release.pub` is in place.

## Tests

Tests never use the real key. `tests/release_manifest_test.h` makes keys from fixed seeds, and
`utils/release/test-hs-release.sh` makes a throwaway key in its own temporary folder.
