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
#include "game_map.h"
#include "game_player.h"
#include "game_system.h"
#include "input.h"
#include "main_data.h"
#include "output.h"
#include "player.h"
#include "scene_map.h"
#include "sprite_character.h"
#include "text.h"
#include "tilemap.h"

#include <algorithm>
#include <cmath>
#include <unordered_set>

namespace {
	constexpr char instructions_text[] = "Use Z/X to zoom in/out. Hold X to exit";
	constexpr auto exit_hold_duration = std::chrono::seconds(2);
	constexpr int exit_progress_width = 32;
	constexpr int cursor_edge_margin = 2;
	constexpr double max_zoom = 4.0;
	constexpr int max_mipmap_level = 4;
	constexpr Color color_black(0, 0, 0, 255);
	constexpr Color color_white(255, 255, 255, 255);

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

	std::vector<BitmapRef> GenerateSpriteMipmaps(BitmapRef bitmap) {
		std::vector<BitmapRef> mipmaps;
		if (!bitmap) {
			return mipmaps;
		}
		mipmaps.push_back(std::move(bitmap));
		while (mipmaps.size() <= max_mipmap_level) {
			const BitmapRef& previous = mipmaps.back();
			const int width = std::max(1, (previous->GetWidth() + 1) / 2);
			const int height = std::max(1, (previous->GetHeight() + 1) / 2);
			BitmapRef next = Bitmap::Create(width, height, true);
			if (!next) {
				Output::Warning("MapView: Unable to create a character sprite mipmap");
				break;
			}
			next->StretchBlit(Rect(0, 0, width, height), *previous, previous->GetRect(), Opacity::Opaque());
			mipmaps.push_back(std::move(next));
		}
		return mipmaps;
	}

	std::vector<int> VisibleSpritePositions(int position, int size, int period, int view_size, bool loops) {
		if (!loops || period <= 0) {
			if (position + size > 0 && position < view_size) {
				return { position };
			}
			return {};
		}

		while (position > 0) {
			position -= period;
		}
		while (position + size <= 0) {
			position += period;
		}

		std::vector<int> positions;
		for (; position < view_size; position += period) {
			positions.push_back(position);
		}
		return positions;
	}
}

Scene_MapView::Scene_MapView() {
	type = Scene::MapView;
}

void Scene_MapView::Start() {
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
	instructions->SetZ(Priority_Window + 1);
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
	exit_progress->SetZ(Priority_Window + 2);
	exit_progress->SetBitmap(progress_bitmap);
	exit_progress->SetX(8);
	exit_progress->SetY(instructions->GetY() + text_bitmap->GetHeight() + 2);
	exit_progress->SetVisible(false);
}

void Scene_MapView::InitializeMap() {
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

	const auto map_scene = std::dynamic_pointer_cast<Scene_Map>(Scene::Find(Scene::Map));
	if (!map_scene || !map_scene->spriteset || !map_scene->spriteset->GetTilemap()) {
		Output::Warning("MapView: Unable to access the current map chipset");
		return;
	}

	const BitmapRef& chipset = map_scene->spriteset->GetTilemap()->GetChipset();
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
	InitializeCharacterSprites(*map_scene);

	cursor_x = Main_Data::game_player->GetX();
	cursor_y = Main_Data::game_player->GetY();
	cursor_x = Game_Map::LoopHorizontal() ? Wrap(cursor_x, map_width) : std::clamp(cursor_x, 0, map_width - 1);
	cursor_y = Game_Map::LoopVertical() ? Wrap(cursor_y, map_height) : std::clamp(cursor_y, 0, map_height - 1);

	map_sprite.reset(new Sprite());
	map_sprite->SetZ(Priority_TilesetBelow);
	cursor_sprite.reset(new Sprite());
	cursor_sprite->SetZ(Priority_Window);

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
}

int Scene_MapView::GetViewportWidth() const {
	return std::max(1, Player::screen_width);
}

int Scene_MapView::GetViewportHeight() const {
	return std::max(1, Player::screen_height);
}

int Scene_MapView::GetMipmapLevel() const {
	return std::min(max_mipmap_level,
		zoom < 1.0 ? static_cast<int>(std::lround(std::log2(1.0 / zoom))) : 0);
}

