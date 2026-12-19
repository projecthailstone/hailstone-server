-- zs_qt (slice S5-7 live test, docs/server/zone-state.md 16.5): quest timers keyed by uid survive a #zonestate
-- load. Installed for one zone as <zone>/player.lua by zs_qt_script.sql (zs_quest_timer.sh fills in @TYPE@ and
-- @FIRE_MS@); removed again by zs_qt_script_off.sql.
-- "zs_qt setup" from a GM: an NPC of type @TYPE@ spawned by quest beside the GM (entity variable zs_qt = quest) with a
-- running quest timer zs_qt_fire of @FIRE_MS@ ms, a quest timer zs_qt_paused of 30 s paused at once, and a signal 7 to
-- NPC type @TYPE@ queued for 10 minutes. Its script (<zone>/@TYPE@.lua) says when zs_qt_fire fires, and stops it.
-- "zs_qt status": the quest NPC's timers and the server's clock (Unix seconds).
-- "zs_qt resume": resumes zs_qt_paused, says its time left, and stops it.
-- Setup also spawns a second NPC of the type with no timers (entity variable zs_qt = plain), carried in the save.
-- "zs_qt rr": resumetimer while a timer of that name runs (stock restarted a copy, S5-7 restarts the real one): on the
-- quest NPC zs_qt_rr runs 50 s, is paused, set again to 5 s, resumed: it should have about 50 s; then it is stopped.
-- "zs_qt late" (after the save): the quest NPC gets zs_qt_late running and zs_qt_late_p paused, the plain NPC gets
-- zs_qt_plain running and zs_qt_plain_p paused; none is in the saved file.
-- "zs_qt check" (after loading that file in place): what each of them holds now.
local TYPE = @TYPE@
local FIRE_MS = @FIRE_MS@

local function tagged_npc(tag)
	for npc in eq.get_entity_list():GetNPCList().entries do
		if npc:EntityVariableExists("zs_qt") and npc:GetEntityVariable("zs_qt") == tag then
			return npc
		end
	end
	return nil
end

local function quest_npc()
	return tagged_npc("quest")
end

function event_say(e)
	local c = e.self
	if e.message == "zs_qt setup" then
		local m = eq.spawn2(TYPE, 0, 0, c:GetX() + 10, c:GetY(), c:GetZ(), c:GetHeading())
		if m == nil or not m.valid then
			c:Message(15, "zs_qt setup: cannot spawn NPC type " .. TYPE)
			return
		end
		local q = m:CastToNPC()
		q:SetEntityVariable("zs_qt", "quest")
		q:SetTimerMS("zs_qt_fire", FIRE_MS)
		q:SetTimerMS("zs_qt_paused", 30000)
		q:PauseTimer("zs_qt_paused")
		eq.signal(TYPE, 7, 600000)
		local pl = eq.spawn2(TYPE, 0, 0, c:GetX() - 10, c:GetY(), c:GetZ(), c:GetHeading())
		if pl ~= nil and pl.valid then
			pl:CastToNPC():SetEntityVariable("zs_qt", "plain")
		end
		c:Message(15, string.format("zs_qt setup done: quest NPC %s fire %d paused %s now %d", q:GetName(),
			q:GetRemainingTimeMS("zs_qt_fire"), tostring(q:IsPausedTimer("zs_qt_paused")), os.time()))
	elseif e.message == "zs_qt status" then
		local q = quest_npc()
		if q == nil then
			c:Message(15, "zs_qt status: no quest npc now " .. os.time())
			return
		end
		c:Message(15, string.format("zs_qt status: has_fire %s remaining %d paused %s now %d", tostring(q:HasTimer("zs_qt_fire")),
			q:GetRemainingTimeMS("zs_qt_fire"), tostring(q:IsPausedTimer("zs_qt_paused")), os.time()))
	elseif e.message == "zs_qt resume" then
		local q = quest_npc()
		if q == nil then
			c:Message(15, "zs_qt resume: no quest npc")
			return
		end
		q:ResumeTimer("zs_qt_paused")
		local left = q:GetRemainingTimeMS("zs_qt_paused")
		q:StopTimer("zs_qt_paused")
		c:Message(15, string.format("zs_qt resumed remaining %d paused %s", left, tostring(q:IsPausedTimer("zs_qt_paused"))))
	elseif e.message == "zs_qt rr" then
		local q = quest_npc()
		if q == nil then
			c:Message(15, "zs_qt rr: no quest npc")
			return
		end
		q:SetTimerMS("zs_qt_rr", 50000)
		q:PauseTimer("zs_qt_rr")
		q:SetTimerMS("zs_qt_rr", 5000)
		q:ResumeTimer("zs_qt_rr")
		local left = q:GetRemainingTimeMS("zs_qt_rr")
		q:StopTimer("zs_qt_rr")
		c:Message(15, string.format("zs_qt rr remaining %d paused %s", left, tostring(q:IsPausedTimer("zs_qt_rr"))))
	elseif e.message == "zs_qt late" then
		local q, pl = quest_npc(), tagged_npc("plain")
		if q == nil or pl == nil then
			c:Message(15, "zs_qt late: no quest or plain npc")
			return
		end
		q:SetTimerMS("zs_qt_late", 120000)
		q:SetTimerMS("zs_qt_late_p", 120000)
		q:PauseTimer("zs_qt_late_p")
		pl:SetTimerMS("zs_qt_plain", 120000)
		pl:SetTimerMS("zs_qt_plain_p", 120000)
		pl:PauseTimer("zs_qt_plain_p")
		c:Message(15, string.format("zs_qt late done: quest late %s late_p %s plain %s plain_p %s",
			tostring(q:HasTimer("zs_qt_late")), tostring(q:IsPausedTimer("zs_qt_late_p")),
			tostring(pl:HasTimer("zs_qt_plain")), tostring(pl:IsPausedTimer("zs_qt_plain_p"))))
	elseif e.message == "zs_qt check" then
		local q, pl = quest_npc(), tagged_npc("plain")
		if q == nil or pl == nil then
			c:Message(15, "zs_qt check: no quest or plain npc")
			return
		end
		c:Message(15, string.format("zs_qt check: fire %s paused %s late %s late_p %s plain %s plain_p %s",
			tostring(q:HasTimer("zs_qt_fire")), tostring(q:IsPausedTimer("zs_qt_paused")),
			tostring(q:HasTimer("zs_qt_late")), tostring(q:IsPausedTimer("zs_qt_late_p")),
			tostring(pl:HasTimer("zs_qt_plain")), tostring(pl:IsPausedTimer("zs_qt_plain_p"))))
	end
end
