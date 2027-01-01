#pragma once
#include "npc_sync.h"
#include <unordered_map>
#include <unordered_set>
#include "multiplayercharacter.h"
#include "packets/npcsync/eventownershipreleasepacket.h"
#include "packets/npcsync/eventownershipreleaseallpacket.h"
#include "packets/npcsync/eventownershiprequestpacket.h"
#include "packets/npcsync/eventwalktowardspacket.h"
#include "packets/npcsync/eventwalkawaypacket.h"
#include "packets/npcsync/eventwalkrandompacket.h"
#include "packets/npcsync/eventpositionpacket.h"
#include "packets/npcsync/eventzchangepacket.h"
#include "packets/coverpacket.h"
#include <vector>
#include "connection.h"
#include "settings.h"
#include "game_event.h"
#include "game_map.h"
#include "game_player.h"
#include "main_data.h"
#include "sync_rules.h"

namespace NpcSync {

	std::unordered_set<uint16_t> registeredEvents;
	std::unordered_set<uint16_t> controlledEvents;
	std::unordered_map<uint16_t, int> currentMoveTypes;
	std::unordered_map<uint16_t, std::unordered_set<uint64_t>> eventsPlayersToMoveAwayFrom; 
	std::unordered_map<uint16_t, std::unordered_set<uint64_t>> eventsPlayersToMoveTowards;
	std::unordered_map<uint16_t, std::pair<int16_t, int16_t>> eventPositions;
	// Event layers per player: playerId -> (eventId -> layer)
	std::unordered_map<uint64_t, std::unordered_map<uint16_t, uint8_t>> eventLayers;
	std::unordered_map<uint16_t, uint8_t> clientSavedEventLayers;

	void update() 
	{
		if(Settings::npcSync == false && !controlledEvents.empty()) 
		{
			releaseAllEventControl();
		}
	}

	void registerEvent(uint16_t eventId) 
	{
		registeredEvents.insert(eventId);
		if (!isEventMovementBlacklisted(eventId)) {
			sendEventOwnershipRequest(eventId);
		}
	}
	void unregisterEvent(uint16_t eventId) 
	{
		registeredEvents.erase(eventId);
		controlledEvents.erase(eventId);
		currentMoveTypes.erase(eventId);
		sendEventOwnershipRelease(eventId);
	}
	bool isEventMovementControlledByThisClient(uint16_t eventId) 
	{
		return !isEventMovementBlacklisted(eventId) &&
			controlledEvents.find(eventId) != controlledEvents.end();
	}

	bool isEventMovementBlacklisted(uint16_t eventId)
	{
		return IsEventMovementBlacklisted(Game_Map::GetMapId(), eventId);
	}

	void refreshEventMovementBlacklist(const std::vector<uint16_t>& unblacklistedEventIds)
	{
		std::vector<uint16_t> toRelease;
		for (uint16_t eventId : registeredEvents) {
			if (isEventMovementBlacklisted(eventId)) {
				if (controlledEvents.find(eventId) != controlledEvents.end()) {
					toRelease.push_back(eventId);
				}
				eventPositions.erase(eventId);
				eventsPlayersToMoveAwayFrom.erase(eventId);
				eventsPlayersToMoveTowards.erase(eventId);
			}
		}
		for (uint16_t eventId : toRelease) {
			sendEventOwnershipRelease(eventId);
		}
		for (uint16_t eventId : unblacklistedEventIds) {
			if (registeredEvents.find(eventId) == registeredEvents.end() ||
				controlledEvents.find(eventId) != controlledEvents.end()) {
				continue;
			}
			const auto moveType = currentMoveTypes.find(eventId);
			if (moveType != currentMoveTypes.end() &&
				(moveType->second == lcf::rpg::EventPage::MoveType_random ||
				 moveType->second == lcf::rpg::EventPage::MoveType_toward ||
				 moveType->second == lcf::rpg::EventPage::MoveType_away)) {
				const int type = moveType->second;
				currentMoveTypes.erase(moveType);
				setEventMoveType(eventId, type);
			}
		}
	}

