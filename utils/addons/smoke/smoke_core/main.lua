-- The add-on host's live smoke test: each #smoke subcommand checks one part of hs.* and replies with what it saw.
local util = require("util")

if hs.settings.get("broken") then
	error("broken on purpose (setting broken)")
end

hs.state.count = hs.state.count or 0
hs.state.loads = (hs.state.loads or 0) + 1

-- npc.say: an NPC told "addon-ping" answers from here, and its own quest script does not run.
hs.on("npc.say", function(e)
	if e.data:find("addon%-ping") then
		e.self:Say("pong from smoke_core " .. hs.version)
		return hs.CANCEL
	end
end, { priority = 10 })

hs.on_timer("tell", function(data)
	local who = hs.mob(data.id)
	if data.char then
		-- by character: a zone state load (S5-9) may bring the timer into a zone where the player has another id
		who = nil
		for _, p in ipairs(hs.world.players()) do
			if p:CharacterID() == data.char then
				who = p
			end
		end
	end
	if who then
		who:Message(15, "smoke timer fired: " .. data.text)
	end
end)

local commands = {}

function commands.reset(player, rest, reply)
	hs.state.count = 0
	hs.state.loads = 1
	reply("smoke state cleared")
end

function commands.ping(player, rest, reply)
	hs.state.count = hs.state.count + 1
	reply(string.format("smoke pong count=%d loads=%d", hs.state.count, hs.state.loads))
end

function commands.give(player, rest, reply)
	reply("smoke give " .. tostring(hs.items.give(player, 13005, 1)))
end

function commands.db(player, rest, reply)
	hs.db.query("INSERT INTO {visits} (character_id, note) VALUES (?, ?)", player:CharacterID(), "it's a visit")
	local rows = hs.db.query("SELECT COUNT(*) AS n FROM {visits} WHERE character_id = ?", player:CharacterID())
	local ok, err = pcall(hs.db.query, "SELECT * FROM account")
	reply("smoke db rows=" .. rows[1].n .. " guarded=" .. tostring(not ok and err:find("not the add%-on's") ~= nil))
end

function commands.setting(player, rest, reply)
	reply("smoke setting " .. hs.settings.get("greeting"))
end

function commands.call(player, rest, reply)
	local doubled, label = hs.call("smoke_lib", "twice", 21)
	reply("smoke call " .. doubled .. " " .. label)
end

-- #smoke timer [seconds]: one tell after 1 s, or after the seconds given (zs_encounter.sh carries a long one across a
-- zone state save and load).
function commands.timer(player, rest, reply)
	local seconds = tonumber(rest) or 1
	hs.timer.start("tell", math.floor(seconds * 1000),
		{ data = { id = player:GetID(), char = player:CharacterID(), text = util.shout("tick") } })
	reply("smoke timer started")
end

function commands.read(player, rest, reply)
	local z = hs.world.zone()
	reply("smoke read zone=" .. z.short_name .. " players=" .. #hs.world.players())
end

-- A client script's message (OP_HailstoneAddonMessage): answered to the same player.
hs.net.on_message(function(player, payload)
	hs.net.send(player, "pong:" .. payload)
end)

-- Cross-zone: #smoke xz TEXT goes out through world to this zone's own name and comes back here; the player who
-- asked hears of it as an add-on message.
local xz_player = 0
hs.cross_zone.on_message(function(from_zone, payload)
	hs.net.send(xz_player, "xz from " .. from_zone .. ": " .. payload)
end)

function commands.xz(player, rest, reply)
	xz_player = player:GetID()
	reply("smoke xz sent " .. tostring(hs.cross_zone.send(hs.world.zone().short_name, rest)))
end

-- Bot hooks (bots.quest): the owner hears of each, and the AI ticks are counted.
local bot_ticks = 0
local function tell_owner(e, what)
	if e.other then e.other:Message(15, "smoke saw " .. what .. " " .. e.self:GetCleanName()) end
end
hs.on("bot.spawn", function(e) tell_owner(e, "bot.spawn") end)
hs.on("bot.store", function(e) tell_owner(e, "bot.store") end)
hs.on("bot.ai_tick", function(e) bot_ticks = bot_ticks + 1 end)

function commands.bots(player, rest, reply)
	reply("smoke bot ticks " .. (bot_ticks > 0 and "seen" or "none"))
end

hs.command("smoke", function(player, args, reply)
	local sub, rest = args:match("^(%S+)%s*(.*)$")
	local fn = commands[sub or ""]
	if not fn then
		reply("smoke: reset ping give db setting call timer read xz bots")
		return
	end
	fn(player, rest, reply)
end, { level = 0, help = "the add-on host's smoke test" })

function on_load()
	hs.log("smoke_core loaded; saved count " .. tostring(hs.state.count))
end

function on_reload(old_state)
	hs.log("smoke_core reloaded; count " .. tostring(old_state.count))
end

function on_unload()
	hs.log("smoke_core unloading")
end
