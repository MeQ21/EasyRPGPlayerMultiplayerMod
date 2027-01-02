#pragma once
#include "basepacket.h"
#include <cstdint>
#pragma pack(push)
#pragma pack(1)
struct DataPacketFlag
{
	enum Flag {
	broadcastForMap = 1 << 0,//1
	broadcastForGame = 1 << 1,//2
	saveForPlayer = 1 << 3,//8
	saveForMap = 1 << 4,//16
	saveForGame = 1 << 5//32
	// 1 << 2 and 1 << 6 sent to every game: only the server itself does that
	};
};

#define PIC_SLOTS 16
#define VAR_SLOTS 128
#define SWITCH_SLOTS 128
#define EVENT_SLOTS 128
#define ACTOR_SLOTS 8

#define SlotsRange(name, range) name##0, name##Last = name##0 + range - 1

struct DataPacketScope 
{
	enum Scope 
	{
		responce,
		personal,
		map,
		game,
		server,
		direct,
	};
};

struct DataPacketSlot
{
	enum Slot {
		//+ implemented
		//~ implemented with bugs
		//- not implemented
		//? needs testing
		position,//+
		facing,//+
		movespeed,//+
		sprite,//+
		hidesprite,//~
		sound,//+
		pflash,//+ player flash, continious by default
		mflash,//- flash screen for current map
		mtint,//- tint screen for current map
		weather,//-
		jump,//+
		chatmsg,//+
		nametag,//+
		system,//+
		spritebitmap,//-
		transparency,//?
		active,//-
		battlestart,//-
		connectionnotification,
		eventwalk,//Send new event position.
		eventwalkaway,//Send event intent to walk away from player.
		eventwalktowards,//Send event intent to walk towards player.
		eventwalkrandom,//Send event intent to walk randomly.
		eventsprite,//Send new event sprite.
		eventownershiprequest,//Send request to server to own an event.
		eventownership,//Send notification to client that they now own an event.
		eventownershiprelease, //Send notification to client that client no longer owns an event, or request to release ownership.
		eventownershipreleaseall, //Send notification to client that client no longer owns any events, or request to release all ownerships.
		visibilitymask,
		eventzchange, //Broadcast that an event crossed the below/above layer boundary (either way) at least once.
		cover, //Whether something is drawn over the player where they stand, in their game (1 byte).
		pbattleanim, //Battle animation played above the player character.
		customframes, //Ordered frames cut out of a sheet, drawn instead of the normal sprite (variable length).
		typing, //Whether the player is typing a chat message, one byte (never stored).
		SlotsRange(actorinfo, ACTOR_SLOTS),
		partysync,
		partyitemuse,
		mpbattlestart,
		battleaction,
		battleleave,
		battleatb,
		variablesync,
		switchsync,
		eventpagesync,
		syncrulesupdate,
		playerpushrequest,
		lastSlot //
	};
};

struct IDataPacket : IncomingPacket
{
	unsigned char scope;
	uint64_t ownerId;
	unsigned int mapId;
	unsigned short slot;
};


struct ODataPacket : OutgoingPacket
{
	unsigned char flags;
	unsigned short slot;
	ODataPacket();
};

#pragma pack(pop)