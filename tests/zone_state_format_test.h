#pragma once

// The zone state container (common/zone_state/format.h, docs/server/zone-state.md 5): byte round trip, unknown
// tags and sections, majors, defaults, malformed input, the state digest, the backup's record map and the tag lock.

#include "common/zone_state/format.h"
#include "common/zone_state/schema.h"
#include "cppunit/cpptest.h"
#include <zlib.h>

#include <cmath>
#include <cstring>
#include <fstream>
#include <limits>
#include <map>
#include <random>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

class ZoneStateFormatTest : public Test::Suite {
public:
	ZoneStateFormatTest()
	{
		TEST_ADD(ZoneStateFormatTest::VarintTest);
		TEST_ADD(ZoneStateFormatTest::HeaderTest);
		TEST_ADD(ZoneStateFormatTest::ByteRoundTripTest);
		TEST_ADD(ZoneStateFormatTest::UnknownTagSkippedTest);
		TEST_ADD(ZoneStateFormatTest::MissingTagDefaultTest);
		TEST_ADD(ZoneStateFormatTest::SectionMajorTest);
		TEST_ADD(ZoneStateFormatTest::WriterOrderTest);
		TEST_ADD(ZoneStateFormatTest::ParserOrderTest);
		TEST_ADD(ZoneStateFormatTest::TruncatedRefusedTest);
		TEST_ADD(ZoneStateFormatTest::BadCrcRefusedTest);
		TEST_ADD(ZoneStateFormatTest::OversizedRefusedTest);
		TEST_ADD(ZoneStateFormatTest::UidSetTest);
		TEST_ADD(ZoneStateFormatTest::IncrementalDigestTest);
		TEST_ADD(ZoneStateFormatTest::RecordMapDeltaTest);
		TEST_ADD(ZoneStateFormatTest::TagLockTest);
		TEST_ADD(ZoneStateFormatTest::TagLockRulesTest);
	}

private:
	using Fields = hs::zone_state::Fields;

	static hs::zone_state::Header MakeHeader(bool delta = false)
	{
		hs::zone_state::Header h;
		h.delta = delta;
		h.zone_id = 202;
		h.instance_id = 7;
		h.instance_version = 2;
		h.epoch = 0x1122334455667788ull;
		h.seq = 1000;
		h.content_set_id = 42;
		h.content_version = 9;
		h.content_build_hash = 0xdeadbeefcafef00dull;
		hs::zone_state::SetBuildShaHex(h, "0123456789abcdef0123456789abcdef01234567");
		h.wall_ms = 1765584000000ull;
		return h;
	}

	// A small full state with every wire type, two sections and a nested list. Digest and count are filled in.
	static std::string SampleFull(bool compress, hs::zone_state::Header *header_out = nullptr)
	{
		using namespace hs::zone_state;
		Fields zone;
		NestedList timers;
		timers.Add(1, Fields().Varint(1, 1).Varint(2, 2500).Varint(3, 6000));
		timers.Add(2, Fields().Varint(2, 100));
		zone.Varint(1, 3).Sint(2, -12345).Float(3, 1.5f).Double(4, -2.25).Fixed64(5, 0xfeedfacecafebeefull)
			.Bytes(6, std::string("var\0bytes", 9)).Nested(7, timers);

		Fields npc_a;
		npc_a.Varint(1, 1234).Float(2, 10.0f).Float(3, -20.5f).Sint(4, -1);
		Fields npc_b;
		npc_b.Varint(1, 5678);

		StateDigest d;
		d.Upsert(kSectionZone, 0, 0, zone.bytes());
		d.Upsert(kSectionNpcs, 0x0000000100000001ull, 1, npc_a.bytes());
		d.Upsert(kSectionNpcs, 0x0000000100000002ull, 2, npc_b.bytes());

		Header h = MakeHeader();
		h.state_digest = d.digest();
		h.record_count = d.count();
		BlobWriter w(h);
		w.BeginSection(kSectionZone);
		w.Upsert(0, 0, zone);
		w.EndSection();
		w.BeginSection(kSectionNpcs);
		w.Upsert(0x0000000100000001ull, 1, npc_a);
		w.Upsert(0x0000000100000002ull, 2, npc_b);
		w.EndSection();
		if (header_out) {
			*header_out = h;
		}
		return w.Finish(compress);
	}

	static bool Parses(const std::string &bytes)
	{
		hs::zone_state::Blob b;
		std::string error;
		return hs::zone_state::ParseBlob(bytes, b, error);
	}

	static void PutU32(std::string &s, size_t at, uint32 v)
	{
		for (int i = 0; i < 4; ++i) {
			s[at + i] = static_cast<char>((v >> (8 * i)) & 0xFF);
		}
	}

	void VarintTest()
	{
		using namespace hs::zone_state;
		const uint64 values[] = {0, 1, 127, 128, 300, 16383, 16384, 0xFFFFFFFFull, 0x8000000000000000ull, ~0ull};
		for (uint64 v : values) {
			std::string s;
			PutVarint(s, v);
			std::string_view in = s;
			uint64 back = 1;
			TEST_ASSERT(GetVarint(in, back));
			TEST_ASSERT_EQUALS(back, v);
			TEST_ASSERT(in.empty());
			// Every shorter prefix is truncated, and leaves the input alone.
			for (size_t n = 0; n < s.size(); ++n) {
				std::string_view part(s.data(), n);
				TEST_ASSERT(!GetVarint(part, back));
				TEST_ASSERT_EQUALS(part.size(), n);
			}
		}
		// Eleven bytes, or a tenth byte above 1, is more than 64 bits.
		std::string over(10, '\xff');
		over.push_back('\x01');
		std::string_view in = over;
		uint64 v = 0;
		TEST_ASSERT(!GetVarint(in, v));
		std::string ten(9, '\xff');
		ten.push_back('\x02');
		in = ten;
		TEST_ASSERT(!GetVarint(in, v));

		const int64 signed_values[] = {0, -1, 1, -64, 64, std::numeric_limits<int64>::min(),
			std::numeric_limits<int64>::max()};
		for (int64 sv : signed_values) {
			TEST_ASSERT_EQUALS(UnZigZag(ZigZag(sv)), sv);
		}
		TEST_ASSERT_EQUALS(ZigZag(-1), 1ull);
		TEST_ASSERT_EQUALS(ZigZag(1), 2ull);

		// FNV-1a 64 reference values.
		TEST_ASSERT_EQUALS(Fnv1a64(""), 0xcbf29ce484222325ull);
		TEST_ASSERT_EQUALS(Fnv1a64("a"), 0xaf63dc4c8601ec8cull);
	}

