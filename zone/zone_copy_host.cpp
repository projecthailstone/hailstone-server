/*	EQEmu: EQEmulator

	Copyright (C) 2001-2026 EQEmu Development Team

	This program is free software; you can redistribute it and/or modify
	it under the terms of the GNU General Public License as published by
	the Free Software Foundation; either version 3 of the License, or
	(at your option) any later version.

	This program is distributed in the hope that it will be useful,
	but WITHOUT ANY WARRANTY; without even the implied warranty of
	MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
	GNU General Public License for more details.

	You should have received a copy of the GNU General Public License
	along with this program. If not, see <http://www.gnu.org/licenses/>.
*/
#include "zone/zone_copy_host.h"
#include "common/hailstone/resume_host.h"

#include "common/eqemu_logsys.h"
#include "common/hs_tick_page.h"
#include "common/hs_zone_move.h"
#include "common/rulesys.h"
#include "zone/zone_thread_runner.h"

#include "fmt/format.h"

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <mutex>

namespace hs::zonehost {

namespace zc  = hs::zone_copy;
namespace zcz = hs::zone_copy_z;
namespace zm  = hs::zone_move;
namespace zs  = hs::zone_state;
namespace zt  = hs::zone_thread;
namespace fs  = std::filesystem;

struct CopyHost::Queue {
	std::mutex                         mutex;
	std::vector<std::function<void()>> fns;
	std::function<void()>              wake;

	void Post(std::function<void()> fn)
	{
		{
			std::lock_guard<std::mutex> lock(mutex);
			fns.push_back(std::move(fn));
		}
		if (wake) {
			wake();
		}
	}
	std::vector<std::function<void()>> Take()
	{
		std::lock_guard<std::mutex>        lock(mutex);
		std::vector<std::function<void()>> out;
		out.swap(fns);
		return out;
	}
};

struct CopyHost::Conn {
	std::string address;
	uint16_t    port     = 0;
	uint32_t    id       = 0;
	bool        up       = false;
	bool        down     = false; // gone: a new one is made after kRetryMs
	uint64_t    down_ms  = 0;
};

struct CopyHost::Out {
	zc::Assignment                   a;
	ZoneSpec                         spec;
	uint32_t                         stream   = 0;
	uint32_t                         conn     = 0;
	bool                             attached = false;
	std::shared_ptr<zcz::Stats>      stats;
	bool                             have_state = false;
	uint64_t                         seq = 0, digest = 0;
	uint32_t                         count = 0;
	uint64_t                         sent_frames = 0;
	uint64_t                         resyncs_asked = 0;
	uint64_t                         unopen_since_ms = 0; // the zone runs here and its stream is not open since
	bool                             alerted = false;     // copy.stale sent
	bool                             kept_sent = false;   // S5-20: the kept fulls went to this stream's backup
	uint64_t                         kept_files = 0;      // how many
};

struct CopyHost::In {
	hs::resume::Target owner;
	uint32_t           conn = 0, stream = 0;
	std::string        zone, from;
	uint32_t           zone_id = 0, instance_id = 0;
	zs::CopyReceiver   rx;
	uint64_t           next_full_ms = 0;
	bool               scanned = false;
	std::vector<zs::KeptFull> files;
	uint64_t           files_written = 0;
	uint64_t           files_deleted = 0;
	uint64_t           kept_received = 0; // S5-20: kept fulls the new primary sent after a takeover
	uint64_t           opened_ms = 0;
	uint64_t           retired_ms = 0; // kept: when its stream went
	bool               alerted = false; // copy.stale sent
};

namespace {

constexpr uint64_t kRetryMs = 2000;    // a connection to a backup that failed is made again after this
constexpr uint64_t kLogEveryMs = 10000;

uint64_t WallMs()
{
	return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
		std::chrono::system_clock::now().time_since_epoch()).count());
}

std::string KeyOf(const std::string &zone, uint32_t instance)
{
	return zone + "@" + std::to_string(instance);
}

uint32_t FullEveryMs()
{
	return static_cast<uint32_t>(std::clamp(RuleI(ZoneState, FullEverySeconds), 5, 3600)) * 1000;
}

uint32_t LinkTimeoutMs()
{
	return static_cast<uint32_t>(std::clamp(RuleI(ZoneState, LinkTimeoutMS), 200, 60000));
}

std::string CopyControl(uint32_t stream, const nlohmann::json &body)
{
	return zm::EncodeFrame(zm::Frame{zm::FrameKind::CopyControl, stream, body.dump()});
}

} // namespace

CopyHost::CopyHost(Driver &driver, ZoneStateLink &link, std::string host)
	: m_driver(driver), m_link(link), m_host(std::move(host)), m_queue(std::make_shared<Queue>())
{
	m_queue->wake = [&driver] { driver.Notify(); };
}

CopyHost::~CopyHost() = default;

bool CopyHost::IsCopyFrame(const std::string &bytes)
{
	return !bytes.empty() && (static_cast<uint8_t>(bytes[0]) == static_cast<uint8_t>(zm::FrameKind::CopyControl) ||
		static_cast<uint8_t>(bytes[0]) == static_cast<uint8_t>(zm::FrameKind::CopyState) ||
		static_cast<uint8_t>(bytes[0]) == static_cast<uint8_t>(zm::FrameKind::CopyKept));
}

