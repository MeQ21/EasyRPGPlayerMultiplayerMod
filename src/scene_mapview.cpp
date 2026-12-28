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

#include "scene_mapview.h"

#include "bitmap.h"
#include "font.h"
#include "baseui.h"
#include "game_event.h"
#include "game_map.h"
#include "game_player.h"
#include "game_system.h"
#include "input.h"
#include "main_data.h"
#include "map_data.h"
#include "output.h"
#include "plane.h"
#include "point.h"
#include "player.h"
#include "scene_map.h"
#include "sprite_character.h"
#include "text.h"
#include "tilemap.h"
#include "multiplayer/multiplayercharacter.h"
#include "multiplayer/nametags.h"
#include "multiplayer/settings.h"
#ifdef __EMSCRIPTEN__
#include <emscripten.h>
#endif
#include "multiplayer/teleport_finder.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>

namespace {
	constexpr char instructions_text[] = "Z/X: zoom in/out. Hold Z: path here. Hold X: exit";
	// Holding Z this long shows a path to the cursor; shorter taps zoom in when released
	constexpr auto path_hold_duration = std::chrono::milliseconds(900);
	// Touching or clicking a tile and holding still this long shows a path to it
	constexpr auto touch_hold_duration = std::chrono::milliseconds(600);
	// Holding X this long closes the viewer; shorter taps zoom out when released
	constexpr auto exit_hold_duration = path_hold_duration;
	// A press that moves more than this many pixels is a drag (scrolls), not a tap
	constexpr int drag_threshold = 4;
	// A pinch zooms one step each time the fingers get this much further apart or closer
	constexpr float pinch_step = 1.5f;
	constexpr int button_size = 19;
	// Zoom in, zoom out (touch screens only; a two finger tap closes the viewer)
	constexpr int button_count = 2;
	constexpr int button_gap = 6;
	// Space between the buttons and the screen edge
	constexpr int button_margin = 4;
	constexpr int exit_progress_width = 32;
	constexpr int cursor_edge_margin = 2;
	constexpr double max_zoom = 4.0;
	constexpr int max_mipmap_level = 4;
	// Characters are downscaled at most this many times (each halves the size)
	constexpr int max_sprite_mipmap_level = 2;
	constexpr size_t max_cached_mipmaps = 512;
	constexpr Color color_black(0, 0, 0, 255);
	constexpr Color color_white(255, 255, 255, 255);

	// The viewer is drawn over everything the map scene shows (the game keeps running under it).
	// Inside its layer: tiles below, characters below, tiles above, characters above, then markers.
	constexpr Drawable::Z_t z_overlay = Priority_Maximum;
	constexpr Drawable::Z_t z_map_below = z_overlay;
	// The path line (white, outlined in black like in the game): over the ground, under the characters
	constexpr Drawable::Z_t z_path_line = z_overlay + 0xFF;
	constexpr Drawable::Z_t z_characters_below = z_overlay + 0x100;
	constexpr Drawable::Z_t z_map_above = z_overlay + 0x10000;
	constexpr Drawable::Z_t z_characters_above = z_overlay + 0x10100;
	constexpr Drawable::Z_t z_teleport_dot = z_overlay + 0x20000;
	constexpr Drawable::Z_t z_teleport_line = z_teleport_dot - 1;
	// Dashed map edges (when idle): over the map and the characters, under the pins and names
	constexpr Drawable::Z_t z_map_limits = z_teleport_line - 1;
	constexpr Drawable::Z_t z_teleport_label = z_teleport_dot + 1;
	constexpr Drawable::Z_t z_player_label = z_teleport_dot + 2;
	constexpr Drawable::Z_t z_cursor = z_teleport_dot + 3;
	constexpr Drawable::Z_t z_instructions = z_teleport_dot + 4;
	constexpr Drawable::Z_t z_exit_progress = z_teleport_dot + 5;

	// Fixed colours (not the game's system graphic) so names read on any map
	constexpr Color teleport_color(255, 214, 90, 255);
	constexpr Color self_color(255, 255, 255, 255);
	constexpr Color player_colors[] = {
		Color(255, 96, 96, 255),
		Color(90, 200, 255, 255),
		Color(120, 230, 100, 255),
		Color(205, 140, 255, 255),
		Color(70, 230, 200, 255),
		Color(255, 125, 205, 255),
		Color(190, 255, 90, 255),
	};
	constexpr int label_gap = 2;
	// How many rows above and below its pin a teleport name may be piled
	constexpr int max_label_pile = 24;
	constexpr size_t max_label_bytes = 28;
	// No input for this long: the names and their lines fade and the map's edges show
	constexpr auto idle_delay = std::chrono::milliseconds(2500);
	// Opacity of the names and their lines once faded
	constexpr int idle_label_alpha = 35;
	// Frames to fade out when idle, and to come back on input
	constexpr int idle_fade_out_frames = 30;
	constexpr int idle_fade_in_frames = 6;
	// Dashes of the map edges, in screen pixels
	constexpr int limit_dash = 4;
	constexpr int limit_gap = 3;
	constexpr int limit_dash_period = limit_dash + limit_gap;
	// The dashes move along the edges one pixel every this many frames
	constexpr int limit_march_frames = 3;

	int Wrap(int value, int size) {
		const int remainder = value % size;
		return remainder < 0 ? remainder + size : remainder;
	}

	void DrawCursorCorner(Bitmap& bitmap, bool right, bool bottom) {
		const int horizontal_x = right ? 9 : 0;
		const int horizontal_y = bottom ? 14 : 0;
		const int vertical_x = right ? 14 : 0;
		const int vertical_y = bottom ? 9 : 0;

		bitmap.FillRect(Rect(horizontal_x, horizontal_y, 7, 2), color_black);
		bitmap.FillRect(Rect(vertical_x, vertical_y, 2, 7), color_black);
		bitmap.FillRect(Rect(right ? 10 : 1, bottom ? 14 : 1, 5, 1), color_white);
		bitmap.FillRect(Rect(right ? 14 : 1, bottom ? 10 : 1, 1, 5), color_white);
	}

	// Filled diamond with a black outline, centred on the sprite origin
	BitmapRef CreateDiamondBitmap(Color fill, int size) {
		BitmapRef bitmap = Bitmap::Create(size, size, true);
		if (!bitmap) {
			return bitmap;
		}
		bitmap->Clear();
		const double center = (size - 1) / 2.0;
		const double outer = size / 2.0;
		const double inner = outer - 1.25;
		for (int y = 0; y < size; ++y) {
			for (int x = 0; x < size; ++x) {
				const double distance = std::abs(x - center) + std::abs(y - center);
				if (distance <= inner) {
					bitmap->FillRect(Rect(x, y, 1, 1), fill);
				} else if (distance <= outer) {
					bitmap->FillRect(Rect(x, y, 1, 1), color_black);
				}
			}
		}
		return bitmap;
	}

	std::string ShortenLabel(std::string text) {
		if (text.size() <= max_label_bytes) {
			return text;
		}
		size_t cut = max_label_bytes - 2;
		// Never cut a UTF-8 character in half
		while (cut > 0 && (static_cast<unsigned char>(text[cut]) & 0xC0) == 0x80) {
			--cut;
		}
		text.resize(cut);
		return text + "..";
	}

	// Text in the marker's colour with a black outline all around, readable on any map
	BitmapRef CreateTagBitmap(const std::string& text, Color color) {
		const FontRef font = Font::Tiny();
		if (!font || text.empty()) {
			return nullptr;
		}
		const Rect text_size = Text::GetSize(*font, text);
		if (text_size.width <= 0 || text_size.height <= 0) {
			return nullptr;
		}
		BitmapRef bitmap = Bitmap::Create(text_size.width + 2, text_size.height + 2, true);
		if (!bitmap) {
			return bitmap;
		}
		bitmap->Clear();
		for (int y = 0; y <= 2; ++y) {
			for (int x = 0; x <= 2; ++x) {
				if (x != 1 || y != 1) {
					Text::Draw(*bitmap, x, y, *font, color_black, text);
				}
			}
		}
		Text::Draw(*bitmap, 1, 1, *font, color, text);
		return bitmap;
	}

	std::unique_ptr<Sprite> CreateMarkerSprite(BitmapRef bitmap, Drawable::Z_t z, bool centered) {
		if (!bitmap) {
			return nullptr;
		}
		auto sprite = std::make_unique<Sprite>();
		sprite->SetBitmap(bitmap);
		sprite->SetZ(z);
		if (centered) {
			sprite->SetOx(bitmap->GetWidth() / 2);
			sprite->SetOy(bitmap->GetHeight() / 2);
		}
		sprite->SetVisible(false);
		return sprite;
	}

	// Shortest signed offset from a to b on an axis that may loop
	int WrappedOffset(int a, int b, int size, bool loops) {
		int offset = b - a;
		if (loops && size > 0) {
			offset = Wrap(offset + size / 2, size) - size / 2;
		}
		return offset;
	}

	// Of all the copies of a looping map, the one nearest the middle of the view
	double NearestCopy(double value, double period, double view_size) {
		if (period <= 0.0) {
			return value;
		}
		return value - period * std::floor((value - view_size / 2.0) / period + 0.5);
	}

	bool Overlaps(const Rect& a, const Rect& b) {
		return a.x < b.x + b.width && b.x < a.x + a.width && a.y < b.y + b.height && b.y < a.y + a.height;
	}