	void HeaderTest()
	{
		using namespace hs::zone_state;
		Header written;
		const std::string bytes = SampleFull(false, &written);
		TEST_ASSERT(bytes.size() > kHeaderSize + kCrcSize);
		// The magic is the first four bytes, "HSZS".
		TEST_ASSERT(bytes.compare(0, 4, "HSZS") == 0);
		Header h;
		std::string error;
		TEST_ASSERT(PeekHeader(bytes, h, error));
		TEST_ASSERT(!h.delta);
		TEST_ASSERT_EQUALS(h.format, kFormat);
		TEST_ASSERT_EQUALS(h.zone_id, 202u);
		TEST_ASSERT_EQUALS(h.instance_id, 7u);
		TEST_ASSERT_EQUALS(h.instance_version, 2);
		TEST_ASSERT_EQUALS(h.epoch, 0x1122334455667788ull);
		TEST_ASSERT_EQUALS(h.seq, 1000ull);
		TEST_ASSERT_EQUALS(h.base_seq, 0ull);
		TEST_ASSERT_EQUALS(h.content_set_id, 42ull);
		TEST_ASSERT_EQUALS(h.content_version, 9u);
		TEST_ASSERT_EQUALS(h.content_build_hash, 0xdeadbeefcafef00dull);
		TEST_ASSERT_EQUALS(BuildShaHex(h), std::string("0123456789abcdef0123456789abcdef01234567"));
		TEST_ASSERT_EQUALS(h.wall_ms, 1765584000000ull);
		TEST_ASSERT_EQUALS(h.state_digest, written.state_digest);
		TEST_ASSERT_EQUALS(h.record_count, 3u);
		TEST_ASSERT_EQUALS(h.section_count, 2);
		TEST_ASSERT_EQUALS(h.flags & kBlobCompressed, 0);

		Header z;
		TEST_ASSERT(PeekHeader(SampleFull(true), z, error));
		TEST_ASSERT(z.flags & kBlobCompressed);

		Header d = MakeHeader(true);
		d.base_seq = 999;
		BlobWriter w(d);
		const std::string delta = w.Finish();
		TEST_ASSERT(delta.compare(0, 4, "HSZD") == 0);
		TEST_ASSERT_EQUALS(delta.size(), kHeaderSize + kCrcSize);
		Blob b;
		TEST_ASSERT(ParseBlob(delta, b, error));
		TEST_ASSERT(b.header.delta);
		TEST_ASSERT_EQUALS(b.header.base_seq, 999ull);

		Header bad;
		TEST_ASSERT(!SetBuildShaHex(bad, "xyz"));
		TEST_ASSERT(!SetBuildShaHex(bad, "0123456789abcdef0123456789abcdef0123456g"));
		TEST_ASSERT_EQUALS(BuildShaHex(bad), std::string(40, '0'));
	}

	void ByteRoundTripTest()
	{
		using namespace hs::zone_state;
		for (bool compress : {false, true}) {
			Header h;
			const std::string bytes = SampleFull(compress, &h);
			TEST_ASSERT(!bytes.empty());
			// The same state gives the same bytes.
			TEST_ASSERT(bytes == SampleFull(compress));

			Blob b;
			std::string error;
			TEST_ASSERT(ParseBlob(bytes, b, error));
			TEST_ASSERT_EQUALS(b.sections.size(), 2u);
			TEST_ASSERT_EQUALS(b.sections[0].id, kSectionZone);
			TEST_ASSERT_EQUALS(b.sections[1].id, kSectionNpcs);
			TEST_ASSERT_EQUALS(b.sections[1].major, 1);
			TEST_ASSERT_EQUALS(b.sections[1].records.size(), 2u);

			FieldView zone;
			TEST_ASSERT(zone.Parse(b.sections[0].records[0].fields, error));
			TEST_ASSERT_EQUALS(zone.U(1), 3ull);
			TEST_ASSERT_EQUALS(zone.S(2), -12345ll);
			TEST_ASSERT(zone.F(3) == 1.5f);
			TEST_ASSERT(zone.D(4) == -2.25);
			TEST_ASSERT_EQUALS(zone.Fixed64(5), 0xfeedfacecafebeefull);
			TEST_ASSERT(zone.Bytes(6) == std::string_view("var\0bytes", 9));
			std::vector<FieldView::NestedRecord> timers;
			TEST_ASSERT(zone.Nested(7, timers));
			TEST_ASSERT_EQUALS(timers.size(), 2u);
			TEST_ASSERT_EQUALS(timers[0].kind, 1u);
			FieldView t0;
			TEST_ASSERT(t0.Parse(timers[0].fields, error));
			TEST_ASSERT_EQUALS(t0.U(2), 2500ull);
			TEST_ASSERT_EQUALS(t0.U(3), 6000ull);
			FieldView t1;
			TEST_ASSERT(t1.Parse(timers[1].fields, error));
			TEST_ASSERT_EQUALS(t1.U(1, 77), 77ull);
			TEST_ASSERT_EQUALS(t1.U(2), 100ull);
			TEST_ASSERT(!zone.wire_error());

			const Record &a = b.sections[1].records[0];
			TEST_ASSERT_EQUALS(a.op, kOpUpsert);
			TEST_ASSERT_EQUALS(a.uid, 0x0000000100000001ull);
			TEST_ASSERT_EQUALS(a.kind, 1u);

			// The record map loads it, agrees with the header and writes the same bytes back.
			RecordMap map;
			TEST_ASSERT(map.LoadFull(b) == RecordMap::Result::Ok);
			TEST_ASSERT_EQUALS(map.digest(), h.state_digest);
			TEST_ASSERT_EQUALS(map.count(), 3u);
			TEST_ASSERT(map.ToFull(b.header, compress) == bytes);
			const RecordMap::Entry *e = map.Find(kSectionNpcs, 0x0000000100000002ull);
			TEST_ASSERT(e != nullptr);
			TEST_ASSERT_EQUALS(e->kind, 2u);
		}
		// Compressed and plain hold the same body.
		Blob plain, packed;
		std::string error;
		TEST_ASSERT(ParseBlob(SampleFull(false), plain, error));
		TEST_ASSERT(ParseBlob(SampleFull(true), packed, error));
		RecordMap a, b;
		TEST_ASSERT(a.LoadFull(plain) == RecordMap::Result::Ok);
		TEST_ASSERT(b.LoadFull(packed) == RecordMap::Result::Ok);
		TEST_ASSERT(a.ToFull(plain.header) == b.ToFull(plain.header));

		// -0.0 is not 0.0 for FloatIf: the bits are kept.
		Fields f;
		f.FloatIf(1, -0.0f, 0.0f).FloatIf(2, 0.0f, 0.0f).VarintIf(3, 5, 5).SintIf(4, -2, 0).BytesIf(5, "", "");
		FieldView v;
		TEST_ASSERT(v.Parse(f.bytes(), error));
		TEST_ASSERT(v.Has(1));
		TEST_ASSERT(!v.Has(2));
		TEST_ASSERT(!v.Has(3));
		TEST_ASSERT_EQUALS(v.S(4), -2ll);
		TEST_ASSERT(!v.Has(5));
		TEST_ASSERT(std::signbit(v.F(1)));
	}

