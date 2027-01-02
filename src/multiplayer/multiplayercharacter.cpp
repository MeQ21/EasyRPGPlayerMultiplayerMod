#include "multiplayercharacter.h"
#include "main_data.h"
#include "output.h"
#include "drawable_mgr.h"
#include "scene_map.h"
#include "game_system.h"
#include "game_screen.h"
#include "cache.h"
#include "font.h"
#include "text.h"
#include "async_handler.h"
#include "nametags.h"
#include "teleport_finder.h"
#include "event_id_display.h"
#include <algorithm>
#include <cmath>
#include "settings.h"
#include "multiplayerstate.h"
#include "multiplayerparty.h"
#include "nametagscache.h"
#include "tilemap_layer.h"
#include "player.h"
#include "utils.h"
#include "connection.h"
#include "packets/playerpushpacket.h"
#include <lcf/data.h>
#include <lcf/reader_util.h>
#include <limits>
#ifdef __EMSCRIPTEN__
#include <emscripten.h>
#endif
#define MOVE_QUEUE_CAPACITY 8

namespace {
class MultiplayerBattleAnimationMap : public BattleAnimationMap {
public:
	MultiplayerBattleAnimationMap(const lcf::rpg::Animation& anim, MultiplayerCharacter& target, bool global)
		: BattleAnimationMap(anim, target, global), mp_target(&target) {}

	void Draw(Bitmap& dst) override {
		if (!mp_target->IsConfirmed() || !mp_target->IsVisible()) {
			return;
		}
		BattleAnimationMap::Draw(dst);
	}

protected:
	void ProcessAnimationTiming(const lcf::rpg::AnimationTiming& timing) override {
		mp_target->PlaySound(timing.se);
		if (IsOnlySound()) {
			return;
		}
		ProcessAnimationFlash(timing);
	}

	void UpdateScreenFlash() override {
		// Do not flash the local player's screen for another player's animation.
	}

	void UpdateTargetFlash() override {
		int r, g, b, p;
		UpdateFlashGeneric(target_flash_timing, r, g, b, p);
		if (r > 0 || g > 0 || b > 0 || p > 0) {
			FlashTargets(r, g, b, p);
		}
	}

private:
	MultiplayerCharacter* mp_target;
};

struct DisconnectingArrow {
	std::unique_ptr<Sprite> sprite;
	int alpha = 0;
};
static std::vector<DisconnectingArrow> disconnecting_arrows;

int GetClosestWrappedCoordinate(int coordinate, int origin, int map_size, bool loops) {
	if (!loops || map_size <= 0) {
		return coordinate;
	}

	const int delta = coordinate - origin;
	return origin + Utils::PositiveModulo(delta + map_size / 2, map_size) - map_size / 2;
}
}

void MultiplayerCharacter::MultiplayerMove(const IPositionPacket& packet) 
{
	this->moveQueue.push(packet);
	if(moveQueue.size() > MOVE_QUEUE_CAPACITY)
		moveQueue.pop();
}