	void setEventMovementControl(uint16_t eventId, bool control) 
	{
		if (control) 
		{
			if (isEventMovementBlacklisted(eventId)) {
				sendEventOwnershipRelease(eventId);
				return;
			}
			controlledEvents.insert(eventId);
		} 
		else 
		{
			controlledEvents.erase(eventId);
		}
	}
	void releaseAllEventControl() 
	{
		sendEventOwnershipReleaseAll();
		controlledEvents.clear();
	}
	void requestAllEventControl() 
	{
		for (uint16_t eventId : registeredEvents) 
		{
			if (!isEventMovementBlacklisted(eventId)) {
				sendEventOwnershipRequest(eventId);
			}
		}
	}
	void clearAllEvents() 
	{
		registeredEvents.clear();
		controlledEvents.clear();
		eventPositions.clear();
		currentMoveTypes.clear();
		eventsPlayersToMoveAwayFrom.clear();
		eventsPlayersToMoveTowards.clear();
		eventLayers.clear();
		clientSavedEventLayers.clear();
	}

	void setEventMoveType(uint16_t eventId, int moveType) 
	{
		if (isEventMovementBlacklisted(eventId)) {
			currentMoveTypes[eventId] = moveType;
			if (controlledEvents.find(eventId) != controlledEvents.end()) {
				sendEventOwnershipRelease(eventId);
			}
			eventPositions.erase(eventId);
			eventsPlayersToMoveAwayFrom.erase(eventId);
			eventsPlayersToMoveTowards.erase(eventId);
			return;
		}
		auto it = currentMoveTypes.find(eventId);
		
		if (it != currentMoveTypes.end() && it->second == moveType)
			return;

		const int currentMoveType = it == currentMoveTypes.cend() ? -1 : it->second;

		bool wasShouldBeSynced = 
		currentMoveType == lcf::rpg::EventPage::MoveType_random ||
		currentMoveType == lcf::rpg::EventPage::MoveType_toward ||
		currentMoveType == lcf::rpg::EventPage::MoveType_away;

		bool becameShouldBeSynced = 
		moveType == lcf::rpg::EventPage::MoveType_random ||
		moveType == lcf::rpg::EventPage::MoveType_toward ||
		moveType == lcf::rpg::EventPage::MoveType_away;

		currentMoveTypes[eventId] = moveType;
		
		if(wasShouldBeSynced && !becameShouldBeSynced) 
		{
			sendEventOwnershipRelease(eventId);
		}
		else if(!wasShouldBeSynced && becameShouldBeSynced) 
		{
			sendEventOwnershipRequest(eventId);
		}

		if(!becameShouldBeSynced) 
		{
			eventPositions.erase(eventId);
		}

		switch(moveType) 
		{
			case lcf::rpg::EventPage::MoveType_random:
				sendPacketEventToMoveRandomly(eventId);
			break;
			case lcf::rpg::EventPage::MoveType_toward:
				sendPacketEventToMoveTowardsClientPlayer(eventId);
			break;
			case lcf::rpg::EventPage::MoveType_away:
				sendPacketEventToMoveAwayFromClientPlayer(eventId);
			break;
			default:
				//random move packet actually just removes towards/away intent
				sendPacketEventToMoveRandomly(eventId);
			break;
		}
	}

	std::shared_ptr<MultiplayerCharacter> closestPlayerMovementTargetExists(int x, int y, uint16_t eventId, bool& towardsOut, uint64_t& playerIdOut) 
	{
		if (isEventMovementBlacklisted(eventId)) {
			return nullptr;
		}
		std::shared_ptr<MultiplayerCharacter> closestPlayerWithMovementTarget = nullptr;
		float closestDistance = std::numeric_limits<float>::max();

		for (const auto& [playerId, player] : MultiplayerCharacter::characters) 
		{
			if (!player->IsConfirmed()) 
			{
				continue;
			}

			const int playerX = player->GetX();
			const int playerY = player->GetY();
			const int dx = playerX - x;
			const int dy = playerY - y;
			const float distance = std::sqrt(dx * dx + dy * dy);
			if(distance < closestDistance) 
			{
				if(eventsPlayersToMoveTowards[eventId].find(playerId) != eventsPlayersToMoveTowards[eventId].end()) 
				{
					closestPlayerWithMovementTarget = player;
					playerIdOut = playerId;
					towardsOut = true;
					closestDistance = distance;
				} 
				else if(eventsPlayersToMoveAwayFrom[eventId].find(playerId) != eventsPlayersToMoveAwayFrom[eventId].end()) 
				{
					closestPlayerWithMovementTarget = player;
					playerIdOut = playerId;
					towardsOut = false;
					closestDistance = distance;
				}
			}
		}
		return closestPlayerWithMovementTarget;
	}

