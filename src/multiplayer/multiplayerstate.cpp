#include "multiplayerstate.h"
#include "settings.h"
#include "connection.h"
#include "packets/nametagpacket.h"
#include "packets/positionpacket.h"
#include "packets/movespeedpacket.h"
#include "packets/systempacket.h"
#include "packets/connectionnotification.h"
#include "packets/chatmsgpacket.h"
#include "packets/spritepacket.h"
#include "packets/customframespacket.h"
#include "packets/friendlocationpacket.h"
#include <algorithm>
#include <charconv>
#include <unordered_set>
#include <vector>
#include "init.h"
#ifdef __EMSCRIPTEN__
#include <emscripten.h>
#include <emscripten/websocket.h>
#endif
#include "sprite.h"
#include "bitmap.h"
#include "font.h"
#include "text.h"
#include "game_player.h"
#include "main_data.h"
#include "drawable_mgr.h"
#include "scene_map.h"
#include "scene.h"
#include "game_map.h"
#include "game_system.h"
#include "game_screen.h"
#include "nametags.h"
#include "output.h"
#include "chat_integrated.h"
#include "npc_sync.h"

std::string clientUsername = "";
int currentMapId = -1;

std::string customSpriteSheet = "";
int customSpriteIndex = -1;
std::string realSpriteSheet = "";
int realSpriteIndex = -1;

// The custom frames shown on the local player (and sent to the others): the ones chosen in
// the page (Frame Sets tab) or, when none are, the ones of the sprite override that applies
CustomFrameSet ownCustomFrames;
struct FrameChoice
{
	std::string sheet;
	std::vector<CustomFrame> frames;
	bool directional = false;
	bool Active() const { return !sheet.empty() && !frames.empty(); }
};
FrameChoice chosenFrames;
FrameChoice overrideFrames;

SpriteOverrideSet ownSpriteOverrides;
// What the game set as the player's sprite, before overrides; -1 until it sets one
std::string gameSpriteSheet = "";
int gameSpriteIndex = -1;
// Set while a sprite is chosen on purpose (picker), which is not touched by overrides
bool explicitSpriteChange = false;
// The latest sprites the game gave the player. The overrides window lists them so the
// player can see which sprites the game uses.
RecentSpriteList seenGameSprites;

std::unique_ptr<Sprite> own_nametag_sprite;
Nametags::Fade own_nametag_fade;

namespace {
	std::unique_ptr<Sprite> map_info_sprite;
	std::string map_info_text;
}

void updateMapInfoDisplay()
{
	if (!Settings::mapInfoDisplay || !Main_Data::game_player) {
		if (map_info_sprite) {
			map_info_sprite->SetVisible(false);
		}
		return;
	}

	auto scene_map = Scene::Find(Scene::SceneType::Map);
	if (!scene_map) {
		return;
	}
	// When the game builds a new map screen (loading a save, back from the title...) the box
	// is still on the old one, which is no longer drawn: make it again on the current one.
	const DrawableList& map_list = scene_map->GetDrawableList();
	if (map_info_sprite && std::find(map_list.begin(), map_list.end(), map_info_sprite.get()) == map_list.end()) {
		map_info_sprite.reset();
		map_info_text.clear();
	}
	if (!map_info_sprite) {
		auto old_list = &DrawableMgr::GetLocalList();
		DrawableMgr::SetLocalList(&scene_map->GetDrawableList());
		map_info_sprite = std::make_unique<Sprite>();
		DrawableMgr::SetLocalList(old_list);
		map_info_sprite->SetZ(Priority_Overlay);
		map_info_sprite->SetX(4);
		map_info_sprite->SetY(4);
		map_info_sprite->SetOx(0);
		map_info_sprite->SetOy(0);
	}

	const std::string text = "map id: " + std::to_string(Game_Map::GetMapId()) +
		"\ntile: " + std::to_string(Main_Data::game_player->GetX()) +
		", " + std::to_string(Main_Data::game_player->GetY());
	if (map_info_text == text) {
		map_info_sprite->SetVisible(true);
		return;
	}
	map_info_sprite->SetVisible(false);

	const size_t newline = text.find('\n');
	const std::string first_line = text.substr(0, newline);
	const std::string second_line = text.substr(newline + 1);
	FontRef font = Font::Tiny();
	if (!font) {
		return;
	}
	const Rect first_size = Text::GetSize(*font, first_line);
	const Rect second_size = Text::GetSize(*font, second_line);
	const int width = std::max(first_size.width, second_size.width);
	const int line_height = std::max(first_size.height, second_size.height);
	constexpr int padding = 2;
	constexpr int line_spacing = 1;
	BitmapRef bitmap = Bitmap::Create(width + padding * 2,
		line_height * 2 + line_spacing + padding * 2, Color(0, 0, 0, 0));
	if (!bitmap) {
		return;
	}

	for (int line = 0; line < 2; ++line) {
		const std::string& line_text = line == 0 ? first_line : second_line;
		const int y = padding + line * (line_height + line_spacing);
		for (int offset_y = -1; offset_y <= 1; ++offset_y) {
			for (int offset_x = -1; offset_x <= 1; ++offset_x) {
				if (offset_x != 0 || offset_y != 0) {
					Text::Draw(*bitmap, padding + offset_x, y + offset_y,
						*font, Color(0, 0, 0, 255), line_text);
				}
			}
		}
		Text::Draw(*bitmap, padding, y, *font, Color(255, 255, 255, 255), line_text);
	}
	map_info_sprite->SetBitmap(bitmap);
	map_info_sprite->SetVisible(true);
	map_info_text = text;
}

