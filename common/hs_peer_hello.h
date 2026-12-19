#pragma once

// The servertalk hello (docs/server/hot-patch-ops.md 4.2, slice D5-2a).
//
// Right after the shared-key handshake both ends of every servertalk connection send ServerOP_HsPeerHello: one THSC
// envelope (common/hs_control_protocol.h) whose JSON is
//   {"op": "peer.hello", "servertalk": 1, "min_peer": 1, "build": "<build id>", "role": "<program>", "identity": "Zone"}
// Two peers talk when their windows overlap: peer.min_peer <= our servertalk and our min_peer <= peer.servertalk.
// Both ends compute the same answer, and the connection then speaks min(our servertalk, peer.servertalk).
// No other message is handled before the hello. A release older than D5-2a sends none, so it counts as servertalk 0,
// which every window refuses (SERVERTALK_MIN_PEER >= 1).
//
// HelloGate is the per-connection state; common/net/servertalk_{server,client}_connection.cpp drive it.

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace hs::peer {

constexpr const char* kHelloOp = "peer.hello";
// The hello's wire form is frozen: a THSC header (magic "THSC", u16 format, u16 status, u32 request id, u32 JSON
// length: 16 bytes) at format 1, then the JSON, whatever hs::control::protocol::kFormat becomes. Every release must
// read every other release's hello, or the version window could not even be compared. DecodeHello reads any format
// number from 1 up with this layout, so a release that bumps THSC's format for hs-control still reads, and is read by,
// its neighbours (step5-plan.md 1.4).
constexpr uint16_t kHelloFormat = 1;
constexpr const char* kWindowEnv = "HS_SERVERTALK_WINDOW"; // "<servertalk>:<min_peer>", for tests of other releases
constexpr uint64_t    kHelloTimeoutMs = 10000; // a peer that says nothing for this long after the handshake is refused
constexpr uint64_t    kRefuseCloseMs  = 250;   // our hello goes out before the refused connection closes
constexpr uint64_t    kRefusedRetryMs = 5000;  // a refused client waits this long before it connects again

// What a link does when the peer sends something else before a hello.
enum class Policy {
	Required, // refuse it: every link between Hailstorm programs
	Optional, // a stock EQEmu peer: talk without a version (login links, WebInterface). A hello, if sent, is checked
};

struct Window {
	int servertalk = 0;
	int min_peer   = 0;
};

// The window compiled in (SERVERTALK_VERSION, SERVERTALK_MIN_PEER).
Window BuiltWindow();
// BuiltWindow(), or HS_SERVERTALK_WINDOW when it is set and valid. `note` (optional) gets a line to log when the
// variable is set: what it changed, or why it was ignored.
Window LocalWindow(std::string* note = nullptr);
// "<servertalk>:<min_peer>" with 1 <= min_peer <= servertalk <= 65535
bool ParseWindow(std::string_view text, Window& out);

struct Hello {
	int         servertalk = 0;
	int         min_peer   = 0;
	std::string build;
	std::string role;     // the program: "world", "zone", "ucs", ...
	std::string identity; // the servertalk identity of the connection ("Zone", "UCS", "HsControl", ...)
};

// Our hello for a connection with this identity, from LocalWindow(), hs::BuildId() and GetPlatformName().
Hello LocalHello(const std::string& identity);
std::string EncodeHello(const Hello& hello);
bool DecodeHello(const void* data, size_t size, Hello& out, std::string& error);

struct WindowCheck {
	bool        ok         = false;
	int         negotiated = 0; // min of the two versions, when ok
	std::string reason;         // why not, when !ok
};
WindowCheck CheckWindow(const Window& ours, const Window& peer);

std::string DescribeWindow(const Window& w); // "[1,1]"

class HelloGate {
public:
	enum class State { Waiting, Accepted, StockPeer, Refused };
	enum class Action {
		Deliver,  // hand the message to the program
		Accepted, // it was the peer's hello and it is in range: the link is up
		Refuse,   // close the link; Reason() says why
		Drop,     // swallow it (a second hello, or anything after a refusal)
	};

	HelloGate() = default;
	HelloGate(Policy policy, Window ours) : m_policy(policy), m_ours(ours) {}

	void Reset(Policy policy, Window ours);
	Action OnMessage(uint16_t opcode, const void* data, size_t size);
	// The hello timer ran out: refuses a Required link still waiting, otherwise does nothing (returns Drop).
	Action OnTimeout();

	State              GetState() const { return m_state; }
	Policy             GetPolicy() const { return m_policy; }
	bool               Waiting() const { return m_state == State::Waiting; }
	bool               Refused() const { return m_state == State::Refused; }
	const Window&      Ours() const { return m_ours; }
	const Hello&       Peer() const { return m_peer; }
	int                Negotiated() const { return m_negotiated; }
	const std::string& Reason() const { return m_reason; }

private:
	Action Refuse(std::string reason);

	Policy      m_policy = Policy::Required;
	Window      m_ours{};
	State       m_state = State::Waiting;
	Hello       m_peer;
	int         m_negotiated = 0;
	std::string m_reason;
};

} // namespace hs::peer
