#include "common/hs_peer_hello.h"

#include "common/hs_build_id.h"
#include "common/hs_control_protocol.h"
#include "common/platform.h"
#include "common/servertalk.h"

#include "fmt/format.h"

#include <algorithm>
#include <charconv>
#include <cstdlib>

static_assert(SERVERTALK_MIN_PEER >= 1, "a release without the hello counts as servertalk 0 and must stay refused");
static_assert(SERVERTALK_MIN_PEER <= SERVERTALK_VERSION);
static_assert(hs::peer::kHelloFormat == 1, "the hello's wire form is frozen (hs_peer_hello.h)");

namespace hs::peer {

namespace {

bool ParseInt(std::string_view text, int& out)
{
	if (text.empty()) {
		return false;
	}
	const auto* end = text.data() + text.size();
	auto [ptr, ec]  = std::from_chars(text.data(), end, out);
	return ec == std::errc() && ptr == end;
}

constexpr size_t kHelloHeaderSize = 16;   // frozen with kHelloFormat
constexpr size_t kMaxHelloJson    = 4096; // a hello is about 120 bytes

void PutLe(std::string& out, size_t at, uint32_t v, int bytes)
{
	for (int i = 0; i < bytes; ++i) {
		out[at + i] = static_cast<char>((v >> (8 * i)) & 0xFF);
	}
}

uint32_t GetLe(const unsigned char* p, int bytes)
{
	uint32_t v = 0;
	for (int i = 0; i < bytes; ++i) {
		v |= static_cast<uint32_t>(p[i]) << (8 * i);
	}
	return v;
}

bool ValidWindow(const Window& w)
{
	return w.min_peer >= 1 && w.min_peer <= w.servertalk && w.servertalk <= 65535;
}

} // namespace

Window BuiltWindow()
{
	return Window{SERVERTALK_VERSION, SERVERTALK_MIN_PEER};
}

bool ParseWindow(std::string_view text, Window& out)
{
	const auto colon = text.find(':');
	if (colon == std::string_view::npos) {
		return false;
	}
	Window w;
	if (!ParseInt(text.substr(0, colon), w.servertalk) || !ParseInt(text.substr(colon + 1), w.min_peer) ||
		!ValidWindow(w)) {
		return false;
	}
	out = w;
	return true;
}

Window LocalWindow(std::string* note)
{
	const Window built = BuiltWindow();
	const char*  env   = std::getenv(kWindowEnv);
	if (!env || !*env) {
		return built;
	}
	Window w;
	if (!ParseWindow(env, w)) {
		if (note) {
			*note = fmt::format(
				"{}=[{}] is not <servertalk>:<min_peer> with 1 <= min_peer <= servertalk; using the built window {}",
				kWindowEnv, env, DescribeWindow(built)
			);
		}
		return built;
	}
	if (note) {
		*note = fmt::format(
			"{} set: this process says servertalk window {} instead of its built {} (a test of another release)",
			kWindowEnv, DescribeWindow(w), DescribeWindow(built)
		);
	}
	return w;
}

std::string DescribeWindow(const Window& w)
{
	return fmt::format("[{},{}]", w.min_peer, w.servertalk);
}

Hello LocalHello(const std::string& identity)
{
	const Window w = LocalWindow();
	Hello        h;
	h.servertalk = w.servertalk;
	h.min_peer   = w.min_peer;
	h.build      = hs::BuildId();
	h.role       = GetPlatformName();
	h.identity   = identity;
	return h;
}

std::string EncodeHello(const Hello& hello)
{
	nlohmann::json j = {
		{"op", kHelloOp},
		{"servertalk", hello.servertalk},
		{"min_peer", hello.min_peer},
		{"build", hello.build},
		{"role", hello.role},
		{"identity", hello.identity},
	};
	const std::string json = hs::control::protocol::Dump(j);
	// the frozen layout (kHelloFormat), written here rather than by hs::control::protocol::Encode so a later THSC
	// format cannot change it
	std::string out(kHelloHeaderSize, '\0');
	PutLe(out, 0, hs::control::protocol::kMagic, 4);
	PutLe(out, 4, kHelloFormat, 2);
	PutLe(out, 6, 0, 2);
	PutLe(out, 8, 0, 4);
	PutLe(out, 12, static_cast<uint32_t>(json.size()), 4);
	out += json;
	return out;
}

bool DecodeHello(const void* data, size_t size, Hello& out, std::string& error)
{
	// the frozen layout (kHelloFormat): any format number from 1 up reads, so a THSC format bump does not break it
	const auto* p = static_cast<const unsigned char*>(data);
	if (!p || size < kHelloHeaderSize) {
		error = fmt::format("{} bytes, shorter than the {}-byte header", size, kHelloHeaderSize);
		return false;
	}
	if (GetLe(p, 4) != hs::control::protocol::kMagic) {
		error = fmt::format("bad magic {:#010x}", GetLe(p, 4));
		return false;
	}
	const auto format = GetLe(p + 4, 2);
	if (format < kHelloFormat) {
		error = fmt::format("format {}", format);
		return false;
	}
	const auto len = GetLe(p + 12, 4);
	if (len > kMaxHelloJson || size != kHelloHeaderSize + len) {
		error = fmt::format("{} bytes, but the header says {} of JSON", size, len);
		return false;
	}
	nlohmann::json body = nlohmann::json::parse(
		reinterpret_cast<const char*>(p + kHelloHeaderSize), reinterpret_cast<const char*>(p + size), nullptr, false
	);
	if (body.is_discarded() || !body.is_object()) {
		error = "the JSON is not an object";
		return false;
	}
	auto op_it = body.find("op");
	const std::string op = (op_it != body.end() && op_it->is_string()) ? op_it->get<std::string>() : std::string();
	if (op != kHelloOp) {
		error = fmt::format("op [{}], not [{}]", op, kHelloOp);
		return false;
	}
	auto int_field = [&](const char* name, int& v) {
		auto it = body.find(name);
		if (it == body.end() || !it->is_number_integer()) {
			error = fmt::format("no integer \"{}\"", name);
			return false;
		}
		const auto n = it->get<int64_t>();
		if (n < 0 || n > 65535) {
			error = fmt::format("\"{}\" {} is out of range", name, n);
			return false;
		}
		v = static_cast<int>(n);
		return true;
	};
	auto str_field = [&](const char* name, std::string& v) {
		auto it = body.find(name);
		v       = (it != body.end() && it->is_string()) ? it->get<std::string>() : std::string();
		if (v.size() > 64) {
			v.resize(64); // only ever logged
		}
	};
	Hello h;
	if (!int_field("servertalk", h.servertalk) || !int_field("min_peer", h.min_peer)) {
		return false;
	}
	if (!ValidWindow(Window{h.servertalk, h.min_peer})) {
		error = fmt::format("window {} is not valid", DescribeWindow(Window{h.servertalk, h.min_peer}));
		return false;
	}
	str_field("build", h.build);
	str_field("role", h.role);
	str_field("identity", h.identity);
	out = std::move(h);
	return true;
}

WindowCheck CheckWindow(const Window& ours, const Window& peer)
{
	WindowCheck c;
	if (peer.servertalk < ours.min_peer) {
		c.reason = fmt::format(
			"the peer speaks servertalk {} and we need at least {}: our window is {} and the peer's is {}",
			peer.servertalk, ours.min_peer, DescribeWindow(ours), DescribeWindow(peer)
		);
		return c;
	}
	if (peer.min_peer > ours.servertalk) {
		c.reason = fmt::format(
			"the peer needs servertalk {} or newer and we speak at most {}: our window is {} and the peer's is {}",
			peer.min_peer, ours.servertalk, DescribeWindow(ours), DescribeWindow(peer)
		);
		return c;
	}
	c.ok         = true;
	c.negotiated = std::min(ours.servertalk, peer.servertalk);
	return c;
}

void HelloGate::Reset(Policy policy, Window ours)
{
	*this = HelloGate(policy, ours);
}

HelloGate::Action HelloGate::Refuse(std::string reason)
{
	m_state  = State::Refused;
	m_reason = std::move(reason);
	return Action::Refuse;
}

HelloGate::Action HelloGate::OnMessage(uint16_t opcode, const void* data, size_t size)
{
	if (m_state == State::Refused) {
		return Action::Drop;
	}
	if (opcode == ServerOP_HsPeerHello) {
		if (m_state != State::Waiting) {
			return Action::Drop; // one hello per connection; a second one changes nothing
		}
		Hello       h;
		std::string error;
		if (!DecodeHello(data, size, h, error)) {
			return Refuse(fmt::format("its hello does not read: {}", error));
		}
		m_peer       = h;
		const auto c = CheckWindow(m_ours, Window{h.servertalk, h.min_peer});
		if (!c.ok) {
			return Refuse(c.reason);
		}
		m_negotiated = c.negotiated;
		m_state      = State::Accepted;
		return Action::Accepted;
	}
	if (m_state == State::Waiting) {
		if (m_policy == Policy::Optional) {
			m_state = State::StockPeer; // a stock EQEmu peer: no hello, no version
			return Action::Deliver;
		}
		return Refuse(fmt::format(
			"it sent message {:#06x} before its hello: a release older than D5-2a (servertalk 0), outside our window {}",
			opcode, DescribeWindow(m_ours)
		));
	}
	return Action::Deliver;
}

HelloGate::Action HelloGate::OnTimeout()
{
	if (m_state == State::Waiting && m_policy == Policy::Required) {
		return Refuse(fmt::format(
			"it sent no hello within {} s: a release older than D5-2a (servertalk 0), outside our window {}",
			kHelloTimeoutMs / 1000, DescribeWindow(m_ours)
		));
	}
	return Action::Drop;
}

} // namespace hs::peer
