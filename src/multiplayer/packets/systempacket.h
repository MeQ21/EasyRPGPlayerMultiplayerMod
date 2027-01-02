#pragma once
#include "datapacket.h"
#include "../../async_handler.h"
#include <cstdint>
#include <string_view>

#pragma pack(push)
#pragma pack(1)
struct ISystemPacket : IDataPacket
{
	uint16_t systemId;
};

struct OSystemPacket : ODataPacket
{
	uint16_t systemId;
	OSystemPacket(std::string_view systemname)
	{
		this->flags = DataPacketFlag::broadcastForMap | DataPacketFlag::saveForPlayer;
		this->systemId = static_cast<uint16_t>(AsyncHandler::GetResourceId("system", systemname));
		this->slot = DataPacketSlot::system;
	}
};
#pragma pack(pop)