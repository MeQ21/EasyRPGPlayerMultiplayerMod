#pragma once
#include "datapacket.h"
#include "../../game_actor.h"

#define actor_face_name_max_length (32)
#define actor_sprite_name_max_length (32)
#define actor_title_max_length (32)
#define actor_name_max_length (32)
#define actor_max_synced_states (8)

#pragma pack(push)
#pragma pack(1)
struct IActorInfoPacket : public IDataPacket
{
	int32_t actorId;
	uint16_t battlerAnimation;
	uint16_t classId;
	int32_t currentHp;
	int32_t currentSp;
	int32_t baseMaxHp;
	int32_t baseMaxSp;
	uint16_t baseAtk;
	uint16_t baseDef;
	uint16_t baseSpi;
	uint16_t baseAgi;
	int32_t exp;
	uint16_t level;
	uint8_t faceId;
	uint8_t spriteId;
	uint8_t transparency;
	uint8_t battleRow;
	uint8_t statesCount;
	int16_t stateIds[actor_max_synced_states];
	char title[actor_title_max_length];
	char spriteName[actor_sprite_name_max_length];
	char name[actor_name_max_length];
	char faceName[actor_face_name_max_length];
};

struct OActorInfoPacket : public ODataPacket
{
	int32_t actorId;
	uint16_t battlerAnimation;
	uint16_t classId;
	int32_t currentHp;
	int32_t currentSp;
	int32_t baseMaxHp;
	int32_t baseMaxSp;
	uint16_t baseAtk;
	uint16_t baseDef;
	uint16_t baseSpi;
	uint16_t baseAgi;
	int32_t exp;
	uint16_t level;
	uint8_t faceId;
	uint8_t spriteId;
	uint8_t transparency;
	uint8_t battleRow;
	uint8_t statesCount;
	int16_t stateIds[actor_max_synced_states];
	char title[actor_title_max_length];
	char spriteName[actor_sprite_name_max_length];
	char name[actor_name_max_length];
	char faceName[actor_face_name_max_length];

	OActorInfoPacket(Game_Actor* actor, int partyIndex);
};
#pragma pack(pop)
