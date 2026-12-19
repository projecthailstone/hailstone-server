#pragma once

// BufferedStream (common/net/buffered_stream.h; docs/server/client-resume.md 7.3, zone-state.md 12, slice S5-15):
// order, copies, the overflow rule (trim the replaceable, then drop everything), flush into a real stream, expiry.

#include "common/emu_opcodes.h"
#include "common/eq_packet.h"
#include "common/eq_packet_structs.h"
#include "common/net/buffered_stream.h"
#include "cppunit/cpptest.h"

#include <cstring>
#include <memory>
#include <vector>

class BufferedStreamTest : public Test::Suite {
public:
	BufferedStreamTest()
	{
		TEST_ADD(BufferedStreamTest::ReportsEstablishedNoInputTest);
		TEST_ADD(BufferedStreamTest::KeepsCopiesInOrderTest);
		TEST_ADD(BufferedStreamTest::FastQueueTakesOwnershipTest);
		TEST_ADD(BufferedStreamTest::FlushInOrderTest);
		TEST_ADD(BufferedStreamTest::ReplaceableTest);
		TEST_ADD(BufferedStreamTest::TrimFirstTest);
		TEST_ADD(BufferedStreamTest::NewReplaceableDroppedTest);
		TEST_ADD(BufferedStreamTest::OverflowDropsEverythingTest);
		TEST_ADD(BufferedStreamTest::BuffersAgainAfterOverflowTest);
		TEST_ADD(BufferedStreamTest::ZeroCapTest);
		TEST_ADD(BufferedStreamTest::ExpireAndCloseTest);
		TEST_ADD(BufferedStreamTest::AddressAndVersionTest);
		TEST_ADD(BufferedStreamTest::ReplaceableCountTest);
		TEST_ADD(BufferedStreamTest::OwnSpawnIdRejudgesTest);
	}

private:
	// A stream that records what it is given, as the zone's real stream would take it.
	class RecordingStream : public EQStreamInterface {
	public:
		std::vector<EmuOpcode> opcodes;
		std::vector<bool>      acks;
		std::vector<uint32>    sizes;
		std::vector<uint8>     first_bytes;

		void QueuePacket(const EQApplicationPacket* p, bool ack_req = true) override
		{
			EQApplicationPacket* c = p->Copy();
			FastQueuePacket(&c, ack_req);
		}
		void FastQueuePacket(EQApplicationPacket** p, bool ack_req = true) override
		{
			opcodes.push_back((*p)->GetOpcode());
			acks.push_back(ack_req);
			sizes.push_back((*p)->size);
			first_bytes.push_back((*p)->size > 0 ? (*p)->pBuffer[0] : 0);
			delete *p;
			*p = nullptr;
		}
		EQApplicationPacket* PopPacket() override { return nullptr; }
		void Close() override {}
		void ReleaseFromUse() override {}
		void RemoveData() override {}
		std::string GetRemoteAddr() const override { return ""; }
		uint32 GetRemoteIP() const override { return 0; }
		uint16 GetRemotePort() const override { return 0; }
		bool CheckState(EQStreamState state) override { return state == ESTABLISHED; }
		std::string Describe() const override { return "recording"; }
		EQStreamState GetState() override { return ESTABLISHED; }
		void SetOpcodeManager(OpcodeManager**) override {}
		OpcodeManager* GetOpcodeManager() const override { return nullptr; }
		Stats GetStats() const override { return Stats{}; }
		void ResetStats() override {}
		EQStreamManagerInterface* GetManager() const override { return nullptr; }
	};

	static std::unique_ptr<EQApplicationPacket> Make(EmuOpcode op, size_t len, uint8 fill = 0)
	{
		auto p = std::make_unique<EQApplicationPacket>(op, len);
		if (len > 0) {
			std::memset(p->pBuffer, fill, len);
		}
		return p;
	}

	// a position update of spawn `id` (PlayerPositionUpdateServer_Struct starts with the u16 spawn id)
	static std::unique_ptr<EQApplicationPacket> Position(uint16 id)
	{
		auto p = std::make_unique<EQApplicationPacket>(OP_ClientUpdate, sizeof(PlayerPositionUpdateServer_Struct));
		std::memset(p->pBuffer, 0, p->size);
		std::memcpy(p->pBuffer, &id, sizeof(id));
		return p;
	}

	static std::unique_ptr<EQApplicationPacket> MobHealth(uint16 id)
	{
		auto p = std::make_unique<EQApplicationPacket>(OP_MobHealth, sizeof(SpawnHPUpdate_Struct2));
		std::memset(p->pBuffer, 0, p->size);
		std::memcpy(p->pBuffer, &id, sizeof(id));
		return p;
	}

