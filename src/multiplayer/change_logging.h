#pragma once

#include <string>

void InstallChangeLogHooks();
void ClearChangeLogMutes();
bool MuteVariable(int id, const std::string& description);
bool MuteSwitch(int id, const std::string& description);
std::string GetMutedVariableList();
std::string GetMutedSwitchList();
bool SetMutedVariables(const std::string& mutedJson);
bool SetMutedSwitches(const std::string& mutedJson);
bool SetEventLoggingConfiguration(const std::string& eventLoggingJson);
void LogEventChange(int mapId, int eventId, const std::string& eventName,
	const std::string& property, const std::string& oldValue, const std::string& newValue);
