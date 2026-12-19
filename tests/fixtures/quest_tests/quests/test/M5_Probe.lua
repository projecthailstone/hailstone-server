-- hs-control live test (utils/control/smoke/quest_test.sh, slice M5): removed again by the test
function event_say(e)
	if e.message:findi("hail") then
		e.self:Say("Hail, " .. e.other:GetName() .. ". The quest test runner hears you.")
	elseif e.message:findi("runner") then
		
		e.self:Say("The runner records what I say.")
	end
end