	void handleEventOwnershipReleasePacket(uint16_t eventId) 
	{
		controlledEvents.erase(eventId);
	}
	void handleEventOwnershipPacket(uint16_t eventId) 
	{
		if (isEventMovementBlacklisted(eventId)) {
			sendEventOwnershipRelease(eventId);
			return;
		}
		controlledEvents.insert(eventId);
	}
	void handlePacketEventToMoveTowardsPlayer(uint16_t eventId, uint64_t playerId) 
	{
		if (isEventMovementBlacklisted(eventId)) return;
		eventsPlayersToMoveTowards[eventId].insert(playerId);
		eventsPlayersToMoveAwayFrom[eventId].erase(playerId);
	}
	void handlePacketEventToMoveAwayFromPlayer(uint16_t eventId, uint64_t playerId) 
	{
		if (isEventMovementBlacklisted(eventId)) return;
		eventsPlayersToMoveAwayFrom[eventId].insert(playerId);
		eventsPlayersToMoveTowards[eventId].erase(playerId);
	}
	void handlePacketEventToMoveRandomly(uint16_t eventId, uint64_t playerId) 
	{
		if (isEventMovementBlacklisted(eventId)) return;
		eventsPlayersToMoveAwayFrom[eventId].erase(playerId);
		eventsPlayersToMoveTowards[eventId].erase(playerId);
	}

	// Network helpers 
	void sendPacketEventToMoveTowardsClientPlayer(uint16_t eventId) 
	{
		OEventWalkTowardsPacket packet(eventId);
		sendMessage((unsigned char*)&packet, sizeof(packet));
	}
	void sendPacketEventToMoveAwayFromClientPlayer(uint16_t eventId) 
	{
		OEventWalkAwayPacket packet(eventId);
		sendMessage((unsigned char*)&packet, sizeof(packet));
	}
	void sendPacketEventToMoveRandomly(uint16_t eventId) 
	{
		OEventWalkRandomlyPacket packet(eventId);
		sendMessage((unsigned char*)&packet, sizeof(packet));
	}
	void sendEventOwnershipRequest(uint16_t eventId)
	{
		OEventOwnershipRequestPacket packet(eventId);
		sendMessage((unsigned char*)&packet, sizeof(packet));
	}
	void sendEventOwnershipRelease(uint16_t eventId)
	{
		OEventOwnershipReleasePacket packet(eventId);
		sendMessage((unsigned char*)&packet, sizeof(packet));
		controlledEvents.erase(eventId);
	}
	void sendEventOwnershipReleaseAll()
	{
		OEventOwnershipReleaseAllPacket packet;
		sendMessage((unsigned char*)&packet, sizeof(packet));
		controlledEvents.clear();
	}
	void sendEventPosition(uint16_t eventId, int x, int y)
	{
		OEventPositionPacket packet(eventId, static_cast<unsigned short>(x), static_cast<unsigned short>(y));
		sendMessage((unsigned char*)&packet, sizeof(packet));
	}
	
	void handlePacketEventMovement(uint16_t eventId, uint16_t x, uint16_t y) 
	{
		if (isEventMovementBlacklisted(eventId)) return;
		eventPositions[eventId] = std::make_pair(x, y);
	}

	void handleEventZChangePacket(uint64_t playerId, uint16_t eventId, uint8_t layer)
	{
		eventLayers[playerId][eventId] = layer;
	}

	void sendEventZChange(uint16_t eventId, uint8_t layer)
	{
		OEventZChangePacket packet(eventId, layer);
		sendMessage((unsigned char*)&packet, sizeof(packet));
		clientSavedEventLayers[eventId] = layer;
	}

	std::optional<uint8_t> getEventLayer(uint64_t playerId, uint16_t eventId)
	{
		auto playerIt = eventLayers.find(playerId);
		if(playerIt == eventLayers.end()) 
		{
			return std::nullopt;
		}
		auto eventIt = playerIt->second.find(eventId);
		if(eventIt == playerIt->second.end()) 
		{
			return std::nullopt;
		}
		return eventIt->second;
	}

