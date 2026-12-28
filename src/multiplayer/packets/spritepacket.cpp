#include "spritepacket.h"
#include "../../async_handler.h"
#include "../../output.h"

OSpritePacket::OSpritePacket(std::string_view spriteName, unsigned int index)
{
	this->flags = DataPacketFlag::broadcastForMap | DataPacketFlag::saveForPlayer;
	uint16_t resourceId = AsyncHandler::GetResourceId("charset", spriteName);
	if (resourceId > 0x1FFF) {
		Output::Warning("OSpritePacket: CharSet resource ID {} for '{}' exceeds 13-bit limit", resourceId, spriteName);
		resourceId = 0;
	}
	this->packed = static_cast<uint16_t>((resourceId << 3) | (index & 0x7));
	this->slot = DataPacketSlot::sprite;
}