	// Thin line in the teleport colour with a black outline, from one point to another (screen pixels)
	BitmapRef CreateLineBitmap(Point from, Point to, Color color) {
		const int left = std::min(from.x, to.x) - 1;
		const int top = std::min(from.y, to.y) - 1;
		BitmapRef bitmap = Bitmap::Create(std::abs(to.x - from.x) + 3, std::abs(to.y - from.y) + 3, true);
		if (!bitmap) {
			return bitmap;
		}
		bitmap->Clear();
		std::vector<Point> points;
		int x = from.x;
		int y = from.y;
		const int dx = std::abs(to.x - from.x);
		const int dy = -std::abs(to.y - from.y);
		const int sx = from.x < to.x ? 1 : -1;
		const int sy = from.y < to.y ? 1 : -1;
		int error = dx + dy;
		while (true) {
			points.emplace_back(x - left, y - top);
			if (x == to.x && y == to.y) {
				break;
			}
			const int e2 = 2 * error;
			if (e2 >= dy) {
				error += dy;
				x += sx;
			}
			if (e2 <= dx) {
				error += dx;
				y += sy;
			}
		}
		for (const Point& p : points) {
			bitmap->FillRect(Rect(p.x - 1, p.y - 1, 3, 3), color_black);
		}
		for (const Point& p : points) {
			bitmap->FillRect(Rect(p.x, p.y, 1, 1), color);
		}
		return bitmap;
	}

	void SetZIfChanged(Sprite& sprite, Drawable::Z_t z) {
		if (sprite.GetZ() != z) {
			sprite.SetZ(z);
		}
	}
}

MapView::MapView(Scene_Map& map_scene) : map_scene(map_scene) {
	map_id = Game_Map::GetMapId();
	// Two fingers pinch to zoom here, and a two finger tap goes back (closes) instead of pressing B
	BaseUi::SetTwoFingerTapEnabled(false);
	Start();
	CreateButtons();
	// Lay the name tags out again now that the instructions exist
	labels_dirty = true;
}

void MapView::Start() {
	InitializeMap();

	const FontRef font = Font::Tiny();
	if (!font) {
		Output::Warning("MapView: Tiny font is unavailable; instructions cannot be displayed");
		return;
	}

	const Rect text_size = Text::GetSize(*font, instructions_text);
	BitmapRef text_bitmap = Bitmap::Create(text_size.width + 2, text_size.height + 2, true);
	if (!text_bitmap) {
		Output::Warning("MapView: Unable to create the instruction text bitmap");
		return;
	}

	for (int y = -1; y <= 1; ++y) {
		for (int x = -1; x <= 1; ++x) {
			if (x != 0 || y != 0) {
				Text::Draw(*text_bitmap, 1 + x, 1 + y, *font, color_black, instructions_text);
			}
		}
	}
	Text::Draw(*text_bitmap, 1, 1, *font, color_white, instructions_text);

	instructions.reset(new Sprite());
	instructions->SetZ(z_instructions);
	instructions->SetBitmap(text_bitmap);
	instructions->SetX(8);
	instructions->SetY(Player::screen_height - text_bitmap->GetHeight() - 8);

	BitmapRef progress_bitmap = Bitmap::Create(exit_progress_width + 2, 3, true);
	if (!progress_bitmap) {
		Output::Warning("MapView: Unable to create the exit progress bar bitmap");
		return;
	}
	progress_bitmap->Fill(color_black);

	exit_progress.reset(new Sprite());
	exit_progress->SetZ(z_exit_progress);
	exit_progress->SetBitmap(progress_bitmap);
	exit_progress->SetX(8);
	exit_progress->SetY(instructions->GetY() + text_bitmap->GetHeight() + 2);
	exit_progress->SetVisible(false);
}

void MapView::InitializeMap() {
	map_width = Game_Map::GetTilesX();
	map_height = Game_Map::GetTilesY();
	if (map_width <= 0 || map_height <= 0) {
		Output::Warning("MapView: Current map has invalid dimensions");
		return;
	}
	const double map_fit_zoom = std::min(
		Player::screen_width / static_cast<double>(map_width * TILE_SIZE),
		Player::screen_height / static_cast<double>(map_height * TILE_SIZE));
	min_zoom = 1.0;
	while (min_zoom > map_fit_zoom) {
		min_zoom *= 0.5;
	}

	if (!map_scene.spriteset || !map_scene.spriteset->GetTilemap()) {
		Output::Warning("MapView: Unable to access the current map chipset");
		return;
	}

	const BitmapRef& chipset = map_scene.spriteset->GetTilemap()->GetChipset();
	if (!chipset) {
		Output::Warning("MapView: Current map chipset is unavailable");
		return;
	}

	if (const Plane* plane = map_scene.spriteset->GetPanoramaPlane()) {
		panorama = plane->GetBitmap();
	}

	lower_tiles.reset(new TilemapLayer(0));
	upper_tiles.reset(new TilemapLayer(1));
	for (TilemapLayer* layer : { lower_tiles.get(), upper_tiles.get() }) {
		layer->SetVisible(false);
		layer->SetWidth(map_width);
		layer->SetHeight(map_height);
		layer->SetLoopOverride(Game_Map::LoopHorizontal(), Game_Map::LoopVertical());
		layer->SetChipset(chipset);
	}

	lower_tiles->SetAnimationType(Game_Map::GetAnimationType());
	lower_tiles->SetAnimationSpeed(Game_Map::GetAnimationSpeed());
	lower_tiles->SetPassable(Game_Map::GetPassagesDown());
	upper_tiles->SetPassable(Game_Map::GetPassagesUp());
	lower_tiles->SetMapData(Game_Map::GetMapDataDown());
	upper_tiles->SetMapData(Game_Map::GetMapDataUp());
	// Animated tiles are the autotiles (water) and the C block of the chipset
	has_animated_tiles = false;
	for (const auto* layer : { &Game_Map::GetMapDataDown(), &Game_Map::GetMapDataUp() }) {
		for (const auto id : *layer) {
			if (id < BLOCK_D) {
				has_animated_tiles = true;
				break;
			}
		}
	}

	cursor_x = Main_Data::game_player->GetX();
	cursor_y = Main_Data::game_player->GetY();
	cursor_x = Game_Map::LoopHorizontal() ? Wrap(cursor_x, map_width) : std::clamp(cursor_x, 0, map_width - 1);
	cursor_y = Game_Map::LoopVertical() ? Wrap(cursor_y, map_height) : std::clamp(cursor_y, 0, map_height - 1);

	map_sprite.reset(new Sprite());
	map_sprite->SetZ(z_map_below);
	map_above_sprite.reset(new Sprite());
	map_above_sprite->SetZ(z_map_above);
	cursor_sprite.reset(new Sprite());
	cursor_sprite->SetZ(z_cursor);

	BitmapRef cursor_bitmap = Bitmap::Create(TILE_SIZE, TILE_SIZE, true);
	if (!cursor_bitmap) {
		Output::Warning("MapView: Unable to create the cursor bitmap");
		return;
	}
	cursor_bitmap->Clear();
	DrawCursorCorner(*cursor_bitmap, false, false);
	DrawCursorCorner(*cursor_bitmap, true, false);
	DrawCursorCorner(*cursor_bitmap, false, true);
	DrawCursorCorner(*cursor_bitmap, true, true);
	cursor_sprite->SetBitmap(cursor_bitmap);

	UpdateCamera(true);
	RedrawMap();

	InitializeTeleportMarkers();
	self_label = CreateMarkerSprite(CreateTagBitmap("You", self_color), z_player_label, false);
	UpdateMarkers();
}

void MapView::InitializeTeleportMarkers() {
	const std::vector<Multiplayer::ActiveTeleport> teleports = Multiplayer::GetActiveTeleports();
	const bool loop_x = Game_Map::LoopHorizontal();
	const bool loop_y = Game_Map::LoopVertical();
	std::vector<bool> grouped(teleports.size(), false);

	// One point of interest per door: neighbouring events that lead to the same map are merged
	for (size_t seed = 0; seed < teleports.size(); ++seed) {
		if (grouped[seed]) {
			continue;
		}
		grouped[seed] = true;
		std::vector<size_t> members = { seed };
		for (size_t current = 0; current < members.size(); ++current) {
			const Multiplayer::ActiveTeleport& member = teleports[members[current]];
			for (size_t candidate = 0; candidate < teleports.size(); ++candidate) {
				if (grouped[candidate] || teleports[candidate].target_map_id != member.target_map_id) {
					continue;
				}
				const int dx = std::abs(WrappedOffset(member.event_x, teleports[candidate].event_x, map_width, loop_x));
				const int dy = std::abs(WrappedOffset(member.event_y, teleports[candidate].event_y, map_height, loop_y));
				if (dx <= 1 && dy <= 1) {
					grouped[candidate] = true;
					members.push_back(candidate);
				}
			}
		}

		const Multiplayer::ActiveTeleport& first = teleports[seed];
		double total_x = 0.0;
		double total_y = 0.0;
		for (size_t index : members) {
			total_x += WrappedOffset(first.event_x, teleports[index].event_x, map_width, loop_x);
			total_y += WrappedOffset(first.event_y, teleports[index].event_y, map_height, loop_y);
		}

		MapMarker marker;
		for (size_t index : members) {
			marker.event_ids.push_back(teleports[index].event_id);
		}
		marker.world_x = (first.event_x + total_x / members.size()) * TILE_SIZE + TILE_SIZE / 2.0;
		marker.world_y = (first.event_y + total_y / members.size()) * TILE_SIZE + TILE_SIZE / 2.0;
		marker.dot_bitmap = CreateDiamondBitmap(teleport_color, 9);
		marker.dot = CreateMarkerSprite(marker.dot_bitmap, z_teleport_dot, true);
		marker.label_text = ShortenLabel(Multiplayer::GetMapLocationName(first.target_map_id));
		marker.label_bitmap = CreateTagBitmap(marker.label_text, teleport_color);
		marker.label = CreateMarkerSprite(marker.label_bitmap, z_teleport_label, false);
		if (marker.dot) {
			teleport_markers.push_back(std::move(marker));
		}
	}
}