// ---------------------------------------------------------------------------------------------------------------------
// Primary

bool CopyHost::OnAssignment(const nlohmann::json &body, std::string &why)
{
	zc::Assignment a;
	if (!zc::ParseAssignment(body, a, why)) {
		return false;
	}
	a.host = m_host;
	const std::string key = KeyOf(a.zone, a.instance_id);
	auto it = m_out.find(key);
	if (it != m_out.end()) {
		if (it->second->a == a) {
			return true; // hs-control's reassertion
		}
		Detach(*it->second, a.backup.empty() ? "no backup any more" : "the backup changed to " + a.backup, true);
		m_out.erase(it);
	}
	if (a.backup.empty()) {
		return true;
	}
	auto o    = std::make_unique<Out>();
	o->a      = a;
	o->spec   = ZoneSpec{a.zone, a.instance_id};
	o->stream = m_next_stream++;
	o->stats  = std::make_shared<zcz::Stats>();
	LogInfo("[copy] Zone [{}]: backup [{}] at [{}:{}] (stream [{}])", key, a.backup, a.address, a.state_port, o->stream);
	m_out.emplace(key, std::move(o));
	return true;
}

CopyHost::Conn *CopyHost::ConnById(uint32_t id)
{
	for (auto &c : m_conns) {
		if (c->id == id) {
			return c.get();
		}
	}
	return nullptr;
}

CopyHost::Conn *CopyHost::ConnFor(const std::string &address, uint16_t port, uint64_t now_ms)
{
	for (auto &c : m_conns) {
		if (c->address == address && c->port == port && !c->down) {
			return c.get();
		}
	}
	for (auto &c : m_conns) {
		if (c->address == address && c->port == port && c->down && now_ms - c->down_ms < kRetryMs) {
			return nullptr; // wait before a new try
		}
	}
	m_conns.erase(std::remove_if(m_conns.begin(), m_conns.end(), [&](const std::unique_ptr<Conn> &c) {
		return c->address == address && c->port == port && c->down;
	}), m_conns.end());
	auto c     = std::make_unique<Conn>();
	c->address = address;
	c->port    = port;
	c->id      = m_link.Connect(address, port);
	m_conns.push_back(std::move(c));
	return m_conns.back().get();
}

CopyHost::Out *CopyHost::OutByStream(uint32_t stream)
{
	for (auto &[k, o] : m_out) {
		if (o->stream == stream) {
			return o.get();
		}
	}
	return nullptr;
}

void CopyHost::Attach(Out &o)
{
	auto *runner = m_driver.Find(o.spec);
	if (!runner) {
		return;
	}
	nlohmann::json open = {{"op", zc::op::kOpen}, {"zone", o.a.zone}, {"zone_id", o.a.zone_id},
		{"instance_id", o.a.instance_id}, {"host", m_host}, {"owner_address", o.a.owner_address},
		{"owner_port", o.a.owner_port}};
	m_link.Send(o.conn, CopyControl(o.stream, open));
	auto ch    = std::make_shared<zcz::Channel>();
	ch->client_address = o.a.client_address;
	ch->client_local_address = o.a.client_local_address;
	ch->client_port = o.a.state_port;
	ch->stream = o.stream;
	ch->backup = o.a.backup;
	ch->stats  = o.stats;
	std::weak_ptr<Queue> queue = m_queue;
	const uint32_t       stream = o.stream;
	// Use the host queue and match the original connection so a delayed test
	// command cannot disconnect a replacement stream.
	ch->disconnect = [queue, stream, conn = o.conn, this]() {
		if (auto q = queue.lock()) {
			q->Post([this, stream, conn]() {
				if (auto *out = OutByStream(stream); out && out->attached && out->conn == conn) {
					m_link.Close(conn);
				}
			});
		}
	};
	ch->send = [queue, stream, this](std::string blob, bool full, uint64 seq, uint64 digest, uint32 count) {
		if (auto q = queue.lock()) {
			q->Post([this, stream, blob = std::move(blob), full, seq, digest, count]() mutable {
				OnSent(stream, std::move(blob), full, seq, digest, count);
			});
		}
	};
	zt::Command c;
	c.kind = zt::CommandKind::Exec;
	c.fn   = [ch]() -> std::string {
		zcz::Start(ch);
		return "";
	};
	if (runner->Send(std::move(c)) == 0) {
		LogWarning("[copy] Zone [{}]: its inbox refused the stream", o.spec.Text());
		return;
	}
	o.attached   = true;
	o.have_state = false;
	o.kept_sent  = false;
	LogInfo("[copy] Zone [{}]: stream [{}] open to [{}]", o.spec.Text(), o.stream, o.a.backup);
}

