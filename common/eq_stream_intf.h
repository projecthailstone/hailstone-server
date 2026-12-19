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
#pragma once

#include "common/emu_versions.h"
#include "common/eq_packet.h"
#include "common/net/reliable_stream_connection.h"

#include <string>

//this is the only part of an EQStream that is seen by the application.


enum EQStreamState {
	ESTABLISHED,
	CLOSING,		//waiting for pending data to flush.
	DISCONNECTING,	//have sent disconnect, waiting for their disconnect reply.
	CLOSED,			//received a disconnect from remote side.
	UNESTABLISHED
};

class EQApplicationPacket;
class OpcodeManager;

struct EQStreamManagerInterfaceOptions
{
	EQStreamManagerInterfaceOptions() {
		opcode_size = 2;
	}

	EQStreamManagerInterfaceOptions(int port, bool encoded, bool compressed) {
		opcode_size = 2;

		//World seems to support both compression and xor zone supports one or the others.
		//Enforce one or the other in the convienence construct
		//Login I had trouble getting to recognize compression at all
		//but that might be because it was still a bit buggy when i was testing that.
		if (compressed) {
			reliable_stream_options.encode_passes[0] = EQ::Net::EncodeCompression;
		}
		else if (encoded) {
			reliable_stream_options.encode_passes[0] = EQ::Net::EncodeXOR;
		}

		reliable_stream_options.port = port;
	}

	int opcode_size;
	bool track_opcode_stats;
	EQ::Net::ReliableStreamConnectionManagerOptions reliable_stream_options;
};

class EQStreamManagerInterface
{
public:
	EQStreamManagerInterface(const EQStreamManagerInterfaceOptions &options) { m_options = options; }
	virtual ~EQStreamManagerInterface() { };

	EQStreamManagerInterfaceOptions GetOptions() { return m_options; }
	const EQStreamManagerInterfaceOptions& GetOptions() const { return m_options; }
	virtual void SetOptions(const EQStreamManagerInterfaceOptions& options) = 0;
protected:
	EQStreamManagerInterfaceOptions m_options;
};

class EQStreamInterface {
public:
	virtual ~EQStreamInterface() {}

	class Signature {
	public:
		//this object could get more complicated if needed...
		uint16 ignore_eq_opcode;		//0=dont ignore
		uint16 first_eq_opcode;
		uint32 first_length;			//0=dont check length
	};

	typedef enum {
		MatchNotReady,
		MatchSuccessful,
		MatchFailed
	} MatchState;

	// The stream identifier's test of a stream's first application packet (the one after an ignored opcode) against a
	// signature, as stock does it: the opcode must be the signature's, and the length (the payload, without the
	// opcode) its first_length; a packet with no payload matches any length. Pure, so a signature can be tested
	// without a socket (hailstorm, client-resume.md 7.1: the 136-byte resume hello).
	static MatchState MatchFirstPacket(const Signature& sig, uint16 opcode, size_t length)
	{
		if (opcode != sig.first_eq_opcode) {
			return MatchFailed;
		}
		return (length == sig.first_length || length == 0) ? MatchSuccessful : MatchFailed;
	}

	struct Stats
	{
		EQ::Net::ReliableStreamConnectionStats ReliableStreamStats;
		int RecvCount[_maxEmuOpcode];
		int SentCount[_maxEmuOpcode];
	};

	virtual void QueuePacket(const EQApplicationPacket *p, bool ack_req=true) = 0;
	virtual void FastQueuePacket(EQApplicationPacket **p, bool ack_req=true) = 0;
	virtual EQApplicationPacket *PopPacket() = 0;
	virtual void Close() = 0;
	virtual void ReleaseFromUse() = 0;
	virtual void RemoveData() = 0;
	virtual std::string GetRemoteAddr() const = 0;
	virtual uint32 GetRemoteIP() const = 0;
	virtual uint16 GetRemotePort() const = 0;
	virtual bool CheckState(EQStreamState state) = 0;
	virtual std::string Describe() const = 0;
	virtual void SetActive(bool val) { }
	virtual MatchState CheckSignature(const Signature *sig) { return MatchFailed; }
	virtual EQStreamState GetState() = 0;
	virtual void SetOpcodeManager(OpcodeManager **opm) = 0;
	virtual OpcodeManager* GetOpcodeManager() const = 0;
	virtual const EQ::versions::ClientVersion ClientVersion() const { return EQ::versions::ClientVersion::Unknown; }
	virtual Stats GetStats() const = 0;
	virtual void ResetStats() = 0;
	virtual EQStreamManagerInterface* GetManager() const = 0;
	// hailstorm (docs/server/client-resume.md 6, slice C5-3): this stream's own keepalive delay in ms, 0 = the
	// stream manager's. Only a socket stream acts on it; the default keeps nothing (buffers, test streams).
	virtual void SetKeepaliveDelay(uint32 ms) { }
	virtual uint32 GetKeepaliveDelay() const { return 0; }
	// hailstorm (client-resume.md 7.3 A2, slice C5-4b): milliseconds since the far end last sent anything, -1 when the
	// stream cannot tell (a buffer, a test stream). A zone holds a lost link for the rest of the resume window from it.
	virtual int64 MsSinceLastRecv() const { return -1; }
};
