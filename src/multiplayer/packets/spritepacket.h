#pragma once
#include "datapacket.h"
#include <cstdint>
#include <string_view>

#pragma pack(push)
#pragma pack(1)
struct ISpritePacket : IDataPacket
{
	// 3 least significant bits: sprite index (0-7), remaining 13 bits: charset resource ID
	uint16_t packed;
};

struct OSpritePacket : ODataPacket
{
	uint16_t packed;
	OSpritePacket(std::string_view spriteName, unsigned int index);
};
#pragma pack(pop)