-- player.lua
function event_say(e)
    if e.message ~= "hsreference" then return end
    local client = e.self
    local failed = {}

    local function check(label, fn)
        local ok, _ = pcall(fn)
        if not ok then
            table.insert(failed, label)
        end
    end

    check("language_number", function()
        assert(type(e.language) == "number")
    end)

    check("accountid_number", function()
        assert(type(client:AccountID()) == "number")
    end)

    check("getlevel_number", function()
        assert(type(client:GetLevel()) == "number")
    end)

    check("getname_string", function()
        assert(type(client:GetName()) == "string")
    end)

    check("isclient_true", function()
        assert(client:IsClient() == true)
    end)

    check("getid_number", function()
        assert(type(client:GetID()) == "number")
    end)

    check("gethpratio_number", function()
        assert(type(client:GetHPRatio()) == "number")
    end)

    check("getexp_number", function()
        assert(type(client:GetEXP()) == "number")
    end)

    check("calcdist_self", function()
        assert(type(client:CalculateDistance(client)) == "number")
    end)

    check("calcdist_xyz", function()
        assert(type(client:CalculateDistance(client:GetX(), client:GetY(), client:GetZ())) == "number")
    end)

    check("event_say_type_number", function()
        assert(type(Event.say) == "number")
    end)

    check("maxlevel_string", function()
        assert(type(eq.get_rule("Character:MaxLevel")) == "string")
    end)

    check("zone_id_number", function()
        assert(type(eq.get_zone_id()) == "number")
    end)

    check("spawnbotcount_zero", function()
        assert(type(quest.spawnbotcount()) == "number")
    end)

    check("spawnbotcount_one", function()
        assert(type(quest.spawnbotcount(1)) == "number")
    end)

    local text = "HSPLAYER OK"
    if #failed > 0 then
        text = "HSPLAYER FAIL " .. table.concat(failed, ",")
    end
    client:Message(15, text)
end
