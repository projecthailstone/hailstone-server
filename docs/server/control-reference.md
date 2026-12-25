# HS Control operator reference

## Quest attachments

To find the script that answers a hail, identify the NPC type ID, zone short name and instance version. Open Quests and search paths and script text. Check the attachment target before editing. A file name can be misleading when a script has a literal quest header.

For each location the zone tries the NPC type ID, then the NPC name, then the default quest. Check the instance version first, then the zone, then global scripts. A more specific match can explain why an edit to a default script has no effect.

| Example header target | Where it applies |
| --- | --- |
| quest.npc(1234, ...) | NPC type 1234 in any zone |
| quest.npc({zone = "example", id = 1234}, ...) | NPC type 1234 in the specified zone |
| quest.npc({zone = "example", version = 1, file = "Guard_A"}, ...) | Guard_A in instance version 1 |
| quest.npc({zone = "example", default = true}, ...) | NPCs without a more specific quest in the zone |

The following example assumes a disposable zone called example. Substitute its real short name and the intended NPC type ID before testing.

```lua
quest.npc({zone = "example", id = 1234}, {
    say = function(e)
        if e.message:lower() == "hail" then
            e.self:Say("Welcome to the outpost.")
        end
    end,
})
```

A literal header keeps its attachment when the file moves. A script without a header or with a computed target can attach by path. Resolve collision warnings before publishing. Two scripts targeting the same place can leave one unused. Search the Guide for Lua quest reference to look up handlers and methods.

## Quest conversations and hand-ins

Open Quest data to edit keywords, conditions, turn-ins and rewards. Open Quests to edit the NPC script that attaches the data. Search for the exact document name in the script, including the zone folder. For example, the NPC script can use the following call for a document named example/Guard_A.

```lua
quest.data("example/Guard_A")
```

A new document needs a script that calls it. Each event has one handler. A Lua say handler can coexist with a data-driven trade handler, but defining say in both places causes a conflict. Check all scripts using a document before deleting it or changing a named hook.

In Conversation, place specific rules before general ones. Each rule needs a matching keyword and all its conditions. Select stop after this rule fires to prevent additional matching rules from running. Use Links to follow the greeting through the dialogue and find choices that lead nowhere.

In Turn-ins, check item IDs, quantities and each coin denomination. Pay particular attention to when the rule checks conditions.

| Condition timing | Effect of a failed condition |
| --- | --- |
| Before the hand-in | This rule leaves the offered items available. Later rules can still match. |
| After the hand-in | A matching hand-in consumes the required items even when the condition prevents the reward. |

Choose how to handle unused items. The always returned option explicitly returns leftovers. The server rule option follows Items:AlwaysReturnHandins. Neither choice restores items already consumed by a matching rule. Use a synthetic character to check a successful exchange, a missing item, an extra item, an incorrect coin amount and a failed eligibility check. Confirm both the remaining inventory and the reward after logging back in.

## Quest testing and recovery

Check the change set number before testing. In the script editor, Save to draft and test writes the current text to a draft. Test runs the selected version. In Quest data, first confirm that a script names the document. A document without a caller has no script for the runner to exercise.

Read the test job output for load errors, failed cases and skipped cases. Recorded tests compare calls against earlier traces. Smoke tests exercise generated inputs, including newly added keywords. The runner uses simulated player and NPC state. A passing test cannot verify live zone selection, inventory persistence or delivery to a client.

Before publishing, inspect every row in the change set. Save and publish can publish the entire set. If the result says submitted for review, wait for the review decision. For a newer publish, compare the published version on the left with your work on the right. Use my side rebases the edited text on the newer version. Save again and retest after merging.

Record the published content version. Exercise the affected interaction in the intended zone and instance. For a missed reload, check Server reloads and the affected zone before retrying. A dispatch acknowledgment alone cannot confirm that the zone loaded the change.

To recover a previous script, open History, inspect its commit and select Restore this version. Review the resulting change set, test and publish it. If history is empty, check whether the server has an initialized quest export repository. Restoring script text leaves earlier player transactions intact. Investigate any missing or duplicate reward separately before repeating a hand-in.

## Access for operators

Open **Admins** to create a separate account for each operator. Choose the least privileged role that covers the assignment. An owner can manage every account. An admin can manage GM, content developer and read-only accounts. Check any additional grants when reviewing an existing operator.

**New account** and **Reset** show a temporary password once. Deliver it privately to the intended operator, then dismiss the notice. First login requires a password change and TOTP enrollment. A reset requires enrollment again.

For a departing operator, confirm the account name before choosing **Disable**. Disabling ends sessions and revokes API tokens. Identify any integrations that depend on those tokens before a planned change. Review the action in Audit and verify that other authorized operators can still sign in.

## Review an audit entry

Open **Audit** and narrow the time range. Try `1h` for the last hour or `2d` for two days. Filter by exact actor, action such as `changeset.*`, or target type. Select **Search**. Use **Older** for earlier records or **Show them** when new entries arrive.

