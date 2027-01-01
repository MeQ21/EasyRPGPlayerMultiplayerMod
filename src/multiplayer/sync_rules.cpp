#include "sync_rules.h"

#include <limits>
#include <nlohmann/json.hpp>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "config_ids.h"
#include "connection.h"
#include "game_event.h"
#include "game_map.h"
#include "game_switches.h"
#include "game_variables.h"
#include "init.h"
#include "main_data.h"
#include "npc_sync.h"
#include "packets/datapacket.h"
#include "settings.h"

namespace {
	constexpr int maxSyncId = 10000;
	static_assert(DataPacketSlot::variablesync == 48);
	static_assert(DataPacketSlot::switchsync == 49);
	static_assert(DataPacketSlot::eventpagesync == 50);
	static_assert(DataPacketSlot::syncrulesupdate == 51);

#pragma pack(push, 1)
	struct OVariableSyncPacket : ODataPacket {
		uint16_t id;
		int32_t value;

		OVariableSyncPacket(int variableId, int32_t newValue)
			: id(static_cast<uint16_t>(variableId)), value(newValue) {
			flags = DataPacketFlag::broadcastForGame;
			slot = DataPacketSlot::variablesync;
		}
	};

	struct OSwitchSyncPacket : ODataPacket {
		uint16_t id;
		uint8_t value;

		OSwitchSyncPacket(int switchId, bool newValue)
			: id(static_cast<uint16_t>(switchId)), value(newValue ? 1 : 0) {
			flags = DataPacketFlag::broadcastForGame;
			slot = DataPacketSlot::switchsync;
		}
	};

	struct OEventPageSyncPacket : ODataPacket {
		uint16_t eventId;
		uint16_t page;

		OEventPageSyncPacket(int newEventId, int newPage)
			: eventId(static_cast<uint16_t>(newEventId)), page(static_cast<uint16_t>(newPage)) {
			flags = DataPacketFlag::broadcastForMap;
			slot = DataPacketSlot::eventpagesync;
		}
	};
#pragma pack(pop)

	std::unordered_map<int, std::unordered_set<int>> eventPageSyncIdsByMap;
	std::unordered_map<int, std::unordered_set<int>> eventMovementBlacklistByMap;
	std::unordered_map<int, int> pendingEventPages;
	std::unordered_set<int> syncedVariableIds;
	std::unordered_set<int> syncedSwitchIds;
	std::unordered_map<int, int32_t> pendingVariableValues;
	std::unordered_map<int, bool> pendingSwitchValues;
	bool applyingRemoteSync = false;
}

bool SetEventMovementSyncBlacklist(const std::string& eventMovementBlacklistJson)
{
	const nlohmann::json entries = nlohmann::json::parse(eventMovementBlacklistJson, nullptr, false);
	if (!entries.is_array()) {
		return false;
	}
	std::unordered_map<int, std::unordered_set<int>> parsed;
	for (const auto& entry : entries) {
		int mapId = 0;
		if (!entry.is_object() || !entry.contains("mapId") ||
			!MultiplayerConfig::ReadPositiveId(entry["mapId"], mapId) ||
			!entry.contains("eventIds") || !entry["eventIds"].is_array()) {
			return false;
		}
		auto& eventIds = parsed[mapId];
		for (const auto& eventIdValue : entry["eventIds"]) {
			int eventId = 0;
			if (!MultiplayerConfig::ReadPositiveId(eventIdValue, eventId) ||
				eventId > std::numeric_limits<uint16_t>::max()) {
				return false;
			}
			eventIds.insert(eventId);
		}
	}
	std::vector<uint16_t> unblacklistedEventIds;
	const int currentMapId = Game_Map::GetMapId();
	const auto previousMap = eventMovementBlacklistByMap.find(currentMapId);
	const auto nextMap = parsed.find(currentMapId);
	if (previousMap != eventMovementBlacklistByMap.end()) {
		for (int eventId : previousMap->second) {
			if (nextMap == parsed.end() || nextMap->second.find(eventId) == nextMap->second.end()) {
				unblacklistedEventIds.push_back(static_cast<uint16_t>(eventId));
			}
		}
	}
	eventMovementBlacklistByMap = std::move(parsed);
	NpcSync::refreshEventMovementBlacklist(unblacklistedEventIds);
	return true;
}