bool MapView::ToScreen(double world_x, double world_y, int margin, int& screen_x, int& screen_y) const {
	const double view_world_width = GetViewportWidth() / zoom;
	const double view_world_height = GetViewportHeight() / zoom;
	double x = world_x - camera_x * TILE_SIZE;
	double y = world_y - camera_y * TILE_SIZE;
	if (Game_Map::LoopHorizontal()) {
		x = NearestCopy(x, map_width * TILE_SIZE, view_world_width);
	}
	if (Game_Map::LoopVertical()) {
		y = NearestCopy(y, map_height * TILE_SIZE, view_world_height);
	}
	screen_x = static_cast<int>(std::lround(x * zoom));
	screen_y = static_cast<int>(std::lround(y * zoom));
	return screen_x > -margin && screen_x < GetViewportWidth() + margin &&
		screen_y > -margin && screen_y < GetViewportHeight() + margin;
}

bool MapView::PlaceMarker(MapMarker& marker) {
	if (!marker.dot) {
		return false;
	}
	int screen_x = 0;
	int screen_y = 0;
	const bool on_screen = ToScreen(marker.world_x, marker.world_y, marker.dot->GetBitmap()->GetWidth(), screen_x, screen_y);
	if (on_screen == marker.on_screen && (!on_screen || (screen_x == marker.screen_x && screen_y == marker.screen_y))) {
		return false;
	}
	marker.on_screen = on_screen;
	marker.screen_x = screen_x;
	marker.screen_y = screen_y;
	marker.dot->SetVisible(on_screen);
	if (on_screen) {
		marker.dot->SetX(screen_x);
		marker.dot->SetY(screen_y);
	}
	return true;
}

const BitmapRef& MapView::GetSpriteMipmap(const BitmapRef& source, const Rect& frame, int level) {
	static const BitmapRef none;
	const auto key = std::make_tuple(source.get(), frame.x, frame.y, frame.width, frame.height, level);
	const auto cached = mipmap_cache.find(key);
	if (cached != mipmap_cache.end()) {
		return cached->second.second;
	}
	if (mipmap_cache.size() >= max_cached_mipmaps) {
		mipmap_cache.clear();
	}

	// Halve the frame `level` times, averaging pixels like the tiles (no flicker when zoomed out)
	BitmapRef image = Bitmap::Create(frame.width, frame.height, true);
	if (!image) {
		return none;
	}
	image->Clear();
	image->Blit(0, 0, *source, frame, Opacity::Opaque());
	for (int i = 0; i < level; ++i) {
		const int width = std::max(1, (image->GetWidth() + 1) / 2);
		const int height = std::max(1, (image->GetHeight() + 1) / 2);
		BitmapRef next = Bitmap::Create(width, height, true);
		if (!next) {
			return none;
		}
		next->Clear();
		next->Downsample2xBlit(Rect(0, 0, width, height), *image, image->GetRect());
		image = std::move(next);
	}
	// The source is kept so its address can't be reused by another bitmap while cached
	auto& entry = mipmap_cache[key];
	entry = { source, image };
	return entry.second;
}

bool MapView::MirrorSprite(LiveSprite& live, const Sprite_Character& game_sprite, Game_Character& character, int level) {
	const BitmapRef& source = game_sprite.GetBitmap();
	const Rect frame = game_sprite.GetCurrentFrameRect();
	if (!source || frame.width <= 0 || frame.height <= 0 || frame.x < 0 || frame.y < 0 ||
		frame.x + frame.width > source->GetWidth() || frame.y + frame.height > source->GetHeight()) {
		return false;
	}
	if (!live.sprite) {
		live.sprite = std::make_unique<Sprite>();
	}
	Sprite& sprite = *live.sprite;

	int scale = 1;
	if (level <= 0) {
		if (sprite.GetBitmap() != source) {
			sprite.SetBitmap(source);
		}
		sprite.SetSrcRect(frame);
	} else {
		const BitmapRef& mipmap = GetSpriteMipmap(source, frame, level);
		if (!mipmap) {
			return false;
		}
		if (sprite.GetBitmap() != mipmap) {
			sprite.SetBitmap(mipmap);
		}
		scale = 1 << level;
	}
	live.source = source;
	live.frame = frame;
	live.level = level;

	sprite.SetOx(game_sprite.GetOx() / scale);
	sprite.SetOy(game_sprite.GetOy() / scale);
	sprite.SetFlipX(game_sprite.GetFlipX());
	sprite.SetFlipY(game_sprite.GetFlipY());
	sprite.SetBlendType(game_sprite.GetBlendType());
	sprite.SetBushDepth(game_sprite.GetBushDepth() / scale);
	live.opacity_top = game_sprite.GetOpacity(0);
	live.opacity_bottom = game_sprite.GetOpacity(1);

	// Feet of the character, in map pixels, like the game draws it
	constexpr double pixel_scale = SCREEN_TILE_SIZE / TILE_SIZE;
	live.world_x = character.GetSpriteX() / pixel_scale + TILE_SIZE / 2.0;
	live.world_y = character.GetSpriteY() / pixel_scale + TILE_SIZE - character.GetJumpHeight();
	live.game_z = game_sprite.GetZ();
	live.seen = true;
	PlaceLiveSprite(live, 255);
	return true;
}

void MapView::PlaceLiveSprite(LiveSprite& live, int alpha) {
	Sprite& sprite = *live.sprite;
	const int scale = live.level > 0 ? 1 << live.level : 1;
	sprite.SetZoomX(zoom * scale);
	sprite.SetZoomY(zoom * scale);
	sprite.SetOpacity(live.opacity_top * alpha / 255, live.opacity_bottom * alpha / 255);
	const int margin = static_cast<int>(std::ceil(std::max(live.frame.width, live.frame.height) * zoom)) + 1;
	live.on_screen = ToScreen(live.world_x, live.world_y, margin, live.screen_x, live.screen_y);
	live.screen_height = static_cast<int>(std::lround(live.frame.height * zoom));
	sprite.SetX(live.screen_x);
	sprite.SetY(live.screen_y);
	sprite.SetVisible(live.on_screen && sprite.GetOpacity(0) > 0);
}

void MapView::UpdateLiveSprites() {
	if (!map_scene.spriteset) {
		return;
	}
	const int level = std::min(GetMipmapLevel(), max_sprite_mipmap_level);
	constexpr size_t color_count = sizeof(player_colors) / sizeof(player_colors[0]);

	for (auto& entry : event_sprites) {
		entry.second.seen = false;
	}
	for (auto& entry : player_sprites) {
		entry.second.live.seen = false;
	}

	// The hero, events and vehicles: only those the game draws (they have a graphic and are shown)
	self_sprite = nullptr;
	for (const auto& game_sprite : map_scene.spriteset->GetCharacterSprites()) {
		Game_Character* character = game_sprite ? game_sprite->GetCharacter() : nullptr;
		if (!character || character->GetMapId() != Game_Map::GetMapId() ||
			!game_sprite->IsVisible() || !game_sprite->GetBitmap()) {
			continue;
		}
		if (MirrorSprite(event_sprites[game_sprite.get()], *game_sprite, *character, level) &&
			character == Main_Data::game_player.get()) {
			self_sprite = game_sprite.get();
		}
	}

	// Other players. Their sprite already fades in (appearing, teleporting); when they
	// leave it is gone, so the last frame is kept here and faded out.
	for (const auto& [id, character] : MultiplayerCharacter::characters) {
		if (!character || !character->IsConfirmed() || !character->sprite ||
			!character->sprite->IsVisible() || !character->sprite->GetBitmap()) {
			continue;
		}
		PlayerSprite& player = player_sprites[id];
		player.gone_alpha = 255;
		if (!MirrorSprite(player.live, *character->sprite, *character, level)) {
			continue;
		}
		if (!player.label || player.name != character->GetNametag()) {
			player.name = character->GetNametag();
			player.label = CreateMarkerSprite(CreateTagBitmap(ShortenLabel(player.name), player_colors[id % color_count]),
				z_player_label, false);
		}
	}

	for (auto it = event_sprites.begin(); it != event_sprites.end(); ) {
		it = it->second.seen ? std::next(it) : event_sprites.erase(it);
	}
	constexpr int fade_step = (255 + Nametags::FADE_FRAMES - 1) / Nametags::FADE_FRAMES;
	for (auto it = player_sprites.begin(); it != player_sprites.end(); ) {
		PlayerSprite& player = it->second;
		if (!player.live.seen) {
			player.gone_alpha = std::max(0, player.gone_alpha - fade_step);
			if (player.gone_alpha <= 0 || !player.live.sprite) {
				it = player_sprites.erase(it);
				continue;
			}
			// Still drawn with its last frame where they were; follows the view when it scrolls or zooms
			PlaceLiveSprite(player.live, player.gone_alpha);
		}
		if (player.label) {
			player.label->SetOpacity((player.live.sprite ? player.live.sprite->GetOpacity(0) : 0) * GetLabelAlpha() / 255);
		}
		++it;
	}
	if (self_label) {
		const auto self = event_sprites.find(self_sprite);
		self_label->SetOpacity((self != event_sprites.end() && self->second.sprite ? self->second.sprite->GetOpacity(0) : 0)
			* GetLabelAlpha() / 255);
	}

	SortLiveSprites();
	// Characters move every frame: their names follow
	labels_dirty = true;
}

