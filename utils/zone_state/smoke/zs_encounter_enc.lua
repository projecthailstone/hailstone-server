-- zs_enc (slice S5-9 live test, docs/server/zone-state.md 16.11): the test encounter, installed as
-- <zone>/encounters/zs_enc.lua by zs_encounter_script.sql. Every registration names a file-level function, so a zone
-- state carries it by name; the fight's state is file-level locals (the phase, a list and an index sharing their
-- entries, the boss as a quest object) and an encounter timer.
-- Signal 1 to the boss: the next phase, told to every client as "zs_enc phase N: <line>".
-- A player's "zs_enc status": the state as one line.
local TYPE = @TYPE@
local LINES = { "the boss wakes", "the boss calls its adds", "the boss enrages", "the boss falls" }

local phase = 0
local hits = {}
local by_phase = {}
local boss = nil
local ticks = 0

local function tell_all(msg)
	for c in eq.get_entity_list():GetClientList().entries do
		c:Message(15, msg)
	end
end

local function Boss_Signal(e)
	if e.signal ~= 1 or not e.self:EntityVariableExists("zs_enc") then
		return
	end
	phase = phase + 1
	local entry = { phase = phase, line = LINES[phase] or "the end" }
	table.insert(hits, entry)
	by_phase[phase] = entry
	tell_all(string.format("zs_enc phase %d: %s", phase, entry.line))
end

local function Player_Say(e)
	if e.message ~= "zs_enc status" then
		return
	end
	local shared = #hits > 0
	for _, h in ipairs(hits) do
		if by_phase[h.phase] ~= h then
			shared = false
		end
	end
	local b = "nil"
	if boss ~= nil and boss.valid then
		b = boss:GetEntityVariable("zs_enc")
	end
	e.self:Message(15, string.format("zs_enc status: phase %d hits %d shared %s boss %s ticks %d", phase, #hits,
		tostring(shared), b, ticks))
end

function event_timer(e)
	if e.timer == "zs_enc_tick" then
		ticks = ticks + 1
	end
end

function event_encounter_load(e)
	for n in eq.get_entity_list():GetNPCList().entries do
		if n:GetNPCTypeID() == TYPE and n:EntityVariableExists("zs_enc") then
			boss = n
		end
	end
	eq.register_npc_event(Event.signal, TYPE, Boss_Signal)
	eq.register_player_event(Event.say, Player_Say)
	eq.set_timer("zs_enc_tick", 2000)
	tell_all("zs_enc loaded")
end
