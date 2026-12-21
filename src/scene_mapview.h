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

#ifndef EP_SCENE_MAPVIEW_H
#define EP_SCENE_MAPVIEW_H

#include "scene.h"
#include "sprite.h"
#include "tilemap_layer.h"

#include <chrono>
#include <memory>
#include <vector>

class Game_Character;
class Scene_Map;
class Scene_MapView : public Scene {
public:
	Scene_MapView();

	void Start() override;

protected:
	void vUpdate() override;

private:
	struct CharacterSpriteMipmap {
		Game_Character* character = nullptr;
		std::vector<BitmapRef> mipmaps;
		Drawable::Z_t z = 0;
		int origin_x = 0;
		int origin_y = 0;
		int opacity = 255;
		int blend_type = 0;
	};

	void InitializeMap();
	void InitializeCharacterSprites(Scene_Map& map_scene);
	void DrawCharacterSprites(Bitmap& bitmap, bool above_tiles, double render_scale);
	void RedrawMap();
	bool UpdateCamera(bool center_on_cursor = false);
	void UpdateCursorSprite();
	void SetZoom(double zoom);
	int GetMipmapLevel() const;
	int GetViewportWidth() const;
	int GetViewportHeight() const;

	std::unique_ptr<TilemapLayer> lower_tiles;
	std::unique_ptr<TilemapLayer> upper_tiles;
	std::unique_ptr<Sprite> map_sprite;
	std::unique_ptr<Sprite> cursor_sprite;
	std::unique_ptr<Sprite> instructions;
	std::unique_ptr<Sprite> exit_progress;
	std::vector<CharacterSpriteMipmap> character_sprites;
	std::chrono::steady_clock::time_point cancel_started;
	int map_width = 0;
	int map_height = 0;
	int cursor_x = 0;
	int cursor_y = 0;
	int camera_x = 0;
	int camera_y = 0;
	int progress_width = -1;
	double zoom = 1.0;
	double min_zoom = 1.0;
	bool cancel_held = false;
};

#endif
