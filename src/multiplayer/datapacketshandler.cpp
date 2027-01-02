#include <cstring>
#include <string>
#include "output.h"
#include "multiplayercharacter.h"
#include "datapacketshandler.h"
#include "sync_rules.h"
#include "game_map.h"
#include "game_event.h"
#include "game_player.h"
#include "main_data.h"
#include "packets/datapacket.h"
#include "packets/positionpacket.h"
#include "packets/movespeedpacket.h"
#include "packets/facingpacket.h"
#include "packets/spritepacket.h"
#include "packets/jumppacket.h"
#include "packets/playerpushpacket.h"
#include "packets/soundpacket.h"
#include "packets/spritebitmappacket.h"
#include "packets/customframespacket.h"
#include "packets/typingpacket.h"
#include "packets/chatmsgpacket.h"
#include "packets/hidespritepacket.h"
#include "packets/transparencypacket.h"
#include "packets/coverpacket.h"
#include "packets/flashpacket.h"
#include "packets/systempacket.h"
#include "packets/actorinfopacket.h"
#include "packets/nametagpacket.h"
#include "packets/battleanimpacket.h"
#include "packets/connectionnotification.h"
#include "packets/npcsync/eventownershipreleasepacket.h"
#include "packets/npcsync/eventwalktowardspacket.h"
#include "packets/npcsync/eventwalkawaypacket.h"
#include "packets/npcsync/eventwalkrandompacket.h"
#include "packets/npcsync/eventownershippacket.h"
#include "packets/npcsync/eventpositionpacket.h"
#include "packets/npcsync/eventzchangepacket.h"
#include "settings.h"
#include "multiplayerstate.h"
#include "multiplayerparty.h"
#include "multiplayerbattle.h"
#include "npc_sync.h"
#include "nametagscache.h"
#include "chat_integrated.h"
#ifdef __EMSCRIPTEN__
#include <emscripten.h>
#endif

void ShowSystemMessage(const std::string& message)
{
	#ifdef __EMSCRIPTEN__
	EM_ASM({
		window.parent.EasyRPGMultiplayer.showSystemMessage(UTF8ToString($0));
	}, message.c_str());
	#else
	Chat_Integrated::showInfo(message);
	#endif
}

void ShowConnectionInfo(uint64_t accountId, bool joined)
{
	if (!Settings::joinMessages || accountId == 0) {
		return;
	}

	const std::string verb = joined ? "joined" : "left";
	std::string cachedName;
	if (findStoredUserNametag(accountId, cachedName) && !cachedName.empty()) {
		ShowSystemMessage(cachedName + " " + verb + ".");
		return;
	}

	#ifdef __EMSCRIPTEN__
	const std::string accountIdString = std::to_string(accountId);
	EM_ASM({
		(async (accountId, verb) => {
			try {
				const user = await window.parent.EasyRPGMultiplayer.getUsernameById(accountId);
				if (!user || !user.username || !user.id)
					return;
				window.easyrpgPlayer.setUserNametagById(accountId, user.username);
				window.parent.EasyRPGMultiplayer.showSystemMessage(
					`${user.username} ${verb}.`
				);
			} catch (error) {
				console.error("Failed to load username:", error);
			}
		})(UTF8ToString($0), UTF8ToString($1));
	}, accountIdString.c_str(), verb.c_str());
	#endif
}