void MultiplayerCharacter::Update() 
{
	SetProcessed(false);
	Game_Character::Update();

	if (!this->sprite) {
		auto scene_map = Scene::Find(Scene::SceneType::Map);
		if (scene_map) {
			auto old_list = &DrawableMgr::GetLocalList();
			DrawableMgr::SetLocalList(&scene_map->GetDrawableList());
			this->sprite = std::make_unique<Sprite_Character>(this);
			DrawableMgr::SetLocalList(old_list);
		}
	}

	if (!this->nametag_sprite) {
		auto scene_map = Scene::Find(Scene::SceneType::Map);
		if (scene_map) {
			auto old_list = &DrawableMgr::GetLocalList();
			DrawableMgr::SetLocalList(&scene_map->GetDrawableList());
			this->nametag_sprite = std::make_unique<Nametags::NametagSprite>();
			DrawableMgr::SetLocalList(old_list);
			Nametags::UpdateNametagBitmap(*this->nametag_sprite, this->nametag,
				this->system_graphic_ready ? this->systemname : std::string(), this);
		}
	}

	if (!this->offscreen_arrow_sprite) {
		auto scene_map = Scene::Find(Scene::SceneType::Map);
		if (scene_map) {
			auto old_list = &DrawableMgr::GetLocalList();
			DrawableMgr::SetLocalList(&scene_map->GetDrawableList());
			this->offscreen_arrow_sprite = std::make_unique<Nametags::NametagSprite>();
			DrawableMgr::SetLocalList(old_list);
			this->offscreen_arrow_sprite->SetVisible(false);
			UpdateOffscreenArrowBitmap();
		}
	}

	// Our view of their tile against theirs decides their draw depth
	const bool ours = NpcSync::isCoveredAt(this->GetX(), this->GetY());
	this->coverState = (ours && !theirCovered) ? 1 : (!ours && theirCovered) ? -1 : 0;

	if (this->sprite) {
		if (Main_Data::game_player) {
			this->SetLayer(Main_Data::game_player->GetLayer());
		}
		this->sprite->SetFlashEffect(Main_Data::game_screen->GetFlashColor());
		this->sprite->SetTone(Main_Data::game_screen->GetTone());
	}

	if (flashR || flashG || flashB || flashP || flashT) 
	{
		this->Flash(flashR, flashG, flashB, flashP, flashT);
	}

	if (this->sprite)
	{
		// Fade in when appearing/teleporting and out when hidden, like the nametag
		const bool shown = this->confirmed && this->IsVisible();
		int fade = this->sprite_fade.Update(shown, this->GetX(), this->GetY());
		if (shown)
		{
			this->sprite->Update();
			this->sprite->SetFlashEffect(this->GetFlashColor());
		}
		this->sprite->SetFadeAlpha(fade);
		this->sprite->SetVisible(fade > 0);
	}

	if (this->nametag_sprite) {
		bool visible = getShouldDisplayNametags() && this->confirmed && this->IsVisible() && !this->nametag.empty();
		int fade = this->nametag_fade.Update(visible, this->GetX(), this->GetY());
		Nametags::ApplyFade(*this->nametag_sprite, fade, this->GetOpacity());
		if (fade > 0) {
			unsigned int stackHeight = 0;
			if(getShouldDisplayOwnNametag() && this->GetX() == Main_Data::game_player->GetX() && this->GetY() == Main_Data::game_player->GetY()) 
			{
				stackHeight++;
			}
			for(auto[id, character] : characters) 
			{
				if(id > this->id && character->confirmed && character->GetX() == this->GetX() && character->GetY() == this->GetY())
				{
					stackHeight++;
				}
			}
			this->nametag_sprite->SetX(this->GetScreenX());
			this->nametag_sprite->SetY(this->GetScreenY() - Nametags::OFFSET_Y - Nametags::STACK_HEIGHT * stackHeight);
			this->nametag_sprite->SetZ(Priority_EventsAbove + 1000);
			this->nametag_sprite->SetTone(Main_Data::game_screen->GetTone());
			this->nametag_sprite->SetFlashEffect(this->GetFlashColor());
		}
	}

	UpdateOffscreenArrow();

	if (this->IsStopping() && !moveQueue.empty()) 
	{
		unsigned int nextX;
		unsigned int nextY;
		unsigned int covered;
		unsigned int transparency;
		unsigned int facing;
		unpackIPositionPacket(nextX, nextY, covered, facing, transparency, moveQueue.front());
		moveQueue.pop();

		int dx = nextX - GetX();
		int dy = nextY - GetY();

		dx += 1;
		dy += 1;

		if (dx >= 0 && dy >= 0 && dx <= 2 && dy <= 2) {

			const int directions[3][3] = 
			{
				{Direction::UpLeft, 	Direction::Up, 		Direction::UpRight		},
				{Direction::Left, 		-1, 				Direction::Right		},
				{Direction::DownLeft,	Direction::Down, 	Direction::DownRight	}
			};

			int direction = directions[dy][dx];
			if (direction != -1)
				Move(direction);
		} 
		else 
		{
			SetX(nextX);
			SetY(nextY);
		}
		this->SetCovered(covered);
		//this->SetTransparency(transparency);
		//this->SetFacing(facing);
	}

	auto scene_map = Scene::Find(Scene::SceneType::Map);
	text_bubbles.Update();

	if (typing_bubble) {
		if (!Settings::typingStatusAnimation) {
			ClearTyping();
		} else {
			typing_bubble->Update();
			if (typing_bubble->IsFinished()) {
				ClearTyping();
			}
		}
	}

	for (auto it = battle_animations.begin(); it != battle_animations.end(); ) {
		(*it)->Update();
		if ((*it)->IsDone()) {
			auto old_list = &DrawableMgr::GetLocalList();
			if (scene_map) {
				DrawableMgr::SetLocalList(&scene_map->GetDrawableList());
			}
			it = battle_animations.erase(it);
			if (scene_map) {
				DrawableMgr::SetLocalList(old_list);
			}
		} else {
			++it;
		}
	}
}

