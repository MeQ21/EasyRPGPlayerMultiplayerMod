#include "multiplayerbattle.h"
#include <algorithm>
#include <cstring>
#include <map>
#include <lcf/reader_util.h>
#include "connection.h"
#include "multiplayerparty.h"
#include "packets/datapacket.h"
#include "../game_actor.h"
#include "../game_battle.h"
#include "../game_battlealgorithm.h"
#include "../game_enemy.h"
#include "../game_enemyparty.h"
#include "../game_party.h"
#include "../main_data.h"
#include "../output.h"

namespace {
	constexpr size_t BATTLE_START_HEADER_BYTES = 4 + 8 + 4 + 4 + 1 + 1 + 1 + 1 + 64 + 1; // 89
	constexpr size_t BATTLE_ACTION_BYTES = 34;
	constexpr size_t BATTLE_LEAVE_BYTES = 21;
	constexpr size_t BATTLE_ATB_HEADER_BYTES = 6; // battleId(4) + enemyCount(1) + allyCount(1)

	enum class TargetType : uint8_t {
		None = 0,
		Enemy = 1,
		AllEnemies = 2,
		Ally = 3,
		AllAllies = 4,
	};

	enum BattleLeaveReason : uint8_t {
		ReasonFinished = 0,
		ReasonDisconnected = 1,
		ReasonHostChanged = 2,
		ReasonBattleEnded = 3,
	};

	bool active = false;
	bool awaitingStartAck = false;
	bool joiningFromNetwork = false;
	uint32_t currentBattleId = 0;
	uint64_t currentHostId = 0;
	std::vector<uint64_t> activeParticipants;
	MultiplayerBattleParty allyParty;

	bool hasPendingJoin = false;
	MultiplayerBattle::PendingJoin pendingJoin;

	std::vector<MultiplayerBattle::QueuedRemoteAction> remoteActionQueue;
	std::map<const Game_Battler*, uint32_t> rngSeeds;
	std::map<const Game_Battler*, int32_t> orderAgis;
	bool localTurnSubmitted = false;
	bool partyDirty = false;
	int atbSyncCounter = 0;

	uint16_t ReadUint16LE(const unsigned char* data) {
		return static_cast<uint16_t>(data[0] | (static_cast<uint16_t>(data[1]) << 8));
	}

	int16_t ReadInt16LE(const unsigned char* data) {
		return static_cast<int16_t>(ReadUint16LE(data));
	}

	uint32_t ReadUint32LE(const unsigned char* data) {
		return static_cast<uint32_t>(data[0])
			| (static_cast<uint32_t>(data[1]) << 8)
			| (static_cast<uint32_t>(data[2]) << 16)
			| (static_cast<uint32_t>(data[3]) << 24);
	}

	int32_t ReadInt32LE(const unsigned char* data) {
		return static_cast<int32_t>(ReadUint32LE(data));
	}

	uint64_t ReadUint64LE(const unsigned char* data) {
		uint64_t value = 0;
		for (int i = 0; i < 8; ++i) {
			value |= static_cast<uint64_t>(data[i]) << (i * 8);
		}
		return value;
	}

	void WriteUint16LE(unsigned char* dst, uint16_t value) {
		dst[0] = static_cast<unsigned char>(value & 0xff);
		dst[1] = static_cast<unsigned char>((value >> 8) & 0xff);
	}

	void WriteUint32LE(unsigned char* dst, uint32_t value) {
		dst[0] = static_cast<unsigned char>(value & 0xff);
		dst[1] = static_cast<unsigned char>((value >> 8) & 0xff);
		dst[2] = static_cast<unsigned char>((value >> 16) & 0xff);
		dst[3] = static_cast<unsigned char>((value >> 24) & 0xff);
	}

	void WriteInt32LE(unsigned char* dst, int32_t value) {
		WriteUint32LE(dst, static_cast<uint32_t>(value));
	}