const std::string& getClientUsername()
{
	return clientUsername;
}
void setClientUsername(const std::string& username)
{
	if(username.length() > max_nametag_byte_length - 1) return;
	clientUsername = username;
	updateOwnNametagBitmap();
}

void setCurrentMapId(int map)
{
	currentMapId = map;
	#ifdef __EMSCRIPTEN__
	EM_ASM({
		window.parent.EasyRPGMultiplayer.setMapIdStatus(UTF8ToString($0));
	}, std::to_string(map).c_str());
	#endif
}

int getCurrentMapId()
{
	return currentMapId;
}

void sendAllSettings()
{
	if(clientUsername.empty() == false)
	{
		ONametagPacket nametagPacket(clientUsername);
		sendMessage((unsigned char*)&nametagPacket, sizeof(nametagPacket));
	}
	OPositionPacket positionPacket(
		Main_Data::game_player->GetX(), 
		Main_Data::game_player->GetY(), 
		NpcSync::isCoveredAt(Main_Data::game_player->GetX(), Main_Data::game_player->GetY()), 
		Main_Data::game_player->GetFacing(), 
		Main_Data::game_player->GetFacing()
	);
	sendPacket(positionPacket);
	sendFriendLocation();
	OMoveSpeedPacket speedPacket(Main_Data::game_player->GetMoveSpeed());
	sendPacket(speedPacket);
	OSystemPacket systemPacket(std::string(Main_Data::game_system->GetSystemName()));
	sendPacket(systemPacket);
	OSpritePacket spritePacket(Main_Data::game_player->GetSpriteName(), Main_Data::game_player->GetSpriteIndex());
	sendPacket(spritePacket);
	if(ownCustomFrames.Active())
	{
		OCustomFramesPacket framesPacket(ownCustomFrames.sheet, ownCustomFrames.frames, ownCustomFrames.directional);
		sendMessage((unsigned char*)&framesPacket, framesPacket.ByteLength());
	}
	NpcSync::requestAllEventControl();
}

void sendConnectionNotification()
{
	OConnectionNotificationPacket connectNotifPacket;
	sendPacket(connectNotifPacket);
}

void sendFriendLocation()
{
	if (!Main_Data::game_player) {
		return;
	}
	const int x = Main_Data::game_player->GetX();
	const int y = Main_Data::game_player->GetY();
	if (x < 0 || x > 511 || y < 0 || y > 511) {
		return;
	}
	sendPacket(OFriendLocationPacket(static_cast<unsigned int>(x), static_cast<unsigned int>(y)));
}

bool getShouldDisplayOwnNametag()
{
	return Settings::drawOwnNametag;
}

bool isOwnNametagShown()
{
	return own_nametag_sprite && own_nametag_sprite->IsVisible() && own_nametag_sprite->GetBitmap();
}