void CopyHost::Detach(Out &o, const std::string &reason, bool tell_backup)
{
	if (!o.attached) {
		return;
	}
	o.attached = false;
	if (auto *runner = m_driver.Find(o.spec)) {
		zt::Command c;
		c.kind = zt::CommandKind::Exec;
		c.fn   = []() -> std::string {
			zcz::Stop();
			return "";
		};
		runner->Send(std::move(c));
	}
	if (tell_backup && o.conn) {
		// the backup changed or went: the old backup's copy is not needed any more (final)
		m_link.Send(o.conn, CopyControl(o.stream, {{"op", zc::op::kClose}, {"reason", reason}, {"final", true}}));
	}
	LogInfo("[copy] Zone [{}]: stream [{}] to [{}] closed: {}", o.spec.Text(), o.stream, o.a.backup, reason);
}

void CopyHost::OnSent(uint32_t stream, std::string blob, bool full, uint64_t seq, uint64_t digest, uint32_t count)
{
	Out *o = OutByStream(stream);
	if (!o || !o->attached || !o->conn) {
		return; // closed since the zone made it
	}
	std::string error;
	std::string z = zs::CompressBlob(blob, 1, error);
	if (z.empty()) {
		LogWarning("[copy] Zone [{}]: a blob not sent: {}", o->spec.Text(), error);
		return;
	}
	if (o->stats) {
		o->stats->sent_bytes += z.size() + zm::kFrameHeader;
	}
	m_link.Send(o->conn, zm::EncodeFrame(zm::Frame{zm::FrameKind::CopyState, stream, std::move(z)}));
	o->have_state = true;
	o->seq        = seq;
	o->digest     = digest;
	o->count      = count;
	++o->sent_frames;
	if (full && !o->kept_sent && m_taken_over.count(KeyOf(o->a.zone, o->a.instance_id))) {
		SendKept(*o); // 11.4: after the first full, the kept fulls (the backup holds a good map first)
	}
}

void CopyHost::TakenOver(const std::string &zone, uint32_t instance_id)
{
	const std::string key = KeyOf(zone, instance_id);
	m_taken_over.insert(key);
	if (auto kept = m_kept.find(key); kept != m_kept.end()) {
		if (kept->second->alerted) {
			Alert(false, zone, instance_id, "backup", kept->second->from, m_host, "taken over here");
		}
		m_kept.erase(kept);
	}
	LogInfo("[copy] Zone [{}]: taken over here; its kept fulls go to each new backup after the first full", key);
}