	const std::unordered_map<uint16_t, uint8_t>& getEventLayersForPlayer(uint64_t playerId)
	{
		static const std::unordered_map<uint16_t, uint8_t> empty;
		auto it = eventLayers.find(playerId);
		if(it == eventLayers.end()) 
		{
			return empty;
		}
		return it->second;
	}

	void clearPlayerEventLayers(uint64_t playerId)
	{
		eventLayers.erase(playerId);
	}

	void updateOcclusion()
	{
		for (Game_Event& ev : Game_Map::GetEvents()) {
			ev.ResetOcclusion();
		}
		for (const auto& [playerId, mpChar] : MultiplayerCharacter::characters) {
			if (mpChar) {
				mpChar->ResetOcclusion();
			}
		}

		if (!Main_Data::game_player) {
			return;
		}

		const int playerLayer = Main_Data::game_player->GetLayer();

		for (const auto& [playerId, mpChar] : MultiplayerCharacter::characters) {
			if (!mpChar || !mpChar->IsConfirmed() || !mpChar->IsVisible()) {
				continue;
			}

			for (Game_Event& ev : Game_Map::GetEvents()) {
				if (!ev.IsVisible() || ev.GetId() <= 0) {
					continue;
				}

				const std::optional<uint8_t> remoteEventLayer = getEventLayer(playerId, static_cast<uint16_t>(ev.GetId()));
				if (!remoteEventLayer) {
					continue;
				}

				if (*remoteEventLayer == lcf::rpg::EventPage::Layers_below) {
					ev.OccludeBy(mpChar.get());
				} else if (*remoteEventLayer == lcf::rpg::EventPage::Layers_above) {
					mpChar->OccludeBy(&ev);
				}
			}
		}
	}

	// Tile indices (x + y * width) of the visible "above hero" events with a picture, rebuilt once per frame
	std::vector<int> coveringEventTiles;
	// Our last sent cover flag: -1 = nothing sent yet on this map
	int sentCover = -1;

	void updateCoverCache()
	{
		coveringEventTiles.clear();
		if (Game_Map::GetMapId() <= 0) {
			return;
		}
		const int width = Game_Map::GetTilesX();
		for (Game_Event& ev : Game_Map::GetEvents()) {
			if (ev.GetLayer() != lcf::rpg::EventPage::Layers_above || !ev.IsVisible()) {
				continue;
			}
			if (ev.GetSpriteName().empty() && ev.GetTileId() <= 0) {
				continue;
			}
			coveringEventTiles.push_back(ev.GetX() + ev.GetY() * width);
		}
	}

	bool isCoveredAt(int x, int y)
	{
		if (!Game_Map::IsValid(x, y)) {
			return false;
		}
		const int index = x + y * Game_Map::GetTilesX();
		for (int tile : coveringEventTiles) {
			if (tile == index) {
				return true;
			}
		}
		return Game_Map::IsStarTileAt(x, y);
	}

	void updateOwnCover()
	{
		if (!Main_Data::game_player || Game_Map::GetMapId() <= 0) {
			return;
		}
		const int covered = isCoveredAt(Main_Data::game_player->GetX(), Main_Data::game_player->GetY()) ? 1 : 0;
		if (covered != sentCover) {
			sentCover = covered;
			sendPacket(OCoverPacket(covered != 0));
		}
	}

	void resetOwnCover()
	{
		sentCover = -1;
	}

	bool getEventPosition(uint16_t eventId, uint16_t& outX, uint16_t& outY) 
	{
		auto it = eventPositions.find(eventId);
		if(it == eventPositions.cend()) 
		{
			return false;
		}
		outX = it->second.first;
		outY = it->second.second;
		return true;
	}

	bool hasSentZPacket(uint16_t eventId) 
	{
		return clientSavedEventLayers.find(eventId) != clientSavedEventLayers.cend();
	}

	void sendAllEventsLayers() 
	{
		for(auto[event, layer] : clientSavedEventLayers) 
		{
			sendEventZChange(event, layer);
		}
	}
}