	void UnknownTagSkippedTest()
	{
		using namespace hs::zone_state;
		// A newer minor added tags 3 and 9 (one nested); an old reader asks only for 1 and 2.
		NestedList extra;
		extra.Add(4, Fields().Varint(1, 1));
		Fields newer;
		newer.Varint(1, 10).Sint(2, -3).Bytes(3, "new").Nested(9, extra);
		std::string error;
		FieldView v;
		TEST_ASSERT(v.Parse(newer.bytes(), error));
		TEST_ASSERT_EQUALS(v.U(1), 10ull);
		TEST_ASSERT_EQUALS(v.S(2), -3ll);
		TEST_ASSERT(!v.wire_error());

		// An unknown droppable section (id 40) is skipped; a known section next to it is kept.
		Header h = MakeHeader();
		BlobWriter w(h);
		w.BeginSection(kSectionZone);
		w.Upsert(0, 0, Fields().Varint(1, 1));
		w.EndSection();
		w.BeginSection(40, 1, 0, kSectionDroppable);
		w.Upsert(5, 0, Fields().Varint(1, 1));
		w.EndSection();
		Blob b;
		TEST_ASSERT(ParseBlob(w.Finish(), b, error));
		std::vector<std::string> dropped;
		TEST_ASSERT(CheckSections(b, dropped, error));
		TEST_ASSERT_EQUALS(b.sections.size(), 1u);
		TEST_ASSERT_EQUALS(b.sections[0].id, kSectionZone);
		TEST_ASSERT_EQUALS(dropped.size(), 1u);

		// An unknown section that is not droppable is refused.
		BlobWriter w2(h);
		w2.BeginSection(40, 1, 0, 0);
		w2.EndSection();
		TEST_ASSERT(ParseBlob(w2.Finish(), b, error));
		dropped.clear();
		TEST_ASSERT(!CheckSections(b, dropped, error));
		TEST_ASSERT(!error.empty());
	}

	void MissingTagDefaultTest()
	{
		using namespace hs::zone_state;
		std::string error;
		FieldView empty;
		TEST_ASSERT(empty.Parse("", error));
		TEST_ASSERT_EQUALS(empty.U(1, 55), 55ull);
		TEST_ASSERT_EQUALS(empty.S(2, -7), -7ll);
		TEST_ASSERT(empty.F(3, 2.5f) == 2.5f);
		TEST_ASSERT(empty.D(4, 0.125) == 0.125);
		TEST_ASSERT(empty.B(5, true));
		TEST_ASSERT(empty.Bytes(6, "dflt") == "dflt");
		std::vector<FieldView::NestedRecord> list{{1, "x"}};
		TEST_ASSERT(empty.Nested(7, list));
		TEST_ASSERT(list.empty());
		TEST_ASSERT(!empty.wire_error());

		// Asked with the wrong wire type: the default, and wire_error.
		FieldView v;
		TEST_ASSERT(v.Parse(Fields().Varint(1, 9).Bytes(2, "b").bytes(), error));
		TEST_ASSERT_EQUALS(v.S(1, 4), 4ll);
		TEST_ASSERT(v.wire_error());
		FieldView v2;
		TEST_ASSERT(v2.Parse(Fields().Bytes(2, "b").bytes(), error));
		TEST_ASSERT(!v2.Nested(2, list));
		TEST_ASSERT(v2.wire_error());

		// A record with no fields at all (everything at its default) is legal and round-trips.
		Header h = MakeHeader();
		StateDigest d;
		d.Upsert(kSectionDoors, 9, 0, "");
		h.state_digest = d.digest();
		h.record_count = 1;
		BlobWriter w(h);
		w.BeginSection(kSectionDoors);
		w.Upsert(9, 0, Fields());
		w.EndSection();
		const std::string bytes = w.Finish();
		Blob b;
		TEST_ASSERT(ParseBlob(bytes, b, error));
		TEST_ASSERT(b.sections[0].records[0].fields.empty());
		RecordMap map;
		TEST_ASSERT(map.LoadFull(b) == RecordMap::Result::Ok);
		TEST_ASSERT(map.ToFull(h) == bytes);
	}

	void SectionMajorTest()
	{
		using namespace hs::zone_state;
		auto blob_with = [](uint16 id, uint8 major, uint8 minor, uint8 flags) {
			BlobWriter w(MakeHeader());
			w.BeginSection(id, major, minor, flags);
			w.Upsert(1, 0, Fields().Varint(1, 1));
			w.EndSection();
			return w.Finish();
		};
		std::string error;
		std::vector<std::string> dropped;
		Blob b;

		// A known major with any minor is read.
		TEST_ASSERT(ParseBlob(blob_with(kSectionNpcs, 1, 37, 0), b, error));
		TEST_ASSERT(CheckSections(b, dropped, error));
		TEST_ASSERT_EQUALS(b.sections.size(), 1u);

		// An unknown major of a non-droppable section is refused.
		TEST_ASSERT(ParseBlob(blob_with(kSectionNpcs, 2, 0, 0), b, error));
		error.clear();
		TEST_ASSERT(!CheckSections(b, dropped, error));
		TEST_ASSERT(error.find("npcs") != std::string::npos);

		// An unknown major of a droppable section is dropped with a line.
		TEST_ASSERT(ParseBlob(blob_with(kSectionLua, 2, 0, kSectionDroppable), b, error));
		dropped.clear();
		TEST_ASSERT(CheckSections(b, dropped, error));
		TEST_ASSERT(b.sections.empty());
		TEST_ASSERT_EQUALS(dropped.size(), 1u);

		// The schema: every section 1-21 is readable at the major this build writes, ids unique and in order.
		uint16 last = 0;
		for (const auto &s : kSections) {
			TEST_ASSERT(s.id > last);
			last = s.id;
			TEST_ASSERT(CanReadMajor(s.id, s.major));
			TEST_ASSERT(FindSection(s.id) == &s);
		}
		TEST_ASSERT_EQUALS(last, kSectionLast);
		TEST_ASSERT_EQUALS(sizeof(kSections) / sizeof(kSections[0]), static_cast<size_t>(kSectionLast));
		TEST_ASSERT(FindSection(22) == nullptr);
		TEST_ASSERT(FindSection(kSectionPlayerFull)->droppable);
		TEST_ASSERT(!FindSection(kSectionPlayers)->droppable);
		TEST_ASSERT_EQUALS(SectionName(kSectionHate), std::string("hate"));
		TEST_ASSERT_EQUALS(SectionName(50), std::string("section50"));

		// BeginSection(id) takes the schema's major, minor and droppable flag.
		BlobWriter w(MakeHeader());
		w.BeginSection(kSectionAddons, kSectionReplace);
		w.EndSection();
		TEST_ASSERT(ParseBlob(w.Finish(), b, error));
		TEST_ASSERT_EQUALS(b.sections[0].flags, kSectionDroppable | kSectionReplace);
	}