void MultiplayerCharacter::UpdateNextMovementAction() {};

MultiplayerCharacter::MultiplayerCharacter(uint64_t id) : Game_PlayerBase(MPlayer)
{
	for(int i = 0; i < ACTOR_SLOTS; i++) 
	{
		actors[i] = nullptr;
	}
	//Uncomment to show user id as nametag for debugging 
	//this->nametag = std::to_string(id);
	this->systemname = (std::string)Main_Data::game_system->GetSystemName();
	this->id = id;
	this->SetSpriteGraphic(Main_Data::game_player->GetSpriteName(), Main_Data::game_player->GetSpriteIndex());
	this->SetX(Main_Data::game_player->GetX());
	this->SetY(Main_Data::game_player->GetY());
	this->SetLayer(Main_Data::game_player->GetLayer());
	this->SetMoveSpeed(Main_Data::game_player->GetMoveSpeed());
	this->SetMoveFrequency(Main_Data::game_player->GetMoveFrequency());
	this->SetThrough(true);

	auto old_list = &DrawableMgr::GetLocalList();
	auto scene_map = Scene::Find(Scene::SceneType::Map);
	if (scene_map) {
		DrawableMgr::SetLocalList(&scene_map->GetDrawableList());
	}
	sprite = std::make_unique<Sprite_Character>(this);
	nametag_sprite = std::make_unique<Nametags::NametagSprite>();
	offscreen_arrow_sprite = std::make_unique<Nametags::NametagSprite>();
	if (scene_map) {
		DrawableMgr::SetLocalList(old_list);
	}

	SetFlash(255, 255, 255, 0, 0);
	Nametags::UpdateNametagBitmap(*this->nametag_sprite, this->nametag, this->systemname, this);
	offscreen_arrow_sprite->SetVisible(false);
	UpdateOffscreenArrowBitmap();
	Output::Debug("[Multiplayer] New Multiplayer Character Created, id: {}.", id);
	
	#ifdef __EMSCRIPTEN__
	if (this->id != 0) {
		std::string userIdStr = std::to_string(this->id);
		EM_ASM({
			const accountId = UTF8ToString($0);
			(async () => {
				try {
					const user = await window.parent.EasyRPGMultiplayer.getUsernameById(accountId);

					if (!user || !user.username || !user.id)
						return;

					window.easyrpgPlayer.setUserNametagById(accountId, user.username);
				} catch (error) {
					console.error("Failed to load username:", error);
				}
			})();
		}, userIdStr.c_str());
	}
	#endif
}

