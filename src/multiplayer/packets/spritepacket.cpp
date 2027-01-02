#include "spritepacket.h"
#include "../../async_handler.h"
#include "../../output.h"

OSpritePacket::OSpritePacket(std::string_view spriteName, unsigned int index)
{
	this->flags = DataPacketFlag::broadcastForMap | DataPacketFlag::saveForPlayer;
	uint32_t resourceId = AsyncHandler::GetResourceId("charset", spriteName);
	if (resourceId > 0x1FFFFF) {
		Output::Warning("OSpritePacket: CharSet resource ID {} for '{}' exceeds 21-bit limit", resourceId, spriteName);
		resourceId = 0;
	}
	const uint32_t value = (resourceId << 3) | (index & 0x7);
	this->packed[0] = static_cast<uint8_t>(value & 0xFF);
	this->packed[1] = static_cast<uint8_t>((value >> 8) & 0xFF);
	this->packed[2] = static_cast<uint8_t>((value >> 16) & 0xFF);
	this->slot = DataPacketSlot::sprite;
}