	void WriterOrderTest()
	{
		using namespace hs::zone_state;
		// Tags in ascending order only.
		TEST_ASSERT(!Fields().Varint(2, 1).Varint(1, 1).ok());
		TEST_ASSERT(!Fields().Varint(2, 1).Varint(2, 1).ok());
		TEST_ASSERT(!Fields().Varint(0, 1).ok());
		NestedList bad_list;
		bad_list.Add(1, Fields().Varint(3, 1).Varint(1, 1));
		TEST_ASSERT(!Fields().Nested(1, bad_list).ok());

		Header h = MakeHeader();
		{
			BlobWriter w(h);
			w.BeginSection(kSectionNpcs);
			w.Upsert(2, 0, Fields());
			w.Upsert(1, 0, Fields());
			w.EndSection();
			TEST_ASSERT(w.Finish().empty());
			TEST_ASSERT(!w.ok());
		}
		{
			BlobWriter w(h);
			w.BeginSection(kSectionNpcs);
			w.EndSection();
			w.BeginSection(kSectionZone);
			w.EndSection();
			TEST_ASSERT(w.Finish().empty());
		}
		{
			BlobWriter w(h);
			w.BeginSection(kSectionNpcs);
			TEST_ASSERT(w.Finish().empty()); // not ended
		}
		{
			BlobWriter w(h);
			w.Upsert(1, 0, Fields()); // outside a section
			TEST_ASSERT(w.Finish().empty());
		}
		{
			BlobWriter w(h);
			w.BeginSection(kSectionNpcs);
			w.Upsert(1, 0, Fields().Varint(2, 1).Varint(1, 1));
			w.EndSection();
			TEST_ASSERT(w.Finish().empty());
		}
		{
			BlobWriter w(h);
			w.BeginSection(99); // not in the schema
			TEST_ASSERT(!w.ok());
		}
		{
			BlobWriter w(h);
			w.BeginSection(kSectionNpcs);
			w.UidSet({3, 2});
			TEST_ASSERT(!w.ok());
		}

		// A record whose fields are out of order (written raw) is refused by the parser.
		BlobWriter w(h);
		w.BeginSection(kSectionNpcs);
		w.UpsertRaw(1, 0, Fields().Varint(2, 1).bytes() + Fields().Varint(1, 1).bytes());
		w.EndSection();
		const std::string bytes = w.Finish();
		TEST_ASSERT(!bytes.empty());
		TEST_ASSERT(!Parses(bytes));
	}

	// A blob with one section (kSectionNpcs, the schema's major and minor) whose records are `records` as raw bytes,
	// `count` of them (under 128), with a CRC that matches. The writer would refuse most of what this is used for.
	static std::string RawSectionBlob(uint8 count, const std::string &records)
	{
		using namespace hs::zone_state;
		BlobWriter w(MakeHeader());
		w.BeginSection(kSectionNpcs);
		w.EndSection();
		std::string bytes = w.Finish();
		// Section header: u16 id, u8 major, u8 minor, u8 flags, varint count (1 byte, 0), u32 length (0).
		const size_t count_at = kHeaderSize + 5;
		bytes[count_at] = static_cast<char>(count);
		PutU32(bytes, count_at + 1, static_cast<uint32>(records.size()));
		bytes.insert(count_at + 5, records);
		ResealCrc(bytes);
		return bytes;
	}

	static std::string RawRecord(uint8 op, uint64 uid, uint32 kind = 0)
	{
		std::string r(1, static_cast<char>(op));
		for (int i = 0; i < 8; ++i) {
			r += static_cast<char>((uid >> (8 * i)) & 0xFF);
		}
		hs::zone_state::PutVarint(r, kind);
		hs::zone_state::PutVarint(r, 0); // no fields
		return r;
	}

	static std::string RawUidSet(const std::vector<uint64> &uids)
	{
		using namespace hs::zone_state;
		std::string packed;
		uint64 prev = 0;
		for (uint64 u : uids) {
			PutVarint(packed, u - prev);
			prev = u;
		}
		Fields f;
		f.Bytes(kTagUidSetUids, packed);
		std::string r(1, static_cast<char>(kOpUidSet));
		PutVarint(r, f.bytes().size());
		return r + f.bytes();
	}

