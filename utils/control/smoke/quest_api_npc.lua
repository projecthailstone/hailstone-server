-- NPC.lua
function event_say(e)
    local client = e.other
    local failed = {}

    local function check(label, fn)
        local ok, _ = pcall(fn)
        if not ok then
            table.insert(failed, label)
        end
    end

    check("message_string", function()
        assert(type(e.message) == "string")
    end)

    check("language_number", function()
        assert(type(e.language) == "number")
    end)

    check("other_isclient", function()
        assert(client:IsClient() == true)
    end)

    check("npctypeid_number", function()
        assert(type(e.self:GetNPCTypeID()) == "number")
    end)

    check("calcdist_other", function()
        assert(type(e.self:CalculateDistance(e.other)) == "number")
    end)

    check("cleanname_string", function()
        assert(type(e.self:GetCleanName()) == "string")
    end)

    local text = "HSNPC OK"
    if #failed > 0 then
        text = "HSNPC FAIL " .. table.concat(failed, ",")
    end
    client:Message(15, text)
end