MultiplayerCharacter::~MultiplayerCharacter() 
{
	auto old_list = &DrawableMgr::GetLocalList();
	auto scene_map = Scene::Find(Scene::SceneType::Map);
	if (scene_map) {
		DrawableMgr::SetLocalList(&scene_map->GetDrawableList());
	}
	sprite.reset();
	nametag_sprite.reset();
	offscreen_arrow_sprite.reset();
	battle_animations.clear();
	text_bubbles.Clear();
	typing_bubble.reset();
	for (int i = 0; i < ACTOR_SLOTS; i++) 
	{
		delete actors[i];
		actors[i] = nullptr;
	}
	if (scene_map) {
		DrawableMgr::SetLocalList(old_list);
	}
}

void MultiplayerCharacter::OnSystemGraphicReady(FileRequestResult* result) 
{
	if (result && result->success) {
		system_graphic_ready = true;
		Nametags::UpdateNametagBitmap(*this->nametag_sprite, this->nametag, this->systemname, this);
		UpdateOffscreenArrowBitmap();
	}
}

void MultiplayerCharacter::UpdateOffscreenArrowBitmap()
{
	if (!this->offscreen_arrow_sprite) {
		return;
	}
	BitmapRef system;
	if (this->system_graphic_ready && !this->systemname.empty()) {
		system = Cache::System(this->systemname);
	}
	if (!system) {
		system = Cache::SystemOrBlack();
	}
	this->offscreen_arrow_sprite->SetBitmap(system);
	this->offscreen_arrow_sprite->SetSrcRect(Rect(40, 8, 16, 8));
	this->offscreen_arrow_sprite->SetOx(8);
	this->offscreen_arrow_sprite->SetOy(4);
}

void MultiplayerCharacter::UpdateOffscreenArrow()
{
	if (!this->offscreen_arrow_sprite) {
		return;
	}

	const int screen_w = Player::screen_width;
	const int screen_h = Player::screen_height;
	const double cx = screen_w * 0.5;
	const double cy = screen_h * 0.5;

	const int player_x = Main_Data::game_player->GetScreenX();
	const int player_y = Main_Data::game_player->GetScreenY();
	const int char_x = GetClosestWrappedCoordinate(
		this->GetScreenX(), player_x, Game_Map::GetTilesX() * TILE_SIZE, Game_Map::LoopHorizontal());
	const int char_y = GetClosestWrappedCoordinate(
		this->GetScreenY(), player_y, Game_Map::GetTilesY() * TILE_SIZE, Game_Map::LoopVertical());

	const bool offscreen =
		(char_x + 12 <= 0) ||
		(char_x - 12 >= screen_w) ||
		(char_y <= 0) ||
		(char_y - 32 >= screen_h);

	const bool should_show = Settings::offscreenArrows && this->confirmed && this->IsVisible() && offscreen;

	if (Nametags::IsScreenTransitioning()) {
		this->offscreen_arrow_alpha = 0;
	} else {
		constexpr int step = (255 + Nametags::FADE_FRAMES - 1) / Nametags::FADE_FRAMES;
		this->offscreen_arrow_alpha = std::clamp(
			this->offscreen_arrow_alpha + (should_show ? step : -step),
			0, 255
		);
	}

	this->offscreen_arrow_sprite->SetVisible(this->offscreen_arrow_alpha > 0);
	this->offscreen_arrow_sprite->SetOpacity(this->offscreen_arrow_alpha, this->offscreen_arrow_alpha);

	if (this->offscreen_arrow_alpha > 0) {
		if (offscreen) {
			const double dx = static_cast<double>(char_x) - cx;
			const double dy = static_cast<double>(char_y - TILE_SIZE) - cy;
			if (dx != 0.0 || dy != 0.0) {
				constexpr double margin = 6.0;
				const double half_w = std::max(1.0, cx - margin);
				const double half_h = std::max(1.0, cy - margin);
				const double tx_edge = (dx != 0.0) ? (half_w / std::abs(dx)) : std::numeric_limits<double>::infinity();
				const double ty_edge = (dy != 0.0) ? (half_h / std::abs(dy)) : std::numeric_limits<double>::infinity();
				const double t = std::min(tx_edge, ty_edge);

				double angle = 0.0;
				if (tx_edge < ty_edge) {
					angle = (dx > 0.0) ? (M_PI * 0.5) : (-M_PI * 0.5);
				} else {
					angle = (dy > 0.0) ? M_PI : 0.0;
				}

				this->offscreen_arrow_sprite->SetX(static_cast<int>(std::lround(cx + dx * t)));
				this->offscreen_arrow_sprite->SetY(static_cast<int>(std::lround(cy + dy * t)));
				this->offscreen_arrow_sprite->SetAngle(angle);
			}
		}
		this->offscreen_arrow_sprite->SetZ(Priority_EventsAbove + 1001);
		this->offscreen_arrow_sprite->SetTone(Main_Data::game_screen->GetTone());
		this->offscreen_arrow_sprite->SetFlashEffect(this->GetFlashColor());
	}
}

