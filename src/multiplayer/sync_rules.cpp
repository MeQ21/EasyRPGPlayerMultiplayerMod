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

	std::unordered_map<int, std::unordered_map<int, std::unordered_set<int>>> eventPageSyncPagesByMap;
	std::unordered_map<int, std::unordered_set<int>> eventMovementBlacklistByMap;
	std::unordered_map<int, int> pendingEventPages;
	bool eventPageSyncConfigurationLoaded = false;
	std::unordered_set<int> syncedVariableIds;
	std::unordered_set<int> syncedSwitchIds;
	std::unordered_map<int, int32_t> pendingVariableValues;
	std::unordered_map<int, bool> pendingSwitchValues;
	bool applyingRemoteSync = false;

	bool ReadPageId(const nlohmann::json& value, int& pageId)
	{
		if (!value.is_number_integer()) {
			return false;
		}
		if (value.is_number_unsigned()) {
			const uint64_t unsignedId = value.get<uint64_t>();
			if (unsignedId > std::numeric_limits<uint16_t>::max()) {
				return false;
			}
			pageId = static_cast<int>(unsignedId);
			return true;
		}
		const int64_t signedId = value.get<int64_t>();
		if (signedId < 0 || signedId > std::numeric_limits<uint16_t>::max()) {
			return false;
		}
		pageId = static_cast<int>(signedId);
		return true;
	}

	bool IsEventPageSyncPageAllowed(int mapId, int eventId, int page)
	{
		if (!eventPageSyncConfigurationLoaded) {
			return false;
		}
		const auto map = eventPageSyncPagesByMap.find(mapId);
		if (map == eventPageSyncPagesByMap.end()) {
			return false;
		}
		const auto event = map->second.find(eventId);
		return event != map->second.end() && event->second.find(page) != event->second.end();
	}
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
	std::unordered_map<int, std::unordered_map<int, std::unordered_set<int>>> parsed;
	for (const auto& entry : entries) {
		int mapId = 0;
		if (!entry.is_object() || !entry.contains("mapId") ||
			!MultiplayerConfig::ReadPositiveId(entry["mapId"], mapId) ||
			!entry.contains("events") || !entry["events"].is_array()) {
			return false;
		}
		auto& events = parsed[mapId];
		for (const auto& eventEntry : entry["events"]) {
			int eventId = 0;
			if (!eventEntry.is_object() || !eventEntry.contains("eventId") ||
				!MultiplayerConfig::ReadPositiveId(eventEntry["eventId"], eventId) ||
				eventId > maxSyncId || !eventEntry.contains("pageIds") ||
				!eventEntry["pageIds"].is_array()) {
				return false;
			}
			auto& pageIds = events[eventId];
			for (const auto& pageIdValue : eventEntry["pageIds"]) {
				int pageId = 0;
				if (!ReadPageId(pageIdValue, pageId)) {
					return false;
				}
				pageIds.insert(pageId);
			}
			if (pageIds.empty()) {
				return false;
			}
		}
	}
	eventPageSyncPagesByMap = std::move(parsed);
	eventPageSyncConfigurationLoaded = true;
	const auto currentMap = eventPageSyncPagesByMap.find(Game_Map::GetMapId());
	if (currentMap == eventPageSyncPagesByMap.end()) {
		pendingEventPages.clear();
	} else {
		for (auto pending = pendingEventPages.begin(); pending != pendingEventPages.end();) {
			const auto event = currentMap->second.find(pending->first);
			if (event == currentMap->second.end() ||
				event->second.find(pending->second) == event->second.end()) {
				pending = pendingEventPages.erase(pending);
			} else {
				++pending;
			}
		}
	}
	if (Settings::variableSwitchSyncEnabled) {
		ApplyPendingEventPageSync();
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
	const int mapId = Game_Map::GetMapId();
	if (eventPageSyncConfigurationLoaded &&
		!IsEventPageSyncPageAllowed(mapId, eventId, page)) {
		return;
	}
	Game_Event* event = Game_Map::GetEvent(eventId);
	if (eventPageSyncConfigurationLoaded && event && event->GetMapId() == mapId &&
		!IsEventPageSyncPageAllowed(mapId, eventId, event->GetActivePageNumber())) {
		pendingEventPages.erase(eventId);
		return;
	}
	pendingEventPages[eventId] = page;
	if (!Settings::variableSwitchSyncEnabled || !eventPageSyncConfigurationLoaded ||
		!event || event->GetMapId() != mapId) {
		return;
	}
	event->SetSynchronizedPage(page);
	pendingEventPages.erase(eventId);
}

void ApplyPendingEventPageSync()
{
	if (!Settings::variableSwitchSyncEnabled) {
		return;
	}
	const int mapId = Game_Map::GetMapId();
	const auto map = eventPageSyncPagesByMap.find(mapId);
	if (!eventPageSyncConfigurationLoaded || map == eventPageSyncPagesByMap.end()) {
		return;
	}
	for (auto pending = pendingEventPages.begin(); pending != pendingEventPages.end();) {
		const auto event = map->second.find(pending->first);
		if (event == map->second.end() ||
			event->second.find(pending->second) == event->second.end()) {
			pending = pendingEventPages.erase(pending);
			continue;
		}
		if (Game_Event* gameEvent = Game_Map::GetEvent(pending->first);
			gameEvent && gameEvent->GetMapId() == mapId) {
			if (!IsEventPageSyncPageAllowed(mapId, pending->first, gameEvent->GetActivePageNumber())) {
				pending = pendingEventPages.erase(pending);
				continue;
			}
			gameEvent->SetSynchronizedPage(pending->second);
			pending = pendingEventPages.erase(pending);
		} else {
			++pending;
		}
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
		mapId != Game_Map::GetMapId() ||
		eventId < 1 || eventId > maxSyncId || page < 0 ||
		page > std::numeric_limits<uint16_t>::max()) {
		return;
	}
	const auto map = eventPageSyncPagesByMap.find(mapId);
	if (!eventPageSyncConfigurationLoaded || map == eventPageSyncPagesByMap.end()) {
		return;
	}
	const auto event = map->second.find(eventId);
	if (event == map->second.end() || event->second.find(page) == event->second.end()) {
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
	const auto map = eventPageSyncPagesByMap.find(mapId);
	if (!eventPageSyncConfigurationLoaded || map == eventPageSyncPagesByMap.end()) {
		return;
	}
	for (const auto& [eventId, pageIds] : map->second) {
		if (Game_Event* event = Game_Map::GetEvent(eventId);
			event && event->GetMapId() == mapId &&
			pageIds.find(event->GetActivePageNumber()) != pageIds.end()) {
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
		ApplyPendingEventPageSync();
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
	eventPageSyncPagesByMap.clear();
	eventPageSyncConfigurationLoaded = false;
}
