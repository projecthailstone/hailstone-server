-- plugin::IP by hand (utils/quests/convert/plugins): Perl built it with pack/unpack
local P = require("hs_perl")
local plugin = require("plugin")

-- the dotted form of $client->GetIP() (the address's bytes, low byte first)
function plugin.IP(ip)
	ip = P.int(ip)
	local b = {}
	for i = 0, 3 do b[i + 1] = (ip >> (8 * i)) & 0xFF end
	return table.concat(b, ".")
end
