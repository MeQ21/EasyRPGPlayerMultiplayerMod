#include "actorinfopacket.h"
#include "../../async_handler.h"
#include <lcf/rpg/class.h>
#include <algorithm>
#include <cstring>

namespace {
	void CopyCString(char* dst, size_t dstSize, std::string_view src) {
		std::memset(dst, 0, dstSize);
		if (dstSize == 0) return;
		const size_t len = std::min(src.size(), dstSize - 1);
		if (len > 0) {
			std::memcpy(dst, src.data(), len);
		}
		dst[len] = '\0';
	}
}

OActorInfoPacket::OActorInfoPacket(Game_Actor* actor, int partyIndex)
{
	this->slot = static_cast<unsigned short>(DataPacketSlot::actorinfo0 + std::clamp(partyIndex, 0, ACTOR_SLOTS - 1));
	this->flags = DataPacketFlag::saveForPlayer | DataPacketFlag::broadcastForGame;

	this->actorId = actor->GetId();
	this->battlerAnimation = static_cast<uint16_t>(actor->GetBattleAnimationId());
	this->classId = static_cast<uint16_t>(actor->GetClass() ? actor->GetClass()->ID : 0);
	this->currentHp = actor->GetHp();
	this->currentSp = actor->GetSp();
	this->baseMaxHp = actor->GetBaseMaxHp();
	this->baseMaxSp = actor->GetBaseMaxSp();
	this->baseAtk = static_cast<uint16_t>(std::clamp(actor->GetBaseAtk(), 0, 65535));
	this->baseDef = static_cast<uint16_t>(std::clamp(actor->GetBaseDef(), 0, 65535));
	this->baseSpi = static_cast<uint16_t>(std::clamp(actor->GetBaseSpi(), 0, 65535));
	this->baseAgi = static_cast<uint16_t>(std::clamp(actor->GetBaseAgi(), 0, 65535));
	this->exp = actor->GetExp();
	this->level = static_cast<uint16_t>(std::clamp(actor->GetLevel(), 0, 65535));
	this->faceId = static_cast<uint8_t>(actor->GetFaceIndex());
	this->spriteId = static_cast<uint8_t>(actor->GetSpriteIndex());
	this->transparency = static_cast<uint8_t>(actor->GetSpriteTransparency());
	this->battleRow = static_cast<uint8_t>(actor->GetBattleRow());

	std::memset(this->stateIds, 0, sizeof(this->stateIds));
	const auto& states = actor->GetStates();
	uint8_t count = 0;
	for (size_t i = 0; i < states.size() && count < actor_max_synced_states; ++i) {
		if (states[i] > 0) {
			this->stateIds[count++] = static_cast<int16_t>(i + 1);
		}
	}
	this->statesCount = count;

	this->spriteResourceId = static_cast<uint16_t>(AsyncHandler::GetResourceId("charset", actor->GetSpriteName()));
	this->faceResourceId = static_cast<uint16_t>(AsyncHandler::GetResourceId("faceset", actor->GetFaceName()));
	CopyCString(title, actor_title_max_length, actor->GetTitle());
	CopyCString(name, actor_name_max_length, actor->GetName());
}
