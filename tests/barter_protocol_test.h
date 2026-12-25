#pragma once

#include "common/eq_packet_structs.h"
#include "cppunit/cpptest.h"

#include <fstream>
#include <sstream>
#include <string>

class BarterProtocolTest : public Test::Suite {
public:
	BarterProtocolTest()
	{
		TEST_ADD(BarterProtocolTest::PreMutationFailureIsNotRolledBack);
		TEST_ADD(BarterProtocolTest::PostMutationFailureDoesNotGuessCompensation);
		TEST_ADD(BarterProtocolTest::FailureRoutingReachesBothParticipants);
	}

private:
	static std::string ReadSource(const std::string& rel)
	{
		std::ifstream in(std::string(HS_SOURCE_DIR) + "/" + rel, std::ios::binary);
		std::stringstream out;
		out << in.rdbuf();
		return out.str();
	}

	void PreMutationFailureIsNotRolledBack()
	{
		TEST_ASSERT_EQUALS(Barter_FailedBeforeBuyerMutation, 56u);

		const auto zone = ReadSource("zone/worldserver.cpp");
		const auto checks = zone.find("if (!buyer->DoBarterBuyerChecks(sell_line))");
		TEST_ASSERT(checks != std::string::npos);
		const auto checks_end = zone.find("if (inst->IsStackable())", checks);
		TEST_ASSERT(checks_end != std::string::npos);
		const auto checks_block = zone.substr(checks, checks_end - checks);
		TEST_ASSERT(checks_block.find("in->action     = Barter_FailedTransaction;") != std::string::npos);
		TEST_ASSERT(checks_block.find("in->sub_action = Barter_FailedBeforeBuyerMutation;") != std::string::npos);

		const auto failure = zone.find("case Barter_FailedTransaction:");
		TEST_ASSERT(failure != std::string::npos);
		const auto before_case = zone.find("case Barter_FailedBeforeBuyerMutation:", failure);
		TEST_ASSERT(before_case != std::string::npos);
		const auto next_case = zone.find("case Barter_FailedBuyerChecks:", before_case);
		TEST_ASSERT(next_case != std::string::npos);
		const auto before_block = zone.substr(before_case, next_case - before_case);
		TEST_ASSERT(before_block.find("Your inventory and currency were not changed") != std::string::npos);
		TEST_ASSERT(before_block.find("AddMoneyToPP") == std::string::npos);
		TEST_ASSERT(before_block.find("RemoveItem") == std::string::npos);
		const auto item_create = zone.find("database.CreateItem(in->buy_item_id, in->seller_quantity)");
		TEST_ASSERT(item_create != std::string::npos);
		const auto item_create_end = zone.find("if (inst->IsStackable())", item_create);
		TEST_ASSERT(item_create_end != std::string::npos);
		const auto item_create_block = zone.substr(item_create, item_create_end - item_create);
		TEST_ASSERT(item_create_block.find("if (!inst)") != std::string::npos);
		TEST_ASSERT(item_create_block.find("Barter_FailedBeforeBuyerMutation") != std::string::npos);

		const auto fallback = zone.find("default:", next_case);
		TEST_ASSERT(fallback != std::string::npos);
		const auto rollback_block = zone.substr(next_case, fallback - next_case);
		TEST_ASSERT(rollback_block.find("buyer->AddMoneyToPP(total_cost, true);") == std::string::npos);
		TEST_ASSERT(rollback_block.find("buyer->RemoveItem") == std::string::npos);
	}