	void ParserOrderTest()
	{
		using namespace hs::zone_state;
		// The helpers make what the writer makes.
		{
			BlobWriter w(MakeHeader());
			w.BeginSection(kSectionNpcs);
			w.Upsert(3, 0, Fields());
			w.UidSet({3, 9});
			w.Remove(7);
			w.Upsert(9, 0, Fields());
			w.EndSection();
			TEST_ASSERT(w.Finish() ==
				RawSectionBlob(4, RawRecord(kOpUpsert, 3) + RawUidSet({3, 9}) + RawRecord(kOpRemove, 7) +
					RawRecord(kOpUpsert, 9)));
			TEST_ASSERT(Parses(RawSectionBlob(1, RawRecord(kOpUpsert, 0))));
		}

		// Descending uids.
		TEST_ASSERT(!Parses(RawSectionBlob(2, RawRecord(kOpUpsert, 7) + RawRecord(kOpUpsert, 3))));
		TEST_ASSERT(!Parses(RawSectionBlob(2, RawRecord(kOpRemove, 7) + RawRecord(kOpUpsert, 3))));
		// A repeated uid: upsert twice, upsert then remove, uid 0 twice.
		TEST_ASSERT(!Parses(RawSectionBlob(3,
			RawRecord(kOpUpsert, 3) + RawRecord(kOpUpsert, 7) + RawRecord(kOpUpsert, 7))));
		TEST_ASSERT(!Parses(RawSectionBlob(2, RawRecord(kOpUpsert, 7) + RawRecord(kOpRemove, 7))));
		TEST_ASSERT(!Parses(RawSectionBlob(2, RawRecord(kOpUpsert, 0) + RawRecord(kOpUpsert, 0))));
		// 7, 3, 7 and two uid sets.
		TEST_ASSERT(!Parses(RawSectionBlob(5,
			RawRecord(kOpUpsert, 7) + RawRecord(kOpUpsert, 3) + RawRecord(kOpUpsert, 7) + RawUidSet({3}) +
			RawUidSet({7}))));
		// Two uid sets, apart and together.
		TEST_ASSERT(!Parses(RawSectionBlob(3, RawUidSet({3}) + RawRecord(kOpUpsert, 3) + RawUidSet({3}))));
		TEST_ASSERT(!Parses(RawSectionBlob(2, RawUidSet({}) + RawUidSet({}))));
		// A remove carrying a kind.
		TEST_ASSERT(!Parses(RawSectionBlob(1, RawRecord(kOpRemove, 7, 4))));
		TEST_ASSERT(Parses(RawSectionBlob(1, RawRecord(kOpRemove, 7, 0))));

		// The same checks hold in a compressed body (the order is checked after inflating).
		{
			BlobWriter w(MakeHeader());
			w.BeginSection(kSectionNpcs);
			w.Upsert(3, 0, Fields());
			w.Upsert(7, 0, Fields());
			w.EndSection();
			std::string packed = w.Finish(true);
			Blob b;
			std::string error;
			TEST_ASSERT(ParseBlob(packed, b, error));
			// Inflate, swap the two uids, deflate again, reseal.
			std::string raw(static_cast<uint8>(packed[kHeaderSize]) | (static_cast<uint8>(packed[kHeaderSize + 1]) << 8),
				'\0');
			uLongf raw_len = static_cast<uLongf>(raw.size());
			uLong src_len = static_cast<uLong>(packed.size() - kHeaderSize - 4 - kCrcSize);
			TEST_ASSERT_EQUALS(uncompress2(reinterpret_cast<Bytef *>(raw.data()), &raw_len,
				reinterpret_cast<const Bytef *>(packed.data() + kHeaderSize + 4), &src_len), Z_OK);
			const size_t first_uid_at = 10 + 1; // section header, then op
			const size_t second_uid_at = first_uid_at + 11;
			TEST_ASSERT_EQUALS(static_cast<uint8>(raw[first_uid_at]), 3);
			TEST_ASSERT_EQUALS(static_cast<uint8>(raw[second_uid_at]), 7);
			std::swap(raw[first_uid_at], raw[second_uid_at]);
			std::string z(compressBound(static_cast<uLong>(raw.size())), '\0');
			uLongf z_len = static_cast<uLongf>(z.size());
			TEST_ASSERT_EQUALS(compress2(reinterpret_cast<Bytef *>(z.data()), &z_len,
				reinterpret_cast<const Bytef *>(raw.data()), static_cast<uLong>(raw.size()), 1), Z_OK);
			z.resize(z_len);
			std::string bad = packed.substr(0, kHeaderSize + 4) + z + std::string(kCrcSize, '\0');
			ResealCrc(bad);
			TEST_ASSERT(!ParseBlob(bad, b, error));
			TEST_ASSERT(error.find("out of order") != std::string::npos);
		}
	}

	void TruncatedRefusedTest()
	{
		for (bool compress : {false, true}) {
			const std::string bytes = SampleFull(compress);
			TEST_ASSERT(Parses(bytes));
			for (size_t n = 0; n < bytes.size(); ++n) {
				// A copy, so a read past the end would be past a heap block (and caught by a sanitizer build).
				const std::string part = bytes.substr(0, n);
				TEST_ASSERT(!Parses(part));
				// Even with a CRC that matches the shorter bytes.
				std::string resealed = part;
				if (hs::zone_state::ResealCrc(resealed)) {
					TEST_ASSERT(!Parses(resealed));
				}
			}
		}
	}

	void BadCrcRefusedTest()
	{
		for (bool compress : {false, true}) {
			const std::string bytes = SampleFull(compress);
			for (size_t i = 0; i < bytes.size(); ++i) {
				std::string bad = bytes;
				bad[i] = static_cast<char>(bad[i] ^ 0x5a);
				hs::zone_state::Blob b;
				std::string error;
				TEST_ASSERT(!hs::zone_state::ParseBlob(bad, b, error));
				// Byte 0-3 is the magic and 4-5 the format; every other change is caught by the CRC.
				if (i >= 6) {
					TEST_ASSERT_EQUALS(error, std::string("CRC mismatch"));
				}
			}
		}
	}