void MapView::SortLiveSprites() {
	// Same order as the game: below the upper tiles or above them, then by the game's depth
	std::vector<LiveSprite*> sprites;
	sprites.reserve(event_sprites.size() + player_sprites.size());
	for (auto& entry : event_sprites) {
		if (entry.second.sprite) {
			sprites.push_back(&entry.second);
		}
	}
	for (auto& entry : player_sprites) {
		if (entry.second.live.sprite) {
			sprites.push_back(&entry.second.live);
		}
	}
	std::stable_sort(sprites.begin(), sprites.end(), [](const LiveSprite* a, const LiveSprite* b) {
		return a->game_z < b->game_z;
	});
	Drawable::Z_t below = z_characters_below;
	Drawable::Z_t above = z_characters_above;
	for (LiveSprite* live : sprites) {
		SetZIfChanged(*live->sprite, live->game_z >= Priority_TilesetAbove ? above++ : below++);
	}
}

void MapView::LayoutLabels() {
	const int view_width = GetViewportWidth();
	const int view_height = GetViewportHeight();
	std::vector<Rect> taken;

	// The instructions and the teleport pins are never covered by a name. The cursor is left out on
	// purpose: names stay put while it moves instead of jumping out of its way.
	if (instructions && instructions->GetBitmap()) {
		taken.emplace_back(instructions->GetX(), instructions->GetY(),
			instructions->GetBitmap()->GetWidth(), instructions->GetBitmap()->GetHeight());
	}
	for (const Rect& rect : button_rects) {
		if (rect.width > 0) {
			taken.push_back(rect);
		}
	}
	for (const MapMarker& marker : teleport_markers) {
		if (marker.on_screen) {
			const int size = marker.dot->GetBitmap()->GetWidth();
			taken.emplace_back(marker.screen_x - size / 2, marker.screen_y - size / 2, size, size);
		}
	}

	// Names of players go above their head (under their feet at the top of the screen).
	// They are always shown, even on top of each other, so nobody disappears in a crowd.
	auto place_character_label = [&](Sprite* label, const LiveSprite* live) {
		if (!label) {
			return;
		}
		if (!live || !live->on_screen || label->GetOpacity(0) <= 0) {
			label->SetVisible(false);
			return;
		}
		const int width = label->GetBitmap()->GetWidth();
		const int height = label->GetBitmap()->GetHeight();
		int y = live->screen_y - live->screen_height - height;
		if (y < 0) {
			y = live->screen_y + 1;
		}
		label->SetX(std::clamp(live->screen_x - width / 2, 0, std::max(0, view_width - width)));
		label->SetY(std::clamp(y, 0, std::max(0, view_height - height)));
		label->SetVisible(true);
	};

	const auto self = event_sprites.find(self_sprite);
	place_character_label(self_label.get(), self != event_sprites.end() ? &self->second : nullptr);
	for (auto& entry : player_sprites) {
		place_character_label(entry.second.label.get(), &entry.second.live);
	}

	// Teleport names. Only laid out again when the pins or the view changed (moving the cursor or players
	// walking around don't move them), since the search below looks at many spots.
	std::vector<int> layout_key = { view_width, view_height, Settings::mapTeleportLabels ? 1 : 0 };
	for (const MapMarker& marker : teleport_markers) {
		layout_key.push_back(marker.on_screen ? 1 : 0);
		layout_key.push_back(marker.screen_x);
		layout_key.push_back(marker.screen_y);
	}
	if (layout_key == teleport_layout_key) {
		return;
	}
	teleport_layout_key = std::move(layout_key);

	// Each name goes to the free spot closest to its pin: right or left of it, above or below it,
	// or piled a few rows further. Names are never dropped and never put on top of another name
	// while there is room; a name that ends up away from its pin gets a thin line to it.
	struct Spot {
		Rect rect;
		int cost;
	};
	std::vector<Spot> spots;
	for (MapMarker& marker : teleport_markers) {
		if (!marker.label) {
			continue;
		}
		if (!marker.on_screen || !Settings::mapTeleportLabels) {
			marker.label->SetVisible(false);
			if (marker.line) {
				marker.line->SetVisible(false);
			}
			continue;
		}
		const int width = marker.label->GetBitmap()->GetWidth();
		const int height = marker.label->GetBitmap()->GetHeight();
		const int half_dot = marker.dot->GetBitmap()->GetWidth() / 2;
		const int px = marker.screen_x;
		const int py = marker.screen_y;
		const int base_y = py - height / 2;
		const int right_x = px + half_dot + label_gap;
		const int left_x = px - half_dot - label_gap - width;
		const int max_x = std::max(0, view_width - width);
		const int max_y = std::max(0, view_height - height);
		// How far the name is from its pin (squared), with a small preference for right, left, centre
		auto add = [&](int x, int y, int order) {
			const Rect rect(std::clamp(x, 0, max_x), std::clamp(y, 0, max_y), width, height);
			const int dx = std::max({ rect.x - px, 0, px - (rect.x + width) });
			const int dy = std::max({ rect.y - py, 0, py - (rect.y + height) });
			spots.push_back({ rect, (dx * dx + dy * dy) * 4 + order });
		};
		spots.clear();
		const int row_step = height + 1;
		for (int row = -max_label_pile; row <= max_label_pile; ++row) {
			const int y = base_y + row * row_step;
			add(right_x, y, 0);
			add(left_x, y, 1);
			if (row != 0) {
				add(px - width / 2, y, 2);
			}
			// A bit further out to the sides
			for (int step = 1; step <= 3; ++step) {
				add(right_x + step * width / 2, y, 3);
				add(left_x - step * width / 2, y, 3);
			}
		}
		std::sort(spots.begin(), spots.end(), [](const Spot& a, const Spot& b) { return a.cost < b.cost; });
		const Spot* chosen = nullptr;
		for (const Spot& spot : spots) {
			if (std::none_of(taken.begin(), taken.end(), [&spot](const Rect& other) { return Overlaps(spot.rect, other); })) {
				chosen = &spot;
				break;
			}
		}
		if (!chosen) {
			// The screen is full: the spot covering the fewest other names, still shown
			size_t fewest = std::numeric_limits<size_t>::max();
			for (const Spot& spot : spots) {
				const size_t covered = std::count_if(taken.begin(), taken.end(),
					[&spot](const Rect& other) { return Overlaps(spot.rect, other); });
				if (covered < fewest) {
					fewest = covered;
					chosen = &spot;
				}
			}
		}
		const Rect rect = chosen->rect;
		taken.push_back(rect);
		marker.label->SetX(rect.x);
		marker.label->SetY(rect.y);
		marker.label->SetVisible(true);

		// Right next to its pin: no line. Further away: a line from the pin to the name.
		const Point to(std::clamp(px, rect.x, rect.x + width - 1), std::clamp(py, rect.y, rect.y + height - 1));
		const int reach = half_dot + label_gap + 1;
		if (std::abs(to.x - px) <= reach && std::abs(to.y - py) <= reach) {
			if (marker.line) {
				marker.line->SetVisible(false);
			}
			continue;
		}
		const Point from(px, py);
		if (!marker.line || from.x != marker.line_from.x || from.y != marker.line_from.y
				|| to.x != marker.line_to.x || to.y != marker.line_to.y) {
			marker.line = CreateMarkerSprite(CreateLineBitmap(from, to, teleport_color), z_teleport_line, false);
			marker.line_from = from;
			marker.line_to = to;
		}
		if (marker.line) {
			marker.line->SetX(std::min(from.x, to.x) - 1);
			marker.line->SetY(std::min(from.y, to.y) - 1);
			marker.line->SetVisible(true);
		}
	}
}

void MapView::FollowTeleportEvents() {
	// Teleport events that walk around (NPCs that take you somewhere): the pin moves with them
	constexpr double pixel_scale = SCREEN_TILE_SIZE / TILE_SIZE;
	const double period_x = Game_Map::LoopHorizontal() ? map_width * TILE_SIZE : 0.0;
	const double period_y = Game_Map::LoopVertical() ? map_height * TILE_SIZE : 0.0;
	auto toward = [](double value, double reference, double period) {
		return period > 0.0 ? value - period * std::round((value - reference) / period) : value;
	};
	for (MapMarker& marker : teleport_markers) {
		double total_x = 0.0;
		double total_y = 0.0;
		int count = 0;
		double first_x = 0.0;
		double first_y = 0.0;
		for (int id : marker.event_ids) {
			Game_Event* event = Game_Map::GetEvent(id);
			if (!event) {
				continue;
			}
			double x = event->GetSpriteX() / pixel_scale + TILE_SIZE / 2.0;
			double y = event->GetSpriteY() / pixel_scale + TILE_SIZE / 2.0;
			if (count == 0) {
				first_x = x;
				first_y = y;
			} else {
				x = toward(x, first_x, period_x);
				y = toward(y, first_y, period_y);
			}
			total_x += x;
			total_y += y;
			++count;
		}
		if (count == 0) {
			continue;
		}
		const double x = total_x / count;
		const double y = total_y / count;
		if (x != marker.world_x || y != marker.world_y) {
			marker.world_x = x;
			marker.world_y = y;
			if (PlaceMarker(marker)) {
				labels_dirty = true;
			}
		}
	}
}

void MapView::UpdateMarkers() {
	if (!map_sprite) {
		return;
	}
	if (camera_x != marker_camera_x || camera_y != marker_camera_y || zoom != marker_zoom) {
		marker_camera_x = camera_x;
		marker_camera_y = camera_y;
		marker_zoom = zoom;
		for (MapMarker& marker : teleport_markers) {
			PlaceMarker(marker);
		}
		labels_dirty = true;
	}
	FollowTeleportEvents();
	UpdateHighlights();
	UpdatePathLine();
	UpdateLiveSprites();
	if (labels_dirty) {
		labels_dirty = false;
		LayoutLabels();
	}
}

