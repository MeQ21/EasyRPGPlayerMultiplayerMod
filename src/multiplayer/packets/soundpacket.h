#pragma once
#include <lcf/rpg/sound.h>
#include "datapacket.h"
#include "../../async_handler.h"
#include <cstdint>

#pragma pack(push)
#pragma pack(1)
struct ISoundPacket : IDataPacket
{
	unsigned char volume;
	unsigned char balance;
	unsigned char tempo;
	uint16_t soundId;
};

struct OSoundPacket : ODataPacket
{
	unsigned char volume;
	unsigned char balance;
	unsigned char tempo;
	uint16_t soundId;
	OSoundPacket(const lcf::rpg::Sound& sound)
	{
		this->flags = DataPacketFlag::broadcastForMap;
		this->soundId = static_cast<uint16_t>(AsyncHandler::GetResourceId("sound", sound.name));
		this->volume = sound.volume;
		this->balance = sound.balance;
		this->tempo = sound.tempo;

		this->slot = DataPacketSlot::sound;
	}
};

#pragma pack(pop)