void HandleDataPacket(unsigned char* packetData, int byteLength) 
{
	if(sizeof(IDataPacket) > byteLength)
	{
		Output::Debug("[Multiplayer] Rejected packet due to size mismatch");
		return;
	}
	IDataPacket packetHeader;
	memcpy(&packetHeader, packetData, sizeof(IDataPacket));
	// The server stamps every packet with the room the receiver was in when it
	// was sent. Packets for the room we just left can still arrive after we
	// changed rooms: drop them. Personal, game and server data is not tied to a room.
	// (scope is a value of DataPacketScope, not a set of bit flags)
	const bool roomIndependent =
		packetHeader.scope == DataPacketScope::personal ||
		packetHeader.scope == DataPacketScope::game ||
		packetHeader.scope == DataPacketScope::server ||
		packetHeader.scope == DataPacketScope::direct;
	if(!roomIndependent && packetHeader.mapId != getCurrentMapId())
	{
		Output::Debug("[Multiplayer] Rejected map scope packet due to map id mismatch");
		return;
	}
	if(packetHeader.slot >= DataPacketSlot::lastSlot) 
	{
		Output::Debug("[Multiplayer] Received data with unknown slot {} with owner id {}", packetHeader.slot, packetHeader.ownerId);
	}
	std::shared_ptr<MultiplayerCharacter> dataOwnerCharacter = MultiplayerCharacter::GetPlayer(packetHeader.ownerId);
	// Room data from a player proves they are in this room (see MultiplayerCharacter::Confirm)
	if(dataOwnerCharacter.get() && packetHeader.scope == DataPacketScope::map)
	{
		dataOwnerCharacter->Confirm();
	}
	switch (packetHeader.slot)
	{
	case DataPacketSlot::position:
		if(dataOwnerCharacter.get()) 
		{
			if(sizeof(IPositionPacket) != byteLength)
				return;
			IPositionPacket pos;
			memcpy(&pos, packetData, sizeof(IPositionPacket));
			dataOwnerCharacter->MultiplayerMove(pos);
		}
	break;
	case DataPacketSlot::movespeed:
	if(dataOwnerCharacter.get()) 
	{
		if(sizeof(IMoveSpeedPacket) != byteLength)
			return;
		IMoveSpeedPacket speed;
		memcpy(&speed, packetData, sizeof(IMoveSpeedPacket));
		dataOwnerCharacter->SetMoveSpeed(speed.speed);
	}
	break;
	case DataPacketSlot::facing:
	if(dataOwnerCharacter.get()) 
	{
		if(sizeof(IFacingPacket) != byteLength)
			return;
		IFacingPacket facing;
		memcpy(&facing, packetData, sizeof(IFacingPacket));
		dataOwnerCharacter->SetFacing(facing.facing);
	}
	break;
	case DataPacketSlot::sprite:
	if(dataOwnerCharacter.get()) 
	{
		if(sizeof(ISpritePacket) != byteLength)
			return;
		ISpritePacket sprite;
		memcpy(&sprite, packetData, sizeof(ISpritePacket));
		const uint32_t packedValue =
			static_cast<uint32_t>(sprite.packed[0]) |
			(static_cast<uint32_t>(sprite.packed[1]) << 8) |
			(static_cast<uint32_t>(sprite.packed[2]) << 16);
		const uint32_t resourceId = packedValue >> 3;
		const unsigned int index = packedValue & 0x7;
		const std::string sheetName = AsyncHandler::GetResourceName("charset", resourceId);
		dataOwnerCharacter->SetSpriteGraphic(sheetName, index);
	}
	break;
	case DataPacketSlot::customframes:
	if(dataOwnerCharacter.get())
	{
		std::string sheet;
		std::vector<CustomFrame> frames;
		bool directional = false;
		// Wrong size or unusable frames: ignore the whole packet
		if(!ParseCustomFramesPacket(packetData, byteLength, sheet, frames, directional))
			return;
		if(frames.empty())
			dataOwnerCharacter->ClearCustomFrames();
		else
			dataOwnerCharacter->SetCustomFrames(sheet, frames, directional);
	}
	break;
	case DataPacketSlot::typing:
	if(dataOwnerCharacter.get())
	{
		if(sizeof(ITypingPacket) != byteLength)
			return;
		ITypingPacket typing;
		memcpy(&typing, packetData, sizeof(ITypingPacket));
		if(Settings::typingStatusAnimation)
			dataOwnerCharacter->SetTyping(typing.state != 0);
	}
	break;
	case DataPacketSlot::sound:
	if(dataOwnerCharacter.get()) 
	{
		if(sizeof(ISoundPacket) != byteLength)
			return;
		ISoundPacket soundPacket;
		memcpy(&soundPacket, packetData, sizeof(ISoundPacket));
		lcf::rpg::Sound sound;
		sound.name = AsyncHandler::GetResourceName("sound", soundPacket.soundId);
		sound.volume = soundPacket.volume;
		sound.tempo = soundPacket.tempo;
		sound.balance = soundPacket.balance;
		dataOwnerCharacter->PlaySound(sound);
	}
	break;
	case DataPacketSlot::jump:
	if(dataOwnerCharacter.get()) 
	{
		if(sizeof(IJumpPacket) != byteLength)
			return;
		IJumpPacket jump;
		memcpy(&jump, packetData, sizeof(IJumpPacket));
		unsigned int x;
		unsigned int y;
		unsigned int covered;
		unpackIJumpPacket(x, y, covered, jump);
		dataOwnerCharacter->Jump(x, y);
		dataOwnerCharacter->SetCovered(covered != 0);
	}
	break;
	case DataPacketSlot::playerpushrequest:
		if (sizeof(IPlayerPushRequestPacket) != byteLength
				|| !Settings::playerCollision
				|| packetHeader.ownerId == MultiplayerParty::GetOwnPlayerId()
				|| packetHeader.ownerId == 0
				|| !Main_Data::game_player
				|| !Main_Data::game_player->CanBeMultiplayerPushed()
				|| !dataOwnerCharacter || !dataOwnerCharacter->IsConfirmed()) {
			return;
		}
		{
			IPlayerPushRequestPacket request;
			memcpy(&request, packetData, sizeof(request));
			if (request.targetId != MultiplayerParty::GetOwnPlayerId()
					|| request.direction > Game_Character::Left) {
				return;
			}

			const int expected_x = Game_Map::RoundX(
				dataOwnerCharacter->GetX() + Game_Character::GetDxFromDirection(request.direction));
			const int expected_y = Game_Map::RoundY(
				dataOwnerCharacter->GetY() + Game_Character::GetDyFromDirection(request.direction));
			if (expected_x != Game_Map::RoundX(Main_Data::game_player->GetX())
					|| expected_y != Game_Map::RoundY(Main_Data::game_player->GetY())) {
				return;
			}

			Main_Data::game_player->Jump(
				Game_Map::RoundX(Main_Data::game_player->GetX()
					+ Game_Character::GetDxFromDirection(request.direction)),
				Game_Map::RoundY(Main_Data::game_player->GetY()
					+ Game_Character::GetDyFromDirection(request.direction)));
		}
		break;

	case DataPacketSlot::hidesprite:
	if(dataOwnerCharacter.get()) 
	{
		if(sizeof(IHideSpritePacket) != byteLength)
			return;
		IHideSpritePacket hide;
		memcpy(&hide, packetData, sizeof(IHideSpritePacket));
		dataOwnerCharacter->SetSpriteHidden(hide.hide);
	}
	break;

	case DataPacketSlot::transparency:
	if(dataOwnerCharacter.get()) 
	{
		if(sizeof(ITransparencyPacket) != byteLength)
			return;
		ITransparencyPacket transparency;
		memcpy(&transparency, packetData, sizeof(ITransparencyPacket));
		dataOwnerCharacter->SetTransparency(transparency.transparency);
	}
	break;

	case DataPacketSlot::cover:
	//Position packet will handle cover instead
	//if(dataOwnerCharacter.get())
	//{
	//	if(sizeof(ICoverPacket) != byteLength)
	//		return;
	//	ICoverPacket cover;
	//	memcpy(&cover, packetData, sizeof(ICoverPacket));
	//	dataOwnerCharacter->SetCovered(cover.covered != 0);
	//}
	break;

	case DataPacketSlot::system:
	if(dataOwnerCharacter.get()) 
	{
		if(sizeof(ISystemPacket) != byteLength)
			return;
		ISystemPacket system;
		memcpy(&system, packetData, sizeof(ISystemPacket));
		dataOwnerCharacter->SetSystem(AsyncHandler::GetResourceName("system", system.systemId));
	}
	break;

	case DataPacketSlot::pflash:
	if(dataOwnerCharacter.get()) 
	{
		if(sizeof(IFlashPacket) != byteLength)
			return;
		IFlashPacket flash;
		memcpy(&flash, packetData, sizeof(IFlashPacket));
		dataOwnerCharacter->SetFlash(flash.r, flash.g, flash.b, flash.power, flash.frames);
	}
	break;

	case DataPacketSlot::pbattleanim:
	if(dataOwnerCharacter.get())
	{
		if(sizeof(IBattleAnimPacket) != byteLength)
			return;
		IBattleAnimPacket battleAnim;
		memcpy(&battleAnim, packetData, sizeof(IBattleAnimPacket));
		dataOwnerCharacter->ShowBattleAnimation(battleAnim.animationId, battleAnim.global != 0, battleAnim.startFrame);
	}
	break;

	case DataPacketSlot::nametag: 
	if(dataOwnerCharacter.get()) 
	{
		if(sizeof(INametagPacket) != byteLength)
			return;
		std::string cachedName;
		if(findStoredUserNametag(packetHeader.ownerId, cachedName)) 
		{
			dataOwnerCharacter->SetNametag(cachedName);
		}
		else 
		{
			INametagPacket nametag;
			memcpy(&nametag, packetData, sizeof(INametagPacket));
			nametag.nametag[max_nametag_byte_length - 1] = 0;
			size_t len = strnlen(nametag.nametag, max_nametag_byte_length);
			for(size_t i = 0; i < len; i++) 
			{
				char c = nametag.nametag[i];
				if(c == 0) break;
				if(
					(c < 'a' || c > 'z') &&
					(c < 'A' || c > 'Z') &&
					(c < '0' || c > '9') &&
					c != '_' &&
					c != '-'
				) nametag.nametag[i] = '-';
			}
			std::string name(nametag.nametag, len);
			dataOwnerCharacter->SetNametag(name);
			if (packetHeader.ownerId != 0) {
				storeUserNametag(packetHeader.ownerId, name);
			}
		}
	}
	break;

	case DataPacketSlot::connectionnotification:
	{
		if(sizeof(IConnectionNotificationPacket) != byteLength) 
		{
			return;
		}
		ShowConnectionInfo(packetHeader.ownerId, true);
	}
	break;
	case DataPacketSlot::variablesync:
	{
		if (byteLength != static_cast<int>(sizeof(IDataPacket) + sizeof(uint16_t) + sizeof(int32_t))) {
			return;
		}
		uint16_t id = 0;
		int32_t value = 0;
		const unsigned char* payload = packetData + sizeof(IDataPacket);
		memcpy(&id, payload, sizeof(id));
		memcpy(&value, payload + sizeof(id), sizeof(value));
		ApplyVariableSync(id, value);
	}
	break;
	case DataPacketSlot::switchsync:
	{
		if (byteLength != static_cast<int>(sizeof(IDataPacket) + sizeof(uint16_t) + sizeof(uint8_t))) {
			return;
		}
		uint16_t id = 0;
		uint8_t value = 0;
		const unsigned char* payload = packetData + sizeof(IDataPacket);
		memcpy(&id, payload, sizeof(id));
		memcpy(&value, payload + sizeof(id), sizeof(value));
		if (value <= 1) {
			ApplySwitchSync(id, value != 0);
		}
	}
	break;
	case DataPacketSlot::eventpagesync:
	{
		if (packetHeader.scope != DataPacketScope::map ||
			byteLength != static_cast<int>(sizeof(IDataPacket) + sizeof(uint16_t) * 2)) {
			return;
		}
		uint16_t eventId = 0;
		uint16_t page = 0;
		const unsigned char* payload = packetData + sizeof(IDataPacket);
		memcpy(&eventId, payload, sizeof(eventId));
		memcpy(&page, payload + sizeof(eventId), sizeof(page));
		if (packetHeader.ownerId != 0 &&
			packetHeader.ownerId == MultiplayerParty::GetOwnPlayerId()) {
			break;
		}
		ApplyEventPageSync(eventId, page);
	}
	break;
	case DataPacketSlot::syncrulesupdate:
	{
		if (packetHeader.scope != DataPacketScope::game || packetHeader.ownerId != 0 ||
			byteLength <= static_cast<int>(sizeof(IDataPacket)) ||
			byteLength > static_cast<int>(sizeof(IDataPacket) + 1024)) {
			return;
		}
		const std::string update(
			reinterpret_cast<const char*>(packetData + sizeof(IDataPacket)),
			byteLength - sizeof(IDataPacket)
		);
		#ifdef __EMSCRIPTEN__
		EM_ASM({
			window.parent.EasyRPGMultiplayer.receiveSyncRulesUpdate(UTF8ToString($0));
		}, update.c_str());
		#endif
	}
	break;
	case DataPacketSlot::chatmsg:
	{
		// The message part is sent only as long as the text
		constexpr int minChatBytes = sizeof(IDataPacket) + max_nametag_byte_length;
		if(byteLength < minChatBytes || byteLength > static_cast<int>(sizeof(IChatMsgPacket)))
			return;
		IChatMsgPacket msg;
		memset(&msg, 0, sizeof(IChatMsgPacket));
		memcpy(&msg, packetData, byteLength);
		msg.nametag[max_nametag_byte_length - 1] = 0;
		msg.message[max_chat_message_length - 1] = 0;
		if(msg.ownerId == 0) 
		{
			#ifdef __EMSCRIPTEN__
			std::string systemMessage = std::string(msg.message);
			EM_ASM({
				window.parent.EasyRPGMultiplayer.showSystemMessage(UTF8ToString($0));
			}, systemMessage.c_str());
			#endif
			return;
		}
		if(isPlayerMuted(msg.ownerId))
		{
			return;
		}
		bool isGlobal = msg.scope == DataPacketScope::game;
		bool isPersonal = msg.scope == DataPacketScope::personal;
		std::string author = dataOwnerCharacter.get() ? dataOwnerCharacter->GetNametag() : std::string(msg.nametag);
		// The message replaces the typing bubble
		if(dataOwnerCharacter.get())
		{
			dataOwnerCharacter->ClearTyping();
		}
		if(dataOwnerCharacter.get() && Settings::chatBubbles) 
		{
			dataOwnerCharacter->CreateMessageBubble(std::string(msg.message));
		}
		#ifdef __EMSCRIPTEN__
		// Browser: the web chat is the single source of chat state. In integrated
		// mode it mirrors what it displays into the in-game chat.
		// The author id is passed as a string: account ids are full uint64 and
		// would lose precision as a JS number.
		const std::string authorIdString = std::to_string(msg.ownerId);
		EM_ASM({
			window.parent.EasyRPGMultiplayer.receiveMessage({
				author: UTF8ToString($0),
				message: UTF8ToString($1),
				isGlobal: $2,
				isPersonal: $3,
				mapId: $4,
				authorId: UTF8ToString($5)
			});
		}, author.c_str(), msg.message, isGlobal, isPersonal, msg.mapId, authorIdString.c_str());
		#else
		// Standalone: no web chat, the integrated chat displays messages itself
		if(Chat_Integrated::IsEnabled())
		{
			Chat_Integrated::gotMessage(author, "", std::string(msg.message), isPersonal ? "P" : isGlobal ? "G" : "L");
		}
		#endif
	}
	break;
	case DataPacketSlot::eventownership:
	{
		if(sizeof(IEventOwnershipPacket) != byteLength)
			return;
		IEventOwnershipPacket ownership;
		memcpy(&ownership, packetData, sizeof(IEventOwnershipPacket));
		NpcSync::handleEventOwnershipPacket(ownership.eventId);
	}
	break;
	case DataPacketSlot::eventownershiprelease:
	{
		if(sizeof(IEventOwnershipPacket) != byteLength)
			return;
		IEventOwnershipPacket ownership;
		memcpy(&ownership, packetData, sizeof(IEventOwnershipPacket));
		NpcSync::handleEventOwnershipReleasePacket(ownership.eventId);
	}
	break;
	case DataPacketSlot::eventwalkaway:
	{
		if(sizeof(IEventWalkAwayPacket) != byteLength)
			return;
		IEventWalkAwayPacket walkaway;
		memcpy(&walkaway, packetData, sizeof(IEventWalkAwayPacket));
		NpcSync::handlePacketEventToMoveAwayFromPlayer(walkaway.eventId, packetHeader.ownerId);
	}
	break;
	case DataPacketSlot::eventwalktowards:
	{
		if(sizeof(IEventWalkTowardsPacket) != byteLength)
			return;
		IEventWalkTowardsPacket walktowards;
		memcpy(&walktowards, packetData, sizeof(IEventWalkTowardsPacket));
		NpcSync::handlePacketEventToMoveTowardsPlayer(walktowards.eventId, packetHeader.ownerId);
	}
	break;
	case DataPacketSlot::eventwalkrandom:
	{
		if(sizeof(IEventWalkRandomlyPacket) != byteLength)
			return;
		IEventWalkRandomlyPacket walkrandom;
		memcpy(&walkrandom, packetData, sizeof(IEventWalkRandomlyPacket));
		NpcSync::handlePacketEventToMoveRandomly(walkrandom.eventId, packetHeader.ownerId);
	}
	break;
	case DataPacketSlot::eventwalk:
	{
		if(sizeof(IEventPositionPacket) != byteLength)
			return;
		IEventPositionPacket pos;
		memcpy(&pos, packetData, sizeof(IEventPositionPacket));
		unsigned int eid, x, y;
		unpackIEventPositionPacket(eid, x, y, pos);
		NpcSync::handlePacketEventMovement(eid, x, y);
	}
	break;
	case DataPacketSlot::eventzchange:
	{
		if(sizeof(IEventZChangePacket) != byteLength)
			return;
		IEventZChangePacket zchange;
		memcpy(&zchange, packetData, sizeof(IEventZChangePacket));
		NpcSync::handleEventZChangePacket(packetHeader.ownerId, zchange.eventId, zchange.layer);
	}
	break;
	case DataPacketSlot::partysync:
	{
		if (packetHeader.ownerId != 0) {
			return;
		}
		MultiplayerParty::HandlePartySyncPacket(packetData, byteLength);
	}
	break;
	case DataPacketSlot::partyitemuse:
	{
		MultiplayerParty::HandlePartyItemUsePacket(packetHeader.ownerId, packetData, byteLength);
	}
	break;
	case DataPacketSlot::mpbattlestart:
	{
		MultiplayerBattle::HandleBattleStartPacket(packetData, byteLength);
	}
	break;
	case DataPacketSlot::battleaction:
	{
		MultiplayerBattle::HandleBattleActionPacket(packetHeader.ownerId, packetData, byteLength);
	}
	break;
	case DataPacketSlot::battleleave:
	{
		if (packetHeader.ownerId != 0) {
			return;
		}
		MultiplayerBattle::HandleBattleLeavePacket(packetData, byteLength);
	}
	break;
	case DataPacketSlot::battleatb:
	{
		MultiplayerBattle::HandleBattleAtbPacket(packetHeader.ownerId, packetData, byteLength);
	}
	break;
	default:
		if(packetHeader.slot >= DataPacketSlot::actorinfo0 && packetHeader.slot <= DataPacketSlot::actorinfoLast)
		{
			int actorIndex = packetHeader.slot - DataPacketSlot::actorinfo0;
			if(sizeof(IActorInfoPacket) != byteLength)
				return;
			IActorInfoPacket actorInfo;
			memcpy(&actorInfo, packetData, sizeof(IActorInfoPacket));
			MultiplayerParty::HandleActorInfoPacket(packetHeader.ownerId, actorIndex, actorInfo);
		}
		break;
	}
}