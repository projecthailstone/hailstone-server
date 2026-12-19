-- plugins/MySQL.pl by hand (utils/quests/convert/plugins): Perl's DBI handle for the plugins that query the database
-- themselves (rathunt, Doors_Manip, MP3). It runs on the zone's Database class (zone/lua_database.cpp), on the
-- connection quests use, instead of reading eqemu_config.json for credentials.
local P = require("hs_perl")
local plugin = require("plugin")

local Statement = {}
Statement.__index = Statement

function Statement:execute(...)
	local args = table.pack(...)
	if args.n > 0 then
		local params = {}
		for i = 1, args.n do params[i] = args[i] end
		self.stmt:execute(params)
	else
		self.stmt:execute()
	end
	return 1
end

-- a row as values (Perl's list), nothing when there are no more
function Statement:fetchrow_array()
	local row = self.stmt:fetch_array()
	if row == nil then return end
	local n = self.stmt:num_fields()
	local out = {}
	for i = 1, n do out[i] = row[i] end
	return table.unpack(out, 1, n)
end

function Statement:fetchrow_hashref()
	return self.stmt:fetch_hash()
end

function Statement:rows()
	return self.stmt:num_rows()
end

function Statement:finish()
	return 1
end

local Handle = {}
Handle.__index = Handle

function Handle:prepare(sql)
	return setmetatable({ stmt = self.db:prepare(P.s(sql)) }, Statement)
end

function Handle:execute_sql(sql)
	local stmt = self:prepare(sql)
	stmt:execute()
	return stmt:rows()
end
Handle["do"] = Handle.execute_sql

function Handle:quote(s)
	return "'" .. P.s(s):gsub("\\", "\\\\"):gsub("'", "\\'") .. "'"
end

function Handle:disconnect()
	self.db:close()
	return 1
end

function plugin.LoadMysql()
	return setmetatable({ db = Database() }, Handle)
end
