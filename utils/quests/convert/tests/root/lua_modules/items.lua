-- items.check_turn_in and items.return_items, as the PEQ quests' lua_modules/items.lua
local items = {};

function items.check_turn_in(trade, trade_check)
    local handin_data = {};
    local index = 1;
    for key, value in pairs(trade) do
        if (key:findi("item")) then
            local item_id = value:GetID()
            if item_id ~= nil and item_id ~= 0 then
                if handin_data[item_id] ~= nil then
                    handin_data[item_id] = handin_data[item_id] + 1
                else
                    handin_data[item_id] = 1
                end
            end
        end
    end

    local item_data = {};
    for x = 1, 4 do
        local inst = trade["item" .. x];
        if (inst.valid) then
            item_data[x] = inst
        end
    end

    local required_data = {}
    for i = 1, 4 do
        local key = "item" .. i;
        local item_id = trade_check[key]
    
        if item_id ~= nil and item_id ~= 0 then
            if required_data[item_id] ~= nil then
                required_data[item_id] = required_data[item_id] + 1
            else
                required_data[item_id] = 1
            end
        end
    end

	local currencies = { "platinum", "gold", "silver", "copper" }

	-- Loop through each currency and check the corresponding key in trade_check
	for _, currency in ipairs(currencies) do
		if trade_check[currency] ~= nil and trade_check[currency] ~= 0 then
			-- Process the currency value
			local amount = trade_check[currency]
			required_data[currency] = amount
			-- You can perform your logic here, like adding to total or comparing values
		end
	end

	for _, currency in ipairs(currencies) do
		if trade[currency] ~= nil and trade[currency] ~= 0 then
			handin_data[currency] = trade[currency]
		end 
	end

    if (trade.self) then
        return trade.self:CheckHandin(trade.other, handin_data, required_data, item_data);
    else
        return false
    end
end

function items.return_items(npc, client, trade, text)
	npc:ReturnHandinItems(client);
end

return items;