	// the cap that holds exactly `n` packets of `len` bytes
	static size_t CapFor(size_t n, size_t len) { return n * (len + 2 + BufferedStream::kPacketOverhead); }

	void ReportsEstablishedNoInputTest()
	{
		BufferedStream s(1024);
		TEST_ASSERT(s.CheckState(ESTABLISHED));
		TEST_ASSERT(!s.CheckState(CLOSING));
		TEST_ASSERT(s.GetState() == ESTABLISHED);
		auto p = Make(OP_GroupUpdate, 8);
		s.QueuePacket(p.get());
		TEST_ASSERT(s.PopPacket() == nullptr); // never yields input
		TEST_ASSERT(s.GetManager() != nullptr); // zone/api_service.cpp reads its options
		TEST_ASSERT_EQUALS(s.BufferedPackets(), (size_t) 1);
	}

	void KeepsCopiesInOrderTest()
	{
		BufferedStream s(1 << 20);
		{
			auto a = Make(OP_GroupUpdate, 10, 1);
			auto b = Make(OP_BuffDefinition, 20, 2);
			auto c = Make(OP_ChannelMessage, 30, 3);
			s.QueuePacket(a.get());
			s.QueuePacket(b.get(), false);
			s.QueuePacket(c.get());
			a->pBuffer[0] = 9; // the caller's packet changes after queueing (a static packet, mob.cpp SendHPUpdate)
		} // and is gone
		TEST_ASSERT_EQUALS(s.BufferedPackets(), (size_t) 3);
		TEST_ASSERT_EQUALS(s.BufferedBytes(), (size_t) (60 + 3 * (2 + BufferedStream::kPacketOverhead)));
		RecordingStream r;
		TEST_ASSERT_EQUALS(s.Flush(&r), (size_t) 3);
		TEST_ASSERT(r.opcodes == (std::vector<EmuOpcode>{OP_GroupUpdate, OP_BuffDefinition, OP_ChannelMessage}));
		TEST_ASSERT(r.acks == (std::vector<bool>{true, false, true}));
		TEST_ASSERT(r.first_bytes == (std::vector<uint8>{1, 2, 3})); // copies, taken at queue time
	}

	void FastQueueTakesOwnershipTest()
	{
		BufferedStream s(1 << 20);
		auto* p = new EQApplicationPacket(OP_GroupUpdate, 4);
		s.FastQueuePacket(&p);
		TEST_ASSERT(p == nullptr);
		EQApplicationPacket* none = nullptr;
		s.FastQueuePacket(&none); // nothing to take
		s.FastQueuePacket(nullptr);
		s.QueuePacket(nullptr);
		TEST_ASSERT_EQUALS(s.BufferedPackets(), (size_t) 1);
	}

	void FlushInOrderTest()
	{
		BufferedStream s(1 << 20);
		for (uint8 i = 0; i < 50; i++) {
			auto p = Make(i % 2 ? OP_GroupUpdate : OP_BuffDefinition, 4, i);
			s.QueuePacket(p.get());
		}
		RecordingStream r;
		TEST_ASSERT_EQUALS(s.Flush(&r), (size_t) 50);
		for (uint8 i = 0; i < 50; i++) {
			TEST_ASSERT_EQUALS(r.first_bytes[i], i);
		}
		TEST_ASSERT_EQUALS(s.BufferedPackets(), (size_t) 0);
		TEST_ASSERT_EQUALS(s.BufferedBytes(), (size_t) 0);
		TEST_ASSERT_EQUALS(s.GetCounters().flushed_packets, (size_t) 50);
		TEST_ASSERT_EQUALS(s.Flush(&r), (size_t) 0); // flushed once
		TEST_ASSERT(s.CheckState(ESTABLISHED)); // still a buffer until the attach drops it
	}

