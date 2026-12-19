#pragma once

// The zone's event bus (zone/event_bus.h): names, priorities, cancel and override, filters, formulas.

#include "cppunit/cpptest.h"
#include "zone/event_bus.h"

#include <stdexcept>
#include <string>
#include <vector>

class EventBusTest : public Test::Suite {
public:
	EventBusTest()
	{
		TEST_ADD(EventBusTest::NamesTest);
		TEST_ADD(EventBusTest::PriorityOrderTest);
		TEST_ADD(EventBusTest::CancelTest);
		TEST_ADD(EventBusTest::OverrideTest);
		TEST_ADD(EventBusTest::AfterQuestsTest);
		TEST_ADD(EventBusTest::FilterTest);
		TEST_ADD(EventBusTest::UnsubscribeTest);
		TEST_ADD(EventBusTest::ThrowingHandlerTest);
		TEST_ADD(EventBusTest::FormulaTest);
		TEST_ADD(EventBusTest::HookTest);
	}

private:
	static hs::EventArgs Say(std::uint32_t npc_id)
	{
		hs::EventArgs a;
		a.source = hs::EventSource::NPC;
		a.event  = EVENT_SAY;
		a.npc_id = npc_id;
		a.data   = "hail";
		return a;
	}

	void NamesTest()
	{
		TEST_ASSERT_EQUALS(std::string("npc.say"), hs::EventName(hs::EventSource::NPC, EVENT_SAY));
		TEST_ASSERT_EQUALS(std::string("player.enter_zone"), hs::EventName(hs::EventSource::Player, EVENT_ENTER_ZONE));
		TEST_ASSERT_EQUALS(std::string("item.item_click"), hs::EventName(hs::EventSource::Item, EVENT_ITEM_CLICK));
		TEST_ASSERT_EQUALS(std::string("bot.ai_tick"), hs::EventName(hs::EventSource::Hook, hs::HOOK_BOT_AI_TICK));
		auto p = hs::ParseEventName("player.zone");
		TEST_ASSERT(p.has_value());
		TEST_ASSERT(p->first == hs::EventSource::Player);
		TEST_ASSERT_EQUALS(static_cast<int>(EVENT_ZONE), p->second);
		auto h = hs::ParseEventName("combat.damage");
		TEST_ASSERT(h.has_value() && h->first == hs::EventSource::Hook && h->second == hs::HOOK_COMBAT_DAMAGE);
		TEST_ASSERT(!hs::ParseEventName("npc.nonsense").has_value());
		TEST_ASSERT(!hs::ParseEventName("say").has_value());
		TEST_ASSERT(!hs::ParseEventName("nobody.say").has_value());
		// Every name reads back as itself.
		int names = 0;
		for (const auto& n : hs::AllEventNames()) {
			auto q = hs::ParseEventName(n);
			TEST_ASSERT(q.has_value());
			if (q) {
				TEST_ASSERT_EQUALS(n, hs::EventName(q->first, q->second));
			}
			++names;
		}
		TEST_ASSERT_EQUALS(8 * static_cast<int>(_LargestEventID) + (hs::_LargestHookEvent - _LargestEventID), names);
	}

	void PriorityOrderTest()
	{
		hs::EventBus bus;
		std::vector<std::string> ran;
		bus.Subscribe("npc.say", [&](const hs::EventArgs&) { ran.push_back("p0a"); return hs::HandlerResult::Go(); });
		bus.Subscribe("npc.say", [&](const hs::EventArgs&) { ran.push_back("p10"); return hs::HandlerResult::Go(); }, 10);
		bus.Subscribe("npc.say", [&](const hs::EventArgs&) { ran.push_back("p0b"); return hs::HandlerResult::Go(); });
		bus.Subscribe("npc.say", [&](const hs::EventArgs&) { ran.push_back("p-5"); return hs::HandlerResult::Go(); }, -5);
		int v = bus.Raise(Say(1), [&] { ran.push_back("quests"); return 7; });
		TEST_ASSERT_EQUALS(7, v);
		std::string order;
		for (auto& r : ran) {
			order += r + " ";
		}
		TEST_ASSERT_EQUALS(std::string("p10 p0a p0b quests p-5 "), order);
	}

