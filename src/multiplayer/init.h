#pragma once
#include <string>
#include "credentials.h"
std::string getGameName();
std::string getServerURL();
Credentials getCredentials();
void MultiplayerStart();
bool IsMultiplayerStarted();
void MultiplayerUpdate();
void MultiplayerClose();
void ChangeMap(int map);
void CreateOwnTextBubble(const std::string& text);
void UpdateOwnTextBubbles();
bool MuteVariable(int id, const std::string& description);
bool MuteSwitch(int id, const std::string& description);
std::string GetMutedVariableList();
std::string GetMutedSwitchList();