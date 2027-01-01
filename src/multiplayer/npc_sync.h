#pragma once
#include <cstdint>
#include <utility>
#include <optional>
#include <unordered_map>
#include <vector>

class MultiplayerCharacter;
class Game_Event;

namespace NpcSync {
	// Registers an event with the NPC sync system. This should be called when an event is created or loaded.
	// Sends a request to the server to take control of the event's movement.
	void registerEvent(uint16_t eventId);
	// Unregisters an event from the NPC sync system. This should be called when an event is deleted or unloaded.
	// Sends a request to the server to release control of the event's movement.
	void unregisterEvent(uint16_t eventId);
	// Checks if the current client has control over the movement of the specified event.
	// Returns true if the current client controls the movement of the event, false otherwise.
	bool isEventMovementControlledByThisClient(uint16_t eventId);
	bool isEventMovementBlacklisted(uint16_t eventId);
	void refreshEventMovementBlacklist(const std::vector<uint16_t>& unblacklistedEventIds);
	// Sets whether the current client should control the movement of the specified event.
	void setEventMovementControl(uint16_t eventId, bool control);
	// Releases control of all events owned by the current client.
	// This should be called when client opens a menu. Dissconect/Map change control is handled by the server.
	void releaseAllEventControl();
	// Request control for all registered events.
	// This should be called when client closes a menu.
	// This sends requests for each registered event.
	// Server will allocate control equally among all clients that request control for the same event.
	void requestAllEventControl();
	// Clear all registered events and controlled events. This should be called when the client disconnects or changes maps.
	void clearAllEvents();

	bool getEventPosition(uint16_t eventId, uint16_t& outX, uint16_t& outY);

	// Cover: is something drawn over a character standing on tile (x, y) in this game?
	// True for a visible "above hero" event with a picture, or a star tile. Used to draw other
	// players like their own game draws them (bridges). The event list is built by updateCoverCache.
	void updateCoverCache();
	bool isCoveredAt(int x, int y);
	// Sends our own cover flag when it changes (and once after a map change)
	void updateOwnCover();
	void resetOwnCover();
	
	void update();

	std::shared_ptr<MultiplayerCharacter> closestPlayerMovementTargetExists(int x, int y, uint16_t eventId, bool& towardsOut, uint64_t& playerIdOut);

	void setEventMoveType(uint16_t eventId, int moveType);

	// Network helpers 
	void sendPacketEventToMoveTowardsClientPlayer(uint16_t eventId);
	void sendPacketEventToMoveAwayFromClientPlayer(uint16_t eventId);
	void sendPacketEventToMoveRandomly(uint16_t eventId);
	void sendEventOwnershipRequest(uint16_t eventId);
	void sendEventOwnershipRelease(uint16_t eventId);
	void sendEventOwnershipReleaseAll();
	void sendEventPosition(uint16_t eventId, int x, int y);
	void handleEventOwnershipReleasePacket(uint16_t eventId);
	void handleEventOwnershipPacket(uint16_t eventId);
	void handlePacketEventToMoveTowardsPlayer(uint16_t eventId, uint64_t playerId);
	void handlePacketEventToMoveAwayFromPlayer(uint16_t eventId, uint64_t playerId);
	void handlePacketEventToMoveRandomly(uint16_t eventId, uint64_t playerId);
	void handlePacketEventMovement(uint16_t eventId, uint16_t x, uint16_t y);

	// Stores the layer of an event sent by a player. Called when receiving an event layer change packet.
	void handleEventZChangePacket(uint64_t playerId, uint16_t eventId, uint8_t layer);
	// Sends the layer change notification for an event to the map.
	void sendEventZChange(uint16_t eventId, uint8_t layer);
	// Returns the layer of an event for a specific player, or std::nullopt if unknown.
	std::optional<uint8_t> getEventLayer(uint64_t playerId, uint16_t eventId);
	// Returns all event layers for a specific player (eventId -> layer).
	const std::unordered_map<uint16_t, uint8_t>& getEventLayersForPlayer(uint64_t playerId);
	// Removes stored event layers for a player (e.g. when they leave the map).
	void clearPlayerEventLayers(uint64_t playerId);
	// Updates per-frame sprite occlusion between Game_Events and MultiplayerCharacters.
	void updateOcclusion();

	bool hasSentZPacket(uint16_t eventId);

	void sendAllEventsLayers();
}