	void ReplaceableTest()
	{
		TEST_ASSERT(BufferedStream::IsReplaceable(*Make(OP_NewSpawn, 8), 0));
		TEST_ASSERT(BufferedStream::IsReplaceable(*Make(OP_ZoneSpawns, 8), 0));
		TEST_ASSERT(BufferedStream::IsReplaceable(*Make(OP_DeleteSpawn, 8), 0));
		TEST_ASSERT(BufferedStream::IsReplaceable(*Position(5), 0));
		TEST_ASSERT(BufferedStream::IsReplaceable(*Position(5), 7));  // another mob's position
		TEST_ASSERT(!BufferedStream::IsReplaceable(*Position(7), 7)); // the own position is kept
		TEST_ASSERT(BufferedStream::IsReplaceable(*MobHealth(5), 7));
		TEST_ASSERT(!BufferedStream::IsReplaceable(*MobHealth(7), 7));
		TEST_ASSERT(!BufferedStream::IsReplaceable(*Make(OP_HPUpdate, 10), 0)); // own HP
		TEST_ASSERT(!BufferedStream::IsReplaceable(*Make(OP_GroupUpdate, 8), 0));
		TEST_ASSERT(!BufferedStream::IsReplaceable(*Make(OP_BuffDefinition, 8), 0));
		TEST_ASSERT(!BufferedStream::IsReplaceable(*Make(OP_ChannelMessage, 8), 0));
		TEST_ASSERT(!BufferedStream::IsReplaceable(*Make(OP_RaidUpdate, 8), 0));
		TEST_ASSERT(!BufferedStream::IsReplaceable(*Make(OP_TaskActivity, 8), 0));
	}

	void TrimFirstTest()
	{
		// room for four 8-byte packets; two of them positions of other mobs
		BufferedStream s(CapFor(4, 8));
		s.SetOwnSpawnId(7);
		auto g1  = Make(OP_GroupUpdate, 8, 1);
		auto pos = Make(OP_DeleteSpawn, 8, 2);
		auto g2  = Make(OP_BuffDefinition, 8, 3);
		auto sp  = Make(OP_NewSpawn, 8, 4);
		s.QueuePacket(g1.get());
		s.QueuePacket(pos.get());
		s.QueuePacket(g2.get());
		s.QueuePacket(sp.get());
		TEST_ASSERT_EQUALS(s.BufferedBytes(), s.CapBytes());
		TEST_ASSERT(!s.Trimmed());

		auto tell = Make(OP_ChannelMessage, 8, 5); // over the cap: the despawn and the spawn go, the tell stays
		s.QueuePacket(tell.get());
		TEST_ASSERT(s.Trimmed());
		TEST_ASSERT(!s.Overflowed());
		TEST_ASSERT_EQUALS(s.GetCounters().trimmed_packets, (size_t) 2);
		TEST_ASSERT_EQUALS(s.GetCounters().dropped_packets, (size_t) 0);
		RecordingStream r;
		s.Flush(&r);
		TEST_ASSERT(r.first_bytes == (std::vector<uint8>{1, 3, 5})); // order kept
	}

	void NewReplaceableDroppedTest()
	{
		BufferedStream s(CapFor(2, 8));
		s.SetOwnSpawnId(7);
		auto a = Make(OP_GroupUpdate, 8, 1);
		auto b = Make(OP_BuffDefinition, 8, 2);
		s.QueuePacket(a.get());
		s.QueuePacket(b.get());
		auto other = MobHealth(5); // full of keepers: a replaceable newcomer is the one dropped
		s.QueuePacket(other.get());
		TEST_ASSERT(s.Trimmed());
		TEST_ASSERT(!s.Overflowed());
		TEST_ASSERT_EQUALS(s.BufferedPackets(), (size_t) 2);
		TEST_ASSERT_EQUALS(s.GetCounters().trimmed_packets, (size_t) 1);
	}

	void OverflowDropsEverythingTest()
	{
		auto own   = Position(7); // the own position is not replaceable
		auto a     = Make(OP_GroupUpdate, 8, 1);
		auto other = Position(9);
		BufferedStream s(BufferedStream::CostOf(*own) + BufferedStream::CostOf(*a) + BufferedStream::CostOf(*other));
		s.SetOwnSpawnId(7);
		std::vector<bool> losses; // the loss hook (C5-8's resume metrics): a trim, then the overflow
		s.OnLoss([&losses](bool overflow) { losses.push_back(overflow); });
		s.QueuePacket(own.get());
		s.QueuePacket(a.get());
		s.QueuePacket(other.get());
		TEST_ASSERT_EQUALS(s.BufferedPackets(), (size_t) 3);

		// a big one: trimming the other's position is not enough, so everything goes, the new packet too
		auto big = Make(OP_RaidUpdate, BufferedStream::CostOf(*other) + 1, 2);
		s.QueuePacket(big.get());
		TEST_ASSERT(s.Overflowed());
		TEST_ASSERT(s.Trimmed());
		TEST_ASSERT_EQUALS(s.BufferedPackets(), (size_t) 0);
		TEST_ASSERT_EQUALS(s.BufferedBytes(), (size_t) 0);
		TEST_ASSERT_EQUALS(s.GetCounters().trimmed_packets, (size_t) 1);
		TEST_ASSERT_EQUALS(s.GetCounters().dropped_packets, (size_t) 3); // own position, group update, raid update
		TEST_ASSERT_EQUALS(s.GetCounters().overflows, (size_t) 1);
		TEST_ASSERT_EQUALS(s.GetCounters().packets_in, (size_t) 4);
		TEST_ASSERT(losses == (std::vector<bool>{false, true}));
	}