	void CancelTest()
	{
		hs::EventBus bus;
		bool later = false, quests = false;
		bus.Subscribe("npc.say", [&](const hs::EventArgs&) { return hs::HandlerResult::Cancel(3); }, 5);
		bus.Subscribe("npc.say", [&](const hs::EventArgs&) { later = true; return hs::HandlerResult::Go(); }, 1);
		bus.Subscribe("npc.say", [&](const hs::EventArgs&) { later = true; return hs::HandlerResult::Go(); }, -1);
		int v = bus.Raise(Say(1), [&] { quests = true; return 0; });
		TEST_ASSERT_EQUALS(3, v);
		TEST_ASSERT(!later);
		TEST_ASSERT(!quests);
	}

	void OverrideTest()
	{
		hs::EventBus bus;
		bool quests = false;
		bus.Subscribe("npc.say", [&](const hs::EventArgs&) { return hs::HandlerResult::Override(1); });
		int v = bus.Raise(Say(1), [&] { quests = true; return 9; });
		TEST_ASSERT(quests); // an override lets the scripts run; its value is the event's
		TEST_ASSERT_EQUALS(1, v);
	}

	void AfterQuestsTest()
	{
		hs::EventBus bus;
		int seen = -1;
		bus.Subscribe("npc.say", [&](const hs::EventArgs&) { return hs::HandlerResult::Go(); }, -1);
		TEST_ASSERT_EQUALS(4, bus.Raise(Say(1), [] { return 4; }));
		bus.Subscribe("npc.say", [&](const hs::EventArgs& a) { seen = a.npc_id; return hs::HandlerResult::Override(2); }, -2);
		TEST_ASSERT_EQUALS(2, bus.Raise(Say(77), [] { return 4; }));
		TEST_ASSERT_EQUALS(77, seen);
	}

	void FilterTest()
	{
		hs::EventBus bus(22);
		int hits = 0;
		hs::EventFilter only_5;
		only_5.npc_id = 5;
		bus.Subscribe("npc.say", [&](const hs::EventArgs&) { ++hits; return hs::HandlerResult::Go(); }, 0, only_5);
		TEST_ASSERT(!bus.Has(hs::EventSource::NPC, EVENT_SAY, 6, 0, 0));
		TEST_ASSERT(bus.Has(hs::EventSource::NPC, EVENT_SAY, 5, 0, 0));
		bus.Raise(Say(6), nullptr);
		bus.Raise(Say(5), nullptr);
		TEST_ASSERT_EQUALS(1, hits);

		hs::EventFilter other_zone;
		other_zone.zone_id = 23;
		bus.Subscribe("npc.say", [&](const hs::EventArgs&) { hits += 100; return hs::HandlerResult::Go(); }, 0, other_zone);
		bus.Raise(Say(5), nullptr);
		TEST_ASSERT_EQUALS(2, hits);

		hs::EventFilter this_zone;
		this_zone.zone_id = 22;
		this_zone.item_id = 1001;
		bus.Subscribe("item.item_click", [&](const hs::EventArgs&) { hits += 10; return hs::HandlerResult::Go(); }, 0, this_zone);
		hs::EventArgs click;
		click.source  = hs::EventSource::Item;
		click.event   = EVENT_ITEM_CLICK;
		click.item_id = 1001;
		bus.Raise(click, nullptr);
		click.item_id = 1002;
		bus.Raise(click, nullptr);
		TEST_ASSERT_EQUALS(12, hits);
	}