int MapView::GetViewportWidth() const {
	return std::max(1, Player::screen_width);
}

int MapView::GetViewportHeight() const {
	return std::max(1, Player::screen_height);
}

int MapView::GetMipmapLevel() const {
	return std::min(max_mipmap_level,
		zoom < 1.0 ? static_cast<int>(std::lround(std::log2(1.0 / zoom))) : 0);
}

bool MapView::UpdateCamera(bool center_on_cursor) {
	const int old_camera_x = camera_x;
	const int old_camera_y = camera_y;
	const int view_tiles_x = std::max(1, static_cast<int>(std::ceil(
		Player::screen_width / (TILE_SIZE * zoom))));
	const int view_tiles_y = std::max(1, static_cast<int>(std::ceil(
		Player::screen_height / (TILE_SIZE * zoom))));

	auto update_axis = [center_on_cursor](int cursor, int& camera, int map_size, int view_tiles, bool loops) {
		if (loops) {
			const int edge_margin = std::min(cursor_edge_margin, view_tiles / 2);
			const int relative = cursor - camera;
			if (center_on_cursor) {
				camera = cursor - view_tiles / 2;
			} else if (relative < edge_margin) {
				camera = cursor - edge_margin;
			} else if (relative >= view_tiles - edge_margin) {
				camera = cursor - (view_tiles - edge_margin - 1);
			}
			return;
		}

		const int max_camera = std::max(0, map_size - view_tiles);
		if (center_on_cursor) {
			camera = std::clamp(cursor - view_tiles / 2, 0, max_camera);
		} else {
			const int edge_margin = std::min(cursor_edge_margin, view_tiles / 2);
			if (cursor - camera < edge_margin) {
				camera = std::clamp(cursor - edge_margin, 0, max_camera);
			} else if (cursor - camera >= view_tiles - edge_margin) {
				camera = std::clamp(cursor - (view_tiles - edge_margin - 1), 0, max_camera);
			}
		}
	};

	update_axis(cursor_x, camera_x, map_width, view_tiles_x, Game_Map::LoopHorizontal());
	update_axis(cursor_y, camera_y, map_height, view_tiles_y, Game_Map::LoopVertical());
	return old_camera_x != camera_x || old_camera_y != camera_y;
}

void MapView::RedrawMap() {
	if (!map_sprite || !map_above_sprite || !lower_tiles || !upper_tiles) {
		return;
	}
	drawn_animation_frame = GetTileAnimationFrame();

	const int width = GetViewportWidth();
	const int height = GetViewportHeight();
	BitmapRef bitmap = map_sprite->GetBitmap();
	if (!bitmap || bitmap->GetWidth() != width || bitmap->GetHeight() != height) {
		bitmap = Bitmap::Create(width, height, color_black);
		if (!bitmap) {
			Output::Warning("MapView: Unable to create the map viewport bitmap");
			return;
		}
		map_sprite->SetBitmap(bitmap);
	}
	BitmapRef above_bitmap = map_above_sprite->GetBitmap();
	if (!above_bitmap || above_bitmap->GetWidth() != width || above_bitmap->GetHeight() != height) {
		above_bitmap = Bitmap::Create(width, height, true);
		if (!above_bitmap) {
			Output::Warning("MapView: Unable to create the upper map viewport bitmap");
			return;
		}
		map_above_sprite->SetBitmap(above_bitmap);
	}
	bitmap->Fill(color_black);
	above_bitmap->Clear();

	const int supersample = std::max(1, static_cast<int>(std::ceil(1.0 / (TILE_SIZE * zoom))));
	const int render_width = width * supersample;
	const int render_height = height * supersample;
	BitmapRef render_bitmap = bitmap;
	BitmapRef render_above = above_bitmap;
	if (supersample > 1) {
		render_bitmap = Bitmap::Create(render_width, render_height, color_black);
		render_above = Bitmap::Create(render_width, render_height, true);
		if (!render_bitmap || !render_above) {
			Output::Warning("MapView: Unable to create a high-resolution map render target");
			return;
		}
		render_above->Clear();
	}
	const double render_scale = zoom * supersample;

	const int camera_ox = camera_x * TILE_SIZE;
	const int camera_oy = camera_y * TILE_SIZE;
	// The background goes under the tiles, scrolling and zooming with the map.
	// It is scaled once per zoom level; each redraw is a single tiled copy.
	if (panorama && panorama->GetWidth() > 0 && panorama->GetHeight() > 0) {
		if (panorama_scale != render_scale || !panorama_scaled) {
			panorama_scale = render_scale;
			const int scaled_width = std::max(1, static_cast<int>(std::lround(panorama->GetWidth() * render_scale)));
			const int scaled_height = std::max(1, static_cast<int>(std::lround(panorama->GetHeight() * render_scale)));
			if (scaled_width == panorama->GetWidth() && scaled_height == panorama->GetHeight()) {
				panorama_scaled = panorama;
			} else {
				panorama_scaled = Bitmap::Create(scaled_width, scaled_height, color_black);
				if (panorama_scaled) {
					panorama_scaled->StretchBlit(panorama_scaled->GetRect(), *panorama, panorama->GetRect(), Opacity::Opaque());
				}
			}
		}
		if (panorama_scaled) {
			render_bitmap->TiledBlit(
				static_cast<int>(std::lround(camera_ox * render_scale)),
				static_cast<int>(std::lround(camera_oy * render_scale)),
				panorama_scaled->GetRect(), *panorama_scaled, render_bitmap->GetRect(), Opacity::Opaque());
		}
	}
	lower_tiles->SetOx(camera_ox);
	lower_tiles->SetOy(camera_oy);
	upper_tiles->SetOx(camera_ox);
	upper_tiles->SetOy(camera_oy);
	// Tiles under the characters, then (in their own image) the tiles drawn over them
	lower_tiles->Draw(*render_bitmap, TilemapLayer::TileBelow, 0, 0, nullptr,
		render_width, render_height, render_scale, GetMipmapLevel());
	upper_tiles->Draw(*render_bitmap, TilemapLayer::TileBelow + 1, 0, 0, nullptr,
		render_width, render_height, render_scale, GetMipmapLevel());
	lower_tiles->Draw(*render_above, TilemapLayer::TileAbove, 0, 0, nullptr,
		render_width, render_height, render_scale, GetMipmapLevel());
	upper_tiles->Draw(*render_above, TilemapLayer::TileAbove + 1, 0, 0, nullptr,
		render_width, render_height, render_scale, GetMipmapLevel());
	if (supersample > 1) {
		bitmap->StretchBlit(bitmap->GetRect(), *render_bitmap, render_bitmap->GetRect(), Opacity::Opaque());
		above_bitmap->StretchBlit(above_bitmap->GetRect(), *render_above, render_above->GetRect(), Opacity::Opaque());
	}
	map_sprite->SetZoomX(1.0);
	map_sprite->SetZoomY(1.0);
	map_above_sprite->SetZoomX(1.0);
	map_above_sprite->SetZoomY(1.0);
	UpdateCursorSprite();
}

void MapView::UpdateCursorSprite() {
	if (!cursor_sprite || map_width <= 0 || map_height <= 0) {
		return;
	}

	// The cursor is kept in the camera's coordinates, not wrapped to the map: zoomed out on a
	// looping map, the map shows several times and the cursor stays on the copy it was put on
	// (drawing "the copy nearest the middle" made it jump from copy to copy while moving the view).
	// Only the tile it points at is wrapped (Game_Map::RoundX/RoundY where it is used).
	const int screen_x = cursor_x - camera_x;
	const int screen_y = cursor_y - camera_y;
	// Zoomed out, a tile is smaller than the cursor: keep the cursor centred on its tile
	const double scale = std::max(1.0, zoom);
	const double tile_pixels = TILE_SIZE * zoom;
	const double offset = (tile_pixels - TILE_SIZE * scale) / 2.0;
	cursor_sprite->SetX(static_cast<int>(std::lround(screen_x * tile_pixels + offset)));
	cursor_sprite->SetY(static_cast<int>(std::lround(screen_y * tile_pixels + offset)));
	cursor_sprite->SetZoomX(scale);
	cursor_sprite->SetZoomY(scale);
	// Player names are laid out again (teleport names stay where they are)
	labels_dirty = true;
}

void MapView::SetZoom(double new_zoom) {
	new_zoom = std::clamp(new_zoom, min_zoom, max_zoom);
	if (zoom == new_zoom || !map_sprite) {
		return;
	}
	zoom = new_zoom;
	UpdateCamera(true);
	RedrawMap();
}

int MapView::GetTileAnimationFrame() const {
	// Same steps as TilemapLayer::Draw: C tiles every 6 frames, autotiles by the map's speed
	const auto frames = Main_Data::game_system ? static_cast<uint32_t>(Main_Data::game_system->GetFrameCounter()) : 0u;
	const int speed = std::max(1, Game_Map::GetAnimationSpeed());
	return static_cast<int>(((frames / 6) % 4) * 1000 + (frames / speed) % 12);
}

void MapView::Update() {
	UpdateInput();
	// Animated tiles keep moving while the map is open, like in the game. Redrawn
	// only when their frame changes, and not when zoomed out so far that a tile is
	// a few pixels and the animation can't be seen.
	if (has_animated_tiles && zoom * TILE_SIZE >= 4.0) {
		const int frame = GetTileAnimationFrame();
		if (frame != drawn_animation_frame) {
			RedrawMap();
		}
	}
	UpdateIdle();
	// After the input, so the characters and markers move together with the map
	UpdateMarkers();
	// After the markers: the names' lines may have just been made again
	ApplyIdleFade();
}

