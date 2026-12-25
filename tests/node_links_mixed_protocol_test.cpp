#include "hs-control/node_links.h"

#include "common/event/event_loop.h"
#include "common/event/timer.h"
#include "common/hs_node_protocol.h"
#include "common/net/servertalk_client_connection.h"
#include "common/servertalk.h"

#include <arpa/inet.h>
#include <sys/socket.h>
#include <unistd.h>

#include <iostream>
#include <stdexcept>

namespace {
using nlohmann::json;

void Check(bool ok, const char* message)
{
	if (!ok) throw std::runtime_error(message);
	std::cout << "PASS " << message << '\n';
}

int AvailablePort()
{
	const int fd = socket(AF_INET, SOCK_STREAM, 0);
	if (fd < 0) throw std::runtime_error("create port probe socket");
	sockaddr_in address{};
	address.sin_family = AF_INET;
	address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	address.sin_port = 0;
	if (bind(fd, reinterpret_cast<sockaddr*>(&address), sizeof(address)) != 0) {
		close(fd);
		throw std::runtime_error("bind port probe socket");
	}
	socklen_t size = sizeof(address);
	if (getsockname(fd, reinterpret_cast<sockaddr*>(&address), &size) != 0) {
		close(fd);
		throw std::runtime_error("read port probe socket");
	}
	const int port = ntohs(address.sin_port);
	close(fd);
	return port;
}

void SendNodeHello(EQ::Net::ServertalkClient& client, const std::string& node, int protocol)
{
	hs::control::protocol::Envelope envelope;
	envelope.json = hs::control::protocol::Dump(json{{"op", hs::node::protocol::op::kHello},
		{"node", node}, {"machine", "fixture"}, {"node_protocol", protocol}, {"processes", json::array()}});
	std::string bytes;
	std::string error;
	if (!hs::control::protocol::Encode(envelope, bytes, &error)) throw std::runtime_error(error);
	EQ::Net::DynamicPacket packet;
	packet.PutData(0, bytes.data(), bytes.size());
	client.Send(ServerOP_HsControlEvent, packet);
}

} // namespace

int main() try
{
	const int port = AvailablePort();
	hs::control::ControlListener listener;
	std::string error;
	Check(listener.Listen("127.0.0.1", port, "mixed-protocol-test-key", false, error), "listen on loopback");
	hs::control::NodeLinks nodes(listener, 1000);
	EQ::Net::ServertalkClient old_node("127.0.0.1", port, false, hs::node::protocol::kIdentity,
		"mixed-protocol-test-key");
	EQ::Net::ServertalkClient future_node("127.0.0.1", port, false, hs::node::protocol::kIdentity,
		"mixed-protocol-test-key");
	EQ::Net::ServertalkClient current_node("127.0.0.1", port, false, hs::node::protocol::kIdentity,
		"mixed-protocol-test-key");
	bool old_refused = false;
	bool future_refused = false;
	bool old_request_received = false;
	bool future_request_received = false;
	bool current_request_received = false;
	bool current_reply_lost_after_send = false;
	bool old_reported_incompatible = false;
	bool timed_out = false;
	EQ::Timer deadline([&](EQ::Timer*) {
		timed_out = true;
		EQ::EventLoop::Get().Shutdown();
	});
	deadline.Start(5000, false);
	old_node.OnConnect([&](EQ::Net::ServertalkClient* client) {
		SendNodeHello(*client, "old-node", hs::node::protocol::kNodeProtocol - 1);
	});
	old_node.OnMessage([&](uint16_t opcode, EQ::Net::Packet&) {
		if (opcode == ServerOP_HsControlRequest) old_request_received = true;
	});
	future_node.OnConnect([&](EQ::Net::ServertalkClient* client) {
		SendNodeHello(*client, "future-node", hs::node::protocol::kNodeProtocol + 1);
	});
	future_node.OnMessage([&](uint16_t opcode, EQ::Net::Packet&) {
		if (opcode == ServerOP_HsControlRequest) future_request_received = true;
	});
	current_node.OnConnect([&](EQ::Net::ServertalkClient* client) {
		hs::control::protocol::Envelope envelope;
		envelope.json = hs::control::protocol::Dump(json{{"op", hs::node::protocol::op::kHello},
			{"node", "current-node"}, {"machine", "fixture"},
			{"node_protocol", hs::node::protocol::kNodeProtocol}, {"processes", json::array()}});
		std::string bytes;
		std::string encode_error;
		if (!hs::control::protocol::Encode(envelope, bytes, &encode_error)) throw std::runtime_error(encode_error);
		EQ::Net::DynamicPacket packet;
		packet.PutData(0, bytes.data(), bytes.size());
		client->Send(ServerOP_HsControlEvent, packet);
	});
	current_node.OnMessage([&](uint16_t opcode, EQ::Net::Packet&) {
		if (opcode != ServerOP_HsControlRequest) return;
		current_request_received = true;
	});
	nodes.OnEvent([&](const json& event) {
		if (event.value("op", "") != hs::node::protocol::op::kHello) return;
		const auto node = event.value("node", "");
		if (node == "old-node" || node == "future-node") {
			if (node == "old-node") old_reported_incompatible = event.value("compatible", true) == false;
			nodes.Request(node, hs::node::protocol::op::kRestartZone,
				json{{"name", "zonehost-1"}, {"pid", 123}, {"started_at", 10}, {"restart_at", 20}},
				[node, &old_refused, &future_refused, &current_request_received](hs::control::NodeLinks::Result result) {
					const bool refused = !result.request_sent && result.incompatible_protocol && !result.answered;
					if (node == "old-node") old_refused = refused;
					else future_refused = refused;
				});
		} else if (node == "current-node") {
			nodes.Request(node, hs::node::protocol::op::kRestartZone,
				json{{"name", "zonehost-1"}, {"pid", 123}, {"started_at", 10}, {"restart_at", 20}},
				[&](hs::control::NodeLinks::Result result) {
					current_reply_lost_after_send = result.request_sent && !result.answered;
					if (old_refused && future_refused && current_request_received) EQ::EventLoop::Get().Shutdown();
				}, 100);
		}
	});
	EQ::EventLoop::Get().Run();
	Check(!timed_out, "mixed-protocol refusal completes before timeout");
	Check(old_refused, "older node protocol is refused before a guarded restart request");
	Check(old_reported_incompatible, "node inventory marks older protocol incompatible");
	Check(!old_request_received, "no restart opcode crosses the wire to an old-protocol node");
	Check(future_refused && !future_request_received, "newer node protocol is also refused before send");
	Check(current_request_received, "compatible node receives the restart opcode as a positive control");
	Check(current_reply_lost_after_send, "reply timeout records that the positive-control request was sent");
	return 0;
} catch (const std::exception& e) {
	std::cerr << "FAIL " << e.what() << '\n';
	return 1;
}
