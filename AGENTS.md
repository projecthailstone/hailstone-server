# Guidance for coding agents

Read [CONTRIBUTING.md](CONTRIBUTING.md) and the [agent briefing](docs/agents/README.md) before making or reviewing a change. This file is the shared source of instructions for the repository. Use the [workflow](docs/agents/workflow.md) to resume or hand off work.

## What this project is

Hailstone Server is a C++20 server derived from EQEmu. It serves RoF2 clients, negotiates optional Hailstone features and runs Lua quests. The dashboard uses Svelte and TypeScript. The client and server have separate repositories, build systems and licenses.

## Protect player state

- Identify the authority for a write. Check the database role, ownership epoch, transaction and retry behavior before changing a save. Keep transfers of items and currency atomic.
- A zone host can run several zones concurrently. Keep zone state on the owning thread. Hand workers snapshots or owned values and check the lifetime of callbacks during teardown.
- Preserve packet layouts, opcode assignments, capability negotiation and fallback behavior. Check size and bounds before decoding. Update both ends of an internal protocol change and test mixed versions where supported.
- Keep established file names, rule prefixes, database identifiers and build flags compatible. A project rename alone does not justify changing them.
- Enforce permissions and audit sensitive actions in the backend. Check denied requests and expired selections. Read the [contracts](docs/agents/contracts.md) before changing these boundaries.

## Build and test

Use [BUILD.md](BUILD.md) and the [validation guide](docs/agents/validation.md). Give each worktree its own build directory. Add regression coverage near the owning tests. Run the relevant checks and explain any missing dependencies or skipped suites. Report offline, simulated, database and live results separately.

## Operations and privacy

- A local script can change a running cluster. Inspect its targets and side effects first. Use disposable databases and synthetic accounts for development.
- Keep credentials, operator identities, real network addresses, private configuration, logs, dumps and game assets out of commits and shared reports. Use documentation addresses and placeholders.
- Keep live operations, publication and sibling repositories within the user's authorized scope. Never send secrets to review tools. Share project material with external reviewers only when authorized for that scope.

## Git workflow

Start from this repository's `main`. The public history starts with the sanitized Step 6 snapshot. Never import earlier private commits, branches or tags. Port reviewed changes as clean diffs.

Use a separate branch and worktree for concurrent work. Preserve other contributors' edits. Avoid stashing, resetting or rewriting shared work. Keep commits focused, use descriptive subjects and omit generated attribution trailers. Do not skip hooks, force-push or publish without authorization.

## When you finish

Update behavior docs, examples and tests alongside the change. Report files changed, checks and results, open risks and any required operator action. Distinguish a commit, a push and an installed release.
