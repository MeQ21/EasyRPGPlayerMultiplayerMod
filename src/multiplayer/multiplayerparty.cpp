#include "multiplayerparty.h"
#include <algorithm>
#include <cstring>
#include <map>
#include <lcf/reader_util.h>
#include "connection.h"
#include "multiplayerbattle.h"
#include "multiplayercharacter.h"
#include "packets/datapacket.h"
#include "../async_handler.h"
#include "../game_actor.h"
#include "../game_party.h"
#include "../game_system.h"
#include "../main_data.h"
#include "../output.h"

namespace {
	uint64_t ownPlayerId = 0;
	uint64_t leaderId = 0;
	std::vector<uint64_t> memberIds;
	std::vector<uint64_t> pendingInviteIds;

	// Key: (ownerId, actorIndex) -> RemoteActorEntry
	std::map<std::pair<uint64_t, int>, MultiplayerParty::RemoteActorEntry> remoteActorsMap;
	// Cache of last sent OActorInfoPacket bytes per local actor slot
	std::vector<std::vector<unsigned char>> lastSentActorPackets;
	int syncFrameCounter = 0;

	uint64_t ReadUint64LE(const unsigned char* data) {
		uint64_t value = 0;
		for (int i = 0; i < 8; ++i) {
			value |= static_cast<uint64_t>(data[i]) << (i * 8);
		}
		return value;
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

	void WriteUint64LE(unsigned char* dst, uint64_t value) {
		for (int i = 0; i < 8; ++i) {
			dst[i] = static_cast<unsigned char>((value >> (i * 8)) & 0xff);
		}
	}

	void WriteInt32LE(unsigned char* dst, int32_t value) {
		const uint32_t u = static_cast<uint32_t>(value);
		dst[0] = static_cast<unsigned char>(u & 0xff);
		dst[1] = static_cast<unsigned char>((u >> 8) & 0xff);
		dst[2] = static_cast<unsigned char>((u >> 16) & 0xff);
		dst[3] = static_cast<unsigned char>((u >> 24) & 0xff);
	}

	std::string SafeCString(const char* buf, size_t maxLen) {
		return std::string(buf, strnlen(buf, maxLen));
	}

	void ApplyPacketToActor(Game_Actor& actor, const IActorInfoPacket& pkt) {
		actor.SetName(SafeCString(pkt.name, actor_name_max_length));
		actor.SetTitle(SafeCString(pkt.title, actor_title_max_length));
		actor.SetFace(AsyncHandler::GetResourceName("faceset", pkt.faceResourceId), pkt.faceId);
		actor.SetSprite(
			AsyncHandler::GetResourceName("charset", pkt.spriteResourceId),
			pkt.spriteId,
			pkt.transparency != 0
		);
		actor.SetLevel(pkt.level);
		actor.SetExp(pkt.exp);
		actor.SetBaseMaxHp(pkt.baseMaxHp);
		actor.SetBaseMaxSp(pkt.baseMaxSp);
		actor.SetBaseAtk(pkt.baseAtk);
		actor.SetBaseDef(pkt.baseDef);
		actor.SetBaseSpi(pkt.baseSpi);
		actor.SetBaseAgi(pkt.baseAgi);
		actor.SetHp(pkt.currentHp);
		actor.SetSp(pkt.currentSp);
		actor.SetBattleRow(static_cast<Game_Actor::RowType>(pkt.battleRow));

		actor.RemoveAllStates();
		const uint8_t stateCount = std::min<uint8_t>(pkt.statesCount, actor_max_synced_states);
		for (uint8_t i = 0; i < stateCount; ++i) {
			if (pkt.stateIds[i] > 0) {
				actor.AddState(pkt.stateIds[i], true);
			}
		}
	}

	void PlayItemUseSound(int itemId) {
		const lcf::rpg::Item* item = lcf::ReaderUtil::GetElement(lcf::Data::items, itemId);
		if (!item || !Main_Data::game_system) {
			return;
		}
		const bool doSkill = (item->type == lcf::rpg::Item::Type_special)
			|| (item->use_skill && (
				item->type == lcf::rpg::Item::Type_weapon ||
				item->type == lcf::rpg::Item::Type_shield ||
				item->type == lcf::rpg::Item::Type_armor ||
				item->type == lcf::rpg::Item::Type_helmet ||
				item->type == lcf::rpg::Item::Type_accessory));
		if (doSkill) {
			const lcf::rpg::Skill* skill = lcf::ReaderUtil::GetElement(lcf::Data::skills, item->skill_id);
			if (skill) {
				const lcf::rpg::Animation* anim = lcf::ReaderUtil::GetElement(lcf::Data::animations, skill->animation_id);
				if (anim) {
					Main_Data::game_system->SePlay(*anim);
					return;
				}
			}
		}
		Main_Data::game_system->SePlay(Main_Data::game_system->GetSystemSE(Main_Data::game_system->SFX_UseItem));
	}
}

namespace MultiplayerParty {

void SetOwnPlayerId(uint64_t id) {
	ownPlayerId = id;
}

uint64_t GetOwnPlayerId() {
	return ownPlayerId;
}

bool IsInParty() {
	return memberIds.size() > 1;
}

uint64_t GetLeaderId() {
	return leaderId;
}

const std::vector<uint64_t>& GetMemberIds() {
	return memberIds;
}

const std::vector<uint64_t>& GetPendingInviteIds() {
	return pendingInviteIds;
}

std::string GetPartyStateJson() {
	std::string json = "{\"selfId\":\"";
	json += std::to_string(ownPlayerId);
	json += "\",\"isInParty\":";
	json += IsInParty() ? "true" : "false";
	json += ",\"leaderId\":\"";
	json += std::to_string(leaderId);
	json += "\",\"members\":[";
	for (size_t i = 0; i < memberIds.size(); ++i) {
		if (i > 0) json += ",";
		json += "\"" + std::to_string(memberIds[i]) + "\"";
	}
	json += "],\"invites\":[";
	for (size_t i = 0; i < pendingInviteIds.size(); ++i) {
		if (i > 0) json += ",";
		json += "\"" + std::to_string(pendingInviteIds[i]) + "\"";
	}
	json += "]}";
	return json;
}

bool IsPartyMember(uint64_t playerId) {
	return std::find(memberIds.begin(), memberIds.end(), playerId) != memberIds.end();
}

bool HasPartyMembersOnCurrentMap() {
	for (uint64_t id : memberIds) {
		if (id == ownPlayerId || id == 0) continue;
		auto ch = MultiplayerCharacter::GetPlayer(id);
		if (ch && ch->IsConfirmed()) {
			return true;
		}
	}
	return false;
}

void HandlePartySyncPacket(const unsigned char* data, int byteLength) {
	constexpr int headerSize = sizeof(IDataPacket);
	if (byteLength < headerSize + 9) {
		return;
	}
	const unsigned char* payload = data + headerSize;
	const int payloadLen = byteLength - headerSize;

	const uint64_t newLeaderId = ReadUint64LE(payload);
	const uint8_t count = payload[8];
	if (payloadLen < 9 + count * 8) {
		return;
	}

	leaderId = newLeaderId;
	memberIds.clear();
	memberIds.reserve(count);
	for (uint8_t i = 0; i < count; ++i) {
		memberIds.push_back(ReadUint64LE(payload + 9 + i * 8));
	}

	pendingInviteIds.clear();
	const int inviteOffset = 9 + count * 8;
	if (payloadLen > inviteOffset) {
		const uint8_t inviteCount = payload[inviteOffset];
		if (payloadLen >= inviteOffset + 1 + inviteCount * 8) {
			pendingInviteIds.reserve(inviteCount);
			for (uint8_t i = 0; i < inviteCount; ++i) {
				pendingInviteIds.push_back(ReadUint64LE(payload + inviteOffset + 1 + i * 8));
			}
		}
	}

	// Prune remote actors for players no longer in the party (defer if battle is active)
	if (!MultiplayerBattle::IsActive()) {
		PruneNonPartyActors();
	}

	if (IsInParty()) {
		SendLocalPartyActors(true);
	}
}

void HandleActorInfoPacket(uint64_t ownerId, int actorIndex, const IActorInfoPacket& packet) {
	if (ownerId == 0 || ownerId == ownPlayerId || actorIndex < 0 || actorIndex >= ACTOR_SLOTS) {
		return;
	}
	if (!IsPartyMember(ownerId)) {
		return;
	}
	if (packet.actorId <= 0 || !lcf::ReaderUtil::GetElement(lcf::Data::actors, packet.actorId)) {
		return;
	}

	const auto key = std::make_pair(ownerId, actorIndex);
	auto it = remoteActorsMap.find(key);
	if (it == remoteActorsMap.end() || !it->second.actor || it->second.actor->GetId() != packet.actorId) {
		RemoteActorEntry entry;
		entry.ownerId = ownerId;
		entry.actorIndex = actorIndex;
		entry.actor = std::make_unique<Game_Actor>(packet.actorId);
		it = remoteActorsMap.insert_or_assign(key, std::move(entry)).first;
	}

	ApplyPacketToActor(*it->second.actor, packet);
}

void HandlePartyItemUsePacket(uint64_t senderId, const unsigned char* data, int byteLength) {
	constexpr int headerSize = sizeof(IDataPacket);
	if (byteLength != headerSize + 14) {
		return;
	}
	if (!IsPartyMember(senderId) || !Main_Data::game_party) {
		return;
	}

	const unsigned char* payload = data + headerSize;
	const uint64_t targetOwnerId = ReadUint64LE(payload);
	const uint8_t actorIndex = payload[8];
	const int32_t itemId = ReadInt32LE(payload + 9);
	const bool entireParty = payload[13] != 0;

	if (targetOwnerId != ownPlayerId || itemId <= 0) {
		return;
	}
	if (!lcf::ReaderUtil::GetElement(lcf::Data::items, itemId)) {
		return;
	}

	const auto& actors = Main_Data::game_party->GetActors();
	bool applied = false;
	if (entireParty) {
		for (Game_Actor* actor : actors) {
			if (actor && actor->UseItem(itemId, nullptr)) {
				applied = true;
			}
		}
	} else if (actorIndex < actors.size() && actors[actorIndex]) {
		applied = actors[actorIndex]->UseItem(itemId, nullptr);
	}

	if (applied) {
		PlayItemUseSound(itemId);
		SendLocalPartyActors(true);
		FlushMessages();
	}
}

void SendLocalPartyActors(bool force) {
	if (!Main_Data::game_party) {
		return;
	}
	const auto& actors = Main_Data::game_party->GetActors();
	const size_t count = std::min<size_t>(actors.size(), ACTOR_SLOTS);
	if (lastSentActorPackets.size() < count) {
		lastSentActorPackets.resize(count);
	}

	for (size_t i = 0; i < count; ++i) {
		if (!actors[i]) continue;
		OActorInfoPacket pkt(actors[i], static_cast<int>(i));
		const unsigned char* raw = reinterpret_cast<const unsigned char*>(&pkt);
		std::vector<unsigned char> bytes(raw, raw + sizeof(pkt));
		if (force || lastSentActorPackets[i] != bytes) {
			lastSentActorPackets[i] = std::move(bytes);
			sendMessage(reinterpret_cast<unsigned char*>(&pkt), sizeof(pkt));
		}
	}
}

void SendPartyItemUse(uint64_t targetOwnerId, int actorIndex, int itemId, bool entireParty) {
	constexpr size_t payloadSize = 14;
	unsigned char buf[sizeof(ODataPacket) + payloadSize]{};
	ODataPacket header;
	header.flags = DataPacketFlag::broadcastForGame;
	header.slot = static_cast<unsigned short>(DataPacketSlot::partyitemuse);
	std::memcpy(buf, &header, sizeof(header));

	unsigned char* payload = buf + sizeof(ODataPacket);
	WriteUint64LE(payload, targetOwnerId);
	payload[8] = static_cast<unsigned char>(std::clamp(actorIndex, 0, ACTOR_SLOTS - 1));
	WriteInt32LE(payload + 9, itemId);
	payload[13] = entireParty ? 1 : 0;

	sendMessage(buf, sizeof(buf));
	FlushMessages();
}

std::vector<Game_Actor*> GetRemotePartyActors() {
	std::vector<Game_Actor*> result;
	if (!IsInParty()) {
		return result;
	}
	for (uint64_t id : memberIds) {
		if (id == ownPlayerId || id == 0) continue;
		for (int idx = 0; idx < ACTOR_SLOTS; ++idx) {
			auto it = remoteActorsMap.find(std::make_pair(id, idx));
			if (it != remoteActorsMap.end() && it->second.actor) {
				result.push_back(it->second.actor.get());
			}
		}
	}
	return result;
}

std::vector<Game_Actor*> GetCombinedPartyActors() {
	std::vector<Game_Actor*> result;
	if (Main_Data::game_party) {
		const auto& localActors = Main_Data::game_party->GetActors();
		result.insert(result.end(), localActors.begin(), localActors.end());
	}
	auto remote = GetRemotePartyActors();
	result.insert(result.end(), remote.begin(), remote.end());
	return result;
}

bool FindRemoteActor(const Game_Actor* actor, uint64_t& outOwnerId, int& outActorIndex) {
	if (!actor) return false;
	for (const auto& [key, entry] : remoteActorsMap) {
		if (entry.actor.get() == actor) {
			outOwnerId = entry.ownerId;
			outActorIndex = entry.actorIndex;
			return true;
		}
	}
	return false;
}

Game_Actor* GetRemoteActor(uint64_t ownerId, int actorIndex) {
	auto it = remoteActorsMap.find(std::make_pair(ownerId, actorIndex));
	if (it != remoteActorsMap.end()) {
		return it->second.actor.get();
	}
	return nullptr;
}

std::vector<Game_Actor*> GetRemoteActorsForPlayer(uint64_t ownerId) {
	std::vector<Game_Actor*> result;
	for (int idx = 0; idx < ACTOR_SLOTS; ++idx) {
		auto it = remoteActorsMap.find(std::make_pair(ownerId, idx));
		if (it != remoteActorsMap.end() && it->second.actor) {
			result.push_back(it->second.actor.get());
		}
	}
	return result;
}

void Update() {
	if (!IsInParty()) {
		return;
	}
	if (++syncFrameCounter >= 30) {
		syncFrameCounter = 0;
		SendLocalPartyActors(false);
	}
}

void PruneNonPartyActors() {
	for (auto it = remoteActorsMap.begin(); it != remoteActorsMap.end();) {
		if (!IsPartyMember(it->first.first) || it->first.first == ownPlayerId) {
			it = remoteActorsMap.erase(it);
		} else {
			++it;
		}
	}
}

void Reset() {
	ownPlayerId = 0;
	leaderId = 0;
	memberIds.clear();
	pendingInviteIds.clear();
	remoteActorsMap.clear();
	lastSentActorPackets.clear();
	syncFrameCounter = 0;
}

} // namespace MultiplayerParty