void MultiplayerCharacter::SetSystem(const std::string& newsystem) 
{
	if (this->systemname != newsystem) {
		this->systemname = newsystem;
		if (!this->systemname.empty()) {
			system_graphic_ready = false;
			FileRequestAsync* request = AsyncHandler::RequestFile("System", this->systemname);
			request->SetGraphicFile(true);
			system_request_id = request->Bind(&MultiplayerCharacter::OnSystemGraphicReady, this);
			request->Start();
		} else {
			system_graphic_ready = true;
			Nametags::UpdateNametagBitmap(*this->nametag_sprite, this->nametag,
				this->system_graphic_ready ? this->systemname : std::string(), this);
			UpdateOffscreenArrowBitmap();
		}
	}
}

void MultiplayerCharacter::SetNametag(const std::string& newnametag) 
{
	if (this->nametag != newnametag) {
		this->nametag = newnametag;
		Nametags::UpdateNametagBitmap(*this->nametag_sprite, this->nametag,
			this->system_graphic_ready ? this->systemname : std::string(), this);
	}
}

void MultiplayerCharacter::MakeCharacter(uint64_t id)
{
	characters[id] = std::make_shared<MultiplayerCharacter>(id);
	characters[id]->Confirm();
}

Drawable::Z_t MultiplayerCharacter::GetScreenZ(int x_offset, int y_offset) const
{
	const Drawable::Z_t z = Game_Character::GetScreenZ(x_offset, y_offset + 1);
	if (coverState > 0) {
		// Above "above hero" events, below flying ones. Players still sort by y.
		return (z & ((1ULL << z_offset) - 1)) + Priority_EventsAbove + (1ULL << (z_offset - 1));
	}
	if (coverState < 0) {
		// Between the lower tile layer and the upper one (see TilemapLayer)
		return Priority_TilesetBelow + 0x100;
	}
	return z;
}

void MultiplayerCharacter::UpdateCharacters() 
{
	for(auto map_pair : characters)
	{
		// Never update an empty entry, that would crash the game
		if(map_pair.second)
			map_pair.second->Update();
	}

	if (!disconnecting_arrows.empty()) {
		auto old_list = &DrawableMgr::GetLocalList();
		auto scene_map = Scene::Find(Scene::SceneType::Map);
		if (scene_map) {
			DrawableMgr::SetLocalList(&scene_map->GetDrawableList());
		}
		constexpr int step = (255 + Nametags::FADE_FRAMES - 1) / Nametags::FADE_FRAMES;
		const bool transitioning = Nametags::IsScreenTransitioning();
		for (auto it = disconnecting_arrows.begin(); it != disconnecting_arrows.end(); ) {
			it->alpha = transitioning ? 0 : std::max(0, it->alpha - step);
			if (it->alpha <= 0 || !it->sprite) {
				it = disconnecting_arrows.erase(it);
			} else {
				it->sprite->SetVisible(true);
				it->sprite->SetOpacity(it->alpha, it->alpha);
				++it;
			}
		}
		if (scene_map) {
			DrawableMgr::SetLocalList(old_list);
		}
	}
}