bool IsEventMovementBlacklisted(int mapId, int eventId)
{
	const auto map = eventMovementBlacklistByMap.find(mapId);
	return map != eventMovementBlacklistByMap.end() &&
		map->second.find(eventId) != map->second.end();
}

bool SetVariableSyncWhitelist(const std::string& idsJson)
{
	const nlohmann::json ids = nlohmann::json::parse(idsJson, nullptr, false);
	if (!ids.is_array()) {
		return false;
	}
	std::unordered_set<int> parsed;
	for (const auto& id : ids) {
		if (!id.is_number_integer() || id.get<int64_t>() < 1 || id.get<int64_t>() > maxSyncId) {
			return false;
		}
		parsed.insert(id.get<int>());
	}
	syncedVariableIds = std::move(parsed);
	for (int id : syncedVariableIds) {
		const auto pending = pendingVariableValues.find(id);
		if (pending != pendingVariableValues.end()) {
			ApplyVariableSync(id, pending->second);
		}
	}
	return true;
}

bool SetSwitchSyncWhitelist(const std::string& idsJson)
{
	const nlohmann::json ids = nlohmann::json::parse(idsJson, nullptr, false);
	if (!ids.is_array()) {
		return false;
	}
	std::unordered_set<int> parsed;
	for (const auto& id : ids) {
		if (!id.is_number_integer() || id.get<int64_t>() < 1 || id.get<int64_t>() > maxSyncId) {
			return false;
		}
		parsed.insert(id.get<int>());
	}
	syncedSwitchIds = std::move(parsed);
	for (int id : syncedSwitchIds) {
		const auto pending = pendingSwitchValues.find(id);
		if (pending != pendingSwitchValues.end()) {
			ApplySwitchSync(id, pending->second);
		}
	}
	return true;
}

bool SetEventPageSyncConfiguration(const std::string& eventPageSyncJson)
{
	const nlohmann::json entries = nlohmann::json::parse(eventPageSyncJson, nullptr, false);
	if (!entries.is_array()) {
		return false;
	}
	std::unordered_map<int, std::unordered_set<int>> parsed;
	for (const auto& entry : entries) {
		int mapId = 0;
		if (!entry.is_object() || !entry.contains("mapId") ||
			!MultiplayerConfig::ReadPositiveId(entry["mapId"], mapId) ||
			!entry.contains("eventIds") || !entry["eventIds"].is_array()) {
			return false;
		}
		auto& eventIds = parsed[mapId];
		for (const auto& eventIdValue : entry["eventIds"]) {
			int eventId = 0;
			if (!MultiplayerConfig::ReadPositiveId(eventIdValue, eventId) || eventId > maxSyncId) {
				return false;
			}
			eventIds.insert(eventId);
		}
		if (eventIds.empty()) {
			parsed.try_emplace(mapId);
		}
	}
	const int currentMapId = Game_Map::GetMapId();
	eventPageSyncIdsByMap = std::move(parsed);
	const auto currentMap = eventPageSyncIdsByMap.find(currentMapId);
	if (Settings::variableSwitchSyncEnabled) {
		if (currentMap != eventPageSyncIdsByMap.end()) {
			for (const auto& [eventId, page] : pendingEventPages) {
				if (currentMap->second.find(eventId) == currentMap->second.end()) {
					continue;
				}
				if (Game_Event* event = Game_Map::GetEvent(eventId)) {
					event->SetSynchronizedPage(page);
				}
			}
		}
		SendInitialEventPageSync();
	}
	return true;
}

void ApplyVariableSync(int id, int32_t value)
{
	if (id < 1 || id > maxSyncId) {
		return;
	}
	pendingVariableValues[id] = value;
	if (!Settings::variableSwitchSyncEnabled || syncedVariableIds.find(id) == syncedVariableIds.end() ||
		!Main_Data::game_variables) {
		return;
	}
	applyingRemoteSync = true;
	Main_Data::game_variables->Set(id, value);
	applyingRemoteSync = false;
}

void ApplySwitchSync(int id, bool value)
{
	if (id < 1 || id > maxSyncId) {
		return;
	}
	pendingSwitchValues[id] = value;
	if (!Settings::variableSwitchSyncEnabled || syncedSwitchIds.find(id) == syncedSwitchIds.end() ||
		!Main_Data::game_switches) {
		return;
	}
	applyingRemoteSync = true;
	Main_Data::game_switches->Set(id, value);
	applyingRemoteSync = false;
}

