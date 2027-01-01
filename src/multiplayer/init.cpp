#include "init.h"

#include "change_logging.h"
#include "connection.h"
#include "multiplayercharacter.h"
#include "multiplayerstate.h"
#include "npc_sync.h"
#include "output.h"
#include "packets/mappacket.h"
#include "packets/positionpacket.h"
#include "runtime_config.h"
#include "settings.h"
#include "sync_rules.h"
#include "textbubble.h"
#include "chat_integrated.h"
#include "event_id_display.h"
#include "main_data.h"
#include "playertracker.h"
#include "typingbubble.h"
#include "teleport_finder.h"

#ifdef __EMSCRIPTEN__
#include <lcf/data.h>
#include "async_handler.h"
#endif

namespace {
bool multiplayerStarted = false;

#ifdef __EMSCRIPTEN__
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
#endif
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
	Chat_Integrated::SetEnabled(IsIntegratedChatEnabled());
#endif
	Connect(getServerURL(), getGameName(), getCredentials());
	Output::Debug("[Multiplayer] Multiplayer started");
}

void ChangeMap(int map)
{
	ClearPendingEventPages();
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
	if (trackerRenderer == nullptr) {
		trackerRenderer = std::make_unique<PlayerTracker>();
	}
	trackerRenderer->ResetLastPositions();
	NpcSync::sendAllEventsLayers();
	SendInitialEventPageSync();
}

void MultiplayerUpdate()
{
	ConnectionUpdate();
	NpcSync::updateCoverCache();
	// OPositionPacket sends cover info instead.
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
	ResetSyncRulesState();
	ClearChangeLogMutes();
	multiplayerStarted = false;
}