void MultiplayerCharacter::RemovePlayer(uint64_t id) 
{
	auto characterIterator = characters.find(id);
	if(characterIterator == characters.cend()) 
	{
		Output::Debug("[Multiplayer] Trying to remove non existing multiplayer character with id: {}", id);
		return;
	}

	auto old_list = &DrawableMgr::GetLocalList();
	auto scene_map = Scene::Find(Scene::SceneType::Map);
	if (scene_map) {
		DrawableMgr::SetLocalList(&scene_map->GetDrawableList());
	}
	auto& ch = characterIterator->second;
	if (ch && ch->offscreen_arrow_sprite && ch->offscreen_arrow_alpha > 0 && scene_map && !Nametags::IsScreenTransitioning()) {
		disconnecting_arrows.push_back({std::move(ch->offscreen_arrow_sprite), ch->offscreen_arrow_alpha});
		ch->offscreen_arrow_alpha = 0;
	}
	characters.erase(characterIterator);
	NpcSync::clearPlayerEventLayers(id);
	if (scene_map) {
		DrawableMgr::SetLocalList(old_list);
	}
	Output::Debug("[Multiplayer] Removed player, id: {}.", id);
}

std::shared_ptr<MultiplayerCharacter> MultiplayerCharacter::GetPlayer(uint64_t id) 
{
	auto characterIterator = characters.find(id);
	if(characterIterator == characters.cend()) 
		return std::shared_ptr<MultiplayerCharacter>(nullptr);
	
	return (*characterIterator).second;
}

void MultiplayerCharacter::RequestPushInFront(const Game_Player& player)
{
	if (!Settings::playerCollision) {
		return;
	}

	const int target_x = Game_Map::RoundX(
		player.GetX() + Game_Character::GetDxFromDirection(player.GetDirection()));
	const int target_y = Game_Map::RoundY(
		player.GetY() + Game_Character::GetDyFromDirection(player.GetDirection()));
	for (const auto& entry : characters) {
		const auto& other = entry.second;
		if (!other || !other->IsConfirmed() || !other->IsVisible()
				|| Game_Map::RoundX(other->GetX()) != target_x
				|| Game_Map::RoundY(other->GetY()) != target_y) {
			continue;
		}

		sendPacket(OPlayerPushRequestPacket(entry.first, static_cast<unsigned char>(player.GetDirection())));
		return;
	}
}

void MultiplayerCharacter::ClearCharacters() 
{
	auto old_list = &DrawableMgr::GetLocalList();
	auto scene_map = Scene::Find(Scene::SceneType::Map);
	if (scene_map) {
		DrawableMgr::SetLocalList(&scene_map->GetDrawableList());
	}
	characters.clear();
	disconnecting_arrows.clear();
	if (scene_map) {
		DrawableMgr::SetLocalList(old_list);
	}
}

float MultiplayerCharacter::GetDistanceToPlayer() 
{
	auto& player = Main_Data::game_player;
	auto& map = Game_Map::GetMap();

	float dx1 = player->GetX() - this->GetX();
	float dy1 = player->GetY() - this->GetY();
	
	float dx2 = player->GetX() - (this->GetX() - map.width);
	float dy2 = player->GetY() - (this->GetY() - map.height);

	float dx = std::min(dx1, dx2);
	float dy = std::min(dy1, dy2);

	return std::sqrt(dx * dx + dy * dy);
}

void MultiplayerCharacter::PlaySound(lcf::rpg::Sound sound) 
{
	// "SFX sync" off: other players' sounds are not played
	if (!Settings::sfxSync) {
		return;
	}
	float l = GetDistanceToPlayer();

	sound.volume = sound.volume * ((float)Settings::sfxVolume) * 0.01f * std::max(1.0f - l / ((float)std::max(Settings::sfxDistance, 1)), 0.0f);

	Main_Data::game_system->SePlay(sound);
}