	void BuffersAgainAfterOverflowTest()
	{
		BufferedStream s(CapFor(2, 8));
		int overflows = 0, trims = 0; // nothing replaceable: the hook sees the overflow only
		s.OnLoss([&](bool overflow) { ++(overflow ? overflows : trims); });
		auto a = Make(OP_GroupUpdate, 8, 1);
		auto b = Make(OP_GroupUpdate, 8, 2);
		auto c = Make(OP_GroupUpdate, 8, 3);
		s.QueuePacket(a.get());
		s.QueuePacket(b.get());
		s.QueuePacket(c.get()); // overflow: all three lost
		TEST_ASSERT(s.Overflowed());
		TEST_ASSERT_EQUALS(overflows, 1);
		TEST_ASSERT_EQUALS(trims, 0);
		auto d = Make(OP_ChannelMessage, 8, 4);
		s.QueuePacket(d.get()); // newer than the loss: kept
		TEST_ASSERT(s.Overflowed()); // the flag stays for the attach
		RecordingStream r;
		TEST_ASSERT_EQUALS(s.Flush(&r), (size_t) 1);
		TEST_ASSERT(r.first_bytes == (std::vector<uint8>{4}));
		TEST_ASSERT(s.Overflowed());
	}

	void ZeroCapTest()
	{
		BufferedStream s(0); // Zone:ResumeBufferKB 0: nothing is kept, every packet overflows
		auto a = Make(OP_GroupUpdate, 1);
		s.QueuePacket(a.get());
		TEST_ASSERT(s.Overflowed());
		TEST_ASSERT_EQUALS(s.BufferedPackets(), (size_t) 0);
		auto e = Make(OP_GroupUpdate, 0); // even an empty packet costs its opcode and overhead
		s.QueuePacket(e.get());
		TEST_ASSERT_EQUALS(s.BufferedPackets(), (size_t) 0);
		TEST_ASSERT_EQUALS(s.GetCounters().overflows, (size_t) 2);
	}

	void ExpireAndCloseTest()
	{
		BufferedStream s(1 << 20);
		auto a = Make(OP_GroupUpdate, 8);
		s.QueuePacket(a.get());
		s.Expire(); // the wait ran out: the stock lost-link branch sees a dead stream
		TEST_ASSERT(s.Expired());
		TEST_ASSERT(!s.CheckState(ESTABLISHED));
		TEST_ASSERT(s.CheckState(CLOSED));
		TEST_ASSERT(!s.CheckState(CLOSING)); // so Client::Process still polls PopPacket, which yields nothing
		TEST_ASSERT_EQUALS(s.BufferedPackets(), (size_t) 0);
		s.QueuePacket(a.get()); // nothing is kept after
		TEST_ASSERT_EQUALS(s.BufferedPackets(), (size_t) 0);

		BufferedStream c(1 << 20);
		c.QueuePacket(a.get());
		c.Close(); // Client::Disconnect, the destructor
		TEST_ASSERT(!c.Expired());
		TEST_ASSERT(c.CheckState(CLOSED));
		TEST_ASSERT_EQUALS(c.BufferedPackets(), (size_t) 0);
		RecordingStream r;
		TEST_ASSERT_EQUALS(c.Flush(&r), (size_t) 0);
	}

	void AddressAndVersionTest()
	{
		// 10.1.2.3 in network order, port 7000 in network order
		uint32 ip = 0;
		const uint8 octets[4] = {10, 1, 2, 3};
		std::memcpy(&ip, octets, 4);
		const uint16 port = static_cast<uint16>(((7000 & 0xff) << 8) | (7000 >> 8));
		BufferedStream s(1024, EQ::versions::ClientVersion::RoF2, ip, port);
		TEST_ASSERT_EQUALS(s.GetRemoteAddr(), std::string("10.1.2.3"));
		TEST_ASSERT_EQUALS(s.GetRemoteIP(), ip);
		TEST_ASSERT_EQUALS(s.GetRemotePort(), port);
		TEST_ASSERT(s.ClientVersion() == EQ::versions::ClientVersion::RoF2);
		TEST_ASSERT(BufferedStream(1).ClientVersion() == EQ::versions::ClientVersion::RoF2);
	}