	void OversizedRefusedTest()
	{
		using namespace hs::zone_state;
		const std::string plain = SampleFull(false);
		// The first section starts right after the header: u16 id, u8 major, u8 minor, u8 flags, varint count (1 byte
		// here), u32 length.
		const size_t section_length_at = kHeaderSize + 2 + 1 + 1 + 1 + 1;
		auto refused = [](std::string bytes) {
			ResealCrc(bytes);
			return !Parses(bytes);
		};

		// Section length past the end, and one byte short.
		{
			std::string s = plain;
			PutU32(s, section_length_at, 0xFFFFFFF0u);
			TEST_ASSERT(refused(s));
			std::string t = plain;
			const uint32 len = static_cast<uint32>(
				static_cast<uint8>(t[section_length_at]) | (static_cast<uint8>(t[section_length_at + 1]) << 8));
			PutU32(t, section_length_at, len - 1);
			TEST_ASSERT(refused(t));
		}
		// Record count larger than the records.
		{
			std::string s = plain;
			s[kHeaderSize + 5] = 0x7f;
			TEST_ASSERT(refused(s));
		}
		// The header names more sections than the body holds, or fewer.
		{
			std::string s = plain;
			s[104] = 3;
			TEST_ASSERT(refused(s));
			s[104] = 1;
			TEST_ASSERT(refused(s));
		}
		// The first record's field length (after op, u64 uid, kind) past the end of its section.
		{
			std::string s = plain;
			const size_t record_at = section_length_at + 4;
			s[record_at + 1 + 8 + 1] = 0x7f;
			TEST_ASSERT(refused(s));
		}
		// A bytes field, a nested count and a nested record length that claim more than there is.
		{
			Header h = MakeHeader();
			auto one_record = [&](const std::string &fields) {
				BlobWriter w(h);
				w.BeginSection(kSectionZone);
				w.UpsertRaw(0, 0, fields);
				w.EndSection();
				return w.Finish();
			};
			std::string bytes_field;
			PutVarint(bytes_field, (1 << 3) | kWireBytes);
			PutVarint(bytes_field, 1000000);
			bytes_field += "abc";
			TEST_ASSERT(!Parses(one_record(bytes_field)));

			std::string nested_count;
			PutVarint(nested_count, (1 << 3) | kWireNested);
			PutVarint(nested_count, 0xFFFFFFFFFFull);
			TEST_ASSERT(!Parses(one_record(nested_count)));

			std::string nested_len;
			PutVarint(nested_len, (1 << 3) | kWireNested);
			PutVarint(nested_len, 1);
			PutVarint(nested_len, 0);  // kind
			PutVarint(nested_len, 50); // length past the end
			nested_len += "x";
			TEST_ASSERT(!Parses(one_record(nested_len)));

			std::string bad_wire;
			PutVarint(bad_wire, (1 << 3) | 7);
			PutVarint(bad_wire, 1);
			TEST_ASSERT(!Parses(one_record(bad_wire)));

			std::string fixed_short;
			PutVarint(fixed_short, (1 << 3) | kWireFixed64);
			fixed_short += "abc";
			TEST_ASSERT(!Parses(one_record(fixed_short)));

			// Nested lists deeper than kMaxNesting.
			Fields deep;
			deep.Varint(1, 1);
			for (int i = 0; i < kMaxNesting + 2; ++i) {
				NestedList l;
				l.Add(0, deep);
				deep = Fields();
				deep.Nested(1, l);
			}
			TEST_ASSERT(deep.ok());
			TEST_ASSERT(!Parses(one_record(deep.bytes())));
		}
		// A remove with fields, and an unknown op.
		{
			std::string s = plain;
			const size_t record_at = section_length_at + 4;
			s[record_at] = kOpRemove;
			TEST_ASSERT(refused(s));
			s[record_at] = 9;
			TEST_ASSERT(refused(s));
		}
		// Bytes after the last section.
		{
			std::string s = plain.substr(0, plain.size() - kCrcSize) + "xx" + "CRC!";
			TEST_ASSERT(refused(s));
		}
		// Compressed: a stated length past the limit, a stated length that is wrong, a stream with junk after it.
		{
			const std::string packed = SampleFull(true);
			std::string s = packed;
			PutU32(s, kHeaderSize, static_cast<uint32>(kMaxBodyBytes + 1));
			TEST_ASSERT(refused(s));
			std::string t = packed;
			const uint32 raw = static_cast<uint32>(
				static_cast<uint8>(t[kHeaderSize]) | (static_cast<uint8>(t[kHeaderSize + 1]) << 8) |
				(static_cast<uint8>(t[kHeaderSize + 2]) << 16) | (static_cast<uint8>(t[kHeaderSize + 3]) << 24));
			PutU32(t, kHeaderSize, raw + 1);
			TEST_ASSERT(refused(t));
			PutU32(t, kHeaderSize, raw - 1);
			TEST_ASSERT(refused(t));
			std::string u = packed.substr(0, packed.size() - kCrcSize) + "junk" + "CRC!";
			TEST_ASSERT(refused(u));
			// A stated length within the limit but past what deflate can reach from these bytes is refused before
			// the reader allocates it (a few hundred bytes must not commit 256 MB).
			std::string v = packed;
			PutU32(v, kHeaderSize, static_cast<uint32>(kMaxBodyBytes));
			ResealCrc(v);
			Blob vb;
			std::string verror;
			TEST_ASSERT(!ParseBlob(v, vb, verror));
			TEST_ASSERT_EQUALS(verror, std::string("compressed body states a length its bytes cannot inflate to"));
			// A real stream near deflate's best ratio still parses: 4 MB of zeros in one bytes field.
			BlobWriter zw(MakeHeader());
			zw.BeginSection(kSectionZone);
			zw.Upsert(0, 0, Fields().Bytes(1, std::string(4u * 1024u * 1024u, '\0')));
			zw.EndSection();
			const std::string zeros = zw.Finish(true, 9);
			TEST_ASSERT(!zeros.empty());
			TEST_ASSERT(zeros.size() < 8u * 1024u);
			TEST_ASSERT(Parses(zeros));
		}
		// A format this build does not know, and a magic that is not ours.
		{
			std::string s = plain;
			s[4] = 2;
			TEST_ASSERT(refused(s));
			std::string t = plain;
			t[0] = 'X';
			TEST_ASSERT(refused(t));
		}
	}

	void UidSetTest()
	{
		using namespace hs::zone_state;
		Header h = MakeHeader();
		BlobWriter w(h);
		w.BeginSection(kSectionNpcs);
		w.UidSet({0, 5, 6, 0x100000000ull, ~0ull});
		w.EndSection();
		const std::string bytes = w.Finish();
		Blob b;
		std::string error;
		TEST_ASSERT(ParseBlob(bytes, b, error));
		const Record &r = b.sections[0].records[0];
		TEST_ASSERT_EQUALS(r.op, kOpUidSet);
		TEST_ASSERT_EQUALS(r.uids.size(), 5u);
		TEST_ASSERT_EQUALS(r.uids[1], 5ull);
		TEST_ASSERT_EQUALS(r.uids[3], 0x100000000ull);
		TEST_ASSERT_EQUALS(r.uids[4], ~0ull);

		// A repeated uid (a zero delta after the first) is refused.
		std::string packed;
		PutVarint(packed, 5);
		PutVarint(packed, 0);
		Fields f;
		f.Bytes(kTagUidSetUids, packed);
		std::string s = bytes.substr(0, kHeaderSize);
		// One section: npcs, major 1, minor 0, flags 0, count 1, length, then op 3, length, fields.
		std::string rec;
		rec.push_back(static_cast<char>(kOpUidSet));
		PutVarint(rec, f.bytes().size());
		rec += f.bytes();
		s.push_back(static_cast<char>(kSectionNpcs));
		s.push_back(0);
		s.push_back(1);
		s.push_back(0);
		s.push_back(0);
		s.push_back(1);
		std::string len(4, '\0');
		PutU32(len, 0, static_cast<uint32>(rec.size()));
		s += len + rec + "CRC!";
		s[104] = 1;
		s[105] = 0;
		ResealCrc(s);
		TEST_ASSERT(!Parses(s));
	}

	void IncrementalDigestTest()
	{
		using namespace hs::zone_state;
		std::mt19937_64 rng(5150);
		StateDigest d;
		std::map<std::pair<uint16, uint64>, std::pair<uint32, std::string>> truth;
		for (int i = 0; i < 20000; ++i) {
			const uint16 section = static_cast<uint16>(1 + rng() % 21);
			const uint64 uid = rng() % 300;
			if (rng() % 3 == 0) {
				d.Remove(section, uid);
				truth.erase({section, uid});
			} else {
				const uint32 kind = static_cast<uint32>(rng() % 4);
				std::string fields;
				const size_t n = rng() % 24;
				for (size_t j = 0; j < n; ++j) {
					fields.push_back(static_cast<char>(rng()));
				}
				d.Upsert(section, uid, kind, fields);
				truth[{section, uid}] = {kind, fields};
			}
			if (i % 1000 == 0) {
				TEST_ASSERT_EQUALS(d.digest(), d.Recompute());
			}
		}
		// The incremental digest equals one computed from the final records alone.
		uint64 sum = 0;
		StateDigest fresh;
		for (const auto &[k, v] : truth) {
			sum += RecordHash(k.first, k.second, v.first, v.second);
			fresh.Upsert(k.first, k.second, v.first, v.second);
		}
		TEST_ASSERT_EQUALS(d.digest(), sum);
		TEST_ASSERT_EQUALS(d.digest(), fresh.digest());
		TEST_ASSERT_EQUALS(d.digest(), d.Recompute());
		TEST_ASSERT_EQUALS(d.count(), static_cast<uint32>(truth.size()));

		// The hash covers section, uid, kind and fields.
		const uint64 base = RecordHash(5, 1, 0, "ab");
		TEST_ASSERT(RecordHash(6, 1, 0, "ab") != base);
		TEST_ASSERT(RecordHash(5, 2, 0, "ab") != base);
		TEST_ASSERT(RecordHash(5, 1, 1, "ab") != base);
		TEST_ASSERT(RecordHash(5, 1, 0, "ac") != base);
	}

