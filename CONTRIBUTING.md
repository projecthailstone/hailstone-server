# Contributing to Hailstone Server

Bug reports, quest tests, documentation and code changes are welcome. The same review expectations apply to everyone. Coding assistants should also read [AGENTS.md](AGENTS.md).

## Reporting a bug

[Open an issue](https://github.com/projecthailstone/hailstone-server/issues/new) with the smallest sequence that reproduces the problem. Include the expected and observed results, server revision, client build, operating system and relevant database version. For a disconnect, include the zone, instance, host, approximate timestamp with time zone and whether resume was enabled.

A short, redacted excerpt from each affected process helps correlate events. Remove account details, addresses, tokens and player data. Use [private reporting](SECURITY.md) for vulnerabilities or exposed credentials.

## Before you start

- Discuss changes to the wire protocol, schema, public quest API or deployment behavior early. Describe what an older server or client will see.
- Branch from this repository’s `main`. Keep unrelated changes separate. A dedicated worktree lets you use a fresh build directory without disturbing a running checkout.
- Read the [source map](docs/agents/codebase.md) and find an existing test for the behavior. For a bug, try to make that test fail first.

## Building and testing

Follow [BUILD.md](BUILD.md) for prerequisites, the offline suite and source checks. The [validation guide](docs/agents/validation.md) covers focused tests. Use a disposable schema and synthetic accounts for integration work. Inspect the target before running scripts that start services, change rules, write to a database or stop a host.

For a documentation change, verify links and commands against the current tree. For a performance change, report the workload, hardware, sample duration and before/after measurements. Include stalls, lost connections and failed assertions alongside averages.

## Code guidelines

- Use C++20 and match the surrounding style. Keep changes local to the component that owns the behavior.
- Zone hosts run multiple zones in one process. Keep mutable state scoped to its owner and pass owned data to workers. Document any new synchronization.
- Keep money and item transfers atomic in the player database. Test retries and ownership loss for changes to saves or recovery.
- Preserve compatibility with existing configuration names and RoF2 clients. Negotiate optional extensions and test the fallback path.
- For dashboard changes, enforce permissions on the server and test the denied request as well as the visible controls.
- Update the relevant [server guide](docs/server) and regression tests with the behavior. Include upgrade and rollback instructions when operators need them.

## Quests and add-ons

Use the [Lua quest guide](docs/server/quests.md), [quest runner](docs/server/quest-tests.md) and [server add-on API](docs/server/addons.md). Keep examples small and original. For a reward change, show what happens on success, refusal and a repeated hand-in.

## Source and data

Keep upstream credit and license notices intact. Submit only material you have the right to distribute. Exclude proprietary game files, private quest collections, database dumps, captures with account data, keys, logs and local builds. Document the origin and license of any new dependency.

## Working with AI tools

You are responsible for every change you submit. Read the diff, check assumptions against the source and explain how you verified the behavior. Keep private code and operational data out of external tools unless explicitly authorized. The [handbook](docs/agents/README.md) gives contributors and reviewers a common set of checks.

## Commits and pull requests

Use a short subject that describes the change, such as “Restore the seller listing after a zone handover”. Explain the problem, the fix and how to reproduce the result. List the checks you ran and any skipped cases. Distinguish mock results, disposable database tests and live sessions. Include redacted screenshots for visible dashboard changes when useful.

Contributions are made under the project's [GNU General Public License v3](LICENSE.md).
