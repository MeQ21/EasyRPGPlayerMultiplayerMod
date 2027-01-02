#pragma once
#include "game_player.h"
#include "game_party.h"
#include "sprite.h"
#include "sprite_character.h"
#include "battle_animation.h"
#include "packets/actorinfopacket.h"
#include "async_handler.h"
#include <map>
#include <set>
#include <queue>
#include <string>
#include <memory>
#include <cstdint>
#include "textbubble.h"
#include "typingbubble.h"
#include "nametags.h"
#include "packets/positionpacket.h"

class MultiplayerCharacter : public Game_PlayerBase
{
private:
    uint64_t id;
	std::string nametag;
	std::string systemname;
	std::queue<IPositionPacket> moveQueue;
	int flashR, flashG, flashB, flashP, flashT;
	Game_Actor* actors[ACTOR_SLOTS];
	TextBubbleList text_bubbles;
	std::unique_ptr<TypingBubble> typing_bubble;
	std::vector<std::unique_ptr<BattleAnimationMap>> battle_animations;

	FileRequestBinding system_request_id;
	bool system_graphic_ready = true;

	void OnSystemGraphicReady(FileRequestResult* result);
	void UpdateOffscreenArrowBitmap();
	void UpdateOffscreenArrow();

	bool confirmed = false;

	// Cover flag reported by this player. Unknown until received, so false.
	bool theirCovered = false;
	// +1: above what we draw over their tile, -1: below it, 0: as normal
	int coverState = 0;

public:
	inline void Confirm() { confirmed = true; }
	inline bool IsConfirmed() const { return confirmed; }

	std::unique_ptr<Sprite_Character> sprite;
	std::unique_ptr<Sprite> nametag_sprite;
	std::unique_ptr<Sprite> offscreen_arrow_sprite;
	Nametags::Fade nametag_fade;
	Nametags::Fade sprite_fade;
	int offscreen_arrow_alpha = 0;

	MultiplayerCharacter(uint64_t id);
	~MultiplayerCharacter() override;

	// confirmed: the player is known to be in the current room (see `confirmed`)
	static void MakeCharacter(uint64_t id);

	void MultiplayerMove(const IPositionPacket& packet);

	// Their cover flag (see NpcSync::isCoveredAt), received from them
	inline void SetCovered(bool covered) { theirCovered = covered; }
	// Draws them above or below what our game draws over their tile, to match their game
	Drawable::Z_t GetScreenZ(int x_offset, int y_offset) const override;

	void UpdateNextMovementAction() override;

	void Update();

	float GetDistanceToPlayer();

	void PlaySound(lcf::rpg::Sound sound);

	// They started (true) or stopped (false) typing a chat message: shows or fades out their typing bubble
	void SetTyping(bool typing);
	// Removes their typing bubble at once
	void ClearTyping();

	void UpdateActor(IActorInfoPacket* packet, int actorIndex);

	inline void SetFlash(int r, int g, int b, int power, int frames) 
	{
		flashR = r;
		flashG = g;
		flashB = b;
		flashP = power;
		flashT = frames;
	}

	void SetSystem(const std::string& systemname);
	inline const std::string& GetSystem() const { return this->systemname; }
	inline bool IsSystemGraphicReady() const { return this->system_graphic_ready; }

	void SetNametag(const std::string& nametag);
	inline const std::string& GetNametag() const { return this->nametag; }

	static void UpdateCharacters();
	static void ClearCharacters();
	static void RemovePlayer(uint64_t id);

	std::unique_ptr<Game_Party>& GetPlayerParty();
	std::set<uint64_t> GetMyCoopParty();
	
	static std::shared_ptr<MultiplayerCharacter> GetPlayer(uint64_t id);
	static void RequestPushInFront(const Game_Player& player);
	
	static std::map<uint64_t, std::shared_ptr<MultiplayerCharacter>> characters;

	static std::vector<Game_Actor*> GetAllParties();

	static void OnMapDispose();
	void CreateMessageBubble(const std::string text);
	void ShowBattleAnimation(int animation_id, bool global, int start_frame = 0);
	static int GetPlayerCount();
	int GetMoveSpeed() const override;
};