void ApplyEventPageSync(int eventId, int page)
{
	if (eventId < 1 || eventId > maxSyncId || page < 0 ||
		page > std::numeric_limits<uint16_t>::max()) {
		return;
	}
	pendingEventPages[eventId] = page;
	if (!Settings::variableSwitchSyncEnabled) {
		return;
	}
	const auto map = eventPageSyncIdsByMap.find(Game_Map::GetMapId());
	if (map == eventPageSyncIdsByMap.end() || map->second.find(eventId) == map->second.end()) {
		return;
	}
	if (Game_Event* event = Game_Map::GetEvent(eventId)) {
		event->SetSynchronizedPage(page);
	}
}

void SendVariableSyncChange(int id, int32_t oldValue, int32_t value)
{
	if (IsMultiplayerStarted() && !applyingRemoteSync &&
		Settings::variableSwitchSyncEnabled && syncedVariableIds.find(id) != syncedVariableIds.end() &&
		oldValue != value) {
		sendPacket(OVariableSyncPacket(id, value));
	}
}

void SendSwitchSyncChange(int id, bool oldValue, bool value)
{
	if (IsMultiplayerStarted() && !applyingRemoteSync &&
		Settings::variableSwitchSyncEnabled && syncedSwitchIds.find(id) != syncedSwitchIds.end() &&
		oldValue != value) {
		sendPacket(OSwitchSyncPacket(id, value));
	}
}

void SendEventPageSync(int mapId, int eventId, int page)
{
	if (!IsMultiplayerStarted() || !Settings::variableSwitchSyncEnabled ||
		eventId < 1 || eventId > maxSyncId || page < 0 ||
		page > std::numeric_limits<uint16_t>::max()) {
		return;
	}
	const auto map = eventPageSyncIdsByMap.find(mapId);
	if (map == eventPageSyncIdsByMap.end() || map->second.find(eventId) == map->second.end()) {
		return;
	}
	sendPacket(OEventPageSyncPacket(eventId, page));
}

void SendInitialEventPageSync()
{
	if (!IsMultiplayerStarted() || !Settings::variableSwitchSyncEnabled) {
		return;
	}
	const int mapId = Game_Map::GetMapId();
	const auto map = eventPageSyncIdsByMap.find(mapId);
	if (map == eventPageSyncIdsByMap.end()) {
		return;
	}
	for (int eventId : map->second) {
		if (Game_Event* event = Game_Map::GetEvent(eventId)) {
			SendEventPageSync(mapId, eventId, event->GetActivePageNumber());
		}
	}
}

void SendInitialVariableSwitchSync()
{
	if (!IsMultiplayerStarted() || !Settings::variableSwitchSyncEnabled) {
		return;
	}
	if (Main_Data::game_variables) {
		for (int id : syncedVariableIds) {
			sendPacket(OVariableSyncPacket(id, Main_Data::game_variables->Get(id)));
		}
	}
	if (Main_Data::game_switches) {
		for (int id : syncedSwitchIds) {
			sendPacket(OSwitchSyncPacket(id, Main_Data::game_switches->Get(id)));
		}
	}
}

void SyncVariableSwitches()
{
	if (Settings::variableSwitchSyncEnabled) {
		for (int id : syncedVariableIds) {
			const auto pending = pendingVariableValues.find(id);
			if (pending != pendingVariableValues.end()) {
				ApplyVariableSync(id, pending->second);
			}
		}
		for (int id : syncedSwitchIds) {
			const auto pending = pendingSwitchValues.find(id);
			if (pending != pendingSwitchValues.end()) {
				ApplySwitchSync(id, pending->second);
			}
		}
		SendInitialVariableSwitchSync();
		SendInitialEventPageSync();
	}
}

void ClearPendingEventPages()
{
	pendingEventPages.clear();
}

void ResetSyncRulesState()
{
	syncedVariableIds.clear();
	syncedSwitchIds.clear();
	pendingVariableValues.clear();
	pendingSwitchValues.clear();
	pendingEventPages.clear();
	eventMovementBlacklistByMap.clear();
}