	void UnsubscribeTest()
	{
		hs::EventBus bus;
		int hits = 0;
		std::uint64_t self = 0;
		self = bus.Subscribe("npc.say", [&](const hs::EventArgs&) {
			++hits;
			bus.Unsubscribe(self); // a handler may take itself out mid-dispatch
			return hs::HandlerResult::Go();
		});
		bus.Subscribe("npc.say", [&](const hs::EventArgs&) { ++hits; return hs::HandlerResult::Go(); }, 0, {}, "addon_a");
		bus.Subscribe("npc.death", [&](const hs::EventArgs&) { return hs::HandlerResult::Go(); }, 0, {}, "addon_a");
		TEST_ASSERT(self != 0);
		bus.Raise(Say(1), nullptr);
		TEST_ASSERT_EQUALS(2, hits);
		bus.Raise(Say(1), nullptr);
		TEST_ASSERT_EQUALS(3, hits);
		TEST_ASSERT_EQUALS(static_cast<std::size_t>(2), bus.UnsubscribeOwner("addon_a"));
		TEST_ASSERT(!bus.Has(hs::EventSource::NPC, EVENT_SAY));
		TEST_ASSERT_EQUALS(static_cast<std::size_t>(0), bus.HandlerCount());
		TEST_ASSERT_EQUALS(static_cast<std::uint64_t>(0), bus.Subscribe("npc.no_such_event", [](const hs::EventArgs&) { return hs::HandlerResult::Go(); }));
		// A hook is only its own source's.
		TEST_ASSERT_EQUALS(static_cast<std::uint64_t>(0), bus.Subscribe(hs::EventSource::NPC, hs::HOOK_BOT_AI_TICK, [](const hs::EventArgs&) { return hs::HandlerResult::Go(); }));
	}

	void ThrowingHandlerTest()
	{
		hs::EventBus bus;
		std::string reported;
		bus.SetErrorSink([&](const std::string& owner, const std::string& what) { reported = owner + ": " + what; });
		bus.Subscribe("npc.say", [](const hs::EventArgs&) -> hs::HandlerResult { throw std::runtime_error("boom"); }, 1, {}, "bad");
		bus.Subscribe("npc.say", [](const hs::EventArgs&) { return hs::HandlerResult::Override(5); });
		TEST_ASSERT_EQUALS(5, bus.Raise(Say(1), nullptr));
		TEST_ASSERT_EQUALS(std::string("bad: boom"), reported);
	}

	void FormulaTest()
	{
		hs::EventBus bus;
		hs::FormulaArgs args;
		args.Set("level", 10);
		TEST_ASSERT(!bus.Formula("xp.for_kill", args).has_value());
		TEST_ASSERT_EQUALS(static_cast<std::uint64_t>(0), bus.AddFormula("xp.no_such", [](hs::FormulaArgs&) { return std::optional<std::int64_t>(1); }));
		bus.AddFormula("xp.for_kill", [](hs::FormulaArgs&) { return std::optional<std::int64_t>(); }, 10); // declines
		bus.AddFormula("xp.for_kill", [](hs::FormulaArgs& a) { return std::optional<std::int64_t>(a.Get("level") * 3); }, 5);
		bus.AddFormula("xp.for_kill", [](hs::FormulaArgs&) { return std::optional<std::int64_t>(1); }, 1);
		auto v = bus.Formula("xp.for_kill", args);
		TEST_ASSERT(v.has_value());
		TEST_ASSERT_EQUALS(static_cast<std::int64_t>(30), *v);
		// Inputs are outputs too.
		bus.AddFormula("combat.mitigation", [](hs::FormulaArgs& a) {
			a.Set("damage_done", a.Get("damage_done") / 2);
			return std::optional<std::int64_t>(1);
		});
		hs::FormulaArgs hit;
		hit.Set("damage_done", 100);
		TEST_ASSERT(bus.Formula("combat.mitigation", hit).has_value());
		TEST_ASSERT_EQUALS(static_cast<std::int64_t>(50), hit.Get("damage_done"));
		TEST_ASSERT(hs::FormulaExists("loot.drop_chance"));
		TEST_ASSERT(hs::FormulaExists("regen.mana"));
	}

	void HookTest()
	{
		hs::EventBus bus;
		bus.Subscribe("bot.ai_tick", [](const hs::EventArgs&) { return hs::HandlerResult::Cancel(1); });
		hs::EventArgs tick;
		tick.source = hs::EventSource::Hook;
		tick.event  = hs::HOOK_BOT_AI_TICK;
		auto r = bus.DispatchBefore(tick);
		TEST_ASSERT(r.cancelled);
		TEST_ASSERT(bus.Has(hs::EventSource::Hook, hs::HOOK_BOT_AI_TICK));
		TEST_ASSERT(!bus.Has(hs::EventSource::Hook, hs::HOOK_BOT_SPAWN));
	}
};