const Sprite* getOwnNametagSprite()
{
	return own_nametag_sprite.get();
}

void setShouldDisplayOwnNametag(bool value)
{
	Settings::drawOwnNametag = value;
}

void updateOwnNametag()
{
	if (!own_nametag_sprite) {
		auto scene_map = Scene::Find(Scene::SceneType::Map);
		if (scene_map) {
			auto old_list = &DrawableMgr::GetLocalList();
			DrawableMgr::SetLocalList(&scene_map->GetDrawableList());
			own_nametag_sprite = std::make_unique<Nametags::NametagSprite>();
			DrawableMgr::SetLocalList(old_list);
			updateOwnNametagBitmap();
		}
	}

	if (own_nametag_sprite) {
		bool visible = getShouldDisplayOwnNametag() && Main_Data::game_player->IsVisible();
		int fade = own_nametag_fade.Update(visible, Main_Data::game_player->GetX(), Main_Data::game_player->GetY());
		Nametags::ApplyFade(*own_nametag_sprite, fade, Main_Data::game_player->GetOpacity());
		if (fade > 0) {
			own_nametag_sprite->SetX(Main_Data::game_player->GetScreenX());
			own_nametag_sprite->SetY(Main_Data::game_player->GetScreenY() - Nametags::OFFSET_Y);
			own_nametag_sprite->SetZ(Priority_EventsAbove + 1000);
			own_nametag_sprite->SetTone(Main_Data::game_screen->GetTone());
			own_nametag_sprite->SetFlashEffect(Main_Data::game_player->GetFlashColor());
		}
	}
}

void resetOwnNametag()
{
	// Map change: hide right away so the old position is never shown on the
	// new map; it fades in again once the map has finished fading in
	own_nametag_fade.Reset();
	if (own_nametag_sprite) {
		own_nametag_sprite->SetVisible(false);
	}
}

void updateOwnNametagBitmap()
{
	// own_nametag_sprite is created lazily once a map scene exists. sendName
	// can arrive before that (e.g. right after the wasm runtime boots), so
	// guard against dereferencing a null sprite.
	if (!own_nametag_sprite) {
		return;
	}
	Nametags::UpdateNametagBitmap(*own_nametag_sprite, clientUsername, std::string(Main_Data::game_system->GetSystemName()), Main_Data::game_player.get());
}

bool getShouldDisplayNametags()
{
	return Settings::drawOtherNametags;
}
void setShouldDisplayNametags(bool value)
{
	Settings::drawOtherNametags = value;
}

bool hasCustomSprite()
{
	return !customSpriteSheet.empty() && customSpriteIndex >= 0;
}
void setCustomSprite(const std::string& sheet, int index)
{
	if(!hasCustomSprite())
	{
		if(gameSpriteIndex >= 0)
			storeRealSprite(gameSpriteSheet, gameSpriteIndex);
		else
			storeRealSprite(Main_Data::game_player->GetSpriteName(), Main_Data::game_player->GetSpriteIndex());
	}
	customSpriteSheet = "";
	customSpriteIndex = -1;
	explicitSpriteChange = true;
	Main_Data::game_player->SetSpriteGraphic(sheet, index);
	explicitSpriteChange = false;
	customSpriteSheet = sheet;
	customSpriteIndex = index;
}
size_t setOwnSpriteOverrides(const std::string& spec)
{
	const size_t kept = ownSpriteOverrides.Parse(spec);
	// Show the change right away: the sprite is set again, now through the new rules
	if(Main_Data::game_player && !hasCustomSprite() && gameSpriteIndex >= 0)
	{
		Main_Data::game_player->SetSpriteGraphic(gameSpriteSheet, gameSpriteIndex);
	}
	return kept;
}

void rememberGameSprite(const std::string& sheet, int index)
{
	if(explicitSpriteChange)
		return;
	gameSpriteSheet = sheet;
	gameSpriteIndex = index;
	seenGameSprites.Remember(sheet, index);
}

