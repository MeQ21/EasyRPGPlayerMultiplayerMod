#pragma once
#include "datapacket.h"
#include <cstdint>
#include <string_view>

#pragma pack(push)
#pragma pack(1)
struct ISpritePacket : IDataPacket
{
	// 3 least significant bits: sprite index (0-7), remaining 21 bits: charset resource ID
	uint8_t packed[3];
};

struct OSpritePacket : ODataPacket
{
	uint8_t packed[3];
	OSpritePacket(std::string_view spriteName, unsigned int index);
};
#pragma pack(pop)