Open the row number to inspect the request and compare the recorded values. A change may involve several rows. Confirm the action result as well as the target before drawing conclusions. Keep operator identities, request details, scripts and player data in the authorized environment.

Where permitted, select **Verify the chain**. Record the checked row count and last seal. Investigate a broken chain or rows unsealed for more than ten minutes before relying on completeness. Preserve evidence and escalate to the server owner.

## Resolve a change conflict

Open the change set and identify the table and key of each contested row. Use **Compare with the row now** to compare the saved draft with current content. Confirm what the other editor intended before resolving conflicts.

If the current version already covers your change, remove the row from the draft. If both changes are needed, review each overlapping field before reapplying your edit. For a conflicting insertion, confirm the existing record represents the same entity before converting to an update.

Validate the entire change set again. Review linked records and the final diff before requesting approval. After publication, verify the recorded version and the result in the affected zone. If the result is unexpected, inspect later edits before proposing a revert.

## Drain a zone host

Open **Cluster**, select **Refresh** and check the host, its zone instances and player counts. Confirm other eligible hosts can take the load. Check pinned and isolated placements before deciding which host can leave service.

**Drain** stops new zone assignments to the host. Players receive a warning and remaining zones stop at the chosen deadline. Confirm the maintenance window before accepting. Monitor the host until its zones have left. After maintenance, confirm it is healthy and choose **Undrain** to allow assignments again.

To investigate a recurring zone failure, check that an isolation host is available. **Isolate** changes future placement. **Isolate now** also stops the instance. Confirm the zone and instance number first. Use **Clear** once normal placement is safe again.

## Verify a deployment plan

Open **Deploy** and choose **Refresh releases**. Match **From** to the running release and **To** to the intended local release. Check the release notes and decide whether the change is eligible for **Zones only**. Confirm backups and a recovery path before maintenance.

Choose **Plan and verify**. Review every check and the staging result. Expand **Full plan and staging results** to investigate a failure. Changing the releases or scope requires a fresh plan. A successful plan leaves deployment as a separate operator decision.

After an authorized start, follow the deployment number, phase, target and state. If a step fails, check the current state before retrying or choosing a recovery action. Verify release versions, world connectivity, zone capacity and a test login after deployment or rollback.

## Lua event fields and returns

With `quests.read`, open **Quests → Browse Lua quest API**. Set **Event entity** to NPC and **Event callback** to `event_say`, then choose **Inspect entry**. Check the entity before copying a handler. Different entities can receive different fields for the same event.

For a player speaking to an NPC, `e.self` is the NPC, `e.other` is the client, `e.message` is the spoken text and `e.language` is the language ID. In a script attached by path, try this handler with a test character.

```lua
function event_say(e)
    if e.message:lower() == "directions" then
        e.self:Say("Follow the river north.")
    end
    return 0
end
```

The NPC event dispatcher reads one numeric result as an integer. A missing result or a boolean gives zero. The caller decides what each number means. Check the event before using a nonzero return to change game behavior. A method's **Returns** field describes the method itself.

Saving a script draft requires `changes.edit` and `quests.edit`. Testing that draft requires `quests.test` and `quests.edit`. Publishing it requires `changes.publish` and `quests.edit`.

## Dialogue windows

To show directions only to the player who asked, replace the `e.self:Say` line in **Lua event fields and returns** with this call.

```lua
e.other:DialogueWindow("{title:Outpost map}Follow the {gold}river~ north.")
```

The client methods `DialogueWindow` and `DiaWind` use the same renderer. The title appears in the window header. The gold color starts before river and ends at the tilde. Use fixed, reviewed text because the renderer interprets markup and response controls.

On a test client, target the NPC and say directions. Check the title, highlighted word and closing behavior. Try an unrelated phrase and confirm that no window opens. The simulated quest runner cannot verify client rendering.

## Prepared statements

Use a prepared statement for a bounded lookup when a quest needs published content. The script runs with the zone's database access. Dashboard permissions govern who can edit and publish the script. Never write player state directly from quest SQL. Use the owning game or administrative workflow for inventory, currency and other player changes.

This helper borrows the zone's Content connection. Pass a known test item ID. The lookup returns the item name or nil if no row matches.

```lua
local function item_name(id)
    local db = Database(Database.Content)
    local stmt
    local ok, name = pcall(function()
        stmt = db:prepare("SELECT name FROM items WHERE id = ? LIMIT 1")
        stmt:execute({id})
        local row = stmt:fetch_hash()
        return row and row.name
    end)
    if stmt then stmt:close() end
    db:close()
    if not ok then error("Item lookup failed") end
    return name
end
```

Keep SQL fixed and bind values in placeholder order, starting at index one. The first nil ends the argument list. Copy any needed fields before fetching another row because the binding reuses its result table. Close the statement before releasing the database handle, including on error. Check a known item and a missing ID against disposable content before publishing.