namespace
{
	// Shows (and sends) the chosen custom frames, or else the override's, or none
	void showOwnCustomFrames()
	{
		const FrameChoice& wanted = chosenFrames.Active() ? chosenFrames : overrideFrames;
		if(!wanted.Active())
		{
			if(!ownCustomFrames.Active())
				return;
			ownCustomFrames.Clear();
			OCustomFramesPacket packet("", {});
			sendMessage((unsigned char*)&packet, packet.ByteLength());
			return;
		}
		// The same frames again: the other players already have them (and get them again with
		// the rest of the state when the connection is made anew), so nothing is sent
		const bool unchanged = ownCustomFrames.Active() && ownCustomFrames.sheet == wanted.sheet &&
			ownCustomFrames.frames == wanted.frames && ownCustomFrames.directional == wanted.directional;
		if(!ownCustomFrames.Set(wanted.sheet, wanted.frames, wanted.directional) || unchanged)
			return;
		OCustomFramesPacket packet(wanted.sheet, wanted.frames, wanted.directional);
		sendMessage((unsigned char*)&packet, packet.ByteLength());
	}

	void setOverrideFrames(const SpriteOverride* rule)
	{
		if(rule && !rule->frames.empty() && rule->to_sheet.length() < max_custom_frames_sheet_name_length)
		{
			overrideFrames.sheet = rule->to_sheet;
			overrideFrames.frames = rule->frames;
			overrideFrames.directional = rule->frames_directional;
		}
		else
		{
			overrideFrames = FrameChoice();
		}
		showOwnCustomFrames();
	}
}

bool applySpriteOverride(std::string& sheet, int& index)
{
	// A sprite chosen on purpose (picker) is shown as it is
	const SpriteOverride* rule = explicitSpriteChange ? nullptr : ownSpriteOverrides.Resolve(sheet, index);
	// An override to a frame set shows its frames; any other sprite ends them
	setOverrideFrames(rule);
	return rule != nullptr;
}

std::string getOwnGameSprite()
{
	if(gameSpriteIndex < 0)
		return "";
	return gameSpriteSheet + "\t" + std::to_string(gameSpriteIndex);
}

std::string getOwnGameSprites()
{
	return seenGameSprites.ToText();
}

void clearOwnGameSprites()
{
	seenGameSprites.Clear();
}

CustomFrameSet& getOwnCustomFrames()
{
	return ownCustomFrames;
}

bool setOwnCustomFrames(const std::string& sheet, const std::string& spec)
{
	if(sheet.empty() || sheet.length() >= max_custom_frames_sheet_name_length)
		return false;
	std::vector<CustomFrame> frames;
	bool directional = false;
	if(!CustomFrameSet::ParseSpec(spec, frames, &directional))
		return false;
	chosenFrames.sheet = sheet;
	chosenFrames.frames = std::move(frames);
	chosenFrames.directional = directional;
	showOwnCustomFrames();
	return true;
}

void clearOwnCustomFrames()
{
	chosenFrames = FrameChoice();
	// An override to a frame set may still want its frames
	showOwnCustomFrames();
}

void restoreRealSprite()
{
	customSpriteSheet = "";
	customSpriteIndex = -1;
	if(!realSpriteSheet.empty() && realSpriteIndex >= 0)
	{
		Main_Data::game_player->SetSpriteGraphic(realSpriteSheet, realSpriteIndex);
	}
}
void storeRealSprite(const std::string& sheet, int index)
{
	realSpriteSheet = sheet;
	realSpriteIndex = index;
	Output::Debug("[Multiplayer] {}", sheet);
}

void getCustomSprite(std::string& sheet, int& index)
{
	sheet = customSpriteSheet;
	index = customSpriteIndex;
}

namespace Settings {

	bool Reconnect(Input::InputButton action) {
		ConnectionReconnect();
		return true;
	}

	bool ToggleGlobalChatVisibility(Input::InputButton action) {
		Chat_Integrated::refresh();
		Chat_Integrated::toggleGlobalChat();
		return true;
	}

}

namespace {
	std::unordered_set<uint64_t> mutedPlayers;
}

void mutePlayer(uint64_t userId)
{
	if(userId != 0)
	{
		mutedPlayers.insert(userId);
	}
}

void unmutePlayer(uint64_t userId)
{
	mutedPlayers.erase(userId);
}

void clearMutedPlayers()
{
	mutedPlayers.clear();
}

bool isPlayerMuted(uint64_t userId)
{
	return userId != 0 && mutedPlayers.find(userId) != mutedPlayers.end();
}