void MapView::UpdateIdle() {
	if (!map_sprite) {
		return;
	}
	// Any key, the mouse moving, a finger down, or the view moving counts as input
	const auto now = std::chrono::steady_clock::now();
	const Point mouse = Input::GetMousePosition();
	std::vector<int> view = { camera_x, camera_y, static_cast<int>(std::lround(zoom * 1024)) };
	const bool input = Input::IsAnyPressed() || pointer_down || mouse.x != last_mouse.x || mouse.y != last_mouse.y
		|| view != last_view || last_input == std::chrono::steady_clock::time_point{};
	last_mouse = mouse;
	last_view = std::move(view);
	if (input) {
		last_input = now;
	}
	if (now - last_input >= idle_delay) {
		idle_fade = std::min(1.0, idle_fade + 1.0 / idle_fade_out_frames);
	} else {
		idle_fade = std::max(0.0, idle_fade - 1.0 / idle_fade_in_frames);
	}
}

int MapView::GetLabelAlpha() const {
	return static_cast<int>(std::lround(255.0 - (255.0 - idle_label_alpha) * idle_fade));
}

void MapView::ApplyIdleFade() {
	const int label_alpha = GetLabelAlpha();
	for (MapMarker& marker : teleport_markers) {
		if (marker.label) {
			marker.label->SetOpacity(label_alpha);
		}
		if (marker.line) {
			marker.line->SetOpacity(label_alpha);
		}
	}
	if (idle_fade <= 0.0) {
		if (limits_sprite) {
			limits_sprite->SetVisible(false);
		}
		return;
	}
	limits_march = (limits_march + 1) % (limit_march_frames * limit_dash_period);
	DrawMapLimits();
	if (limits_sprite) {
		limits_sprite->SetOpacity(static_cast<int>(std::lround(255.0 * idle_fade)));
		limits_sprite->SetVisible(true);
	}
}

void MapView::DrawMapLimits() {
	const int width = GetViewportWidth();
	const int height = GetViewportHeight();
	// How far the dashes have moved along the edges
	const int march = limits_march / limit_march_frames;
	std::vector<int> key = { camera_x, camera_y, static_cast<int>(std::lround(zoom * 1024)), width, height, march };
	if (limits_sprite && key == limits_key) {
		return;
	}
	if (!limits_sprite) {
		limits_sprite = std::make_unique<Sprite>();
		limits_sprite->SetZ(z_map_limits);
		limits_sprite->SetVisible(false);
	}
	BitmapRef bitmap = limits_sprite->GetBitmap();
	if (!bitmap || bitmap->GetWidth() != width || bitmap->GetHeight() != height) {
		bitmap = Bitmap::Create(width, height, true);
		if (!bitmap) {
			return;
		}
		limits_sprite->SetBitmap(bitmap);
	}
	limits_key = std::move(key);
	bitmap->Clear();

	// Screen position of the map's top left corner, and of one map size further
	const double tile = TILE_SIZE * zoom;
	const double origin_x = -camera_x * tile;
	const double origin_y = -camera_y * tile;
	const double period_x = map_width * tile;
	const double period_y = map_height * tile;
	const bool loop_x = Game_Map::LoopHorizontal();
	const bool loop_y = Game_Map::LoopVertical();

	// On a looping axis, an edge every map size (where the map repeats); otherwise its two edges.
	// Each with the way its dashes move: around the border of a map clockwise, and down or to the
	// right on the lines where a looping map repeats.
	struct Edge {
		int position;
		int direction;
	};
	auto edges = [](double origin, double period, bool loops, int size, int first_direction) {
		std::vector<Edge> positions;
		if (loops && period > 0.0) {
			for (double k = std::ceil((-1 - origin) / period); origin + k * period <= size; k += 1.0) {
				positions.push_back({ static_cast<int>(std::lround(origin + k * period)), 1 });
			}
		} else {
			positions.push_back({ static_cast<int>(std::lround(origin)), first_direction });
			positions.push_back({ static_cast<int>(std::lround(origin + period)) - 1, -first_direction });
		}
		return positions;
	};
	// Along the other axis an edge runs over the whole view if that axis loops, else along the map
	auto extent = [](double origin, double period, bool loops, int size, int& from, int& to) {
		from = loops ? 0 : std::max(0, static_cast<int>(std::lround(origin)));
		to = loops ? size - 1 : std::min(size - 1, static_cast<int>(std::lround(origin + period)) - 1);
	};
	int x_from, x_to, y_from, y_to;
	extent(origin_x, period_x, loop_x, width, x_from, x_to);
	extent(origin_y, period_y, loop_y, height, y_from, y_to);
	// Left edge up, right edge down; top edge to the right, bottom edge to the left
	const std::vector<Edge> columns = edges(origin_x, period_x, loop_x, width, -1);
	const std::vector<Edge> rows = edges(origin_y, period_y, loop_y, height, 1);

	// Dashes move along the edges, and stay with the map while it scrolls
	const int phase_x = static_cast<int>(std::lround(origin_x));
	const int phase_y = static_cast<int>(std::lround(origin_y));
	auto for_each_dash = [](int from, int to, int phase, auto&& draw) {
		int start = from - Wrap(from - phase, limit_dash_period);
		for (; start <= to; start += limit_dash_period) {
			const int a = std::max(from, start);
			const int b = std::min(to, start + limit_dash - 1);
			if (a <= b) {
				draw(a, b - a + 1);
			}
		}
	};
	// Outlined in black, then white, like the path line
	for (int pass = 0; pass < 2; ++pass) {
		const int grow = pass == 0 ? 1 : 0;
		const Color& color = pass == 0 ? color_black : color_white;
		for (const Edge& column : columns) {
			const int x = column.position;
			if (x < -1 || x > width || y_from > y_to) {
				continue;
			}
			for_each_dash(y_from, y_to, phase_y + column.direction * march, [&](int y, int length) {
				bitmap->FillRect(Rect(x - grow, y - grow, 1 + 2 * grow, length + 2 * grow), color);
			});
		}
		for (const Edge& row : rows) {
			const int y = row.position;
			if (y < -1 || y > height || x_from > x_to) {
				continue;
			}
			for_each_dash(x_from, x_to, phase_x + row.direction * march, [&](int x, int length) {
				bitmap->FillRect(Rect(x - grow, y - grow, length + 2 * grow, 1 + 2 * grow), color);
			});
		}
	}
	limits_sprite->SetX(0);
	limits_sprite->SetY(0);
}

void MapView::SetProgress(double fraction) {
	if (!exit_progress) {
		return;
	}
	if (fraction < 0.0) {
		exit_progress->SetVisible(false);
		progress_width = -1;
		return;
	}
	exit_progress->SetVisible(true);
	const int width = std::clamp(static_cast<int>(fraction * exit_progress_width), 0, exit_progress_width);
	if (width != progress_width) {
		progress_width = width;
		BitmapRef& progress_bitmap = exit_progress->GetBitmap();
		progress_bitmap->FillRect(Rect(1, 1, exit_progress_width, 1), color_black);
		if (progress_width > 0) {
			progress_bitmap->FillRect(Rect(1, 1, progress_width, 1), color_white);
		}
		exit_progress->SetDirty(true);
	}
}

void MapView::StartPathToCursor() {
	const int x = Game_Map::RoundX(cursor_x);
	const int y = Game_Map::RoundY(cursor_y);
	const std::string result = Multiplayer::SetTeleportPathTile(x, y, false);
	path_key.clear();
	std::string message;
	if (result == "ok") {
		Main_Data::game_system->SePlay(Main_Data::game_system->GetSystemSE(Main_Data::game_system->SFX_Decision));
	} else if (result == "waiting") {
		Main_Data::game_system->SePlay(Main_Data::game_system->GetSystemSE(Main_Data::game_system->SFX_Decision));
		message = "Unreachable path to X: " + std::to_string(x) + ", Y: " + std::to_string(y)
			+ " for now; it will appear once reachable.";
	} else if (result == "blocked") {
		Main_Data::game_system->SePlay(Main_Data::game_system->GetSystemSE(Main_Data::game_system->SFX_Buzzer));
		message = "Unreachable path: X: " + std::to_string(x) + ", Y: " + std::to_string(y) + " can't be walked on.";
	} else {
		Main_Data::game_system->SePlay(Main_Data::game_system->GetSystemSE(Main_Data::game_system->SFX_Buzzer));
		message = "Could not set a path to X: " + std::to_string(x) + ", Y: " + std::to_string(y) + ".";
	}
	if (!message.empty()) {
#ifdef __EMSCRIPTEN__
		EM_ASM({
			try { window.parent.EasyRPGMultiplayer.showSystemMessage(UTF8ToString($0)); } catch (e) {}
		}, message.c_str());
#else
		Output::Info("{}", message);
#endif
	}
}

