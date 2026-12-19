#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace EQ::Net {

// A short packet is stored once, already framed for OP_Combined. The first
// packet's length tells us whether it needs to go out alone, without framing.
// The sender consumes the view synchronously before the next append.
class CombinedPacket {
public:
	explicit CombinedPacket(uint8_t opcode) : bytes_{0, opcode} {}

	bool TryAppend(const void *data, size_t size, size_t max_packet, size_t crc)
	{
		if (size > 255) {
			return false;
		}
		const size_t total = header + used_ + 1 + size;
		if (total > bytes_.size() || total > max_packet || crc > max_packet - total) {
			return false;
		}
		auto *dest = bytes_.data() + header + used_;
		dest[0] = static_cast<uint8_t>(size);
		if (size) {
			std::memcpy(dest + 1, data, size);
		}
		used_ += 1 + size;
		return true;
	}

	// Hold size counts the length prefixes but excludes the protocol header.
	bool OverLimit(size_t hold_size) const { return used_ > hold_size; }

	template<class Send>
	void Flush(Send send)
	{
		if (!used_) {
			return;
		}
		const size_t skip = used_ == size_t(bytes_[header]) + 1 ? header + 1 : 0;
		send(bytes_.data() + skip, header + used_ - skip);
		used_ = 0;
	}

private:
	static constexpr size_t header = 2;
	std::array<uint8_t, 512> bytes_;
	size_t used_ = 0;
};

} // namespace EQ::Net