void Scene_MapView::InitializeCharacterSprites(Scene_Map& map_scene) {
	std::unordered_set<Game_Character*> seen_characters;
	for (const auto& sprite : map_scene.spriteset->GetCharacterSprites()) {
		Game_Character* character = sprite->GetCharacter();
		if (!character || character->GetMapId() != Game_Map::GetMapId() ||
			!sprite->IsVisible() || !seen_characters.insert(character).second) {
			continue;
		}

		const BitmapRef& source = sprite->GetBitmap();
		const Rect source_rect = sprite->GetCurrentFrameRect();
		if (!source || source_rect.width <= 0 || source_rect.height <= 0 ||
			source_rect.x < 0 || source_rect.y < 0 ||
			source_rect.x + source_rect.width > source->GetWidth() ||
			source_rect.y + source_rect.height > source->GetHeight()) {
			continue;
		}

		BitmapRef frame = Bitmap::Create(source_rect.width, source_rect.height, true);
		if (!frame) {
			Output::Warning("MapView: Unable to create an event sprite bitmap");
			continue;
		}
		frame->Blit(0, 0, *source, source_rect, Opacity::Opaque());
		if (sprite->GetFlipX() || sprite->GetFlipY()) {
			BitmapRef flipped = Bitmap::Create(source_rect.width, source_rect.height, true);
			if (!flipped) {
				Output::Warning("MapView: Unable to create a flipped event sprite bitmap");
				continue;
			}
			flipped->FlipBlit(0, 0, *frame, frame->GetRect(), sprite->GetFlipX(), sprite->GetFlipY(), Opacity::Opaque());
			frame = std::move(flipped);
		}

		CharacterSpriteMipmap entry;
		entry.character = character;
		entry.mipmaps = GenerateSpriteMipmaps(std::move(frame));
		entry.z = sprite->GetZ();
		entry.origin_x = sprite->GetOx();
		entry.origin_y = sprite->GetOy();
		entry.opacity = sprite->GetOpacity();
		entry.blend_type = sprite->GetBlendType();
		if (!entry.mipmaps.empty()) {
			character_sprites.push_back(std::move(entry));
		}
	}

	std::stable_sort(character_sprites.begin(), character_sprites.end(),
		[](const CharacterSpriteMipmap& lhs, const CharacterSpriteMipmap& rhs) {
			return lhs.z < rhs.z;
		});
}

void Scene_MapView::DrawCharacterSprites(Bitmap& bitmap, bool above_tiles, double render_scale) {
	const int level = std::min(GetMipmapLevel(), 2);
	const int map_pixel_width = map_width * TILE_SIZE;
	const int map_pixel_height = map_height * TILE_SIZE;
	const int view_world_width = static_cast<int>(std::ceil(Player::screen_width / zoom));
	const int view_world_height = static_cast<int>(std::ceil(Player::screen_height / zoom));
	const int pixel_scale = SCREEN_TILE_SIZE / TILE_SIZE;

	for (const CharacterSpriteMipmap& sprite : character_sprites) {
		if ((sprite.z >= Priority_TilesetAbove) != above_tiles) {
			continue;
		}

		Game_Character* character = sprite.character;
		if (!character || !character->IsVisible() || character->GetMapId() != Game_Map::GetMapId() ||
			sprite.mipmaps.empty()) {
			continue;
		}

		const BitmapRef& image = sprite.mipmaps[std::min(level, static_cast<int>(sprite.mipmaps.size()) - 1)];
		const int sprite_width = sprite.mipmaps[0]->GetWidth();
		const int sprite_height = sprite.mipmaps[0]->GetHeight();
		const int destination_width = std::max(1, static_cast<int>(std::lround(sprite_width * render_scale)));
		const int destination_height = std::max(1, static_cast<int>(std::lround(sprite_height * render_scale)));
		int anchor_x = character->GetSpriteX() / pixel_scale + TILE_SIZE / 2;
		int anchor_y = character->GetSpriteY() / pixel_scale + TILE_SIZE - character->GetJumpHeight();
		if (Game_Map::LoopHorizontal()) {
			anchor_x = Wrap(anchor_x, map_pixel_width);
		}
		if (Game_Map::LoopVertical()) {
			anchor_y = Wrap(anchor_y, map_pixel_height);
		}

		int relative_x = anchor_x - camera_x * TILE_SIZE;
		int relative_y = anchor_y - camera_y * TILE_SIZE;
		if (Game_Map::LoopHorizontal()) {
			relative_x = Wrap(relative_x, map_pixel_width);
		}
		if (Game_Map::LoopVertical()) {
			relative_y = Wrap(relative_y, map_pixel_height);
		}

		const auto xs = VisibleSpritePositions(relative_x - sprite.origin_x, sprite_width,
			map_pixel_width, view_world_width, Game_Map::LoopHorizontal());
		const auto ys = VisibleSpritePositions(relative_y - sprite.origin_y, sprite_height,
			map_pixel_height, view_world_height, Game_Map::LoopVertical());
		for (int y : ys) {
			for (int x : xs) {
				bitmap.StretchBlit(
					Rect(static_cast<int>(std::lround(x * render_scale)), static_cast<int>(std::lround(y * render_scale)),
						destination_width, destination_height),
					*image,
					image->GetRect(),
					Opacity(sprite.opacity),
					static_cast<Bitmap::BlendMode>(sprite.blend_type));
			}
		}
	}
}