void MapView::UpdateInput() {
	const auto now = std::chrono::steady_clock::now();
	if (map_sprite) {
		UpdatePointer(now);
		if (closed) {
			return;
		}
		if (Input::IsTriggered(Input::SCROLL_UP)) {
			SetZoom(zoom * 2.0);
		} else if (Input::IsTriggered(Input::SCROLL_DOWN)) {
			SetZoom(zoom / 2.0);
		}

		// Z: zoom in when a tap is released; held, it shows a path to the tile under the cursor.
		// (A left click also counts as Z in the game; the pointer has its own handling above.)
		if (Input::IsPressed(Input::DECISION) && !Input::IsRawKeyPressed(Input::Keys::MOUSE_LEFT)) {
			if (!decision_held) {
				decision_held = true;
				path_started = false;
				decision_started = now;
			}
			if (!path_started && !cancel_held) {
				const auto held = now - decision_started;
				SetProgress(std::chrono::duration<double>(held) / path_hold_duration);
				if (held >= path_hold_duration) {
					path_started = true;
					SetProgress(-1.0);
					StartPathToCursor();
				}
			}
		} else if (decision_held) {
			decision_held = false;
			if (!path_started) {
				SetProgress(-1.0);
				SetZoom(zoom * 2.0);
			}
		}

		const int move_step = zoom < 1.0 ? std::max(1, static_cast<int>(std::lround(1.0 / zoom))) : 1;
		int move_x = 0;
		int move_y = 0;
		if (Input::IsRepeated(Input::LEFT)) {
			move_x -= move_step;
		}
		if (Input::IsRepeated(Input::RIGHT)) {
			move_x += move_step;
		}
		if (Input::IsRepeated(Input::UP)) {
			move_y -= move_step;
		}
		if (Input::IsRepeated(Input::DOWN)) {
			move_y += move_step;
		}
		if (move_x != 0 || move_y != 0) {
			cursor_x += move_x;
			cursor_y += move_y;
			if (!Game_Map::LoopHorizontal()) {
				cursor_x = std::clamp(cursor_x, 0, map_width - 1);
			}
			if (!Game_Map::LoopVertical()) {
				cursor_y = std::clamp(cursor_y, 0, map_height - 1);
			}
			if (UpdateCamera()) {
				RedrawMap();
			} else {
				UpdateCursorSprite();
			}
		}
	}

	// X: zoom out when a tap is released; held, it closes the viewer
	if (!Input::IsPressed(Input::CANCEL)) {
		if (cancel_held) {
			cancel_held = false;
			SetProgress(-1.0);
			SetZoom(zoom / 2.0);
		}
		return;
	}
	if (!cancel_held) {
		cancel_held = true;
		cancel_started = now;
	}
	const auto elapsed = now - cancel_started;
	SetProgress(std::chrono::duration<double>(elapsed) / exit_hold_duration);
	if (elapsed >= exit_hold_duration) {
		Main_Data::game_system->SePlay(Main_Data::game_system->GetSystemSE(Main_Data::game_system->SFX_Cancel));
		closed = true;
	}
}

void MapView::UpdateHighlights() {
	// A teleport name turns white while the cursor is on its pin, or while a path leads to it
	int path_x = -1;
	int path_y = -1;
	const bool has_path = Multiplayer::GetTeleportPathTile(path_x, path_y);
	const int cx = Game_Map::RoundX(cursor_x);
	const int cy = Game_Map::RoundY(cursor_y);
	for (MapMarker& marker : teleport_markers) {
		if (!marker.label) {
			continue;
		}
		bool highlighted = false;
		for (int id : marker.event_ids) {
			const Game_Event* event = Game_Map::GetEvent(id);
			if (!event) {
				continue;
			}
			const int ex = Game_Map::RoundX(event->GetX());
			const int ey = Game_Map::RoundY(event->GetY());
			if ((ex == cx && ey == cy) || (has_path && ex == path_x && ey == path_y)) {
				highlighted = true;
				break;
			}
		}
		if (highlighted == marker.highlighted) {
			continue;
		}
		marker.highlighted = highlighted;
		if (highlighted && !marker.label_white_bitmap) {
			marker.label_white_bitmap = CreateTagBitmap(marker.label_text, color_white);
		}
		const BitmapRef& bitmap = highlighted && marker.label_white_bitmap ? marker.label_white_bitmap : marker.label_bitmap;
		if (bitmap && marker.label) {
			marker.label->SetBitmap(bitmap);
		}
		// The pin turns white along with its name
		if (highlighted && !marker.dot_white_bitmap) {
			marker.dot_white_bitmap = CreateDiamondBitmap(color_white, 9);
		}
		const BitmapRef& dot_bitmap = highlighted && marker.dot_white_bitmap ? marker.dot_white_bitmap : marker.dot_bitmap;
		if (dot_bitmap && marker.dot) {
			marker.dot->SetBitmap(dot_bitmap);
		}
	}
}

namespace {
	struct PathSegments {
		std::vector<std::array<int, 4>> segments;
	};

	void CollectPathSegment(int from_x, int from_y, int to_x, int to_y, void* context) {
		static_cast<PathSegments*>(context)->segments.push_back({ from_x, from_y, to_x, to_y });
	}

	template <typename Plot>
	void ForEachLinePixel(int x0, int y0, int x1, int y1, Plot&& plot) {
		const int dx = std::abs(x1 - x0);
		const int dy = -std::abs(y1 - y0);
		const int sx = x0 < x1 ? 1 : -1;
		const int sy = y0 < y1 ? 1 : -1;
		int error = dx + dy;
		int x = x0;
		int y = y0;
		// Long lines far off screen are cut short (a segment is one tile, so this is rare)
		for (int guard = 0; guard < 8192; ++guard) {
			plot(x, y);
			if (x == x1 && y == y1) {
				break;
			}
			const int e2 = 2 * error;
			if (e2 >= dy) {
				error += dy;
				x += sx;
			}
			if (e2 <= dx) {
				error += dx;
				y += sy;
			}
		}
	}
}

void MapView::UpdatePathLine() {
	// The path the game shows (/path, or holding Z here), drawn on the map like in the game
	Game_Player* player = Main_Data::game_player.get();
	int path_x = -1;
	int path_y = -1;
	const bool has_path = player && Multiplayer::GetTeleportPathTile(path_x, path_y);
	std::vector<int> key;
	if (has_path) {
		key = { path_x, path_y, Game_Map::RoundX(player->GetX()), Game_Map::RoundY(player->GetY()),
			camera_x, camera_y, static_cast<int>(zoom * 1024) };
	}
	if (key == path_key && (has_path || !path_sprite || !path_sprite->IsVisible())) {
		return;
	}
	path_key = key;
	PathSegments path;
	if (!has_path || !Multiplayer::VisitTeleportPath(&CollectPathSegment, &path) || path.segments.empty()) {
		if (path_sprite) {
			path_sprite->SetVisible(false);
		}
		return;
	}

	const int width = GetViewportWidth();
	const int height = GetViewportHeight();
	if (!path_sprite) {
		path_sprite = std::make_unique<Sprite>();
		path_sprite->SetZ(z_path_line);
	}
	BitmapRef bitmap = path_sprite->GetBitmap();
	if (!bitmap || bitmap->GetWidth() != width || bitmap->GetHeight() != height) {
		bitmap = Bitmap::Create(width, height, true);
		if (!bitmap) {
			return;
		}
		path_sprite->SetBitmap(bitmap);
	}
	bitmap->Clear();

	const bool loop_x = Game_Map::LoopHorizontal();
	const bool loop_y = Game_Map::LoopVertical();
	std::vector<std::array<int, 4>> lines;
	lines.reserve(path.segments.size());
	// One connected line from the hero: each step starts where the previous one
	// ended. Placing every step on its own nearest copy of a looping map split
	// the path into pieces on different copies.
	bool have_previous = false;
	int previous_tile_x = 0;
	int previous_tile_y = 0;
	double previous_x = 0;
	double previous_y = 0;
	for (const auto& segment : path.segments) {
		// Kept fractional while chaining, so long paths don't drift from rounding
		double start_x = 0;
		double start_y = 0;
		if (have_previous && segment[0] == previous_tile_x && segment[1] == previous_tile_y) {
			start_x = previous_x;
			start_y = previous_y;
		} else {
			// Start of the path (the hero's tile), or after a teleport within the map
			int sx = 0;
			int sy = 0;
			ToScreen(segment[0] * TILE_SIZE + TILE_SIZE / 2.0, segment[1] * TILE_SIZE + TILE_SIZE / 2.0, 1 << 20, sx, sy);
			start_x = sx;
			start_y = sy;
		}
		// The next tile may be across the edge of a looping map: step to it, don't jump
		const double end_x = start_x + WrappedOffset(segment[0], segment[2], map_width, loop_x) * TILE_SIZE * zoom;
		const double end_y = start_y + WrappedOffset(segment[1], segment[3], map_height, loop_y) * TILE_SIZE * zoom;
		have_previous = true;
		previous_tile_x = segment[2];
		previous_tile_y = segment[3];
		previous_x = end_x;
		previous_y = end_y;
		const int x0 = static_cast<int>(std::lround(start_x));
		const int y0 = static_cast<int>(std::lround(start_y));
		const int x1 = static_cast<int>(std::lround(end_x));
		const int y1 = static_cast<int>(std::lround(end_y));
		if (std::max(x0, x1) < -2 || std::min(x0, x1) > width + 2 || std::max(y0, y1) < -2 || std::min(y0, y1) > height + 2) {
			continue;
		}
		lines.push_back({ x0, y0, x1, y1 });
	}
	for (const auto& line : lines) {
		ForEachLinePixel(line[0], line[1], line[2], line[3], [&](int x, int y) {
			bitmap->FillRect(Rect(x - 1, y - 1, 3, 3), color_black);
		});
	}
	for (const auto& line : lines) {
		ForEachLinePixel(line[0], line[1], line[2], line[3], [&](int x, int y) {
			bitmap->FillRect(Rect(x, y, 1, 1), color_white);
		});
	}
	path_sprite->SetX(0);
	path_sprite->SetY(0);
	path_sprite->SetVisible(true);
}

MapView::~MapView() {
	BaseUi::SetTwoFingerTapEnabled(true);
}