std::map<uint64_t, std::shared_ptr<MultiplayerCharacter>> MultiplayerCharacter::characters = std::map<uint64_t, std::shared_ptr<MultiplayerCharacter>>();

void FullresDrawPass(BitmapRef&, int) 
{
}

void MultiplayerCharacter::UpdateActor(IActorInfoPacket* packet, int actorIndex) 
{
	if(!this->actors[actorIndex]) this->actors[actorIndex] = new Game_Actor(0);
	Game_Actor& actor = *this->actors[actorIndex];

	actor.SetBaseMaxHp(packet->baseMaxHp);
	actor.SetBaseMaxSp(packet->baseMaxSp);
	actor.SetHp(packet->currentHp);
	actor.SetSp(packet->currentSp);
	actor.SetName(std::string(packet->name));
	actor.SetTitle(std::string(packet->title));
	actor.SetSprite(AsyncHandler::GetResourceName("charset", packet->spriteResourceId), (int)packet->spriteId, false);
	actor.SetFace(AsyncHandler::GetResourceName("faceset", packet->faceResourceId), (int)packet->faceId);
	actor.SetLevel(packet->level);
}

std::vector<Game_Actor*> MultiplayerCharacter::GetAllParties() 
{
	std::vector<Game_Actor*> mpPartyActors;
	for(auto& character : characters) 
	{
		for(int i = 0; i < ACTOR_SLOTS; i++) 
		{
			if(character.second->actors[i]) 
			{
				mpPartyActors.push_back(character.second->actors[i]);
			}
		}
	}
	return mpPartyActors;
}

void MultiplayerCharacter::CreateMessageBubble(const std::string text) 
{
	text_bubbles.Add(text, this);
}

void MultiplayerCharacter::ShowBattleAnimation(int animation_id, bool global, int start_frame)
{
	(void)global;
	const lcf::rpg::Animation* anim = lcf::ReaderUtil::GetElement(lcf::Data::animations, animation_id);
	if (!anim) {
		Output::Warning("MultiplayerCharacter::ShowBattleAnimation: Invalid battle animation ID {}", animation_id);
		return;
	}

	auto scene_map = Scene::Find(Scene::SceneType::Map);
	if (!scene_map) {
		return;
	}

	auto old_list = &DrawableMgr::GetLocalList();
	DrawableMgr::SetLocalList(&scene_map->GetDrawableList());
	auto instance = std::make_unique<MultiplayerBattleAnimationMap>(*anim, *this, false);
	if (start_frame > 0) {
		instance->SetFrame(start_frame);
	}
	if (!instance->IsDone()) {
		battle_animations.push_back(std::move(instance));
	}
	DrawableMgr::SetLocalList(old_list);
}

void MultiplayerCharacter::OnMapDispose() 
{
	ClearCharacters();
	Multiplayer::ClearTeleportDirections();
	clearEventIdsDisplay();
}

int MultiplayerCharacter::GetPlayerCount() 
{
	int count = 1;
	for(const auto& entry : MultiplayerCharacter::characters)
	{
		if(entry.second->IsConfirmed())
			count++;
	}
	return count;
}

int MultiplayerCharacter::GetMoveSpeed() const
{
	if(moveQueue.size() < MOVE_QUEUE_CAPACITY / 3) 
	{
		return data()->move_speed;
	}
	return 6;
}


void MultiplayerCharacter::SetTyping(bool typing)
{
	if(!typing && !typing_bubble)
	{
		return;
	}
	if(!typing_bubble)
	{
		MapDrawableListScope scope;
		typing_bubble = std::make_unique<TypingBubble>(this);
	}
	typing_bubble->SetActive(typing);
}

void MultiplayerCharacter::ClearTyping()
{
	if(typing_bubble)
	{
		MapDrawableListScope scope;
		typing_bubble.reset();
	}
}
