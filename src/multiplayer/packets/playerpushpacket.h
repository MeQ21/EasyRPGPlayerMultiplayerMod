#pragma once
#include "datapacket.h"
#include <cstdint>

#pragma pack(push)
#pragma pack(1)
struct IPlayerPushRequestPacket : IDataPacket
{
	uint64_t targetId;
	unsigned char direction;
};

struct OPlayerPushRequestPacket : ODataPacket
{
	uint64_t targetId;
	unsigned char direction;

	OPlayerPushRequestPacket(uint64_t targetId, unsigned char direction)
		: targetId(targetId), direction(direction)
	{
		this->slot = DataPacketSlot::playerpushrequest;
		this->flags = DataPacketFlag::broadcastForMap;
	}
};
#pragma pack(pop)
