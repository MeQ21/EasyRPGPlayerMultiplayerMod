#include "change_logging.h"

#include <map>
#include <nlohmann/json.hpp>
#include <unordered_map>
#include <unordered_set>
#include <utility>

#include "config_ids.h"
#include "datapacketshandler.h"
#include "game_switches.h"
#include "game_variables.h"
#include "init.h"
#include "main_data.h"
#include "settings.h"
#include "sync_rules.h"

namespace {
	using MuteSet = std::map<int, std::string>;

	MuteSet mutedVariables;
	MuteSet mutedSwitches;
	std::unordered_map<int, std::unordered_set<int>> eventLoggingIdsByMap;
	Game_Switches* hookedSwitches = nullptr;
	Game_Switches::WriteHook previousSwitchWriteHook = nullptr;
	Game_Variables* hookedVariables = nullptr;
	Game_Variables::WriteHook previousVariableWriteHook = nullptr;
	std::unordered_map<int, bool> lastSwitchValues;

	bool IsMuted(const MuteSet& mutes, int id)
	{
		return mutes.find(id) != mutes.end();
	}

	std::string SerializeMuteList(const MuteSet& mutes)
	{
		nlohmann::json result = nlohmann::json::array();
		for (const auto& [id, description] : mutes) {
			result.push_back({
				{ "id", id },
				{ "description", description }
			});
		}
		return result.dump();
	}

	void LogSwitchChange(int id, bool oldValue, bool value)
	{
		if (!IsMultiplayerStarted() || !Settings::logVariableSwitchChanges ||
			oldValue == value || IsMuted(mutedSwitches, id)) {
			return;
		}

		std::string name(Main_Data::game_switches->GetName(id));
		std::string label = "Switch #" + std::to_string(id);
		if (!name.empty()) {
			label += " (" + name + ")";
		}
		ShowSystemMessage(label + ": " + (oldValue ? "ON" : "OFF") + " -> " + (value ? "ON" : "OFF"));
	}

	bool OnVariableChanged(int id, Game_Variables::Var_t value)
	{
		const Game_Variables::Var_t oldValue = Main_Data::game_variables
			? Main_Data::game_variables->Get(id)
			: value;
		if (previousVariableWriteHook && !previousVariableWriteHook(id, value)) {
			return false;
		}

		SendVariableSyncChange(id, oldValue, value);
		if (IsMultiplayerStarted() && Settings::logVariableSwitchChanges &&
			!IsMuted(mutedVariables, id) &&
			Main_Data::game_variables && oldValue != value) {
			std::string name(Main_Data::game_variables->GetName(id));
			std::string label = "Variable #" + std::to_string(id);
			if (!name.empty()) {
				label += " (" + name + ")";
			}
			ShowSystemMessage(
				label + ": " + std::to_string(oldValue) + " -> " + std::to_string(value));
		}
		return true;
	}

	void OnSwitchChanged(int id)
	{
		if (previousSwitchWriteHook) {
			previousSwitchWriteHook(id);
		}

		if (!Main_Data::game_switches) {
			return;
		}

		const bool value = Main_Data::game_switches->Get(id);
		const auto previous = lastSwitchValues.find(id);
		const bool oldValue = previous != lastSwitchValues.end() && previous->second;
		lastSwitchValues[id] = value;
		SendSwitchSyncChange(id, oldValue, value);
		LogSwitchChange(id, oldValue, value);
	}
}

void InstallChangeLogHooks()
{
	if (Main_Data::game_switches && hookedSwitches != Main_Data::game_switches.get()) {
		hookedSwitches = Main_Data::game_switches.get();
		previousSwitchWriteHook = hookedSwitches->SetWriteHook(OnSwitchChanged);
	}
	if (Main_Data::game_switches) {
		lastSwitchValues.clear();
		for (int id = 1; id <= Main_Data::game_switches->GetSize(); ++id) {
			lastSwitchValues.emplace(id, Main_Data::game_switches->Get(id));
		}
	}

	if (Main_Data::game_variables && hookedVariables != Main_Data::game_variables.get()) {
		hookedVariables = Main_Data::game_variables.get();
		previousVariableWriteHook = hookedVariables->SetWriteHook(OnVariableChanged);
	}
}

void ClearChangeLogMutes()
{
	mutedVariables.clear();
	mutedSwitches.clear();
}

bool MuteVariable(int id, const std::string& description)
{
	if (id <= 0) {
		return false;
	}
	mutedVariables[id] = description;
	return true;
}

bool MuteSwitch(int id, const std::string& description)
{
	if (id <= 0) {
		return false;
	}
	mutedSwitches[id] = description;
	return true;
}

std::string GetMutedVariableList()
{
	return SerializeMuteList(mutedVariables);
}

std::string GetMutedSwitchList()
{
	return SerializeMuteList(mutedSwitches);
}

bool SetMutedVariables(const std::string& mutedJson)
{
	const nlohmann::json entries = nlohmann::json::parse(mutedJson, nullptr, false);
	if (!entries.is_array()) {
		return false;
	}
	MuteSet parsed;
	for (const auto& entry : entries) {
		if (!entry.is_object() || !entry.contains("id") || !entry["id"].is_number_integer() ||
			entry["id"].get<int64_t>() < 1 || entry["id"].get<int64_t>() > 10000 ||
			!entry.contains("description") || !entry["description"].is_string()) {
			return false;
		}
		parsed[entry["id"].get<int>()] = entry["description"].get<std::string>();
	}
	mutedVariables = std::move(parsed);
	return true;
}

bool SetMutedSwitches(const std::string& mutedJson)
{
	const nlohmann::json entries = nlohmann::json::parse(mutedJson, nullptr, false);
	if (!entries.is_array()) {
		return false;
	}
	MuteSet parsed;
	for (const auto& entry : entries) {
		if (!entry.is_object() || !entry.contains("id") || !entry["id"].is_number_integer() ||
			entry["id"].get<int64_t>() < 1 || entry["id"].get<int64_t>() > 10000 ||
			!entry.contains("description") || !entry["description"].is_string()) {
			return false;
		}
		parsed[entry["id"].get<int>()] = entry["description"].get<std::string>();
	}
	mutedSwitches = std::move(parsed);
	return true;
}

bool SetEventLoggingConfiguration(const std::string& eventLoggingJson)
{
	const nlohmann::json entries = nlohmann::json::parse(eventLoggingJson, nullptr, false);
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
			if (!MultiplayerConfig::ReadPositiveId(eventIdValue, eventId)) {
				return false;
			}
			eventIds.insert(eventId);
		}
		if (eventIds.empty()) {
			parsed.try_emplace(mapId);
		}
	}
	eventLoggingIdsByMap = std::move(parsed);
	return true;
}

void LogEventChange(int mapId, int eventId, const std::string& eventName,
	const std::string& property, const std::string& oldValue, const std::string& newValue)
{
	if (!IsMultiplayerStarted() || !Settings::logVariableSwitchChanges) {
		return;
	}
	const auto map = eventLoggingIdsByMap.find(mapId);
	if (map == eventLoggingIdsByMap.end() || map->second.find(eventId) == map->second.end()) {
		return;
	}

	std::string label = "Event #" + std::to_string(eventId);
	if (!eventName.empty()) {
		label += " (" + eventName + ")";
	}
	ShowSystemMessage(label + " " + property + ": " + oldValue + " -> " + newValue);
}