void CopyHost::SendKept(Out &o)
{
	o.kept_sent = true;
	const fs::path dir = fs::path(hs::tickpage::StateDir()) / fmt::format("{}-{}", o.a.zone, o.a.instance_id);
	std::error_code ec;
	std::vector<std::pair<uint64_t, fs::path>> files;
	for (const auto &e : fs::directory_iterator(dir, ec)) {
		if (!e.is_regular_file() || e.path().extension() != ".hszs") {
			continue;
		}
		std::ifstream f(e.path(), std::ios::binary);
		std::string   head(zs::kHeaderSize + zs::kCrcSize, '\0');
		f.read(head.data(), static_cast<std::streamsize>(head.size()));
		zs::Header  h;
		std::string error;
		if (f.gcount() == static_cast<std::streamsize>(head.size()) && zs::PeekHeader(head, h, error)) {
			files.emplace_back(h.seq, e.path());
		}
	}
	std::sort(files.begin(), files.end());
	uint64_t bytes = 0;
	for (const auto &[seq, path] : files) {
		std::ifstream f(path, std::ios::binary);
		std::string   whole((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
		if (whole.empty()) {
			continue;
		}
		bytes += whole.size();
		m_link.Send(o.conn, zm::EncodeFrame(zm::Frame{zm::FrameKind::CopyKept, o.stream, std::move(whole)}));
		++o.kept_files;
	}
	LogInfo("[copy] Zone [{}]: [{}] kept full(s) ([{}] bytes) sent to the new backup [{}] (stream [{}])", o.spec.Text(),
		files.size(), bytes, o.a.backup, o.stream);
}

void CopyHost::OnReport(const ZoneReport &r)
{
	if (r.report.kind != zt::ReportKind::Stopped && r.report.kind != zt::ReportKind::BootFailed) {
		return;
	}
	auto it = m_out.find(KeyOf(r.spec.name, r.spec.instance));
	if (it == m_out.end()) {
		return;
	}
	Out &o = *it->second;
	if (o.attached && o.conn) {
		// A self-stop after losing the lease still has a working state link. Keep its map for takeover.
		const bool abandoned = r.report.stop == zt::StopKind::Abandon;
		m_link.Send(o.conn, CopyControl(o.stream, {{"op", zc::op::kClose}, {"reason", zt::StopKindName(r.report.stop)},
			{"final", !abandoned}}));
	}
	o.attached        = false; // the zone thread is gone with its stream
	o.have_state      = false;
	o.unopen_since_ms = 0;
	if (o.alerted) {
		o.alerted = false;
		Alert(false, o.a.zone, o.a.instance_id, "primary", m_host, o.a.backup, "the zone stopped");
	}
	// The assignment stays: a zone that runs here again (a restart, a boot retry) opens its stream at once, with a
	// full; hs-control's next zone.backup changes or clears it.
	LogInfo("[copy] Zone [{}]: stopped; its stream [{}] ends (it opens again if the zone runs here again)",
		o.spec.Text(), o.stream);
}

// ---------------------------------------------------------------------------------------------------------------------
// Both: the link

void CopyHost::OnLink(const ZoneStateLink::Message &m)
{
	// A frame of another build, or a bug on the peer, must not end the host with every zone on it: a body that does
	// not read as expected is dropped (the fields are read type-checked; this is the last guard).
	try {
		HandleLink(m);
	}
	catch (const std::exception &e) {
		LogWarning("[copy] State link: a frame from connection [{}] was dropped: {}", m.conn, e.what());
	}
}

void CopyHost::HandleLink(const ZoneStateLink::Message &m)
{
	const uint64_t now = hs::tickpage::MonotonicMs();
	if (m.kind != ZoneStateLink::Message::Kind::Frame) {
		const bool up = m.kind == ZoneStateLink::Message::Kind::Up;
		if (!m.inbound) {
			Conn *c = ConnById(m.conn);
			if (!c) {
				return;
			}
			c->up = up;
			if (!up) {
				c->down    = true;
				c->down_ms = now;
				for (auto &[k, o] : m_out) {
					if (o->conn == m.conn) {
						Detach(*o, "the state link to " + o->a.backup + " was lost", false);
						o->conn = 0;
					}
				}
			}
			return;
		}
		if (!up) {
			for (auto it = m_in.begin(); it != m_in.end();) {
				if (it->first.first == m.conn) {
					auto in = std::move(it->second);
					it      = m_in.erase(it);
					Retire(std::move(in), "the state link was lost", false, now);
				}
				else {
					++it;
				}
			}
		}
		return;
	}
	zm::Frame   f;
	std::string error;
	if (!zm::DecodeFrame(m.bytes, f, error)) {
		LogWarning("[copy] State link: a frame was dropped: {}", error);
		return;
	}
	if (!m.inbound) {
		// the backup's answers on our connection
		if (f.kind != zm::FrameKind::CopyControl) {
			return;
		}
		const auto body = nlohmann::json::parse(f.payload, nullptr, false);
		Out       *o    = OutByStream(f.move_id);
		if (body.is_discarded() || !o || !o->attached) {
			return;
		}
		if (zc::JsonStr(body, "op") == zc::op::kResync) {
			++o->resyncs_asked;
			const std::string reason = zc::JsonStr(body, "reason");
			if (auto *runner = m_driver.Find(o->spec)) {
				zt::Command c;
				c.kind = zt::CommandKind::Exec;
				c.fn   = [reason]() -> std::string {
					zcz::Resync(reason);
					return "";
				};
				runner->Send(std::move(c));
			}
		}
		return;
	}
	if (f.kind == zm::FrameKind::CopyControl) {
		auto body = nlohmann::json::parse(f.payload, nullptr, false);
		if (body.is_discarded() || !body.is_object()) {
			LogWarning("[copy] State link: a copy control frame that is not a JSON object was dropped");
			return;
		}
		OnInbound(m.conn, f.move_id, &body, nullptr, now);
		return;
	}
	if (f.kind == zm::FrameKind::CopyState) {
		OnInbound(m.conn, f.move_id, nullptr, &f.payload, now);
		return;
	}
	if (f.kind == zm::FrameKind::CopyKept) {
		OnKeptFull(m.conn, f.move_id, f.payload);
	}
}

void CopyHost::OnKeptFull(uint32_t conn, uint32_t stream, const std::string &bytes)
{
	auto it = m_in.find({conn, stream});
	if (it == m_in.end()) {
		return;
	}
	In         &in = *it->second;
	zs::Header  h;
	std::string error;
	if (!zs::PeekHeader(bytes, h, error)) {
		LogWarning("[copy] Backup of [{}@{}]: a kept full from [{}] was dropped: {}", in.zone, in.instance_id, in.from,
			error);
		return;
	}
	ScanFiles(in);
	const fs::path    dir  = fs::path(hs::tickpage::StateDir()) / fmt::format("{}-{}", in.zone, in.instance_id);
	const std::string name = fmt::format("{}.hszs", h.seq);
	std::error_code   ec;
	fs::create_directories(dir, ec);
	if (!fs::exists(dir / name, ec)) {
		const fs::path tmp = dir / (name + ".tmp");
		{
			std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
			f.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
			if (!f) {
				LogWarning("[copy] Backup of [{}@{}]: the kept full [{}] was not written", in.zone, in.instance_id,
					(dir / name).string());
				return;
			}
		}
		fs::rename(tmp, dir / name, ec);
		if (ec) {
			return;
		}
	}
	if (std::none_of(in.files.begin(), in.files.end(), [&](const zs::KeptFull &k) { return k.name == name; })) {
		in.files.push_back(zs::KeptFull{h.seq, h.wall_ms ? h.wall_ms : WallMs(), name});
	}
	++in.kept_received;
	LogInfo("[copy] Backup of [{}@{}] from [{}]: kept full seq [{}] ([{}] bytes) received", in.zone, in.instance_id,
		in.from, h.seq, bytes.size());
}

// ---------------------------------------------------------------------------------------------------------------------
// Backup

void CopyHost::Resync(In &in, const std::string &reason, uint64_t now_ms)
{
	(void) now_ms;
	LogInfo("[copy] Backup of [{}@{}] from [{}]: a full asked for: {}", in.zone, in.instance_id, in.from, reason);
	m_link.Send(in.conn, CopyControl(in.stream, {{"op", zc::op::kResync}, {"reason", reason}}));
}

void CopyHost::OnInbound(uint32_t conn, uint32_t stream, const nlohmann::json *control, std::string *blob,
	uint64_t now_ms)
{
	const auto key = std::make_pair(conn, stream);
	if (control) {
		const std::string op = zc::JsonStr(*control, "op");
		if (op == zc::op::kOpen) {
			auto in          = std::make_unique<In>();
			in->conn         = conn;
			in->stream       = stream;
			in->zone         = zc::JsonStr(*control, "zone");
			in->zone_id      = static_cast<uint32_t>(zc::JsonU64(*control, "zone_id"));
			in->instance_id  = static_cast<uint32_t>(zc::JsonU64(*control, "instance_id"));
			in->from         = zc::JsonStr(*control, "host");
			in->owner.host = zc::JsonStr(*control, "owner_address");
			const auto port = zc::JsonU64(*control, "owner_port");
			if (port <= 65535) {
				in->owner.port = static_cast<uint16_t>(port);
			}
			in->opened_ms    = now_ms;
			in->next_full_ms = now_ms + FullEveryMs();
			in->rx.SetLinkTimeout(LinkTimeoutMs());
			if (in->zone.empty()) {
				LogWarning("[copy] Backup: stream [{}] on connection [{}] opens with no zone: refused", stream, conn);
				return;
			}
			// the kept fulls on disk go on with this stream (a kept map stays in memory until this one is good)
			if (auto kept = m_kept.find(KeyOf(in->zone, in->instance_id)); kept != m_kept.end()) {
				in->scanned = kept->second->scanned;
				in->files   = std::move(kept->second->files);
				kept->second->files.clear();
			}
			LogInfo("[copy] Backup of [{}@{}] from [{}]: stream [{}] opens", in->zone, in->instance_id, in->from, stream);
			if (auto old = m_in.find(key); old != m_in.end()) {
				auto prev = std::move(old->second);
				m_in.erase(old);
				Retire(std::move(prev), "a new stream opened on its id", false, now_ms);
			}
			m_in[key] = std::move(in);
			return;
		}
		if (op == zc::op::kClose) {
			auto it = m_in.find(key);
			if (it != m_in.end()) {
				auto in = std::move(it->second);
				m_in.erase(it);
				auto       f     = control->find("final");
				const bool final = f != control->end() && f->is_boolean() && f->get<bool>();
				if (final) {
					hs::resume::ZoneRegistry::Host().ForgetBackup(in->zone_id, in->instance_id);
				}
				Retire(std::move(in), "closed: " + zc::JsonStr(*control, "reason"), final, now_ms);
			}
			return;
		}
		if (op == zc::op::kHeartbeat) {
			auto streams = control->find("streams");
			if (streams == control->end() || !streams->is_array()) {
				return;
			}
			for (const auto &s : *streams) {
				if (!s.is_object()) {
					continue;
				}
				auto it = m_in.find({conn, static_cast<uint32_t>(zc::JsonU64(s, "stream"))});
				if (it == m_in.end()) {
					continue;
				}
				const auto &in = *it->second;
				hs::resume::ZoneRegistry::Host().BackupBeat(in.zone_id, in.instance_id, in.owner, now_ms, LinkTimeoutMs());
				const auto act = it->second->rx.OnHeartbeat(zc::JsonU64(s, "seq"), zc::JsonU64(s, "digest"),
					static_cast<uint32_t>(zc::JsonU64(s, "count")), now_ms);
				if (act.ask_full) {
					Resync(*it->second, act.reason, now_ms);
				}
			}
		}
		return;
	}
	auto it = m_in.find(key);
	if (it == m_in.end() || !blob) {
		return;
	}
	const auto act = it->second->rx.OnBlob(*blob, now_ms);
	if (act.ask_full) {
		Resync(*it->second, act.reason, now_ms);
	}
}

void CopyHost::Retire(std::unique_ptr<In> in, const std::string &reason, bool final, uint64_t now_ms)
{
	const std::string key  = KeyOf(in->zone, in->instance_id);
	const bool        good = in->rx.Good();
	if (good) {
		WriteFull(*in, now_ms); // the freshest copy on disk at once (not FullEverySeconds old)
	}
	auto kept = m_kept.find(key);
	if (final) {
		LogInfo("[copy] Backup of [{}@{}] from [{}]: stream [{}] {} (final: the copy is not needed; {})", in->zone,
			in->instance_id, in->from, in->stream, reason, good ? "its last full written" : "no good map to write");
		if (kept != m_kept.end()) {
			m_kept.erase(kept);
		}
		if (in->alerted) {
			Alert(false, in->zone, in->instance_id, "backup", in->from, m_host, reason);
		}
		return;
	}
	if (!good && kept != m_kept.end()) {
		// the older kept map is still good: it stays, this one (never good) goes; its files go on with the kept one
		LogWarning("[copy] Backup of [{}@{}] from [{}]: stream [{}] {} with no good map; the copy kept at seq [{}] "
		           "stays", in->zone, in->instance_id, in->from, in->stream, reason, kept->second->rx.map().seq());
		kept->second->files   = std::move(in->files);
		kept->second->scanned = in->scanned;
		return;
	}
	LogWarning("[copy] Backup of [{}@{}] from [{}]: stream [{}] {}; {}", in->zone, in->instance_id, in->from,
		in->stream, reason, good ? fmt::format("its map at seq [{}] is kept for a takeover until a new stream holds "
		"a good one", in->rx.map().seq()) : std::string("it had no good map"));
	if (!in->alerted) {
		in->alerted = true;
		Alert(true, in->zone, in->instance_id, "backup", in->from, m_host, reason);
	}
	in->retired_ms = now_ms;
	in->conn       = 0;
	m_kept[key]    = std::move(in);
}

void CopyHost::Alert(bool stale, const std::string &zone, uint32_t instance_id, const std::string &side,
	const std::string &primary, const std::string &backup, const std::string &reason)
{
	if (!m_events) {
		return;
	}
	m_events({{"op", stale ? zc::op::kStale : zc::op::kFresh}, {"zone", zone}, {"instance_id", instance_id},
		{"side", side}, {"primary", primary}, {"backup", backup}, {"reason", reason}});
}

const zs::CopyReceiver *CopyHost::LastCopy(const hs::zone_takeover::Request &req) const
{
	const zs::CopyReceiver *best = nullptr;
	const auto consider = [&](const auto &in) {
		if (in->zone == req.zone && in->instance_id == req.instance_id && in->rx.Good() &&
			hs::zone_takeover::MatchesCopy(req, in->from, in->rx.last_header()) &&
			(!best || in->rx.map().seq() > best->map().seq())) {
			best = &in->rx;
		}
	};
	for (const auto &[key, in] : m_in) {
		consider(in);
	}
	auto kept = m_kept.find(KeyOf(req.zone, req.instance_id));
	if (kept != m_kept.end()) {
		consider(kept->second);
	}
	return best;
}

void CopyHost::ScanFiles(In &in)
{
	if (in.scanned) {
		return;
	}
	in.scanned = true;
	const fs::path dir = fs::path(hs::tickpage::StateDir()) / fmt::format("{}-{}", in.zone, in.instance_id);
	std::error_code ec;
	for (const auto &e : fs::directory_iterator(dir, ec)) {
		if (!e.is_regular_file() || e.path().extension() != ".hszs") {
			continue;
		}
		std::ifstream f(e.path(), std::ios::binary);
		std::string   head(zs::kHeaderSize + zs::kCrcSize, '\0');
		f.read(head.data(), static_cast<std::streamsize>(head.size()));
		zs::Header  h;
		std::string error;
		if (f.gcount() == static_cast<std::streamsize>(head.size()) && zs::PeekHeader(head, h, error)) {
			in.files.push_back(zs::KeptFull{h.seq, h.wall_ms, e.path().filename().string()});
		}
	}
}

void CopyHost::WriteFull(In &in, uint64_t now_ms)
{
	(void) now_ms;
	const std::string full = in.rx.ToFull(true);
	if (full.empty()) {
		return; // nothing the writer vouched for (a full is awaited)
	}
	const fs::path dir = fs::path(hs::tickpage::StateDir()) / fmt::format("{}-{}", in.zone, in.instance_id);
	std::error_code ec;
	fs::create_directories(dir, ec);
	ScanFiles(in);
	const uint64_t seq  = in.rx.map().seq();
	const std::string name = fmt::format("{}.hszs", seq);
	const fs::path tmp = dir / (name + ".tmp");
	{
		std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
		f.write(full.data(), static_cast<std::streamsize>(full.size()));
		if (!f) {
			LogWarning("[copy] Backup of [{}@{}]: the full [{}] was not written", in.zone, in.instance_id,
				(dir / name).string());
			return;
		}
	}
	fs::rename(tmp, dir / name, ec);
	if (ec) {
		LogWarning("[copy] Backup of [{}@{}]: the full [{}] was not written: {}", in.zone, in.instance_id,
			(dir / name).string(), ec.message());
		return;
	}
	in.files.erase(std::remove_if(in.files.begin(), in.files.end(), [&](const zs::KeptFull &k) { return k.name == name; }),
		in.files.end());
	in.files.push_back(zs::KeptFull{seq, in.rx.last_header().wall_ms ? in.rx.last_header().wall_ms : WallMs(), name});
	++in.files_written;
	const auto keep = static_cast<uint32_t>(std::clamp(RuleI(ZoneState, KeepFulls), 1, 10));
	const auto drop = zs::FullsToDelete(in.files, WallMs(), zs::KeepAges(keep));
	for (auto i = drop.rbegin(); i != drop.rend(); ++i) {
		fs::remove(dir / in.files[*i].name, ec);
		++in.files_deleted;
		in.files.erase(in.files.begin() + static_cast<std::ptrdiff_t>(*i));
	}
}

// ---------------------------------------------------------------------------------------------------------------------
// The host loop's pass

void CopyHost::Pump(uint64_t now_ms)
{
	for (auto &fn : m_queue->Take()) {
		fn();
	}
	// open the streams whose zone runs here
	std::map<std::string, ZoneState> running;
	for (const auto &z : m_driver.Zones()) {
		running[KeyOf(z.spec.name, z.spec.instance)] = z.state;
	}
	const uint32_t link_timeout = LinkTimeoutMs();
	for (auto &[key, o] : m_out) {
		auto r = running.find(key);
		if (r == running.end() || r->second != ZoneState::Running) {
			o->unopen_since_ms = 0;
			continue;
		}
		// 9.3: a running zone whose stream is not open (no link to its backup) for LinkTimeoutMS: hs-control's alert
		if (o->attached && o->have_state) {
			o->unopen_since_ms = 0;
			if (o->alerted) {
				o->alerted = false;
				Alert(false, o->a.zone, o->a.instance_id, "primary", m_host, o->a.backup, "the stream is open");
			}
		}
		else if (!o->attached) {
			if (o->unopen_since_ms == 0) {
				o->unopen_since_ms = now_ms;
			}
			else if (!o->alerted && now_ms - o->unopen_since_ms >= link_timeout) {
				o->alerted = true;
				LogWarning("[copy] Zone [{}]: no stream to its backup [{}] for [{}] ms: the zone has no live copy",
					key, o->a.backup, now_ms - o->unopen_since_ms);
				Alert(true, o->a.zone, o->a.instance_id, "primary", m_host, o->a.backup,
					o->conn ? "the stream did not open" : "no state link to the backup");
			}
		}
		if (!o->conn) {
			if (Conn *c = ConnFor(o->a.address, o->a.state_port, now_ms)) {
				o->conn = c->id;
			}
		}
		Conn *c = o->conn ? ConnById(o->conn) : nullptr;
		if (c && c->down) {
			o->conn = 0;
			continue;
		}
		if (c && c->up && !o->attached) {
			Attach(*o);
		}
	}
	// heartbeats, one per connection
	if (now_ms >= m_next_heartbeat_ms) {
		m_next_heartbeat_ms = now_ms + zs::kHeartbeatMs;
		std::map<uint32_t, nlohmann::json> beats;
		for (auto &[key, o] : m_out) {
			if (!o->attached || !o->conn || !o->have_state) {
				continue;
			}
			auto &list = beats[o->conn];
			if (list.is_null()) {
				list = nlohmann::json::array();
			}
			list.push_back({{"stream", o->stream}, {"seq", o->seq}, {"digest", o->digest}, {"count", o->count}});
		}
		for (auto &[conn, list] : beats) {
			m_link.Send(conn, CopyControl(0, {{"op", zc::op::kHeartbeat}, {"streams", list}}));
		}
	}
	// the backups: retries, timeouts, the full files
	const uint32_t full_every = FullEveryMs();
	for (auto &[key, in] : m_in) {
		const auto act = in->rx.Tick(now_ms);
		if (act.ask_full) {
			Resync(*in, act.reason, now_ms);
		}
		const uint64_t stale_before = in->rx.metrics().stale_periods;
		const bool     stale        = in->rx.Stale(now_ms);
		if (stale && in->rx.metrics().stale_periods != stale_before) {
			LogWarning("[copy] Backup of [{}@{}] from [{}]: nothing heard for [{}] ms: the zone has no live copy here",
				in->zone, in->instance_id, in->from, now_ms - in->rx.last_frame_ms());
			if (!in->alerted) {
				in->alerted = true;
				Alert(true, in->zone, in->instance_id, "backup", in->from, m_host,
					fmt::format("nothing heard for {} ms", now_ms - in->rx.last_frame_ms()));
			}
		}
		else if (!stale && in->alerted && in->rx.Good()) {
			in->alerted = false;
			Alert(false, in->zone, in->instance_id, "backup", in->from, m_host, "frames again");
		}
		// a new stream holds a good map: the one kept from the stream before goes
		if (in->rx.Good()) {
			auto kept = m_kept.find(KeyOf(in->zone, in->instance_id));
			if (kept != m_kept.end()) {
				LogInfo("[copy] Backup of [{}@{}]: stream [{}] holds a good map; the copy kept since its last stream "
				        "(seq [{}]) is dropped", in->zone, in->instance_id, in->stream, kept->second->rx.map().seq());
				if (kept->second->alerted) {
					Alert(false, in->zone, in->instance_id, "backup", in->from, m_host, "a new stream holds a good map");
				}
				m_kept.erase(kept);
			}
		}
		if (now_ms >= in->next_full_ms) {
			in->next_full_ms = now_ms + full_every;
			WriteFull(*in, now_ms);
		}
	}
	if (now_ms >= m_next_log_ms) {
		if (m_next_log_ms != 0) {
			LogStreams(now_ms);
		}
		m_next_log_ms = now_ms + kLogEveryMs;
	}
}

void CopyHost::LogStreams(uint64_t now_ms)
{
	for (const auto &[key, o] : m_out) {
		if (!o->attached || !o->stats) {
			continue;
		}
		const auto  &s      = *o->stats;
		const uint64 start  = s.started_ms.load();
		const double secs   = now_ms > start ? (now_ms - start) / 1000.0 : 0.0;
		const uint64 deltas = s.deltas.load();
		LogInfo("HS_COPY side=primary zone={} to={} stream={} interval_ms={} refresh_s={} secs={:.0f} frames={} "
		        "deltas={} fulls={} resyncs={} empty={} raw_bytes={} sent_bytes={} sent_per_s={:.0f} delta_us_avg={} "
		        "delta_us_max={} records_changed={} refreshed={} removed={} uid_sets={} quiet_npcs={} timers_only={} "
		        "seq={} count={}",
			key, o->a.backup, o->stream, s.interval_ms.load(), s.refresh_s.load(), secs, s.frames.load(), deltas,
			s.fulls.load(), s.resyncs.load(), s.empty.load(), s.raw_bytes.load(), s.sent_bytes.load(),
			secs > 0 ? s.sent_bytes.load() / secs : 0.0, deltas ? s.delta_us.load() / deltas : 0, s.max_delta_us.load(),
			s.changed.load(), s.refreshed.load(), s.removed.load(), s.uid_sets.load(), s.quiet_npcs.load(),
			s.timers_only.load(), o->seq, o->count);
	}
	for (const auto &[key, in] : m_in) {
		const auto &m    = in->rx.metrics();
		const double secs = now_ms > in->opened_ms ? (now_ms - in->opened_ms) / 1000.0 : 0.0;
		LogInfo("HS_COPY side=backup zone={}@{} from={} stream={} secs={:.0f} fulls={} deltas={} bytes={} "
		        "bytes_per_s={:.0f} digest_ok={} digest_bad={} base_refused={} malformed={} resyncs_asked={} "
		        "heartbeats={} heartbeat_bad={} stale_periods={} good={} map_seq={} records={} files_written={} "
		        "files_kept={} files_deleted={}",
			in->zone, in->instance_id, in->from, in->stream, secs, m.fulls, m.deltas, m.bytes,
			secs > 0 ? m.bytes / secs : 0.0, m.digest_ok, m.digest_bad, m.base_refused, m.malformed, m.resyncs_asked,
			m.heartbeats, m.heartbeat_bad, m.stale_periods, in->rx.Good() ? 1 : 0, in->rx.map().seq(),
			in->rx.map().count(), in->files_written, in->files.size(), in->files_deleted);
	}
	for (const auto &[key, in] : m_kept) {
		LogInfo("HS_COPY side=kept zone={} from={} stream={} gone_s={:.0f} good={} map_seq={} records={}", key,
			in->from, in->stream, now_ms > in->retired_ms ? (now_ms - in->retired_ms) / 1000.0 : 0.0,
			in->rx.Good() ? 1 : 0, in->rx.map().seq(), in->rx.map().count());
	}
}

nlohmann::json CopyHost::Metrics() const
{
	nlohmann::json out = {{"out", nlohmann::json::array()}, {"in", nlohmann::json::array()},
		{"kept", nlohmann::json::array()}, {"taken_over", nlohmann::json::array()}};
	for (const auto &k : m_taken_over) {
		out["taken_over"].push_back(k);
	}
	for (const auto &[key, o] : m_out) {
		nlohmann::json j = {{"zone", key}, {"backup", o->a.backup}, {"stream", o->stream}, {"open", o->attached},
			{"seq", o->seq}, {"kept_files_sent", o->kept_files}};
		if (o->stats) {
			const uint64 deltas = o->stats->deltas.load();
			j["deltas"]       = deltas;
			j["fulls"]        = o->stats->fulls.load();
			j["sent_bytes"]   = o->stats->sent_bytes.load();
			j["delta_us_avg"] = deltas ? o->stats->delta_us.load() / deltas : 0;
			j["delta_us_max"] = o->stats->max_delta_us.load();
		}
		out["out"].push_back(std::move(j));
	}
	for (const auto &[key, in] : m_in) {
		const auto &m = in->rx.metrics();
		out["in"].push_back({{"zone", KeyOf(in->zone, in->instance_id)}, {"from", in->from}, {"stream", in->stream},
			{"good", in->rx.Good()}, {"seq", in->rx.map().seq()}, {"records", in->rx.map().count()},
			{"digest_ok", m.digest_ok}, {"digest_bad", m.digest_bad}, {"base_refused", m.base_refused},
			{"resyncs_asked", m.resyncs_asked}, {"stale_periods", m.stale_periods}, {"files", in->files.size()},
			{"kept_received", in->kept_received}});
	}
	for (const auto &[key, in] : m_kept) {
		out["kept"].push_back({{"zone", key}, {"from", in->from}, {"good", in->rx.Good()}, {"seq", in->rx.map().seq()},
			{"records", in->rx.map().count()}});
	}
	return out;
}

} // namespace hs::zonehost
