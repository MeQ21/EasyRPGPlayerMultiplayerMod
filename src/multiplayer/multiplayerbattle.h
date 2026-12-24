#pragma once
#include <cstdint>
#include <memory>
#include <vector>
#include "../game_party_base.h"
#include "../scene_battle.h"

class Game_Actor;
class Game_Battler;

namespace Game_BattleAlgorithm {
class AlgorithmBase;
}

class MultiplayerBattleParty final : public Game_Party_Base {
public:
	struct Entry {
		uint64_t ownerId = 0;
		int actorIndex = 0;
		Game_Actor* actor = nullptr;
		bool active = true;
	};

	void Clear();
	void AddEntry(uint64_t ownerId, int actorIndex, Game_Actor* actor);
	void DeactivateOwner(uint64_t ownerId);

	const std::vector<Entry>& GetEntries() const { return entries; }
	int FindActorIndex(const Game_Battler* battler) const;
	bool GetActorOwner(const Game_Battler* battler, uint64_t& outOwnerId, int& outActorIndex) const;
	Game_Actor* GetActorByOwner(uint64_t ownerId, int actorIndex) const;
	std::vector<Game_Actor*> GetActors() const;

	Game_Battler& operator[](const int index) override;
	int GetBattlerCount() const override;
	int GetVisibleBattlerCount() const override;

private:
	std::vector<Entry> entries;
};

namespace MultiplayerBattle {
	struct PendingJoin {
		uint32_t battleId = 0;
		uint64_t hostId = 0;
		std::vector<uint64_t> participants;
		BattleArgs args;
	};

	struct QueuedRemoteAction {
		uint64_t actorOwnerId = 0;
		uint8_t actorIndex = 0;
		bool isEnemy = false;
		uint8_t actionType = 0;
		int32_t skillId = 0;
		int32_t itemId = 0;
		uint8_t targetType = 0;
		int16_t targetIndex = -1;
		int32_t battleOrderAgi = 0;
		uint32_t rngSeed = 0;
	};

	bool IsActive();
	bool IsAwaitingStartAck();
	bool IsHost();
	uint32_t GetBattleId();
	uint64_t GetHostId();
	bool IsJoiningFromNetwork();
	void SetJoiningFromNetwork(bool joining);

	void InitiateBattle(const BattleArgs& args);
	void HandleBattleStartPacket(const unsigned char* data, int byteLength);
	void HandleBattleActionPacket(uint64_t senderId, const unsigned char* data, int byteLength);
	void HandleBattleLeavePacket(const unsigned char* data, int byteLength);
	void HandleBattleAtbPacket(uint64_t senderId, const unsigned char* data, int byteLength);
	void SendAtbSync(bool force = false);

	bool HasPendingJoin();
	PendingJoin TakePendingJoin();

	void StartSession(uint32_t battleId, uint64_t hostId, const std::vector<uint64_t>& participants);
	void EndSession(bool notifyServer, bool battleEnded = false);

	MultiplayerBattleParty* GetAllyParty();
	bool IsLocalActor(const Game_Battler* battler);
	bool ConsumePartyDirty();

	void SendBattlerAction(Game_Battler* battler, int32_t battleOrderAgi, uint32_t rngSeed);
	std::vector<QueuedRemoteAction> TakeRemoteActions();

	void SetBattlerRngSeed(const Game_Battler* battler, uint32_t seed);
	uint32_t ConsumeBattlerRngSeed(const Game_Battler* battler);
	void SetBattlerOrderAgi(const Game_Battler* battler, int32_t agi);
	bool GetBattlerOrderAgi(const Game_Battler* battler, int32_t& outAgi);

	std::shared_ptr<Game_BattleAlgorithm::AlgorithmBase> BuildAlgorithmFromAction(
		const QueuedRemoteAction& action,
		Game_Battler* source
	);

	bool AreAllRemoteActionsReady();
	void MarkLocalTurnSubmitted(bool submitted);
	bool IsLocalTurnSubmitted();
	void ResetTurnState();

	void Reset();
}
