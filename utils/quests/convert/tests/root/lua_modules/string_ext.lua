-- string:findi and its pattern transform, as the PEQ quests' lua_modules/string_ext.lua
function string:case_insensitive_pattern()
	local p = self:gsub("(%%?)(.)", function(percent, letter)
		if percent ~= "" or not letter:match("%a") then
			return percent .. letter;
		else
			return string.format("[%s%s]", letter:lower(), letter:upper());
		end
	end);
	return p;
end

function string:findi(pattern, init, plain)
	if(init ~= nil and plain ~= nil) then
		return self:find(pattern:case_insensitive_pattern(), init, plain);
	else
		return self:find(pattern:case_insensitive_pattern());
	end	
end