	// A writer's state: records by (section, uid), and the blobs it would send.
	struct Model {
		std::map<uint16, std::map<uint64, std::pair<uint32, std::string>>> sections;
		hs::zone_state::StateDigest                                        digest;
	};

	static std::string ModelFull(const Model &m, uint64 seq)
	{
		using namespace hs::zone_state;
		Header h = MakeHeader();
		h.seq = seq;
		h.state_digest = m.digest.digest();
		h.record_count = m.digest.count();
		BlobWriter w(h);
		for (const auto &[id, recs] : m.sections) {
			w.BeginSection(id);
			for (const auto &[uid, r] : recs) {
				w.UpsertRaw(uid, r.first, r.second);
			}
			w.EndSection();
		}
		return w.Finish();
	}

	void RecordMapDeltaTest()
	{
		using namespace hs::zone_state;
		std::mt19937_64 rng(1999);
		Model m;
		const uint16 ids[] = {kSectionZone, kSectionNpcs, kSectionBuffs, kSectionDoors, kSectionLua};
		for (uint16 id : ids) {
			m.sections[id];
		}
		auto random_fields = [&]() {
			Fields f;
			f.Varint(1, rng() % 1000).Sint(2, static_cast<int64>(rng() % 200) - 100);
			if (rng() % 2) {
				f.Float(5, static_cast<float>(rng() % 100) / 4.0f);
			}
			return f.bytes();
		};

		RecordMap backup;
		std::string error;
		Blob b;
		uint64 seq = 1;
		TEST_ASSERT(ParseBlob(ModelFull(m, seq), b, error));
		TEST_ASSERT(backup.LoadFull(b) == RecordMap::Result::Ok);

		for (int round = 0; round < 300; ++round) {
			Header h = MakeHeader(true);
			h.base_seq = seq;
			h.seq = ++seq;
			// Changes per section: upserts and removes in uid order, sometimes a uid set, sometimes a replace.
			std::map<uint16, std::map<uint64, std::pair<bool, std::string>>> changes; // uid -> (upsert?, fields)
			std::map<uint16, bool> replace;
			std::map<uint16, std::vector<uint64>> uid_sets;
			for (uint16 id : ids) {
				auto &recs = m.sections[id];
				if (rng() % 25 == 0) {
					replace[id] = true;
					recs.clear();
					for (uint64 uid = 0; uid < rng() % 5; ++uid) {
						changes[id][uid] = {true, random_fields()};
					}
				} else {
					const int n = static_cast<int>(rng() % 6);
					for (int i = 0; i < n; ++i) {
						const uint64 uid = rng() % 40;
						changes[id][uid] = {rng() % 4 != 0, random_fields()};
					}
				}
				for (const auto &[uid, c] : changes[id]) {
					if (c.first) {
						recs[uid] = {static_cast<uint32>(uid % 3), c.second};
					} else {
						recs.erase(uid);
					}
				}
				if (rng() % 10 == 0) {
					// The uid set heals a removal the delta never sent: drop one record without a remove.
					if (!recs.empty() && !replace.count(id)) {
						auto victim = recs.begin();
						std::advance(victim, static_cast<long>(rng() % recs.size()));
						if (!changes[id].count(victim->first)) {
							recs.erase(victim);
						}
					}
					auto &set = uid_sets[id]; // made even when the section is now empty
					for (const auto &[uid, r] : recs) {
						set.push_back(uid);
					}
				}
			}
			m.digest.Clear();
			for (const auto &[id, recs] : m.sections) {
				for (const auto &[uid, r] : recs) {
					m.digest.Upsert(id, uid, r.first, r.second);
				}
			}
			h.state_digest = m.digest.digest();
			h.record_count = m.digest.count();

			BlobWriter w(h);
			for (uint16 id : ids) {
				if (changes[id].empty() && !uid_sets.count(id) && !replace.count(id)) {
					continue;
				}
				w.BeginSection(id, replace.count(id) ? kSectionReplace : 0);
				for (const auto &[uid, c] : changes[id]) {
					if (c.first) {
						w.UpsertRaw(uid, static_cast<uint32>(uid % 3), c.second);
					} else {
						w.Remove(uid);
					}
				}
				if (uid_sets.count(id)) {
					w.UidSet(uid_sets[id]);
				}
				w.EndSection();
			}
			const std::string delta = w.Finish(round % 2 == 0);
			TEST_ASSERT(!delta.empty());
			TEST_ASSERT(ParseBlob(delta, b, error));
			const RecordMap::Result r = backup.ApplyDelta(b);
			TEST_ASSERT_EQUALS_MSG(0, static_cast<int>(r), ("round " + std::to_string(round)).c_str());
			if (r != RecordMap::Result::Ok) {
				return;
			}
			TEST_ASSERT_EQUALS(backup.seq(), seq);
			TEST_ASSERT_EQUALS(backup.digest(), backup.digest_state().Recompute());
		}
		// The backup's map written as a full is the writer's full, byte for byte.
		TEST_ASSERT(backup.ToFull(MakeHeader()) == ModelFull(m, seq));

		// A delta that does not follow the map's seq is refused and changes nothing.
		Header h = MakeHeader(true);
		h.base_seq = seq + 5;
		h.seq = seq + 6;
		TEST_ASSERT(ParseBlob(BlobWriter(h).Finish(), b, error));
		TEST_ASSERT(backup.ApplyDelta(b) == RecordMap::Result::BaseMismatch);
		TEST_ASSERT_EQUALS(backup.seq(), seq);
		TEST_ASSERT(!backup.broken());

		// A delta whose header digest disagrees with the result: the map asks for a full.
		h.base_seq = seq;
		h.seq = seq + 1;
		h.state_digest = backup.digest() + 1;
		h.record_count = backup.count();
		TEST_ASSERT(ParseBlob(BlobWriter(h).Finish(), b, error));
		TEST_ASSERT(backup.ApplyDelta(b) == RecordMap::Result::DigestMismatch);
		TEST_ASSERT(backup.broken());
		// A broken map holds a state no writer vouched for: it will not be written out as a full.
		TEST_ASSERT(backup.ToFull(MakeHeader()).empty());
		TEST_ASSERT(backup.ToFull(MakeHeader(), true).empty());
		// Broken until the next full.
		h.base_seq = seq + 1;
		h.seq = seq + 2;
		TEST_ASSERT(ParseBlob(BlobWriter(h).Finish(), b, error));
		TEST_ASSERT(backup.ApplyDelta(b) == RecordMap::Result::BaseMismatch);
		TEST_ASSERT(ParseBlob(ModelFull(m, seq), b, error));
		TEST_ASSERT(backup.LoadFull(b) == RecordMap::Result::Ok);
		TEST_ASSERT(!backup.broken());
		TEST_ASSERT(backup.ToFull(MakeHeader()) == ModelFull(m, seq));
		// Nor will a map that was never loaded.
		TEST_ASSERT(RecordMap().ToFull(MakeHeader()).empty());

		// A full with a remove is malformed; a delta given as a full, and a full given as a delta, too.
		Header fh = MakeHeader();
		BlobWriter fw(fh);
		fw.BeginSection(kSectionNpcs);
		fw.Remove(3);
		fw.EndSection();
		TEST_ASSERT(ParseBlob(fw.Finish(), b, error));
		RecordMap other;
		TEST_ASSERT(other.LoadFull(b) == RecordMap::Result::Malformed);
		TEST_ASSERT(ParseBlob(ModelFull(m, seq), b, error));
		TEST_ASSERT(backup.ApplyDelta(b) == RecordMap::Result::Malformed);
		TEST_ASSERT(ParseBlob(BlobWriter(MakeHeader(true)).Finish(), b, error));
		TEST_ASSERT(other.LoadFull(b) == RecordMap::Result::Malformed);

		// A delta for a section in another major than the map holds is malformed.
		Header mh = MakeHeader(true);
		mh.base_seq = backup.seq();
		mh.seq = backup.seq() + 1;
		BlobWriter mw(mh);
		mw.BeginSection(kSectionNpcs, 2, 0, 0);
		mw.Upsert(1, 0, Fields());
		mw.EndSection();
		TEST_ASSERT(ParseBlob(mw.Finish(), b, error));
		TEST_ASSERT(backup.ApplyDelta(b) == RecordMap::Result::Malformed);
		TEST_ASSERT(backup.broken());
		TEST_ASSERT(backup.ToFull(MakeHeader()).empty());
	}

