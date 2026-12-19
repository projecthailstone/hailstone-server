# Shared workflow

## Start or resume

1. Identify the symptom, expected result, owning repository and authorized scope. Record the target branch and whether the task concerns source, a packaged build or a running installation.
2. Inspect `git status --short --branch`, `git log -1 --oneline`, `git worktree list`, `git diff` and `git diff --cached`. Keep private paths local.
3. Use the [source map](codebase.md) to trace the operation. Recheck any earlier handoff against the current tree. Identify the smallest reproducible failure and a [validation path](validation.md).

## Implement and review

Add a focused case, make the smallest coherent change and check the failure path. Review the resulting diff for unrelated files, configuration changes and private values. Update operator guidance for any new prerequisite, recovery procedure or compatibility limit.

For a review, describe the triggering conditions, observed effect and relevant file and line. Separate demonstrated defects from unverified concerns.

## Handoff

Record revision, changed behavior, commands run, outcomes, skipped checks and remaining risks. For operational work include the target role, installed revision, temporary changes and restoration status. Remove addresses, account identifiers and secrets.
