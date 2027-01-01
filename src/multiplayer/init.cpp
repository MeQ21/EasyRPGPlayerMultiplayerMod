#include "init.h"
#include <cstring>
#include "connection.h"
#include "datapacketshandler.h"
#include "output.h"
#include "packets/mappacket.h"
#include "multiplayer/multiplayercharacter.h"
#include "multiplayer/npc_sync.h"
#include "packets/positionpacket.h"
#ifdef __EMSCRIPTEN__
#include <emscripten.h>
#include <lcf/data.h>
#include "async_handler.h"
#endif
#include "settings.h"
#include "multiplayerstate.h"
#include "event_id_display.h"
#include "textbubble.h"
#include "typingbubble.h"
#include "main_data.h"
#include "drawable_mgr.h"
#include "scene.h"
#include "game_map.h"
#include "chat_integrated.h"
#include "game_switches.h"
#include "game_variables.h"
#include "playertracker.h"
#include "multiplayer/teleport_finder.h"
#include <map>
#include <nlohmann/json.hpp>
#include <unordered_map>

#ifdef __EMSCRIPTEN__
std::string getGameName()
{
	const char* result = emscripten_run_script_string(
		"new URLSearchParams(window.location.search).get('game') || ''"
	);

	return result ? result : "";
}
bool isIntegratedChatEnabled()
{
	const char* result = emscripten_run_script_string(
		"new URLSearchParams(window.location.search).has('integrated-chat') ? '1' : '0'"
	);
	return result && std::strcmp(result, "1") == 0;
}
std::string getServerURL() 
{
	const char* result = emscripten_run_script_string(
		"window.parent.getServerURL()"
	);
	return result ? result : "";
}

Credentials getCredentials()
{
    Credentials creds;
    const char* authToken = emscripten_run_script_string(
        "window.parent.EasyRPGMultiplayer.getAuthToken ? window.parent.EasyRPGMultiplayer.getAuthToken() : ''"
    );
    if (authToken && strlen(authToken) > 0) {
        creds.authToken = authToken;
    }
    
    const char* accountIdStr = emscripten_run_script_string(
        "window.parent.EasyRPGMultiplayer.getAccountId ? window.parent.EasyRPGMultiplayer.getAccountId() : ''"
    );
    if (accountIdStr && strlen(accountIdStr) > 0) {
        creds.accountId = strtoull(accountIdStr, nullptr, 10);
    }
    
    const char* accountType = emscripten_run_script_string(
        "window.parent.EasyRPGMultiplayer.getAccountType ? window.parent.EasyRPGMultiplayer.getAccountType() : ''"
    );
    if (accountType && strlen(accountType) > 0) {
        creds.accountType = accountType;
    }
    
    const char* username = emscripten_run_script_string(
        "window.parent.EasyRPGMultiplayer.getUsername ? window.parent.EasyRPGMultiplayer.getUsername() : ''"
    );
    if (username && strlen(username) > 0) {
        creds.username = username;
    }
    
    const char* guestUuid = emscripten_run_script_string(
        "window.parent.EasyRPGMultiplayer.getGuestUuid ? window.parent.EasyRPGMultiplayer.getGuestUuid() : ''"
    );
    if (guestUuid && strlen(guestUuid) > 0) {
        creds.guestUuid = guestUuid;
    }
    
    return creds;
}
#else

std::string getGameName() 
{
	/*TO-DO: implement*/
	return "yumenikki";
}
std::string getServerURL() 
{
	return "ws://localhost:4040";
}

Credentials getCredentials()
{
    return Credentials();
}
#endif

std::deque<std::unique_ptr<TextBubble>> ownTextBubbles;

void CreateOwnTextBubble(const std::string& text) 
{
	auto old_list = &DrawableMgr::GetLocalList();
	auto scene_map = Scene::Find(Scene::SceneType::Map);
	if (scene_map) {
		DrawableMgr::SetLocalList(&scene_map->GetDrawableList());
	}
	if(!ownTextBubbles.empty()) 
	{
		ownTextBubbles.back()->FadeNow();
	}
	ownTextBubbles.emplace_back(std::make_unique<TextBubble>(text, Main_Data::game_player.get()));
	if (scene_map) {
		DrawableMgr::SetLocalList(old_list);
	}
}

void UpdateOwnTextBubbles() 
{
	auto old_list = &DrawableMgr::GetLocalList();
	auto scene_map = Scene::Find(Scene::SceneType::Map);
	if (scene_map) {
		DrawableMgr::SetLocalList(&scene_map->GetDrawableList());
	}
	for(auto& textBubble : ownTextBubbles) 
	{
		textBubble->Update();
	}
	while (!ownTextBubbles.empty())
	{
		TextBubble& textBubble = *ownTextBubbles.front().get();
		if(textBubble.GetShouldBeDestroyed()) 
		{
			ownTextBubbles.pop_front();
		}
		else 
		{
			break;
		}
	}
	if (scene_map) {
		DrawableMgr::SetLocalList(old_list);
	}
}