bool Scene_MapView::UpdateCamera(bool center_on_cursor) {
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

void Scene_MapView::RedrawMap() {
	if (!map_sprite || !lower_tiles || !upper_tiles) {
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
	bitmap->Fill(color_black);

	const int supersample = std::max(1, static_cast<int>(std::ceil(1.0 / (TILE_SIZE * zoom))));
	const int render_width = width * supersample;
	const int render_height = height * supersample;
	BitmapRef render_bitmap = bitmap;
	if (supersample > 1) {
		render_bitmap = Bitmap::Create(render_width, render_height, color_black);
		if (!render_bitmap) {
			Output::Warning("MapView: Unable to create a high-resolution map render target");
			return;
		}
	}
	const double render_scale = zoom * supersample;

	const int camera_ox = camera_x * TILE_SIZE;
	const int camera_oy = camera_y * TILE_SIZE;
	lower_tiles->SetOx(camera_ox);
	lower_tiles->SetOy(camera_oy);
	upper_tiles->SetOx(camera_ox);
	upper_tiles->SetOy(camera_oy);
	lower_tiles->Draw(*render_bitmap, TilemapLayer::TileBelow, 0, 0, nullptr,
		render_width, render_height, render_scale, GetMipmapLevel());
	upper_tiles->Draw(*render_bitmap, TilemapLayer::TileBelow + 1, 0, 0, nullptr,
		render_width, render_height, render_scale, GetMipmapLevel());
	DrawCharacterSprites(*render_bitmap, false, render_scale);
	lower_tiles->Draw(*render_bitmap, TilemapLayer::TileAbove, 0, 0, nullptr,
		render_width, render_height, render_scale, GetMipmapLevel());
	upper_tiles->Draw(*render_bitmap, TilemapLayer::TileAbove + 1, 0, 0, nullptr,
		render_width, render_height, render_scale, GetMipmapLevel());
	DrawCharacterSprites(*render_bitmap, true, render_scale);
	if (supersample > 1) {
		bitmap->StretchBlit(bitmap->GetRect(), *render_bitmap, render_bitmap->GetRect(), Opacity::Opaque());
	}
	map_sprite->SetZoomX(1.0);
	map_sprite->SetZoomY(1.0);
	UpdateCursorSprite();
}

void Scene_MapView::UpdateCursorSprite() {
	if (!cursor_sprite || map_width <= 0 || map_height <= 0) {
		return;
	}

	int screen_x = cursor_x - camera_x;
	int screen_y = cursor_y - camera_y;
	cursor_sprite->SetX(static_cast<int>(std::lround(screen_x * TILE_SIZE * zoom)));
	cursor_sprite->SetY(static_cast<int>(std::lround(screen_y * TILE_SIZE * zoom)));
	cursor_sprite->SetZoomX(std::max(1.0, zoom));
	cursor_sprite->SetZoomY(std::max(1.0, zoom));
}

void Scene_MapView::SetZoom(double new_zoom) {
	new_zoom = std::clamp(new_zoom, min_zoom, max_zoom);
	if (zoom == new_zoom || !map_sprite) {
		return;
	}
	zoom = new_zoom;
	UpdateCamera(true);
	RedrawMap();
}

void Scene_MapView::vUpdate() {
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
		Scene::Pop();
	}
}
