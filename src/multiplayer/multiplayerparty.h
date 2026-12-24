#pragma once
#include <cstdint>
#include <memory>
#include <string>
#include <vector>
#include "packets/actorinfopacket.h"

class Game_Actor;

namespace MultiplayerParty {
	struct RemoteActorEntry {
		uint64_t ownerId = 0;
		int actorIndex = 0;
		std::unique_ptr<Game_Actor> actor;
	};

	void SetOwnPlayerId(uint64_t id);
	uint64_t GetOwnPlayerId();

	bool IsInParty();
	uint64_t GetLeaderId();
	const std::vector<uint64_t>& GetMemberIds();
	const std::vector<uint64_t>& GetPendingInviteIds();
	std::string GetPartyStateJson();
	bool IsPartyMember(uint64_t playerId);
	bool HasPartyMembersOnCurrentMap();

	void HandlePartySyncPacket(const unsigned char* data, int byteLength);
	void HandleActorInfoPacket(uint64_t ownerId, int actorIndex, const IActorInfoPacket& packet);
	void HandlePartyItemUsePacket(uint64_t senderId, const unsigned char* data, int byteLength);

	void SendLocalPartyActors(bool force = false);
	void SendPartyItemUse(uint64_t targetOwnerId, int actorIndex, int itemId, bool entireParty);

	std::vector<Game_Actor*> GetRemotePartyActors();
	std::vector<Game_Actor*> GetCombinedPartyActors();
	bool FindRemoteActor(const Game_Actor* actor, uint64_t& outOwnerId, int& outActorIndex);
	Game_Actor* GetRemoteActor(uint64_t ownerId, int actorIndex);
	std::vector<Game_Actor*> GetRemoteActorsForPlayer(uint64_t ownerId);

	void Update();
	void PruneNonPartyActors();
	void Reset();
}