namespace {
bool multiplayerStarted = false;
using MapMutes = std::map<int, std::map<int, std::string>>;
MapMutes mutedVariables;
MapMutes mutedSwitches;
Game_Switches* hookedSwitches = nullptr;
Game_Switches::WriteHook previousSwitchWriteHook = nullptr;
Game_Variables* hookedVariables = nullptr;
Game_Variables::WriteHook previousVariableWriteHook = nullptr;
std::unordered_map<int, bool> lastSwitchValues;

bool IsMutedForCurrentMap(const MapMutes& mutes, int id)
{
	const auto map = mutes.find(Game_Map::GetMapId());
	return map != mutes.end() && map->second.find(id) != map->second.end();
}

std::string SerializeMuteList(const MapMutes& mutes, bool allMaps)
{
	nlohmann::json result = nlohmann::json::array();
	const int currentMapId = Game_Map::GetMapId();
	for (const auto& [mapId, entries] : mutes) {
		if (!allMaps && mapId != currentMapId) {
			continue;
		}
		for (const auto& [id, description] : entries) {
			result.push_back({
				{ "mapId", mapId },
				{ "id", id },
				{ "description", description }
			});
		}
	}
	return result.dump();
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
	if (!multiplayerStarted || !Settings::logVariableSwitchChanges ||
		oldValue == value || IsMutedForCurrentMap(mutedSwitches, id)) {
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

	if (multiplayerStarted && Settings::logVariableSwitchChanges &&
		!IsMutedForCurrentMap(mutedVariables, id) &&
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
}

bool MuteVariableForCurrentMap(int id, const std::string& description)
{
	const int mapId = Game_Map::GetMapId();
	if (id <= 0 || mapId <= 0) {
		return false;
	}
	mutedVariables[mapId][id] = description;
	return true;
}

bool MuteSwitchForCurrentMap(int id, const std::string& description)
{
	const int mapId = Game_Map::GetMapId();
	if (id <= 0 || mapId <= 0) {
		return false;
	}
	mutedSwitches[mapId][id] = description;
	return true;
}

std::string GetMutedVariableList(bool allMaps)
{
	return SerializeMuteList(mutedVariables, allMaps);
}

std::string GetMutedSwitchList(bool allMaps)
{
	return SerializeMuteList(mutedSwitches, allMaps);
}

bool IsMultiplayerStarted()
{
	return multiplayerStarted;
}

void MultiplayerStart()
{
	if (multiplayerStarted) {
		return;
	}
	multiplayerStarted = true;
	Output::Debug("[Multiplayer] Multiplayer start");
	Settings::LoadAll();
	InstallChangeLogHooks();
	Settings::SyncLanguage();
#ifdef __EMSCRIPTEN__
	Chat_Integrated::SetEnabled(isIntegratedChatEnabled());
#endif
	Credentials creds = getCredentials();
	Connect(getServerURL(), getGameName(), creds);
	Output::Debug("[Multiplayer] Multiplayer started");
}

#ifdef __EMSCRIPTEN__
namespace {
void PreloadBattleSprites()
{
	static bool preloaded = false;
	if (preloaded || lcf::Data::animations.empty()) {
		return;
	}
	preloaded = true;

	for (const auto& anim : lcf::Data::animations) {
		if (anim.animation_name.empty()) {
			continue;
		}
		const char* folder = anim.large ? "Battle2" : "Battle";
		FileRequestAsync* request = AsyncHandler::RequestFile(folder, anim.animation_name);
		if (request) {
			request->Start();
		}
	}
}
}
#endif

void ChangeMap(int map) 
{
	MultiplayerStart();
#ifdef __EMSCRIPTEN__
	PreloadBattleSprites();
#endif
	OPositionPacket positionPacket(
		Main_Data::game_player->GetX(), 
		Main_Data::game_player->GetY(), 
		NpcSync::isCoveredAt(Main_Data::game_player->GetX(), Main_Data::game_player->GetY()), 
		Main_Data::game_player->GetFacing(), 
		Main_Data::game_player->GetFacing()
	);
	sendPacket(positionPacket);
	MultiplayerCharacter::ClearCharacters();
	NpcSync::resetOwnCover();
	sendPacket(MapPacket(map));
	setCurrentMapId(map);
	resetOwnNametag();
	Chat_Integrated::refresh();
	Chat_Integrated::setStatusRoom(map);
	if(trackerRenderer == nullptr) {
		trackerRenderer = std::make_unique<PlayerTracker>();
	}
	trackerRenderer->ResetLastPositions();
	NpcSync::sendAllEventsLayers();
}

void MultiplayerUpdate() 
{
	ConnectionUpdate();
	NpcSync::updateCoverCache();
	//OPositionPacket sends cover info instead
	//NpcSync::updateOwnCover();
	MultiplayerCharacter::UpdateCharacters();
	Multiplayer::UpdateTeleportDirections();
	Multiplayer::UpdateTeleportPath();
	Multiplayer::UpdatePathDebugOverlay();
	NpcSync::update();
	updateOwnNametag();
	updateMapInfoDisplay();
	updateEventIdsDisplay();
	UpdateOwnTextBubbles();
	UpdateOwnTyping();
	Chat_Integrated::update();
}

void MultiplayerClose() 
{
	ConnectionClose();
	multiplayerStarted = false;
}