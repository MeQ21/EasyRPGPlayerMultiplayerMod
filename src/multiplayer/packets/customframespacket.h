#pragma once
#include "datapacket.h"
#include "../customframes.h"
#include <cstdint>
#include <string>
#include <vector>

// Custom frames of a player (see customframes.h). Variable length: only `count`
// entries of `frames` are on the wire, each one byte: row * 12 + column on the
// charset grid. count 0 turns custom frames off.
#pragma pack(push)
#pragma pack(1)
struct ICustomFramesPacket : IDataPacket
{
	uint8_t count;
	uint8_t directional;
	uint16_t sheetId;
	unsigned char frames[CustomFrameSet::kMaxFrames];
};

struct OCustomFramesPacket : ODataPacket
{
	uint8_t count;
	uint8_t directional;
	uint16_t sheetId;
	unsigned char frames[CustomFrameSet::kMaxFrames];

	// An empty list makes the packet that turns custom frames off
	OCustomFramesPacket(const std::string& sheet, const std::vector<CustomFrame>& frame_list, bool directional = false);

	// Number of bytes to send: the header and the used part of the packet
	unsigned int ByteLength() const;
};
#pragma pack(pop)

// Reads an incoming packet of `byteLength` bytes. Returns false when it is the
// wrong size or holds anything unusable (the output is then not changed).
// On success `frames` is empty when the packet turns custom frames off.
bool ParseCustomFramesPacket(const unsigned char* data, int byteLength, std::string& sheet, std::vector<CustomFrame>& frames, bool& directional);