	void WriteUint64LE(unsigned char* dst, uint64_t value) {
		for (int i = 0; i < 8; ++i) {
			dst[i] = static_cast<unsigned char>((value >> (i * 8)) & 0xff);
		}
	}

	int FindEnemyIndex(const Game_Battler* battler) {
		if (!Main_Data::game_enemyparty || !battler) return -1;
		const auto& enemies = Main_Data::game_enemyparty->GetEnemies();
		for (size_t i = 0; i < enemies.size(); ++i) {
			if (enemies[i] == battler) {
				return static_cast<int>(i);
			}
		}
		return -1;
	}

	uint8_t EncodeActionType(Game_BattleAlgorithm::Type type) {
		return static_cast<uint8_t>(type);
	}

	void SendBattleLeavePacket(uint32_t battleId, uint64_t leftPlayerId, uint8_t reason) {
		unsigned char buf[sizeof(ODataPacket) + BATTLE_LEAVE_BYTES]{};
		ODataPacket header;
		header.flags = DataPacketFlag::broadcastForGame;
		header.slot = static_cast<unsigned short>(DataPacketSlot::battleleave);
		std::memcpy(buf, &header, sizeof(header));

		unsigned char* payload = buf + sizeof(ODataPacket);
		WriteUint32LE(payload, battleId);
		WriteUint64LE(payload + 4, leftPlayerId);
		WriteUint64LE(payload + 12, 0);
		payload[20] = reason;
		sendMessage(buf, sizeof(buf));
		FlushMessages();
	}
}

void MultiplayerBattleParty::Clear() {
	entries.clear();
}

void MultiplayerBattleParty::AddEntry(uint64_t ownerId, int actorIndex, Game_Actor* actor) {
	if (!actor) return;
	entries.push_back(Entry{ ownerId, actorIndex, actor, true });
}

void MultiplayerBattleParty::DeactivateOwner(uint64_t ownerId) {
	for (auto& e : entries) {
		if (e.ownerId == ownerId) {
			e.active = false;
			if (e.actor) {
				e.actor->SetHidden(true);
				e.actor->SetBattleAlgorithm(nullptr);
			}
		}
	}
}

int MultiplayerBattleParty::FindActorIndex(const Game_Battler* battler) const {
	for (size_t i = 0; i < entries.size(); ++i) {
		if (entries[i].actor == battler) {
			return static_cast<int>(i);
		}
	}
	return -1;
}

bool MultiplayerBattleParty::GetActorOwner(const Game_Battler* battler, uint64_t& outOwnerId, int& outActorIndex) const {
	for (const auto& e : entries) {
		if (e.actor == battler) {
			outOwnerId = e.ownerId;
			outActorIndex = e.actorIndex;
			return true;
		}
	}
	return false;
}

Game_Actor* MultiplayerBattleParty::GetActorByOwner(uint64_t ownerId, int actorIndex) const {
	for (const auto& e : entries) {
		if (e.active && e.ownerId == ownerId && e.actorIndex == actorIndex) {
			return e.actor;
		}
	}
	return nullptr;
}

std::vector<Game_Actor*> MultiplayerBattleParty::GetActors() const {
	std::vector<Game_Actor*> result;
	result.reserve(entries.size());
	for (const auto& e : entries) {
		if (e.actor) {
			result.push_back(e.actor);
		}
	}
	return result;
}

Game_Battler& MultiplayerBattleParty::operator[](const int index) {
	return *entries[index].actor;
}

int MultiplayerBattleParty::GetBattlerCount() const {
	return static_cast<int>(entries.size());
}

int MultiplayerBattleParty::GetVisibleBattlerCount() const {
	int visible = 0;
	for (const auto& e : entries) {
		if (e.active && e.actor && !e.actor->IsHidden()) {
			++visible;
		}
	}
	return visible;
}

