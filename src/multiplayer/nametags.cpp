#include "nametags.h"
#include <algorithm>
#include <cstdlib>
#include "game_character.h"
#include "sprite.h"
#include "game_player.h"
#include "main_data.h"
#include "drawable_mgr.h"
#include "scene_map.h"
#include "game_system.h"
#include "game_screen.h"
#include "game_map.h"
#include "cache.h"
#include "transition.h"
namespace Nametags 
{
	void UpdateNametagBitmap(Sprite& nametag_sprite, const std::string& nametagUntruncated, const std::string& systemname, const Game_Character* character)
	{
		std::string nametag = nametagUntruncated.substr(0, 8);
		if (nametag.empty()) {
			nametag_sprite.SetBitmap(nullptr);
			return;
		}

		FontRef font = Font::Tiny();
		if (!font) {
			return;
		}

		Rect text_size = Text::GetSize(*font, nametag);
		if (text_size.width <= 0 || text_size.height <= 0) {
			return;
		}

		BitmapRef system;
		if (!systemname.empty()) {
			system = Cache::System(systemname);
		}
		if (!system) {
			system = Cache::SystemOrBlack();
		}

		constexpr int padding = 0;
		int w = text_size.width + padding * 2;
		int h = text_size.height + padding * 2;

		BitmapRef bmp = Bitmap::Create(w, h, Color(0, 0, 0, 0));
		if (!bmp) {
			return;
		}

		Text::Draw(*bmp, padding, padding, *font, *system, 0, nametag);

		nametag_sprite.SetBitmap(bmp);
		nametag_sprite.SetOx(w / 2);
		nametag_sprite.SetOy(h);
	}
}
namespace Nametags
{
	// Tiles between two positions on one axis. On a looping map, walking over
	// the edge jumps from the last tile to the first: count the short way
	// around so that isn't mistaken for a teleport.
	static int TileDistance(int a, int b, bool loops, int map_size)
	{
		int distance = std::abs(a - b);
		if (loops && map_size > 0) {
			distance %= map_size;
			distance = std::min(distance, map_size - distance);
		}
		return distance;
	}

	int Fade::Update(bool visible, int tile_x, int tile_y)
	{
		const int dx = TileDistance(tile_x, last_x, Game_Map::LoopHorizontal(), Game_Map::GetTilesX());
		const int dy = TileDistance(tile_y, last_y, Game_Map::LoopVertical(), Game_Map::GetTilesY());
		if (has_position && (dx > 1 || dy > 1)) {
			// Teleported or just placed: don't let the nametag jump, fade it in again here
			alpha = 0;
		}
		has_position = true;
		last_x = tile_x;
		last_y = tile_y;

		// Screen transitions draw snapshots of the screen on top of everything.
		// Stay hidden until the screen is fully shown, then fade in.
		if (IsScreenTransitioning()) {
			alpha = 0;
			return alpha;
		}

		const int step = (255 + FADE_FRAMES - 1) / FADE_FRAMES;
		alpha = std::clamp(alpha + (visible ? step : -step), 0, 255);
		return alpha;
	}

	bool IsScreenTransitioning()
	{
		const auto& transition = Transition::instance();
		return transition.IsActive() || transition.IsErasedNotActive();
	}

	void NametagSprite::Draw(Bitmap& dst)
	{
		// Checked at draw time: the fade-out snapshot is taken before the
		// multiplayer update of that frame could hide the nametag.
		if (IsScreenTransitioning()) {
			return;
		}
		Sprite::Draw(dst);
	}

	void Fade::Reset()
	{
		alpha = 0;
		has_position = false;
	}

	void ApplyFade(Sprite& nametag_sprite, int fade_alpha, int character_opacity)
	{
		nametag_sprite.SetVisible(fade_alpha > 0);
		nametag_sprite.SetOpacity(character_opacity * fade_alpha / 255);
	}
}