	void PostMutationFailureDoesNotGuessCompensation()
	{
		TEST_ASSERT_EQUALS(Barter_FailedAfterBuyerMutation, 57u);
		const auto zone = ReadSource("zone/worldserver.cpp");
		const auto failure = zone.find("case Barter_FailedTransaction:");
		TEST_ASSERT(failure != std::string::npos);
		const auto post_mutation = zone.find("case Barter_FailedAfterBuyerMutation:", failure);
		TEST_ASSERT(post_mutation != std::string::npos);
		const auto fallback = zone.find("default:", post_mutation);
		TEST_ASSERT(fallback != std::string::npos);
		const auto post_mutation_block = zone.substr(post_mutation, fallback - post_mutation);
		TEST_ASSERT(post_mutation_block.find("AddMoneyToPP") == std::string::npos);
		TEST_ASSERT(post_mutation_block.find("RemoveItem") == std::string::npos);
		TEST_ASSERT(post_mutation_block.find("requires manual reconciliation") != std::string::npos);
		TEST_ASSERT(post_mutation_block.find("Barter_SellerCouldNotBeFound") != std::string::npos);
		TEST_ASSERT(post_mutation_block.find("Do not retry until an administrator verifies") != std::string::npos);
		const auto legacy_failure_cases = zone.substr(failure, fallback - failure);
		TEST_ASSERT(legacy_failure_cases.find("case Barter_FailedBuyerChecks:") != std::string::npos);
		TEST_ASSERT(legacy_failure_cases.find("case Barter_FailedSellerChecks:") != std::string::npos);

		const auto buyer = zone.find("if (!buyer->PutItemInInventoryWithStacking(inst.get()))");
		TEST_ASSERT(buyer != std::string::npos);
		const auto buyer_end = zone.find("if (!buyer->TakeMoneyFromPP", buyer);
		TEST_ASSERT(buyer_end != std::string::npos);
		const auto insertion_block = zone.substr(buyer, buyer_end - buyer);
		TEST_ASSERT(insertion_block.find("AddMoneyToPP") == std::string::npos);
		TEST_ASSERT(insertion_block.find("Barter_FailedAfterBuyerMutation") != std::string::npos);

		const auto seller_check = zone.find("if (!seller->DoBarterSellerChecks(sell_line))");
		TEST_ASSERT(seller_check != std::string::npos);
		const auto seller_end = zone.find("uint64 total_cost", seller_check);
		TEST_ASSERT(seller_end != std::string::npos);
		const auto seller_block = zone.substr(seller_check, seller_end - seller_check);
		TEST_ASSERT(seller_block.find("Barter_FailedAfterBuyerMutation") != std::string::npos);
		TEST_ASSERT(zone.find("Strings::EqualFold(seller->GetCleanName(), in->seller_name)") != std::string::npos);
		TEST_ASSERT(zone.find("Strings::EqualFold(buyer->GetCleanName(), in->buyer_name)") != std::string::npos);
	}

	void FailureRoutingReachesBothParticipants()
	{
		const auto world = ReadSource("world/zoneserver.cpp");
		const auto failure = world.find("case Barter_FailedTransaction:");
		TEST_ASSERT(failure != std::string::npos);
		const auto completion = world.find("case Barter_BuyerTransactionComplete:", failure);
		TEST_ASSERT(completion != std::string::npos);
		const auto failure_block = world.substr(failure, completion - failure);
		TEST_ASSERT(failure_block.find("FindCharacter(in->seller_name)") != std::string::npos);
		TEST_ASSERT(failure_block.find("FindCharacter(in->buyer_name)") != std::string::npos);
		TEST_ASSERT(failure_block.find("buyer->zone() != seller->zone()") != std::string::npos);
		TEST_ASSERT(failure_block.find("SendPacket(buyer->zone(), buyer->instance(), pack)") != std::string::npos);

		const auto route_end = world.find("break;", completion);
		TEST_ASSERT(route_end != std::string::npos);
		const auto completion_block = world.substr(completion, route_end - completion);
		TEST_ASSERT(completion_block.find("else") != std::string::npos);
		TEST_ASSERT(completion_block.find("FindCharacter(in->buyer_name)") != std::string::npos);
		TEST_ASSERT(completion_block.find("SendPacket(buyer->zone(), buyer->instance(), pack)") != std::string::npos);
	}
};