	void ReplaceableCountTest()
	{
		// the replaceable entries are counted as packets come and go, so a full buffer of keepers does not scan
		BufferedStream s(CapFor(3, 8) + BufferedStream::CostOf(*MobHealth(5)));
		s.SetOwnSpawnId(7);
		auto a = Make(OP_GroupUpdate, 8, 1);
		auto b = Make(OP_DeleteSpawn, 8, 2);
		auto h = MobHealth(5);
		s.QueuePacket(a.get());
		s.QueuePacket(b.get());
		s.QueuePacket(h.get());
		TEST_ASSERT_EQUALS(s.ReplaceablePackets(), (size_t) 2);
		auto own = MobHealth(7);
		s.QueuePacket(own.get()); // fits; the own HP is a keeper
		TEST_ASSERT_EQUALS(s.ReplaceablePackets(), (size_t) 2);
		TEST_ASSERT(!s.Trimmed());

		auto tell = Make(OP_ChannelMessage, 8, 3); // over the cap: the two replaceable ones go
		s.QueuePacket(tell.get());
		TEST_ASSERT_EQUALS(s.ReplaceablePackets(), (size_t) 0);
		TEST_ASSERT_EQUALS(s.BufferedPackets(), (size_t) 3);
		TEST_ASSERT_EQUALS(
			s.BufferedBytes(),
			BufferedStream::CostOf(*a) + BufferedStream::CostOf(*own) + BufferedStream::CostOf(*tell)
		);
		TEST_ASSERT_EQUALS(s.GetCounters().trimmed_packets, (size_t) 2);

		// fill to the cap with keepers, then many replaceable newcomers: each one is dropped alone
		while (s.BufferedBytes() + BufferedStream::CostOf(*a) <= s.CapBytes()) {
			s.QueuePacket(a.get());
		}
		const size_t kept  = s.BufferedPackets();
		const size_t bytes = s.BufferedBytes();
		for (int i = 0; i < 1000; i++) {
			s.QueuePacket(h.get());
		}
		TEST_ASSERT_EQUALS(s.BufferedPackets(), kept);
		TEST_ASSERT_EQUALS(s.BufferedBytes(), bytes);
		TEST_ASSERT_EQUALS(s.ReplaceablePackets(), (size_t) 0);
		TEST_ASSERT_EQUALS(s.GetCounters().trimmed_packets, (size_t) 1002);
		TEST_ASSERT(!s.Overflowed());

		RecordingStream r;
		s.Flush(&r);
		TEST_ASSERT_EQUALS(s.ReplaceablePackets(), (size_t) 0);
		s.QueuePacket(h.get());
		TEST_ASSERT_EQUALS(s.ReplaceablePackets(), (size_t) 1);
		s.Clear();
		TEST_ASSERT_EQUALS(s.ReplaceablePackets(), (size_t) 0);
	}

	void OwnSpawnIdRejudgesTest()
	{
		// packets buffered before the own id is known count as replaceable; setting the id judges them again
		auto own   = Position(7);
		auto other = Position(9);
		auto a     = Make(OP_GroupUpdate, 8, 1);
		BufferedStream s(BufferedStream::CostOf(*own) + BufferedStream::CostOf(*other) + BufferedStream::CostOf(*a));
		s.QueuePacket(own.get());
		s.QueuePacket(other.get());
		TEST_ASSERT_EQUALS(s.ReplaceablePackets(), (size_t) 2);
		s.SetOwnSpawnId(7);
		TEST_ASSERT_EQUALS(s.OwnSpawnId(), (uint16) 7);
		TEST_ASSERT_EQUALS(s.ReplaceablePackets(), (size_t) 1);
		s.SetOwnSpawnId(7); // the same id each tick: nothing changes
		TEST_ASSERT_EQUALS(s.ReplaceablePackets(), (size_t) 1);
		s.QueuePacket(a.get());
		auto big = Make(OP_ChannelMessage, 8, 2); // over the cap: the other's position goes, the own stays
		s.QueuePacket(big.get());
		TEST_ASSERT(s.Trimmed());
		TEST_ASSERT(!s.Overflowed());
		RecordingStream r;
		s.Flush(&r);
		TEST_ASSERT(r.opcodes == (std::vector<EmuOpcode>{OP_ClientUpdate, OP_GroupUpdate, OP_ChannelMessage}));
		s.SetOwnSpawnId(0); // back to unknown on an empty buffer
		TEST_ASSERT_EQUALS(s.ReplaceablePackets(), (size_t) 0);
	}
};