namespace MultiplayerBattle {

bool IsActive() {
	return active;
}

bool IsAwaitingStartAck() {
	return awaitingStartAck;
}

bool IsHost() {
	if (!active) return true;
	return currentHostId != 0 && currentHostId == MultiplayerParty::GetOwnPlayerId();
}

uint32_t GetBattleId() {
	return currentBattleId;
}

uint64_t GetHostId() {
	return currentHostId;
}

bool IsJoiningFromNetwork() {
	return joiningFromNetwork;
}

void SetJoiningFromNetwork(bool joining) {
	joiningFromNetwork = joining;
}

void InitiateBattle(const BattleArgs& args) {
	awaitingStartAck = true;
	unsigned char buf[sizeof(ODataPacket) + BATTLE_START_HEADER_BYTES]{};
	ODataPacket header;
	header.flags = DataPacketFlag::broadcastForGame;
	header.slot = static_cast<unsigned short>(DataPacketSlot::mpbattlestart);
	std::memcpy(buf, &header, sizeof(header));

	unsigned char* payload = buf + sizeof(ODataPacket);
	WriteUint32LE(payload, 0);
	WriteUint64LE(payload + 4, 0);
	WriteInt32LE(payload + 12, args.troop_id);
	WriteInt32LE(payload + 16, args.terrain_id);
	payload[20] = static_cast<uint8_t>(args.formation);
	payload[21] = static_cast<uint8_t>(args.condition);
	payload[22] = args.first_strike ? 1 : 0;
	payload[23] = args.allow_escape ? 1 : 0;
	const size_t bgLen = std::min<size_t>(args.background.size(), 63);
	if (bgLen > 0) {
		std::memcpy(payload + 24, args.background.data(), bgLen);
	}
	payload[88] = 0;

	sendMessage(buf, sizeof(buf));
	FlushMessages();
}

void HandleBattleStartPacket(const unsigned char* data, int byteLength) {
	constexpr int headerSize = sizeof(IDataPacket);
	if (byteLength < headerSize + static_cast<int>(BATTLE_START_HEADER_BYTES)) {
		return;
	}
	const unsigned char* payload = data + headerSize;
	const int payloadLen = byteLength - headerSize;

	const uint32_t battleId = ReadUint32LE(payload);
	const uint64_t hostId = ReadUint64LE(payload + 4);
	const int32_t troopId = ReadInt32LE(payload + 12);
	const int32_t terrainId = ReadInt32LE(payload + 16);
	const auto formation = static_cast<lcf::rpg::System::BattleFormation>(payload[20]);
	const auto condition = static_cast<lcf::rpg::System::BattleCondition>(payload[21]);
	const bool firstStrike = payload[22] != 0;
	const bool allowEscape = payload[23] != 0;
	const char* bgPtr = reinterpret_cast<const char*>(payload + 24);
	const std::string background(bgPtr, strnlen(bgPtr, 64));
	const uint8_t count = payload[88];
	if (battleId == 0 || troopId <= 0 || !lcf::ReaderUtil::GetElement(lcf::Data::troops, troopId)) {
		return;
	}
	if (payloadLen < static_cast<int>(BATTLE_START_HEADER_BYTES) + count * 8) {
		return;
	}

	std::vector<uint64_t> participants;
	participants.reserve(count);
	for (uint8_t i = 0; i < count; ++i) {
		participants.push_back(ReadUint64LE(payload + BATTLE_START_HEADER_BYTES + i * 8));
	}

	if (awaitingStartAck) {
		awaitingStartAck = false;
		StartSession(battleId, hostId, participants);
		return;
	}

	if (active) {
		if (battleId == currentBattleId) {
			currentHostId = hostId;
			const uint64_t ownId = MultiplayerParty::GetOwnPlayerId();
			bool added = false;
			for (uint64_t pid : participants) {
				if (std::find(activeParticipants.begin(), activeParticipants.end(), pid) != activeParticipants.end()) {
					continue;
				}
				activeParticipants.push_back(pid);
				if (pid != ownId) {
					auto remote = MultiplayerParty::GetRemoteActorsForPlayer(pid);
					for (size_t i = 0; i < remote.size(); ++i) {
						if (remote[i]) {
							remote[i]->RemoveBattleStates();
							remote[i]->SetBattleAlgorithm(nullptr);
							remote[i]->SetAtbGauge(0);
							remote[i]->SetHidden(false);
							remote[i]->SetBattleSprite(nullptr);
							remote[i]->SetWeaponSprite(nullptr);
							allyParty.AddEntry(pid, static_cast<int>(i), remote[i]);
							added = true;
						}
					}
				}
			}
			if (added) {
				partyDirty = true;
				if (IsHost()) {
					SendAtbSync(true);
				}
			}
		}
		return;
	}

	PendingJoin pj;
	pj.battleId = battleId;
	pj.hostId = hostId;
	pj.participants = std::move(participants);
	pj.args.troop_id = troopId;
	pj.args.terrain_id = terrainId;
	pj.args.formation = formation;
	pj.args.condition = condition;
	pj.args.first_strike = firstStrike;
	pj.args.allow_escape = allowEscape;
	pj.args.background = background;
	pendingJoin = std::move(pj);
	hasPendingJoin = true;
}

void HandleBattleActionPacket(uint64_t senderId, const unsigned char* data, int byteLength) {
	constexpr int headerSize = sizeof(IDataPacket);
	if (!active || byteLength != headerSize + static_cast<int>(BATTLE_ACTION_BYTES)) {
		return;
	}
	if (std::find(activeParticipants.begin(), activeParticipants.end(), senderId) == activeParticipants.end()) {
		return;
	}
	const unsigned char* payload = data + headerSize;
	const uint32_t battleId = ReadUint32LE(payload);
	if (battleId != currentBattleId) {
		return;
	}

	QueuedRemoteAction act;
	act.actorOwnerId = ReadUint64LE(payload + 4);
	act.actorIndex = payload[12];
	act.isEnemy = payload[13] != 0;
	if (act.isEnemy) {
		if (senderId != currentHostId) {
			return;
		}
	} else if (act.actorOwnerId != senderId) {
		return;
	}
	act.actionType = payload[14];
	act.skillId = ReadInt32LE(payload + 15);
	act.itemId = ReadInt32LE(payload + 19);
	act.targetType = payload[23];
	act.targetIndex = ReadInt16LE(payload + 24);
	act.battleOrderAgi = ReadInt32LE(payload + 26);
	act.rngSeed = ReadUint32LE(payload + 30);
	remoteActionQueue.push_back(act);
}

void HandleBattleLeavePacket(const unsigned char* data, int byteLength) {
	constexpr int headerSize = sizeof(IDataPacket);
	if (!active || byteLength != headerSize + static_cast<int>(BATTLE_LEAVE_BYTES)) {
		return;
	}
	const unsigned char* payload = data + headerSize;
	const uint32_t battleId = ReadUint32LE(payload);
	if (battleId != currentBattleId) {
		return;
	}

	const uint64_t leftPlayerId = ReadUint64LE(payload + 4);
	const uint64_t newHostId = ReadUint64LE(payload + 12);
	if (newHostId != 0) {
		currentHostId = newHostId;
	}

	activeParticipants.erase(
		std::remove(activeParticipants.begin(), activeParticipants.end(), leftPlayerId),
		activeParticipants.end()
	);
	allyParty.DeactivateOwner(leftPlayerId);
	partyDirty = true;
}

void HandleBattleAtbPacket(uint64_t senderId, const unsigned char* data, int byteLength) {
	constexpr int headerSize = sizeof(IDataPacket);
	if (!active || IsHost() || senderId != currentHostId) {
		return;
	}
	if (byteLength < headerSize + static_cast<int>(BATTLE_ATB_HEADER_BYTES)) {
		return;
	}
	const unsigned char* payload = data + headerSize;
	const int payloadLen = byteLength - headerSize;
	const uint32_t battleId = ReadUint32LE(payload);
	if (battleId != currentBattleId) {
		return;
	}
	const uint8_t enemyCount = payload[4];
	const uint8_t allyCount = payload[5];
	if (payloadLen != static_cast<int>(BATTLE_ATB_HEADER_BYTES) + (enemyCount + allyCount) * 4) {
		return;
	}

	const int maxAtb = Game_Battler::GetMaxAtbGauge();
	int offset = static_cast<int>(BATTLE_ATB_HEADER_BYTES);
	if (Main_Data::game_enemyparty) {
		const auto& enemies = Main_Data::game_enemyparty->GetEnemies();
		const int n = std::min<int>(enemyCount, static_cast<int>(enemies.size()));
		for (int i = 0; i < n; ++i) {
			Game_Enemy* enemy = enemies[i];
			const int32_t atb = std::clamp(ReadInt32LE(payload + offset + i * 4), 0, maxAtb);
			if (enemy && !enemy->GetBattleAlgorithm() && enemy->Exists()) {
				enemy->SetAtbGauge(atb);
			}
		}
	}
	offset += enemyCount * 4;

	const int nAllies = std::min<int>(allyCount, allyParty.GetBattlerCount());
	for (int i = 0; i < nAllies; ++i) {
		Game_Battler& ally = allyParty[i];
		const int32_t atb = std::clamp(ReadInt32LE(payload + offset + i * 4), 0, maxAtb);
		if (!ally.GetBattleAlgorithm() && ally.Exists() && !ally.IsHidden()) {
			ally.SetAtbGauge(atb);
		}
	}
}

void SendAtbSync(bool force) {
	if (!active || !IsHost() || currentBattleId == 0) {
		return;
	}
	if (!force && ++atbSyncCounter < 10) {
		return;
	}
	atbSyncCounter = 0;

	const uint8_t enemyCount = Main_Data::game_enemyparty
		? static_cast<uint8_t>(std::min<size_t>(Main_Data::game_enemyparty->GetEnemies().size(), 255))
		: 0;
	const uint8_t allyCount = static_cast<uint8_t>(std::min<int>(allyParty.GetBattlerCount(), 255));
	const size_t payloadSize = BATTLE_ATB_HEADER_BYTES + (enemyCount + allyCount) * 4;

	std::vector<unsigned char> buf(sizeof(ODataPacket) + payloadSize, 0);
	ODataPacket header;
	header.flags = DataPacketFlag::broadcastForGame;
	header.slot = static_cast<unsigned short>(DataPacketSlot::battleatb);
	std::memcpy(buf.data(), &header, sizeof(header));

	unsigned char* payload = buf.data() + sizeof(ODataPacket);
	WriteUint32LE(payload, currentBattleId);
	payload[4] = enemyCount;
	payload[5] = allyCount;

	int offset = static_cast<int>(BATTLE_ATB_HEADER_BYTES);
	if (Main_Data::game_enemyparty) {
		const auto& enemies = Main_Data::game_enemyparty->GetEnemies();
		for (uint8_t i = 0; i < enemyCount; ++i) {
			WriteInt32LE(payload + offset + i * 4, enemies[i] ? enemies[i]->GetAtbGauge() : 0);
		}
	}
	offset += enemyCount * 4;
	for (uint8_t i = 0; i < allyCount; ++i) {
		WriteInt32LE(payload + offset + i * 4, allyParty[i].GetAtbGauge());
	}

	sendMessage(buf.data(), static_cast<unsigned int>(buf.size()));
	FlushMessages();
}

bool HasPendingJoin() {
	return hasPendingJoin;
}

PendingJoin TakePendingJoin() {
	hasPendingJoin = false;
	return std::move(pendingJoin);
}

void StartSession(uint32_t battleId, uint64_t hostId, const std::vector<uint64_t>& participants) {
	active = true;
	awaitingStartAck = false;
	hasPendingJoin = false;
	currentBattleId = battleId;
	currentHostId = hostId;
	activeParticipants = participants;
	remoteActionQueue.clear();
	rngSeeds.clear();
	orderAgis.clear();
	localTurnSubmitted = false;

	allyParty.Clear();
	const uint64_t ownId = MultiplayerParty::GetOwnPlayerId();
	for (uint64_t pid : activeParticipants) {
		if (pid == ownId) {
			if (Main_Data::game_party) {
				const auto& localActors = Main_Data::game_party->GetActors();
				for (size_t i = 0; i < localActors.size(); ++i) {
					allyParty.AddEntry(ownId, static_cast<int>(i), localActors[i]);
				}
			}
		} else {
			auto remote = MultiplayerParty::GetRemoteActorsForPlayer(pid);
			for (size_t i = 0; i < remote.size(); ++i) {
				if (remote[i]) {
					remote[i]->RemoveBattleStates();
					remote[i]->SetBattleAlgorithm(nullptr);
					remote[i]->SetAtbGauge(0);
					remote[i]->SetHidden(false);
					remote[i]->SetBattleSprite(nullptr);
					remote[i]->SetWeaponSprite(nullptr);
				}
				allyParty.AddEntry(pid, static_cast<int>(i), remote[i]);
			}
		}
	}
	partyDirty = true;
}

void EndSession(bool notifyServer, bool battleEnded) {
	if (notifyServer && currentBattleId != 0) {
		SendBattleLeavePacket(
			currentBattleId,
			MultiplayerParty::GetOwnPlayerId(),
			battleEnded ? ReasonBattleEnded : ReasonFinished
		);
	}
	for (const auto& entry : allyParty.GetEntries()) {
		if (entry.actor && entry.ownerId != MultiplayerParty::GetOwnPlayerId()) {
			entry.actor->RemoveBattleStates();
			entry.actor->SetBattleAlgorithm(nullptr);
			entry.actor->SetAtbGauge(0);
			entry.actor->SetHidden(false);
			entry.actor->SetBattleSprite(nullptr);
			entry.actor->SetWeaponSprite(nullptr);
		}
	}
	active = false;
	awaitingStartAck = false;
	hasPendingJoin = false;
	currentBattleId = 0;
	currentHostId = 0;
	activeParticipants.clear();
	allyParty.Clear();
	remoteActionQueue.clear();
	rngSeeds.clear();
	orderAgis.clear();
	localTurnSubmitted = false;
	partyDirty = false;
	atbSyncCounter = 0;
	MultiplayerParty::PruneNonPartyActors();
}

MultiplayerBattleParty* GetAllyParty() {
	return active ? &allyParty : nullptr;
}

bool IsLocalActor(const Game_Battler* battler) {
	if (!active) return true;
	if (!battler || battler->GetType() != Game_Battler::Type_Ally) return false;
	uint64_t ownerId = 0;
	int actorIdx = 0;
	if (!allyParty.GetActorOwner(battler, ownerId, actorIdx)) {
		return false;
	}
	return ownerId == MultiplayerParty::GetOwnPlayerId();
}

bool ConsumePartyDirty() {
	if (!partyDirty) return false;
	partyDirty = false;
	return true;
}

void SendBattlerAction(Game_Battler* battler, int32_t battleOrderAgi, uint32_t rngSeed) {
	if (!active || !battler || !battler->GetBattleAlgorithm()) {
		return;
	}
	const auto algo = battler->GetBattleAlgorithm();

	bool isEnemy = (battler->GetType() == Game_Battler::Type_Enemy);
	uint64_t ownerId = 0;
	int actorIndex = 0;
	if (isEnemy) {
		if (!IsHost()) return;
		actorIndex = FindEnemyIndex(battler);
		if (actorIndex < 0) return;
	} else {
		if (!allyParty.GetActorOwner(battler, ownerId, actorIndex)) return;
		if (ownerId != MultiplayerParty::GetOwnPlayerId()) return;
	}

	int32_t skillId = 0;
	int32_t itemId = 0;
	if (algo->GetType() == Game_BattleAlgorithm::Type::Skill) {
		auto* skillAlgo = static_cast<Game_BattleAlgorithm::Skill*>(algo.get());
		skillId = skillAlgo->GetSkill().ID;
		if (skillAlgo->GetItem()) {
			itemId = skillAlgo->GetItem()->ID;
		}
	} else if (algo->GetType() == Game_BattleAlgorithm::Type::Item) {
		itemId = algo->GetActionId();
	}

	TargetType targetType = TargetType::None;
	int16_t targetIndex = -1;
	if (algo->GetOriginalPartyTarget() == Main_Data::game_enemyparty.get()) {
		targetType = TargetType::AllEnemies;
	} else if (algo->GetOriginalPartyTarget() != nullptr) {
		targetType = TargetType::AllAllies;
	} else if (Game_Battler* single = algo->GetOriginalSingleTarget()) {
		if (single->GetType() == Game_Battler::Type_Enemy) {
			targetType = TargetType::Enemy;
			targetIndex = static_cast<int16_t>(FindEnemyIndex(single));
		} else {
			targetType = TargetType::Ally;
			targetIndex = static_cast<int16_t>(allyParty.FindActorIndex(single));
		}
	}

	unsigned char buf[sizeof(ODataPacket) + BATTLE_ACTION_BYTES]{};
	ODataPacket header;
	header.flags = DataPacketFlag::broadcastForGame;
	header.slot = static_cast<unsigned short>(DataPacketSlot::battleaction);
	std::memcpy(buf, &header, sizeof(header));

	unsigned char* payload = buf + sizeof(ODataPacket);
	WriteUint32LE(payload, currentBattleId);
	WriteUint64LE(payload + 4, ownerId);
	payload[12] = static_cast<unsigned char>(actorIndex);
	payload[13] = isEnemy ? 1 : 0;
	payload[14] = EncodeActionType(algo->GetType());
	WriteInt32LE(payload + 15, skillId);
	WriteInt32LE(payload + 19, itemId);
	payload[23] = static_cast<uint8_t>(targetType);
	WriteUint16LE(payload + 24, static_cast<uint16_t>(targetIndex));
	WriteInt32LE(payload + 26, battleOrderAgi);
	WriteUint32LE(payload + 30, rngSeed);

	sendMessage(buf, sizeof(buf));
	FlushMessages();
}

std::vector<QueuedRemoteAction> TakeRemoteActions() {
	std::vector<QueuedRemoteAction> out;
	out.swap(remoteActionQueue);
	return out;
}

void SetBattlerRngSeed(const Game_Battler* battler, uint32_t seed) {
	if (battler) {
		rngSeeds[battler] = seed;
	}
}

uint32_t ConsumeBattlerRngSeed(const Game_Battler* battler) {
	auto it = rngSeeds.find(battler);
	if (it == rngSeeds.end()) {
		return 0;
	}
	const uint32_t seed = it->second;
	rngSeeds.erase(it);
	return seed;
}

void SetBattlerOrderAgi(const Game_Battler* battler, int32_t agi) {
	if (battler) {
		orderAgis[battler] = agi;
	}
}

bool GetBattlerOrderAgi(const Game_Battler* battler, int32_t& outAgi) {
	auto it = orderAgis.find(battler);
	if (it == orderAgis.end()) {
		return false;
	}
	outAgi = it->second;
	return true;
}

std::shared_ptr<Game_BattleAlgorithm::AlgorithmBase> BuildAlgorithmFromAction(
	const QueuedRemoteAction& action,
	Game_Battler* source
) {
	if (!source) return nullptr;
	const auto type = static_cast<Game_BattleAlgorithm::Type>(action.actionType);
	const auto targetType = static_cast<TargetType>(action.targetType);

	Game_Battler* singleTarget = nullptr;
	Game_Party_Base* partyTarget = nullptr;
	if (targetType == TargetType::AllEnemies) {
		partyTarget = Main_Data::game_enemyparty.get();
	} else if (targetType == TargetType::AllAllies) {
		partyTarget = &allyParty;
	} else if (targetType == TargetType::Enemy && Main_Data::game_enemyparty) {
		const auto& enemies = Main_Data::game_enemyparty->GetEnemies();
		if (action.targetIndex >= 0 && action.targetIndex < static_cast<int16_t>(enemies.size())) {
			singleTarget = enemies[action.targetIndex];
		} else {
			singleTarget = Main_Data::game_enemyparty->GetRandomActiveBattler();
		}
	} else if (targetType == TargetType::Ally) {
		if (action.targetIndex >= 0 && action.targetIndex < allyParty.GetBattlerCount()) {
			singleTarget = &allyParty[action.targetIndex];
		} else {
			singleTarget = allyParty.GetRandomActiveBattler();
		}
	}

	switch (type) {
		case Game_BattleAlgorithm::Type::Normal:
			if (partyTarget) {
				return std::make_shared<Game_BattleAlgorithm::Normal>(source, partyTarget);
			}
			return std::make_shared<Game_BattleAlgorithm::Normal>(
				source, singleTarget ? singleTarget : Main_Data::game_enemyparty->GetRandomActiveBattler()
			);
		case Game_BattleAlgorithm::Type::Skill: {
			const lcf::rpg::Skill* skill = lcf::ReaderUtil::GetElement(lcf::Data::skills, action.skillId);
			if (!skill) {
				return std::make_shared<Game_BattleAlgorithm::DoNothing>(source);
			}
			const lcf::rpg::Item* item = action.itemId > 0
				? lcf::ReaderUtil::GetElement(lcf::Data::items, action.itemId)
				: nullptr;
			if (partyTarget) {
				return std::make_shared<Game_BattleAlgorithm::Skill>(source, partyTarget, *skill, item);
			}
			if (singleTarget) {
				return std::make_shared<Game_BattleAlgorithm::Skill>(source, singleTarget, *skill, item);
			}
			return std::make_shared<Game_BattleAlgorithm::Skill>(source, *skill, item);
		}
		case Game_BattleAlgorithm::Type::Item: {
			const lcf::rpg::Item* item = lcf::ReaderUtil::GetElement(lcf::Data::items, action.itemId);
			if (!item) {
				return std::make_shared<Game_BattleAlgorithm::DoNothing>(source);
			}
			if (partyTarget) {
				return std::make_shared<Game_BattleAlgorithm::Item>(source, partyTarget, *item);
			}
			if (singleTarget) {
				return std::make_shared<Game_BattleAlgorithm::Item>(source, singleTarget, *item);
			}
			return std::make_shared<Game_BattleAlgorithm::Item>(source, *item);
		}
		case Game_BattleAlgorithm::Type::Defend:
			return std::make_shared<Game_BattleAlgorithm::Defend>(source);
		case Game_BattleAlgorithm::Type::Escape:
			return std::make_shared<Game_BattleAlgorithm::Escape>(source);
		case Game_BattleAlgorithm::Type::DoNothing:
		default:
			return std::make_shared<Game_BattleAlgorithm::DoNothing>(source);
	}
}

bool AreAllRemoteActionsReady() {
	if (!active) return true;
	for (const auto& entry : allyParty.GetEntries()) {
		if (!entry.active || !entry.actor) continue;
		if (entry.actor->IsControllable() && !entry.actor->GetBattleAlgorithm()) {
			return false;
		}
	}
	if (Main_Data::game_enemyparty) {
		for (auto* enemy : Main_Data::game_enemyparty->GetEnemies()) {
			if (enemy && !enemy->IsHidden() && enemy->Exists() && !enemy->GetBattleAlgorithm()) {
				return false;
			}
		}
	}
	return true;
}

void MarkLocalTurnSubmitted(bool submitted) {
	localTurnSubmitted = submitted;
}

bool IsLocalTurnSubmitted() {
	return localTurnSubmitted;
}

void ResetTurnState() {
	localTurnSubmitted = false;
	orderAgis.clear();
}

void Reset() {
	EndSession(false, false);
	hasPendingJoin = false;
}

} // namespace MultiplayerBattle
