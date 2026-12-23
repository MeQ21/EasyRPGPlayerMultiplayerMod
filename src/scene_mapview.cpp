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
#include "game_event.h"
#include "game_map.h"
#include "game_player.h"
#include "game_system.h"
#include "input.h"
#include "main_data.h"
#include "output.h"
#include "point.h"
#include "player.h"
#include "scene_map.h"
#include "sprite_character.h"
#include "text.h"
#include "tilemap.h"
#include "multiplayer/multiplayercharacter.h"
#include "multiplayer/nametags.h"
#include "multiplayer/settings.h"
#include "multiplayer/teleport_finder.h"

#include <algorithm>
#include <cmath>

namespace {
	constexpr char instructions_text[] = "Use Z/X to zoom in/out. Hold X to exit";
	constexpr auto exit_hold_duration = std::chrono::seconds(2);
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
	constexpr Drawable::Z_t z_characters_below = z_overlay + 0x100;
	constexpr Drawable::Z_t z_map_above = z_overlay + 0x10000;
	constexpr Drawable::Z_t z_characters_above = z_overlay + 0x10100;
	constexpr Drawable::Z_t z_teleport_dot = z_overlay + 0x20000;
	constexpr Drawable::Z_t z_teleport_line = z_teleport_dot - 1;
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
	constexpr int max_label_pile = 32;
	constexpr size_t max_label_bytes = 28;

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
	Start();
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
		marker.dot = CreateMarkerSprite(CreateDiamondBitmap(teleport_color, 9), z_teleport_dot, true);
		marker.label = CreateMarkerSprite(
			CreateTagBitmap(ShortenLabel(Multiplayer::GetMapLocationName(first.target_map_id)), teleport_color),
			z_teleport_label, false);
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
			player.label->SetOpacity(player.live.sprite ? player.live.sprite->GetOpacity(0) : 0);
		}
		++it;
	}
	if (self_label) {
		const auto self = event_sprites.find(self_sprite);
		self_label->SetOpacity(self != event_sprites.end() && self->second.sprite ? self->second.sprite->GetOpacity(0) : 0);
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

	// The cursor, the instructions and the teleport pins are never covered by a name
	Rect cursor_rect;
	if (cursor_sprite && cursor_sprite->GetBitmap()) {
		const int size = static_cast<int>(std::lround(TILE_SIZE * std::max(1.0, zoom)));
		cursor_rect = Rect(cursor_sprite->GetX(), cursor_sprite->GetY(), size, size);
		taken.push_back(cursor_rect);
	}
	if (instructions && instructions->GetBitmap()) {
		taken.emplace_back(instructions->GetX(), instructions->GetY(),
			instructions->GetBitmap()->GetWidth(), instructions->GetBitmap()->GetHeight());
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

	// Teleport names go right of their pin, else left; a pin under the cursor puts it outside the
	// cursor. When pins are close together the names pile up above and below instead of hiding;
	// a name that ends up away from its pin gets a thin line pointing to the pin. Every name is shown.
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
		const int base_y = marker.screen_y - height / 2;
		int right_x = marker.screen_x + half_dot + label_gap;
		int left_x = marker.screen_x - half_dot - label_gap - width;
		if (cursor_rect.width > 0 && Overlaps(cursor_rect, Rect(marker.screen_x, marker.screen_y, 1, 1))) {
			right_x = cursor_rect.x + cursor_rect.width + label_gap;
			left_x = cursor_rect.x - label_gap - width;
		}
		const int max_x = std::max(0, view_width - width);
		const int max_y = std::max(0, view_height - height);
		auto free_at = [&](int x, int y, Rect& rect) {
			rect = Rect(std::clamp(x, 0, max_x), std::clamp(y, 0, max_y), width, height);
			return std::none_of(taken.begin(), taken.end(), [&rect](const Rect& other) { return Overlaps(rect, other); });
		};
		Rect rect;
		bool placed = false;
		for (int row = 0; row <= max_label_pile && !placed; ++row) {
			for (int side : { -1, 1 }) {
				if (row == 0 && side > 0) {
					break;
				}
				const int y = base_y + side * row * (height + 1);
				if (free_at(right_x, y, rect) || free_at(left_x, y, rect)) {
					placed = true;
					break;
				}
			}
		}
		if (!placed) {
			// No free room anywhere near: still shown, on top of the others
			free_at(right_x, base_y, rect);
		}
		taken.push_back(rect);
		marker.label->SetX(rect.x);
		marker.label->SetY(rect.y);
		marker.label->SetVisible(true);

		// Next to its pin: no line. Piled away from it: a line from the pin to the name.
		const bool beside_pin = marker.screen_y >= rect.y - 1 && marker.screen_y <= rect.y + height
			&& rect.x <= marker.screen_x + half_dot + label_gap + 1
			&& rect.x + width >= marker.screen_x - half_dot - label_gap - 1;
		if (beside_pin) {
			if (marker.line) {
				marker.line->SetVisible(false);
			}
			continue;
		}
		const Point from(marker.screen_x, marker.screen_y);
		const Point to(std::clamp(marker.screen_x, rect.x, rect.x + width - 1),
			std::clamp(marker.screen_y, rect.y, rect.y + height - 1));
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

	int screen_x = cursor_x - camera_x;
	int screen_y = cursor_y - camera_y;
	cursor_sprite->SetX(static_cast<int>(std::lround(screen_x * TILE_SIZE * zoom)));
	cursor_sprite->SetY(static_cast<int>(std::lround(screen_y * TILE_SIZE * zoom)));
	cursor_sprite->SetZoomX(std::max(1.0, zoom));
	cursor_sprite->SetZoomY(std::max(1.0, zoom));
	// Names keep clear of the cursor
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

void MapView::Update() {
	UpdateInput();
	// After the input, so the characters and markers move together with the map
	UpdateMarkers();
}

void MapView::UpdateInput() {
	if (map_sprite) {
		if (Input::IsTriggered(Input::DECISION)) {
			SetZoom(zoom * 2.0);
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

	if (!Input::IsPressed(Input::CANCEL)) {
		cancel_held = false;
		if (exit_progress) {
			exit_progress->SetVisible(false);
		}
		progress_width = -1;
		return;
	}

	if (!cancel_held) {
		cancel_held = true;
		cancel_started = std::chrono::steady_clock::now();
		if (exit_progress) {
			exit_progress->SetVisible(true);
		}
		SetZoom(zoom / 2.0);
	}

	const auto elapsed = std::chrono::steady_clock::now() - cancel_started;
	const int width = std::clamp(static_cast<int>(
		std::chrono::duration<double>(elapsed).count() / exit_hold_duration.count() * exit_progress_width),
		0, exit_progress_width);
	if (exit_progress && width != progress_width) {
		progress_width = width;
		BitmapRef& progress_bitmap = exit_progress->GetBitmap();
		progress_bitmap->FillRect(Rect(1, 1, exit_progress_width, 1), color_black);
		if (progress_width > 0) {
			progress_bitmap->FillRect(Rect(1, 1, progress_width, 1), color_white);
		}
		exit_progress->SetDirty(true);
	}

	if (elapsed >= exit_hold_duration) {
		Main_Data::game_system->SePlay(Main_Data::game_system->GetSystemSE(Main_Data::game_system->SFX_Cancel));
		closed = true;
	}
}