void MapView::CreateButtons() {
	// Only on phones and tablets (a finger is the main pointer); a mouse has the wheel and Z/X
	bool touch_device = false;
#ifdef __EMSCRIPTEN__
	touch_device = EM_ASM_INT({
		try { return window.matchMedia("(pointer: coarse)").matches ? 1 : 0; } catch (e) { return 0; }
	}) != 0;
#endif
	if (!touch_device) {
		return;
	}
	const int top = button_margin;
	const int right = GetViewportWidth() - button_margin;
	// Same look as the page's own touch buttons: see-through dark, rounded, soft border, thin symbol
	const Color fill(16, 16, 22, 110);
	const Color border(255, 255, 255, 90);
	const Color symbol(255, 255, 255, 220);
	constexpr double radius = 4.5;
	auto inside_rounded = [](double x, double y, double left, double top, double size, double r) {
		const double cx = std::clamp(x, left + r, left + size - r);
		const double cy = std::clamp(y, top + r, top + size - r);
		return (x - cx) * (x - cx) + (y - cy) * (y - cy) <= r * r;
	};
	for (int i = 0; i < button_count; ++i) {
		BitmapRef bitmap = Bitmap::Create(button_size, button_size, true);
		if (!bitmap) {
			continue;
		}
		bitmap->Clear();
		for (int y = 0; y < button_size; ++y) {
			for (int x = 0; x < button_size; ++x) {
				const double px = x + 0.5;
				const double py = y + 0.5;
				if (!inside_rounded(px, py, 0.0, 0.0, button_size, radius)) {
					continue;
				}
				const bool inner = inside_rounded(px, py, 1.0, 1.0, button_size - 2.0, radius - 1.0);
				bitmap->FillRect(Rect(x, y, 1, 1), inner ? fill : border);
			}
		}
		const int mid = button_size / 2;
		const int arm = 5;
		bitmap->FillRect(Rect(mid - arm, mid, arm * 2 + 1, 1), symbol);
		if (i == 0) {
			bitmap->FillRect(Rect(mid, mid - arm, 1, arm), symbol);
			bitmap->FillRect(Rect(mid, mid + 1, 1, arm), symbol);
		}
		button_rects[i] = Rect(right - (button_count - i) * (button_size + button_gap) + button_gap, top, button_size, button_size);
		buttons[i] = std::make_unique<Sprite>();
		buttons[i]->SetBitmap(bitmap);
		buttons[i]->SetZ(z_instructions);
		buttons[i]->SetX(button_rects[i].x);
		buttons[i]->SetY(button_rects[i].y);
	}
}

int MapView::ButtonAt(const Point& pos) const {
	for (int i = 0; i < button_count; ++i) {
		const Rect& rect = button_rects[i];
		// A little larger than drawn, easier to hit with a finger
		if (rect.width > 0 && pos.x >= rect.x - 2 && pos.x < rect.x + rect.width + 2
				&& pos.y >= rect.y - 2 && pos.y < rect.y + rect.height + 2) {
			return i;
		}
	}
	return -1;
}

void MapView::PressButton(int button) {
	Main_Data::game_system->SePlay(Main_Data::game_system->GetSystemSE(Main_Data::game_system->SFX_Cursor));
	SetZoom(button == 0 ? zoom * 2.0 : zoom / 2.0);
}

bool MapView::TileAt(const Point& pos, int& tile_x, int& tile_y) const {
	const double world_x = camera_x * TILE_SIZE + pos.x / zoom;
	const double world_y = camera_y * TILE_SIZE + pos.y / zoom;
	tile_x = static_cast<int>(std::floor(world_x / TILE_SIZE));
	tile_y = static_cast<int>(std::floor(world_y / TILE_SIZE));
	// Outside a map that doesn't loop is just the black around it
	if (!Game_Map::LoopHorizontal() && (tile_x < 0 || tile_x >= map_width)) {
		return false;
	}
	if (!Game_Map::LoopVertical() && (tile_y < 0 || tile_y >= map_height)) {
		return false;
	}
	return true;
}

void MapView::SelectTile(int tile_x, int tile_y) {
	if (tile_x == cursor_x && tile_y == cursor_y) {
		return;
	}
	Main_Data::game_system->SePlay(Main_Data::game_system->GetSystemSE(Main_Data::game_system->SFX_Cursor));
	cursor_x = tile_x;
	cursor_y = tile_y;
	if (UpdateCamera()) {
		RedrawMap();
	} else {
		UpdateCursorSprite();
	}
}

void MapView::PanBy(int tiles_x, int tiles_y) {
	// The view moves; the cursor moves along so it stays at the same place on the screen
	const int view_tiles_x = std::max(1, static_cast<int>(std::ceil(Player::screen_width / (TILE_SIZE * zoom))));
	const int view_tiles_y = std::max(1, static_cast<int>(std::ceil(Player::screen_height / (TILE_SIZE * zoom))));
	int new_camera_x = camera_x - tiles_x;
	int new_camera_y = camera_y - tiles_y;
	if (!Game_Map::LoopHorizontal()) {
		new_camera_x = std::clamp(new_camera_x, 0, std::max(0, map_width - view_tiles_x));
	}
	if (!Game_Map::LoopVertical()) {
		new_camera_y = std::clamp(new_camera_y, 0, std::max(0, map_height - view_tiles_y));
	}
	const int moved_x = new_camera_x - camera_x;
	const int moved_y = new_camera_y - camera_y;
	if (moved_x == 0 && moved_y == 0) {
		return;
	}
	camera_x = new_camera_x;
	camera_y = new_camera_y;
	cursor_x += moved_x;
	cursor_y += moved_y;
	// Not wrapped on a looping axis: it stays where it is on the screen (see UpdateCursorSprite)
	if (!Game_Map::LoopHorizontal()) {
		cursor_x = std::clamp(cursor_x, 0, map_width - 1);
	}
	if (!Game_Map::LoopVertical()) {
		cursor_y = std::clamp(cursor_y, 0, map_height - 1);
	}
	// No camera follow here: it would push the view back when the cursor is near the edge
	RedrawMap();
}

void MapView::UpdatePointer(std::chrono::steady_clock::time_point now) {
	const Point pos = Input::GetMousePosition();
	const bool down = Input::IsRawKeyPressed(Input::Keys::MOUSE_LEFT);

	if (BaseUi::ConsumeTwoFingerTap()) {
		Main_Data::game_system->SePlay(Main_Data::game_system->GetSystemSE(Main_Data::game_system->SFX_Cancel));
		closed = true;
		return;
	}

	// Two fingers: pinch to zoom. Never a tap, a drag or a hold.
	const float pinch = BaseUi::GetPinchDistance();
	if (pinch > 0.0f) {
		if (pinch_base <= 0.0f) {
			pinch_base = pinch;
		} else if (pinch >= pinch_base * pinch_step) {
			SetZoom(zoom * 2.0);
			pinch_base = pinch;
		} else if (pinch <= pinch_base / pinch_step) {
			SetZoom(zoom / 2.0);
			pinch_base = pinch;
		}
		if (pointer_down) {
			pointer_down = false;
			pressed_button = -1;
			SetProgress(-1.0);
		}
		pointer_blocked = true;
		return;
	}
	pinch_base = 0.0f;
	if (pointer_blocked) {
		if (!down) {
			pointer_blocked = false;
		}
		return;
	}

	if (Input::IsRawKeyTriggered(Input::Keys::MOUSE_LEFT) && !pointer_down) {
		if (BaseUi::IsOutsideGameArea(pos)) {
			return;
		}
		pointer_down = true;
		pointer_dragging = false;
		pointer_hold_done = false;
		pointer_start = pos;
		pointer_last = pos;
		pointer_started = now;
		pan_x = 0.0;
		pan_y = 0.0;
		pressed_button = ButtonAt(pos);
		return;
	}
	if (!pointer_down) {
		return;
	}

	if (down) {
		if (pressed_button >= 0) {
			return;
		}
		if (!pointer_dragging && (std::abs(pos.x - pointer_start.x) > drag_threshold
				|| std::abs(pos.y - pointer_start.y) > drag_threshold)) {
			pointer_dragging = true;
			SetProgress(-1.0);
			// Count the whole movement so far, so the map follows the pointer exactly
			pointer_last = pointer_start;
		}
		if (pointer_dragging) {
			pan_x += pos.x - pointer_last.x;
			pan_y += pos.y - pointer_last.y;
			pointer_last = pos;
			const double tile_pixels = TILE_SIZE * zoom;
			const int tiles_x = static_cast<int>(pan_x / tile_pixels);
			const int tiles_y = static_cast<int>(pan_y / tile_pixels);
			if (tiles_x != 0 || tiles_y != 0) {
				pan_x -= tiles_x * tile_pixels;
				pan_y -= tiles_y * tile_pixels;
				PanBy(tiles_x, tiles_y);
			}
			return;
		}
		// Held still: a path to that tile, like holding Z (the bar shows after a short moment)
		if (!pointer_hold_done) {
			const auto held = now - pointer_started;
			if (held >= std::chrono::milliseconds(150)) {
				SetProgress(std::chrono::duration<double>(held) / touch_hold_duration);
			}
			if (held >= touch_hold_duration) {
				pointer_hold_done = true;
				SetProgress(-1.0);
				int tile_x = 0;
				int tile_y = 0;
				if (TileAt(pointer_start, tile_x, tile_y)) {
					SelectTile(tile_x, tile_y);
					StartPathToCursor();
				}
			}
		}
		return;
	}

	// Released
	pointer_down = false;
	if (pressed_button >= 0) {
		if (ButtonAt(pos) == pressed_button) {
			PressButton(pressed_button);
		}
		pressed_button = -1;
		return;
	}
	if (!pointer_dragging && !pointer_hold_done) {
		SetProgress(-1.0);
		int tile_x = 0;
		int tile_y = 0;
		if (TileAt(pointer_start, tile_x, tile_y)) {
			SelectTile(tile_x, tile_y);
		}
	}
}
