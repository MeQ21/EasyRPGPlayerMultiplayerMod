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

#include "drawable.h"
#include "point.h"
#include "rect.h"
#include "sprite.h"
#include "tilemap_layer.h"

#include <chrono>
#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <tuple>
#include <vector>

class Game_Character;
class Scene_Map;
class Sprite_Character;

/**
 * Map viewer drawn over the map scene, which owns it (Scene_Map::OpenMapView).
 * The game keeps running underneath; only the keys are taken from it while open.
 * Must be created while the map scene runs, so its sprites belong to that scene.
 *
 * The tiles are rendered into two cached images (below and above the characters),
 * only again when the view scrolls or zooms. The characters (hero, other players,
 * events with a graphic) are live sprites copied every frame from the game's own
 * sprites, so they move and animate like in the game.
 */
class MapView {
public:
	explicit MapView(Scene_Map& map_scene);

	/** Call once per frame from the map scene, before the game update. */
	void Update();

	/** The player left the viewer (hold X). */
	bool IsClosed() const { return closed; }

	/** Map the viewer shows; it must close when the hero is on another map. */
	int GetMapId() const { return map_id; }

private:
	// A game character drawn in the viewer, mirroring the game's sprite
	struct LiveSprite {
		std::unique_ptr<Sprite> sprite;
		BitmapRef source;
		Rect frame;
		int level = -1;
		// Feet position in map pixels, and the game's opacity, from the last frame it was seen
		double world_x = 0.0;
		double world_y = 0.0;
		int opacity_top = 255;
		int opacity_bottom = 255;
		Drawable::Z_t game_z = 0;
		int screen_x = 0;
		int screen_y = 0;
		// Zoomed frame height, to put a name above the head
		int screen_height = 0;
		bool on_screen = false;
		bool seen = false;
	};

	// Another player: their sprite, their name, and a fade out once they are gone
	struct PlayerSprite {
		LiveSprite live;
		std::unique_ptr<Sprite> label;
		std::string name;
		int gone_alpha = 255;
	};

	// A teleport: a pin plus its destination name, drawn at a fixed size
	struct MapMarker {
		std::unique_ptr<Sprite> dot;
		std::unique_ptr<Sprite> label;
		// Thin line from the pin to its name when the name had to be piled away from it
		std::unique_ptr<Sprite> line;
		Point line_from;
		Point line_to;
		// Teleport events this pin stands for; the pin follows them when they move
		std::vector<int> event_ids;
		// World position in map pixels (tile size 16), centre of the tile
		double world_x = 0.0;
		double world_y = 0.0;
		int screen_x = 0;
		int screen_y = 0;
		bool on_screen = false;
	};

	void Start();
	void InitializeMap();
	void InitializeTeleportMarkers();
	void UpdateInput();
	void UpdateMarkers();
	void UpdateLiveSprites();
	bool MirrorSprite(LiveSprite& live, const Sprite_Character& game_sprite, Game_Character& character, int level);
	void PlaceLiveSprite(LiveSprite& live, int alpha);
	const BitmapRef& GetSpriteMipmap(const BitmapRef& source, const Rect& frame, int level);
	void SortLiveSprites();
	bool ToScreen(double world_x, double world_y, int margin, int& screen_x, int& screen_y) const;
	bool PlaceMarker(MapMarker& marker);
	void LayoutLabels();
	void FollowTeleportEvents();
	void RedrawMap();
	bool UpdateCamera(bool center_on_cursor = false);
	void UpdateCursorSprite();
	void SetZoom(double zoom);
	int GetMipmapLevel() const;
	int GetViewportWidth() const;
	int GetViewportHeight() const;

	Scene_Map& map_scene;
	std::unique_ptr<TilemapLayer> lower_tiles;
	std::unique_ptr<TilemapLayer> upper_tiles;
	std::unique_ptr<Sprite> map_sprite;
	std::unique_ptr<Sprite> map_above_sprite;
	std::unique_ptr<Sprite> cursor_sprite;
	std::unique_ptr<Sprite> instructions;
	std::unique_ptr<Sprite> exit_progress;
	std::map<const Sprite_Character*, LiveSprite> event_sprites;
	std::map<uint64_t, PlayerSprite> player_sprites;
	std::unique_ptr<Sprite> self_label;
	const Sprite_Character* self_sprite = nullptr;
	// Downscaled character frames for zooming out: (bitmap, frame x, y, w, h, level)
	std::map<std::tuple<const Bitmap*, int, int, int, int, int>, std::pair<BitmapRef, BitmapRef>> mipmap_cache;
	std::vector<MapMarker> teleport_markers;
	bool labels_dirty = true;
	int marker_camera_x = -1;
	int marker_camera_y = -1;
	double marker_zoom = 0.0;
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
	bool closed = false;
	int map_id = 0;
};

#endif
