-- items: 13915, 10070, 18815, 13305, 18912
quest.data("qeynos/Captain_Tillin")

function event_signal(e)
	e.self:Say("Ah.  Good.  You have arrived.  Executioner, could you please visit McNeal Jocub at Fish's Tavern.  He has violated our laws and the sentence is death.");
	eq.signal(1202);
end


-- END of FILE Zone:qeynos  ID:1077 -- Captain_Tillin
