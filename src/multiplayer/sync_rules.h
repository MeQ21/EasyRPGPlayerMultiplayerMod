#pragma once

#include <cstdint>
#include <string>

bool SetVariableSyncWhitelist(const std::string& idsJson);
bool SetSwitchSyncWhitelist(const std::string& idsJson);
bool SetEventPageSyncConfiguration(const std::string& eventPageSyncJson);
bool SetEventMovementSyncBlacklist(const std::string& eventMovementBlacklistJson);
bool IsEventMovementBlacklisted(int mapId, int eventId);
void ApplyVariableSync(int id, int32_t value);
void ApplySwitchSync(int id, bool value);
void ApplyEventPageSync(int eventId, int page);
void ApplyPendingEventPageSync();
void SendVariableSyncChange(int id, int32_t oldValue, int32_t value);
void SendSwitchSyncChange(int id, bool oldValue, bool value);
void SendEventPageSync(int mapId, int eventId, int page);
void SendInitialEventPageSync();
void SendInitialVariableSwitchSync();
void SyncVariableSwitches();
void ClearPendingEventPages();
void ResetSyncRulesState();
