/*
 * This file is part of EasyRPG Player.
 *
 * EasyRPG Player is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * EasyRPG Player is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with EasyRPG Player. If not, see <http://www.gnu.org/licenses/>.
 */

#ifndef EP_SPRITE_CHARACTER_H
#define EP_SPRITE_CHARACTER_H

// Headers
#include "sprite.h"
#include <cstdint>
#include <pixman.h>
#include <string>
#include <vector>
#include "async_handler.h"
#include "multiplayer/customframes.h"

class Game_Character;
class FileRequestAsync;
struct FileRequestResult;

/**
 * Sprite character class.
 */
class Sprite_Character : public Sprite {
public:
	/**
	 * Constructor.
	 *
	 * @param character game character to display
	 * @param x_offset X Render offset when being a clone
	 * @param y_offset Y Render offset when being a clone
	 */
	Sprite_Character(Game_Character* character, int x_offset = 0, int y_offset = 0);
	~Sprite_Character() override;

	void Draw(Bitmap& dst) override;

	/**
	 * Updates sprite state.
	 */
	void Update();

	/**
	 * Multiplayer: extra opacity factor (0-255) applied on top of the
	 * character opacity, used to fade other players in and out.
	 */
	void SetFadeAlpha(int alpha) { fade_alpha = alpha; }

	/**
	 * Accumulates occlusion onto this sprite from the given occluding sprite.
	 * Exits early if this sprite is already drawn below the occluder or if
	 * their screen-space bounding boxes do not intersect.
	 */
	void OccludeBy(Sprite_Character& occluder);

	/**
	 * Clears any accumulated occlusion on this sprite, restoring full visibility.
	 */
	void ResetOcclusion();

	/**
	 * Updates the attached character pointer when Game_Character is moved or destroyed.
	 */
	void OnCharacterMoved(Game_Character* new_character);

	/**
	 * Gets game character.
	 *
	 * @return game character.
	 */
	Game_Character* GetCharacter();
	Rect GetCurrentFrameRect() const;

	 /**
	  * Sets game character.
	  *
	  * @param character new game character.
	  */
	void SetCharacter(Game_Character* character);

	/**
	 * Returns a Rect describing the boundaries for a single character
	 *
	 * @param name name of charset
	 * @param index index of character
	 * @param bitmap_rect The dimensions of the charset bitmap
	 *
	 * @return Rect describing image sub region containing character frames.
	 */
	static Rect GetCharacterRect(std::string_view name, int index, Rect bitmap_rect);

	/**
	 * Called when the map chipset is changed by an event
	 */
	void ChipsetUpdated();

private:
	Game_Character* character;

	int tile_id;
	std::string character_name;
	int character_index;

	int chara_width;
	int chara_height;

	// Multiplayer: custom frames (see multiplayer/customframes.h). The sprite
	// keeps the set its bitmap was loaded for, so a change made by the character
	// never mixes with a bitmap that is still loading. A frame is a cell of the
	// 12 x 8 charset grid, its size comes from the loaded sheet.
	int custom_version = 0;
	bool custom_mode = false;
	std::vector<CustomFrame> custom_frame_list;
	// The list is 4 directions x 3 steps: the frame follows facing and walk step
	bool custom_directional = false;
	int custom_cell_width = 0;
	int custom_cell_height = 0;
	Rect GetCustomFrameRect() const;
	void ApplyCustomFrame();

	/** Returns true for charset sprites; false for tiles. */
	bool UsesCharset() const;

	int x_offset = 0;
	int y_offset = 0;
	bool refresh_bitmap = false;
	int fade_alpha = 255;

	std::vector<uint8_t> occlusion_mask;
	std::vector<pixman_box32_t> region_boxes;
	pixman_region32_t local_visible_region{};
	pixman_region32_t draw_clip_region{};
	int mask_width = 0;
	int mask_height = 0;
	int visible_pixel_count = 0;
	bool has_occlusion = false;
	bool occlusion_region_dirty = false;

	bool SyncGraphicIfNeeded();
	bool IsDrawnBelow(const Sprite_Character& occluder) const;
	bool ComputeScreenGeometry(Rect& out_src_rect, Rect& out_screen_bounds) const;
	void ResizeOcclusionMask(int new_width, int new_height);
	void RebuildLocalVisibleRegion();
	bool PrepareClipRegion(const Rect& dst_rect, const Rect& canvas_rect);

	void OnTileSpriteReady(FileRequestResult*);
	void OnCharSpriteReady(FileRequestResult*);

	FileRequestBinding request_id;
};

#endif
