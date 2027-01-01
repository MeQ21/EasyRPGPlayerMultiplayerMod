#include <charconv>
#include <string>
#include "connection.h"
#include "packets/nametagpacket.h"
#include "packets/chatmsgpacket.h"
#include "settings.h"
#include "multiplayerstate.h"
#include "multiplayerparty.h"
#include "change_logging.h"
#include "sync_rules.h"
#include "textbubble.h"
#include "multiplayercharacter.h"
#include "output.h"
#include "main_data.h"
#include "game_player.h"
#include "game_system.h"
#include "nametagscache.h"
#include "chat_integrated.h"
#include "playertracker.h"
#include "typingbubble.h"
#include "teleport_finder.h"
#include "input.h"
#include "teleport_target.h"
#ifdef __EMSCRIPTEN__
#include <emscripten/bind.h>

uint64_t strToUserId(const std::string& userId64) 
{
	uint64_t userId = 0;
	const auto result = std::from_chars(
		userId64.data(),
		userId64.data() + userId64.size(),
		userId
	);
	if (
		userId64.empty() ||
		result.ec != std::errc{} ||
		result.ptr != userId64.data() + userId64.size() ||
		userId == 0
	) {
		return 0;
	}
	return userId;
}

void sendName(const std::string& username) {
	if(username.length() > max_nametag_byte_length - 1) return;
	ONametagPacket nametagPacket(username);
	sendMessage((unsigned char*)&nametagPacket, sizeof(nametagPacket));
	setClientUsername(username);
}

void sendChatMessage(const std::string& text, const std::string nametag, bool isGlobal) {
	if(text.length() > max_chat_message_length - 1) return;
	unsigned char flags = isGlobal ? DataPacketFlag::broadcastForGame : DataPacketFlag::broadcastForMap;
	OChatMsgPacket chatPacket(text, nametag, flags);
    sendMessage((unsigned char*)&chatPacket, chatPacket.ByteLength());
	CancelOwnTyping();
	const bool isCommandPayload = (text.rfind("[pm", 0) == 0) || (text.rfind("[party]", 0) == 0);
	if(Settings::chatBubbles && !isCommandPayload) CreateOwnTextBubble(text);
}

void setShowOwnNametag(bool show) 
{
	setShouldDisplayOwnNametag(show);
}

int getMapPlayerCount() 
{
	return MultiplayerCharacter::GetPlayerCount();
}

std::string getMapPlayerList()
{
	std::string json = "[";
	bool first = true;
	for(const auto& entry : MultiplayerCharacter::characters)
	{
		if(!entry.second || !entry.second->IsConfirmed()) continue;
		if(!first) json += ",";
		first = false;
		const std::string& name = entry.second->GetNametag();
		json += "{\"id\":\"" + std::to_string(entry.first) + "\",\"name\":\"";
		for(char c : name)
		{
			switch(c)
			{
				case '\"': json += "\\\""; break;
				case '\\': json += "\\\\"; break;
				case '\n': json += "\\n"; break;
				case '\r': json += "\\r"; break;
				case '\t': json += "\\t"; break;
				default: json += c; break;
			}
		}
		json += "\"}";
	}
	json += "]";
	return json;
}

//This is used to set multiplayer character nametag and chaches the nametag even if no character was present
void setUserNametagById(const std::string& userId64, const std::string& username) 
{
	uint64_t userId = strToUserId(userId64);
	if(userId == 0) return;
	storeUserNametag(userId, username);
	// The name arrives after a web request: by then the player may have left the room
	// or the room may have changed. Look the player up without adding anything:
	// `characters[userId]` would add an empty entry for them and the game would
	// crash using it in the next frame.
	auto character = MultiplayerCharacter::GetPlayer(userId);
	if (!character)
	{
		return;
	}
	character->SetNametag(username);
}

std::string getSystemGraphicName() 
{
	return std::string(Main_Data::game_system->GetSystemName());
}

void setTeleportLocationName(int mapId, const std::string& locationName)
{
	Multiplayer::SetMapLocationName(mapId, locationName);
}

// Which way the local player looks: 0 up, 1 right, 2 down, 3 left.
// The web chat commands /look and /spin use this pair. Game_Character::SetFacing
// already tells the other players about the change.
// Returns undefined while the game is not running yet, so the page can say it is not ready.
emscripten::val getPlayerFacing()
{
	if (!Main_Data::game_player)
	{
		return emscripten::val::undefined();
	}
	return emscripten::val(Main_Data::game_player->GetFacing());
}

void setPlayerFacing(int facing)
{
	// Anything but the four directions would make the sprite lookup read outside its sheet.
	if (!Main_Data::game_player || facing < 0 || facing > 3)
	{
		return;
	}
	Main_Data::game_player->SetFacing(facing);
}

bool teleportToLocation(int mapId, int x, int y)
{
	if (!Main_Data::game_player || mapId <= 0 ||
		x < 0 || x > 511 || y < 0 || y > 511) {
		return false;
	}
	Main_Data::game_player->ReserveTeleport(mapId, x, y, -1, TeleportTarget::eParallelTeleport);
	return true;
}

// The page calls this when the keyboard leaves the game (Tab to the web chat): the game
// then gets no key releases, so every held key is let go here instead of staying pressed.
void releaseGameKeys()
{
	Input::ResetKeys();
}

void startTrackingPlayer(const std::string& userId64) 
{	
	uint64_t userId = strToUserId(userId64);
	if(userId == 0) return;
	trackerRenderer->Track(userId);
}

void stopTrackingPlayer(const std::string& userId64) 
{
	uint64_t userId = strToUserId(userId64);
	if(userId == 0) return;
	trackerRenderer->Untrack(userId);
}