	void TagLockTest()
	{
		using namespace hs::zone_state;
		const std::string path = std::string(HS_SOURCE_DIR) + "/tests/zone_state/tags.lock";
		std::ifstream in(path, std::ios::binary);
		TEST_ASSERT_MSG(in.good(), ("cannot read " + path).c_str());
		std::stringstream ss;
		ss << in.rdbuf();
		std::vector<TagLockEntry> lock;
		std::string error;
		TEST_ASSERT_MSG(ParseTagLock(ss.str(), lock, error), error.c_str());
		TEST_ASSERT(!lock.empty());
		const auto problems = CheckTagLock(
			lock, kTags, sizeof(kTags) / sizeof(kTags[0]), kRetiredTags.data(), kRetiredTags.size());
		for (const auto &p : problems) {
			TEST_FAIL(p.c_str());
		}
	}

	void TagLockRulesTest()
	{
		using namespace hs::zone_state;
		std::vector<TagLockEntry> lock;
		std::string error;
		TEST_ASSERT(ParseTagLock(
			"# comment\n"
			"5 1 1 varint npc.npc_type_id\n"
			"5 1 2 fixed32 npc.x   # trailing comment\n"
			"\n"
			"5 1 3 sint npc.old_field\n", lock, error));
		TEST_ASSERT_EQUALS(lock.size(), 3u);
		TEST_ASSERT_EQUALS(lock[1].line, 3);

		const TagDef live[] = {
			{5, 1, 1, kWireVarint, "npc.npc_type_id"},
			{5, 1, 2, kWireFixed32, "npc.x"},
		};
		const TagDef retired[] = {{5, 1, 3, kWireSint, "npc.old_field"}};
		TEST_ASSERT(CheckTagLock(lock, live, 2, retired, 1).empty());

		// A tag that changed its wire type.
		const TagDef changed[] = {
			{5, 1, 1, kWireSint, "npc.npc_type_id"},
			{5, 1, 2, kWireFixed32, "npc.x"},
		};
		TEST_ASSERT_EQUALS(CheckTagLock(lock, changed, 2, retired, 1).size(), 1u);
		// A retired tag used again.
		const TagDef reused[] = {
			{5, 1, 1, kWireVarint, "npc.npc_type_id"},
			{5, 1, 2, kWireFixed32, "npc.x"},
			{5, 1, 3, kWireSint, "npc.old_field"},
		};
		TEST_ASSERT(!CheckTagLock(lock, reused, 3, retired, 1).empty());
		// A tag given to another field.
		const TagDef renamed[] = {
			{5, 1, 1, kWireVarint, "npc.npc_type_id"},
			{5, 1, 2, kWireFixed32, "npc.y"},
		};
		TEST_ASSERT_EQUALS(CheckTagLock(lock, renamed, 2, retired, 1).size(), 1u);
		// A new tag not yet in the lock.
		const TagDef added[] = {
			{5, 1, 1, kWireVarint, "npc.npc_type_id"},
			{5, 1, 2, kWireFixed32, "npc.x"},
			{5, 1, 4, kWireVarint, "npc.level"},
		};
		const auto missing = CheckTagLock(lock, added, 3, retired, 1);
		TEST_ASSERT_EQUALS(missing.size(), 1u);
		TEST_ASSERT(missing[0].find("5 1 4 varint npc.level") != std::string::npos);
		// A tag removed without being retired.
		TEST_ASSERT_EQUALS(CheckTagLock(lock, live, 2, nullptr, 0).size(), 1u);
		// A tag assigned twice in the live table.
		const TagDef twice[] = {
			{5, 1, 1, kWireVarint, "npc.npc_type_id"},
			{5, 1, 1, kWireVarint, "npc.npc_type_id"},
			{5, 1, 2, kWireFixed32, "npc.x"},
		};
		TEST_ASSERT_EQUALS(CheckTagLock(lock, twice, 3, retired, 1).size(), 1u);
		// The same tag twice in the lock.
		std::vector<TagLockEntry> dup = lock;
		dup.push_back(lock[0]);
		TEST_ASSERT_EQUALS(CheckTagLock(dup, live, 2, retired, 1).size(), 1u);

		// Malformed lock lines.
		TEST_ASSERT(!ParseTagLock("5 1 1 varint\n", lock, error));
		TEST_ASSERT(!ParseTagLock("5 1 1 float npc.x\n", lock, error));
		TEST_ASSERT(!ParseTagLock("5 1 0 varint npc.x\n", lock, error));
		TEST_ASSERT(!ParseTagLock("5 x 1 varint npc.x\n", lock, error));
		TEST_ASSERT(!ParseTagLock("70000 1 1 varint npc.x\n", lock, error));
	}
};
