-- Slice R7, live: the test buff's hp raised by 40 (100 -> 140), not applied. Run through buff.sh after
-- buff_setup.quest applied the spell and before buff_keep.quest (which casts the buff first, then applies this).
-- Guarded: running it twice changes nothing more.
UPDATE spells_new SET effect_base_value1 = 140 WHERE id = %SPELL% AND effectid1 = 69 AND effect_base_value1 = 100;