void setLanguage(const std::string& lang)
{
	Settings::SetLanguage(lang);
}

void mutePlayerById(const std::string& userId64)
{
	uint64_t userId = strToUserId(userId64);
	if(userId == 0) return;
	mutePlayer(userId);
}

void unmutePlayerById(const std::string& userId64)
{
	uint64_t userId = strToUserId(userId64);
	if(userId == 0) return;
	unmutePlayer(userId);
}

void setMutedPlayers(const std::string& userIdsCsv)
{
	clearMutedPlayers();
	size_t start = 0;
	while(start < userIdsCsv.size())
	{
		size_t end = userIdsCsv.find(',', start);
		if(end == std::string::npos)
		{
			end = userIdsCsv.size();
		}
		if(end > start)
		{
			uint64_t userId = strToUserId(userIdsCsv.substr(start, end - start));
			if(userId != 0)
			{
				mutePlayer(userId);
			}
		}
		start = end + 1;
	}
}

EMSCRIPTEN_BINDINGS(my_module) {
    emscripten::function("sendName", &sendName);
    emscripten::function("sendChatMessage", &sendChatMessage);
	emscripten::function("setVolumes", &Settings::SetVolumes);
	emscripten::function("setShowOwnNametag", &setShowOwnNametag);
	emscripten::function("setOwnSprite", &setCustomSprite);
	emscripten::function("unsetOwnSprite", &restoreRealSprite);
	emscripten::function("setOwnCustomFrames", &setOwnCustomFrames);
	emscripten::function("clearOwnCustomFrames", &clearOwnCustomFrames);
	emscripten::function("setOwnSpriteOverrides", &setOwnSpriteOverrides);
	emscripten::function("getOwnGameSprite", &getOwnGameSprite);
	emscripten::function("getOwnGameSprites", &getOwnGameSprites);
	emscripten::function("clearOwnGameSprites", &clearOwnGameSprites);
	emscripten::function("getMapPlayerCount", &getMapPlayerCount);
	emscripten::function("getMapPlayerList", &getMapPlayerList);
	emscripten::function("setUserNametagById", &setUserNametagById);
	// Integrated chat display, fed by the web chat (frontend integrated-chat.js)
	emscripten::function("addChatMessage", &Chat_Integrated::addMessage);
	emscripten::function("setChatInputState", &Chat_Integrated::setInputState);
	emscripten::function("showChatInfo", &Chat_Integrated::showInfo);
	emscripten::function("clearChatMessages", &Chat_Integrated::clearMessages);
	// Chat keys pressed while the web chat input has the keyboard
	emscripten::function("scrollChat", &Chat_Integrated::ScrollLog);
	emscripten::function("toggleChatGlobalVisibility", &Chat_Integrated::toggleGlobalChat);
	emscripten::function("getSystemGraphicName", &getSystemGraphicName);
	emscripten::function("setTeleportLocationName", &setTeleportLocationName);
	emscripten::function("getTeleportPathTargets", &Multiplayer::GetTeleportPathTargets);
	emscripten::function("setTeleportPathTarget", &Multiplayer::SetTeleportPathTarget);
	emscripten::function("setTeleportPathTile", &Multiplayer::SetTeleportPathTile);
	emscripten::function("startTeleportAutoExplore", &Multiplayer::StartTeleportAutoExplore);
	emscripten::function("clearTeleportPath", &Multiplayer::ClearTeleportPath);
	emscripten::function("notifyOwnTyping", &NotifyOwnTyping);
	emscripten::function("stopOwnTyping", &StopOwnTyping);
	emscripten::function("releaseGameKeys", &releaseGameKeys);
	emscripten::function("setPlayerFacing", &setPlayerFacing);
	emscripten::function("teleportToLocation", &teleportToLocation);
	emscripten::function("getPlayerFacing", &getPlayerFacing);
	emscripten::function("startTrackingPlayer", &startTrackingPlayer);
	emscripten::function("stopTrackingPlayer", &stopTrackingPlayer);
	emscripten::function("setLanguage", &setLanguage);
	emscripten::function("mutePlayer", &mutePlayerById);
	emscripten::function("unmutePlayer", &unmutePlayerById);
	emscripten::function("setMutedPlayers", &setMutedPlayers);
	emscripten::function("muteVariable", &MuteVariable);
	emscripten::function("muteSwitch", &MuteSwitch);
	emscripten::function("getMutedVariableList", &GetMutedVariableList);
	emscripten::function("getMutedSwitchList", &GetMutedSwitchList);
	emscripten::function("setVariableSyncWhitelist", &SetVariableSyncWhitelist);
	emscripten::function("setSwitchSyncWhitelist", &SetSwitchSyncWhitelist);
	emscripten::function("setMutedVariables", &SetMutedVariables);
	emscripten::function("setMutedSwitches", &SetMutedSwitches);
	emscripten::function("setEventLoggingConfiguration", &SetEventLoggingConfiguration);
	emscripten::function("setEventPageSyncConfiguration", &SetEventPageSyncConfiguration);
	emscripten::function("setEventMovementSyncBlacklist", &SetEventMovementSyncBlacklist);
	emscripten::function("setVariableSwitchSyncEnabled", &Settings::SetVariableSwitchSyncEnabled);
	emscripten::function("getVariableSwitchSyncEnabled", &Settings::GetVariableSwitchSyncEnabled);
	emscripten::function("sendInitialVariableSwitchSync", &SendInitialVariableSwitchSync);
	emscripten::function("getPartyState", &MultiplayerParty::GetPartyStateJson);
	emscripten::function("reconnect", &ConnectionReconnect);
}
#endif