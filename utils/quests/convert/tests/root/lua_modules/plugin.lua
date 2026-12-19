-- plugin: the few Perl plugins (converted by pl2lua.py) the converter fixtures call, as the PEQ quests'
-- lua_modules/plugin.lua and lua_modules/plugins/check_handin.lua
local P = require("hs_perl")
local plugin = {}
package.loaded.plugin = plugin

-- plugin::check_handin($item1 => #required_amount,...);
function plugin.check_handin(...)
	local args = {...}
	local hashref = P.shift(args)
	local required = P.list_hash({table.unpack(args)})
	local client = P.client()
	local npc = P.npc()
	local currencies = {"platinum", "gold", "silver", "copper"}
	for _, currency in ipairs(currencies) do
		local value = P.val("$" .. P.s(currency))
		if P.n(value) > 0 then
			hashref[P.k(currency)] = value
		end
	end
	local item_insts = {P.item_inst(P.E, 1), P.item_inst(P.E, 2), P.item_inst(P.E, 3), P.item_inst(P.E, 4)}
	do return (npc:CheckHandin(client, hashref, required, {table.unpack(item_insts)}) and 1 or 0) end
end

function plugin.return_items(...)
end

-- the guildmasters' tome hand-ins: recorded, so a test sees that it ran
function plugin.try_tome_handins(...)
	quest.debug("try_tome_handins")
end

return plugin
