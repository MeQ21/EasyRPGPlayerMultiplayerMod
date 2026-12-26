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

// Headers
#include "sprite_character.h"
#include "cache.h"
#include "drawable_list.h"
#include "drawable_mgr.h"
#include "game_character.h"
#include "game_map.h"
#include "bitmap.h"
#include "output.h"
#include "player.h"
#include "scene.h"
#include "transform.h"
#include <algorithm>
#include <cmath>
#include <cstdlib>

namespace {

int FindRelativeOrderInList(const DrawableList& list, const Drawable* first, const Drawable* second) {
	int idx_first = -1;
	int idx_second = -1;
	int idx = 0;
	for (const Drawable* drawable : list) {
		if (drawable == first) {
			idx_first = idx;
			if (idx_second >= 0) {
				return idx_first < idx_second ? -1 : 1;
			}
		} else if (drawable == second) {
			idx_second = idx;
			if (idx_first >= 0) {
				return idx_first < idx_second ? -1 : 1;
			}
		}
		++idx;
	}
	return 0;
}

bool IsBitmapPixelVisible(const Bitmap& bmp, const uint32_t* pixels_u32, int stride_u32, uint32_t alpha_mask, int x, int y) {
	if (pixels_u32) {
		return (pixels_u32[y * stride_u32 + x] & alpha_mask) != 0;
	}
	return bmp.GetColorAt(x, y).alpha != 0;
}

struct ScopedClipRegion {
	Bitmap& dst;
	ScopedClipRegion(Bitmap& dst, pixman_region32_t* region) : dst(dst) {
		dst.SetClipRegion(region);
	}
	~ScopedClipRegion() {
		dst.SetClipRegion(nullptr);
	}
};

} // namespace

Sprite_Character::Sprite_Character(Game_Character* character, int x_offset, int y_offset) :
	character(character),
	tile_id(-1),
	character_index(0),
	chara_width(0),
	chara_height(0),
	x_offset(x_offset),
	y_offset(y_offset) {

	pixman_region32_init(&local_visible_region);
	pixman_region32_init(&draw_clip_region);

	if (character) {
		character->RegisterSprite(this);
	}

	Update();
}

Sprite_Character::~Sprite_Character() {
	if (character) {
		character->UnregisterSprite(this);
	}
	pixman_region32_fini(&local_visible_region);
	pixman_region32_fini(&draw_clip_region);
}

void Sprite_Character::OnCharacterMoved(Game_Character* new_character) {
	character = new_character;
}

void Sprite_Character::Draw(Bitmap &dst) {
	if (!character) {
		return;
	}

	if (custom_mode) {
		ApplyCustomFrame();
	} else if (UsesCharset()) {
		int row = character->GetFacing();
		auto frame = character->GetAnimFrame();
		if (frame >= lcf::rpg::EventPage::Frame_middle2) frame = lcf::rpg::EventPage::Frame_middle;
		SetSrcRect({frame * chara_width, row * chara_height, chara_width, chara_height});
	}

	SetFlashEffect(character->GetFlashColor());

	SetOpacity(character->GetOpacity() * fade_alpha / 255);

	SetX(character->GetScreenX() + x_offset);
	SetY(character->GetScreenY() + y_offset);

	int bush_split = 4 - character->GetBushDepth();
	SetBushDepth(bush_split > 3 ? 0 : GetHeight() / bush_split);

	if (has_occlusion) {
		if (visible_pixel_count <= 0) {
			return;
		}

		Rect src_rect;
		Rect dst_rect;
		if (!ComputeScreenGeometry(src_rect, dst_rect)) {
			return;
		}
		if (!PrepareClipRegion(dst_rect, dst.GetRect())) {
			return;
		}

		ScopedClipRegion clip_guard(dst, &draw_clip_region);
		Sprite::Draw(dst);
		return;
	}

	Sprite::Draw(dst);
}

void Sprite_Character::ResetOcclusion() {
	has_occlusion = false;
	visible_pixel_count = 0;
	occlusion_region_dirty = false;
}

bool Sprite_Character::IsDrawnBelow(const Sprite_Character& occluder) const {
	if (!character || !occluder.character) {
		return false;
	}

	const Drawable::Z_t my_z = character->GetScreenZ(x_offset, y_offset);
	const Drawable::Z_t occ_z = occluder.character->GetScreenZ(occluder.x_offset, occluder.y_offset);
	if (my_z < occ_z) {
		return true;
	}
	if (my_z > occ_z) {
		return false;
	}

	// Equal Z: std::stable_sort preserves DrawableList order.
	if (const DrawableList* local_list = DrawableMgr::GetLocalListPtr()) {
		const int order = FindRelativeOrderInList(*local_list, this, &occluder);
		if (order != 0) {
			return order < 0;
		}
	}
	if (auto scene_map = Scene::Find(Scene::SceneType::Map)) {
		const int order = FindRelativeOrderInList(scene_map->GetDrawableList(), this, &occluder);
		if (order != 0) {
			return order < 0;
		}
	}

	return false;
}

bool Sprite_Character::ComputeScreenGeometry(Rect& out_src_rect, Rect& out_screen_bounds) const {
	const BitmapRef& bmp = GetBitmap();
	if (!bmp || !character) {
		return false;
	}

	Rect frame_rect;
	if (custom_mode) {
		frame_rect = GetCustomFrameRect();
	} else if (UsesCharset()) {
		int row = character->GetFacing();
		auto frame = character->GetAnimFrame();
		if (frame >= lcf::rpg::EventPage::Frame_middle2) {
			frame = lcf::rpg::EventPage::Frame_middle;
		}
		frame_rect = { frame * chara_width, row * chara_height, chara_width, chara_height };
	} else {
		frame_rect = GetSrcRect();
	}

	Rect sprite_rect = GetSpriteRect();
	sprite_rect.Adjust(bmp->GetWidth(), bmp->GetHeight());
	out_src_rect = sprite_rect.GetSubRect(frame_rect);
	out_src_rect.Adjust(bmp->GetRect());
	if (out_src_rect.IsEmpty()) {
		return false;
	}

	const int sx = character->GetScreenX() + x_offset;
	const int sy = character->GetScreenY() + y_offset;
	const int ox_eff = GetOx() - GetRenderOx();
	const int oy_eff = GetOy() - GetRenderOy();
	const double zx = GetZoomX();
	const double zy = GetZoomY();
	const double angle = GetAngle();
	const int waver = GetWaverDepth();

	if (angle == 0.0 && zx == 1.0 && zy == 1.0 && waver == 0) {
		out_screen_bounds = Rect(sx - ox_eff, sy - oy_eff, out_src_rect.width, out_src_rect.height);
		return !out_screen_bounds.IsEmpty();
	}

	if (zx <= 0.0 || zy <= 0.0) {
		return false;
	}

	if (waver != 0) {
		const int max_shift = static_cast<int>(std::ceil(2.0 * zx * std::abs(waver)));
		out_screen_bounds = Rect(
			sx - static_cast<int>(std::floor(ox_eff * zx)) - max_shift,
			sy - static_cast<int>(std::floor(oy_eff * zy)),
			static_cast<int>(std::floor(out_src_rect.width * zx)) + 2 * max_shift,
			static_cast<int>(std::floor(out_src_rect.height * zy)));
		return !out_screen_bounds.IsEmpty();
	}

	if (angle != 0.0) {
		Transform fwd = Transform::Translation(sx, sy);
		fwd *= Transform::Rotation(angle);
		if (zx != 1.0 || zy != 1.0) {
			fwd *= Transform::Scale(zx, zy);
		}
		fwd *= Transform::Translation(-ox_eff, -oy_eff);
		out_screen_bounds = Bitmap::TransformRectangle(fwd, Rect{ 0, 0, out_src_rect.width, out_src_rect.height });
		return !out_screen_bounds.IsEmpty();
	}

	out_screen_bounds = Rect(
		sx - static_cast<int>(std::floor(ox_eff * zx)),
		sy - static_cast<int>(std::floor(oy_eff * zy)),
		static_cast<int>(std::floor(out_src_rect.width * zx)),
		static_cast<int>(std::floor(out_src_rect.height * zy)));
	return !out_screen_bounds.IsEmpty();
}

void Sprite_Character::ResizeOcclusionMask(int new_width, int new_height) {
	if (new_width <= 0 || new_height <= 0) {
		mask_width = 0;
		mask_height = 0;
		visible_pixel_count = 0;
		occlusion_region_dirty = true;
		return;
	}
	if (mask_width == new_width && mask_height == new_height) {
		return;
	}

	std::vector<uint8_t> resized(static_cast<size_t>(new_width) * new_height, 1);
	const int copy_w = std::min(mask_width, new_width);
	const int copy_h = std::min(mask_height, new_height);
	int new_visible = new_width * new_height;

	for (int y = 0; y < copy_h; ++y) {
		const uint8_t* src_row = &occlusion_mask[static_cast<size_t>(y) * mask_width];
		uint8_t* dst_row = &resized[static_cast<size_t>(y) * new_width];
		for (int x = 0; x < copy_w; ++x) {
			if (src_row[x] == 0) {
				dst_row[x] = 0;
				--new_visible;
			}
		}
	}

	occlusion_mask.swap(resized);
	mask_width = new_width;
	mask_height = new_height;
	visible_pixel_count = new_visible;
	occlusion_region_dirty = true;
}

void Sprite_Character::RebuildLocalVisibleRegion() {
	region_boxes.clear();
	for (int y = 0; y < mask_height; ++y) {
		const uint8_t* row = &occlusion_mask[static_cast<size_t>(y) * mask_width];
		int x = 0;
		while (x < mask_width) {
			while (x < mask_width && row[x] == 0) {
				++x;
			}
			if (x >= mask_width) {
				break;
			}
			const int x_start = x;
			while (x < mask_width && row[x] != 0) {
				++x;
			}
			region_boxes.push_back({ x_start, y, x, y + 1 });
		}
	}

	pixman_region32_fini(&local_visible_region);
	pixman_region32_init_rects(&local_visible_region, region_boxes.data(), static_cast<int>(region_boxes.size()));
	occlusion_region_dirty = false;
}

bool Sprite_Character::PrepareClipRegion(const Rect& dst_rect, const Rect& canvas_rect) {
	if (dst_rect.width != mask_width || dst_rect.height != mask_height) {
		ResizeOcclusionMask(dst_rect.width, dst_rect.height);
		if (visible_pixel_count <= 0) {
			return false;
		}
	}

	if (occlusion_region_dirty) {
		RebuildLocalVisibleRegion();
	}

	pixman_region32_copy(&draw_clip_region, &local_visible_region);
	pixman_region32_translate(&draw_clip_region, dst_rect.x, dst_rect.y);
	pixman_region32_intersect_rect(
		&draw_clip_region,
		&draw_clip_region,
		canvas_rect.x,
		canvas_rect.y,
		canvas_rect.width,
		canvas_rect.height);
	return pixman_region32_not_empty(&draw_clip_region) != 0;
}

void Sprite_Character::OccludeBy(Sprite_Character& occluder) {
	if (&occluder == this || !character || !occluder.character) {
		return;
	}
	if (has_occlusion && visible_pixel_count <= 0) {
		return;
	}
	if (!IsVisible() || !occluder.IsVisible()) {
		return;
	}
	if (!character->IsVisible() || !occluder.character->IsVisible()) {
		return;
	}
	if (character->GetOpacity() * fade_alpha / 255 <= 0 ||
		occluder.character->GetOpacity() * occluder.fade_alpha / 255 <= 0) {
		return;
	}

	// Drawing-order early-out: if this sprite is already drawn below the occluder,
	// normal rendering naturally draws the occluder on top.
	if (IsDrawnBelow(occluder)) {
		return;
	}

	SyncGraphicIfNeeded();
	occluder.SyncGraphicIfNeeded();

	const BitmapRef& occ_bmp = occluder.GetBitmap();
	if (!occ_bmp || occ_bmp->GetImageOpacity() == ImageOpacity::Transparent) {
		return;
	}

	Rect call_src_rect;
	Rect call_bounds;
	if (!ComputeScreenGeometry(call_src_rect, call_bounds)) {
		return;
	}

	Rect occ_src_rect;
	Rect occ_bounds;
	if (!occluder.ComputeScreenGeometry(occ_src_rect, occ_bounds)) {
		return;
	}

	// Screen-space bounding-box intersection check before per-pixel sampling.
	const int ix0 = std::max(call_bounds.x, occ_bounds.x);
	const int iy0 = std::max(call_bounds.y, occ_bounds.y);
	const int ix1 = std::min(call_bounds.x + call_bounds.width, occ_bounds.x + occ_bounds.width);
	const int iy1 = std::min(call_bounds.y + call_bounds.height, occ_bounds.y + occ_bounds.height);
	if (ix0 >= ix1 || iy0 >= iy1) {
		return;
	}

	if (has_occlusion && (mask_width != call_bounds.width || mask_height != call_bounds.height)) {
		ResizeOcclusionMask(call_bounds.width, call_bounds.height);
		if (visible_pixel_count <= 0) {
			return;
		}
	}

	const bool occ_all_opaque = !occ_bmp->GetTransparent() || occ_bmp->GetImageOpacity() == ImageOpacity::Opaque;
	const bool occ_use_u32 = !occ_all_opaque && occ_bmp->bpp() == 4 && occ_bmp->pixels() != nullptr;
	const uint32_t* occ_pixels_u32 = occ_use_u32 ? static_cast<const uint32_t*>(occ_bmp->pixels()) : nullptr;
	const int occ_stride_u32 = occ_use_u32 ? (occ_bmp->pitch() / static_cast<int>(sizeof(uint32_t))) : 0;
	const uint32_t occ_alpha_mask = occ_use_u32 ? occ_bmp->GetFormat().rgba_to_uint32_t(0, 0, 0, 0xFF) : 0;

	const bool occ_flip_x = occluder.GetFlipX();
	const bool occ_flip_y = occluder.GetFlipY();
	const double occ_zx = occluder.GetZoomX();
	const double occ_zy = occluder.GetZoomY();
	const double occ_angle = occluder.GetAngle();
	const int occ_waver = occluder.GetWaverDepth();
	const bool occ_simple_transform = (occ_angle == 0.0 && occ_zx == 1.0 && occ_zy == 1.0 && occ_waver == 0);

	auto hide_pixel = [&](int call_lx, int call_ly) {
		if (!has_occlusion) {
			occlusion_mask.assign(static_cast<size_t>(call_bounds.width) * call_bounds.height, 1);
			mask_width = call_bounds.width;
			mask_height = call_bounds.height;
			visible_pixel_count = call_bounds.width * call_bounds.height;
			has_occlusion = true;
		}
		uint8_t& cell = occlusion_mask[static_cast<size_t>(call_ly) * mask_width + call_lx];
		if (cell != 0) {
			cell = 0;
			--visible_pixel_count;
			occlusion_region_dirty = true;
		}
	};

	if (occ_simple_transform) {
		for (int sy = iy0; sy < iy1; ++sy) {
			const int call_ly = sy - call_bounds.y;
			const int occ_ly = sy - occ_bounds.y;
			const int src_y = occ_src_rect.y + (occ_flip_y ? (occ_src_rect.height - 1 - occ_ly) : occ_ly);

			for (int sx = ix0; sx < ix1; ++sx) {
				const int call_lx = sx - call_bounds.x;
				if (has_occlusion && occlusion_mask[static_cast<size_t>(call_ly) * mask_width + call_lx] == 0) {
					continue;
				}

				if (!occ_all_opaque) {
					const int occ_lx = sx - occ_bounds.x;
					const int src_x = occ_src_rect.x + (occ_flip_x ? (occ_src_rect.width - 1 - occ_lx) : occ_lx);
					if (!IsBitmapPixelVisible(*occ_bmp, occ_pixels_u32, occ_stride_u32, occ_alpha_mask, src_x, src_y)) {
						continue;
					}
				}

				hide_pixel(call_lx, call_ly);
				if (visible_pixel_count == 0) {
					return;
				}
			}
		}
		return;
	}

	// Transformed occluder path (zoom, rotation, or waver).
	const int occ_sx = occluder.character->GetScreenX() + occluder.x_offset;
	const int occ_sy = occluder.character->GetScreenY() + occluder.y_offset;
	const int occ_ox_eff = occluder.GetOx() - occluder.GetRenderOx();
	const int occ_oy_eff = occluder.GetOy() - occluder.GetRenderOy();

	if (occ_angle != 0.0 && occ_waver == 0) {
		Transform fwd = Transform::Translation(occ_sx, occ_sy);
		fwd *= Transform::Rotation(occ_angle);
		if (occ_zx != 1.0 || occ_zy != 1.0) {
			fwd *= Transform::Scale(occ_zx, occ_zy);
		}
		fwd *= Transform::Translation(-occ_ox_eff, -occ_oy_eff);
		const Transform inv = fwd.Inverse();

		for (int sy = iy0; sy < iy1; ++sy) {
			const int call_ly = sy - call_bounds.y;
			for (int sx = ix0; sx < ix1; ++sx) {
				const int call_lx = sx - call_bounds.x;
				if (has_occlusion && occlusion_mask[static_cast<size_t>(call_ly) * mask_width + call_lx] == 0) {
					continue;
				}

				pixman_vector_t vec = {{
					pixman_int_to_fixed(sx) + pixman_fixed_1 / 2,
					pixman_int_to_fixed(sy) + pixman_fixed_1 / 2,
					pixman_fixed_1
				}};
				if (!pixman_transform_point_3d(&inv.matrix, &vec)) {
					continue;
				}
				const int lx = pixman_fixed_to_int(vec.vector[0]);
				const int ly = pixman_fixed_to_int(vec.vector[1]);
				if (lx < 0 || lx >= occ_src_rect.width || ly < 0 || ly >= occ_src_rect.height) {
					continue;
				}

				if (!occ_all_opaque) {
					const int src_x = occ_src_rect.x + (occ_flip_x ? (occ_src_rect.width - 1 - lx) : lx);
					const int src_y = occ_src_rect.y + (occ_flip_y ? (occ_src_rect.height - 1 - ly) : ly);
					if (!IsBitmapPixelVisible(*occ_bmp, occ_pixels_u32, occ_stride_u32, occ_alpha_mask, src_x, src_y)) {
						continue;
					}
				}

				hide_pixel(call_lx, call_ly);
				if (visible_pixel_count == 0) {
					return;
				}
			}
		}
		return;
	}

	const int waver_base_x = occ_sx - static_cast<int>(std::floor(occ_ox_eff * occ_zx));
	const int waver_base_y = occ_sy - static_cast<int>(std::floor(occ_oy_eff * occ_zy));
	const int waver_yclip = waver_base_y < 0 ? -waver_base_y : 0;
	const int zoomed_w = static_cast<int>(std::floor(occ_src_rect.width * occ_zx));
	const int zoomed_h = static_cast<int>(std::floor(occ_src_rect.height * occ_zy));
	const double occ_waver_phase = occluder.GetWaverPhase();

	for (int sy = iy0; sy < iy1; ++sy) {
		const int call_ly = sy - call_bounds.y;
		const int row_i = sy - waver_base_y;
		if (row_i < 0 || row_i >= zoomed_h) {
			continue;
		}
		int row_x_base = waver_base_x;
		if (occ_waver != 0) {
			const double wave_sy = (row_i - waver_yclip) * (2.0 * M_PI) / (32.0 * occ_zy);
			const int wave_offset = static_cast<int>(2.0 * occ_zx * occ_waver * std::sin(occ_waver_phase + wave_sy));
			row_x_base += wave_offset;
		}

		const int ly = std::min(occ_src_rect.height - 1, static_cast<int>(std::floor(row_i / occ_zy)));
		const int src_y = occ_src_rect.y + (occ_flip_y ? (occ_src_rect.height - 1 - ly) : ly);

		for (int sx = ix0; sx < ix1; ++sx) {
			const int call_lx = sx - call_bounds.x;
			if (has_occlusion && occlusion_mask[static_cast<size_t>(call_ly) * mask_width + call_lx] == 0) {
				continue;
			}

			const int col_i = sx - row_x_base;
			if (col_i < 0 || col_i >= zoomed_w) {
				continue;
			}

			if (!occ_all_opaque) {
				const int lx = std::min(occ_src_rect.width - 1, static_cast<int>(std::floor(col_i / occ_zx)));
				const int src_x = occ_src_rect.x + (occ_flip_x ? (occ_src_rect.width - 1 - lx) : lx);
				if (!IsBitmapPixelVisible(*occ_bmp, occ_pixels_u32, occ_stride_u32, occ_alpha_mask, src_x, src_y)) {
					continue;
				}
			}

			hide_pixel(call_lx, call_ly);
			if (visible_pixel_count == 0) {
				return;
			}
		}
	}
}

bool Sprite_Character::SyncGraphicIfNeeded() {
	if (!character) {
		return false;
	}
	// Multiplayer: custom frames name their own sheet
	const CustomFrameSet& custom = character->GetCustomFrames();
	const bool use_custom = custom.Active();
	const std::string& wanted_name = use_custom ? custom.sheet : character->GetSpriteName();
	const int wanted_version = use_custom ? custom.version : 0;
	if (tile_id != character->GetTileId() ||
		character_name != wanted_name ||
		character_index != character->GetSpriteIndex() ||
		custom_version != wanted_version ||
		refresh_bitmap
	) {
		tile_id = character->GetTileId();
		character_name = wanted_name;
		character_index = character->GetSpriteIndex();
		custom_version = wanted_version;
		refresh_bitmap = false;

		if (UsesCharset()) {
			FileRequestAsync* char_request = AsyncHandler::RequestFile("CharSet", character_name);
			char_request->SetGraphicFile(true);
			request_id = char_request->Bind(&Sprite_Character::OnCharSpriteReady, this);
			char_request->Start();
		} else {
			const auto chipset_name = Game_Map::GetChipsetName();
			if (chipset_name.empty()) {
				OnTileSpriteReady(nullptr);
			} else {
				FileRequestAsync *tile_request = AsyncHandler::RequestFile("ChipSet", Game_Map::GetChipsetName());
				tile_request->SetGraphicFile(true);
				request_id = tile_request->Bind(&Sprite_Character::OnTileSpriteReady, this);
				tile_request->Start();
			}
		}
		return true;
	}
	return false;
}

void Sprite_Character::Update() {
	if (!character) {
		return;
	}
	SyncGraphicIfNeeded();

	SetVisible(character->IsVisible());
	SetZ(character->GetScreenZ(x_offset, y_offset));
}

Game_Character* Sprite_Character::GetCharacter() {
	return character;
}

Rect Sprite_Character::GetCurrentFrameRect() const {
	if (!character || !UsesCharset()) {
		return GetSrcRect();
	}

	if (custom_mode) {
		return GetSpriteRect().GetSubRect(GetCustomFrameRect());
	}

	int frame = character->GetAnimFrame();
	if (frame >= lcf::rpg::EventPage::Frame_middle2) {
		frame = lcf::rpg::EventPage::Frame_middle;
	}
	const Rect frame_rect{
		frame * chara_width,
		character->GetFacing() * chara_height,
		chara_width,
		chara_height
	};
	return GetSpriteRect().GetSubRect(frame_rect);
}

void Sprite_Character::SetCharacter(Game_Character* new_character) {
	if (character == new_character) {
		return;
	}
	if (character) {
		character->UnregisterSprite(this);
	}
	character = new_character;
	if (character) {
		character->RegisterSprite(this);
	}
	ResetOcclusion();
}

bool Sprite_Character::UsesCharset() const {
	return !character_name.empty();
}

void Sprite_Character::OnTileSpriteReady(FileRequestResult*) {
	const auto chipset = Game_Map::GetChipsetName();

	BitmapRef tile;
	if (!chipset.empty()) {
		tile = Cache::Tile(Game_Map::GetChipsetName(), tile_id);
	}
	else {
		tile = Bitmap::Create(16, 16, true);
	}

	SetBitmap(tile);

	SetSrcRect({ 0, 0, TILE_SIZE, TILE_SIZE });
	SetOx(8);
	SetOy(16);

	Update();
}

void Sprite_Character::ChipsetUpdated() {
	if (UsesCharset()) {
		return;
	}
	refresh_bitmap = true;
}

Rect Sprite_Character::GetCharacterRect(std::string_view name, int index, const Rect bitmap_rect) {
	Rect rect;
	rect.width = 24 * (TILE_SIZE / 16) * 3;
	rect.height = 32 * (TILE_SIZE / 16) * 4;

	// Allow large 4x2 spriteset of 3x4 sprites
	// when the character name starts with a $ sign.
	// This is not exactly the VX Ace way because
	// VX Ace uses a single 1x1 spriteset of 3x4 sprites.
	if (!name.empty() && name.front() == '$') {
		if (!Player::HasEasyRpgExtensions()) {
			Output::Debug("Ignoring large charset {}. EasyRPG Extension not enabled.", name);
		} else {
			rect.width = bitmap_rect.width * (TILE_SIZE / 16) / 4;
			rect.height = bitmap_rect.height * (TILE_SIZE / 16) / 2;
		}
	}
	rect.x = (index % 4) * rect.width;
	rect.y = (index / 4) * rect.height;
	return rect;
}

Rect Sprite_Character::GetCustomFrameRect() const {
	if (custom_frame_list.empty()) {
		return {};
	}
	int index = character ? character->GetCustomFrames().cursor : 0;
	if (custom_directional && character) {
		// Like a sprite: the row of the direction it faces, the column of its walk step
		int step = character->GetAnimFrame();
		if (step >= lcf::rpg::EventPage::Frame_middle2) step = lcf::rpg::EventPage::Frame_middle;
		const int facing = std::max(0, std::min(3, character->GetFacing()));
		index = facing * 3 + std::max(0, std::min(2, step));
	}
	index = std::abs(index) % static_cast<int>(custom_frame_list.size());
	const CustomFrame& frame = custom_frame_list[index];
	return { frame.col * custom_cell_width, frame.row * custom_cell_height, custom_cell_width, custom_cell_height };
}

void Sprite_Character::ApplyCustomFrame() {
	const Rect rect = GetCustomFrameRect();
	SetSrcRect(rect);
	// Same anchor as a normal character: bottom center of the frame
	SetOx(rect.width / 2);
	SetOy(rect.height);
}

void Sprite_Character::OnCharSpriteReady(FileRequestResult*) {
	SetBitmap(Cache::Charset(character_name));

	custom_mode = false;
	custom_frame_list.clear();
	custom_directional = false;
	if (character) {
		const CustomFrameSet& custom = character->GetCustomFrames();
		if (custom.Active() && custom.version == custom_version && custom.sheet == character_name) {
			custom_cell_width = GetBitmap()->GetWidth() / CustomFrameSet::kColumns;
			custom_cell_height = GetBitmap()->GetHeight() / CustomFrameSet::kRows;
			// A sheet too small for the grid is drawn as usual
			if (custom_cell_width > 0 && custom_cell_height > 0) {
				custom_mode = true;
				custom_frame_list = custom.frames;
				custom_directional = custom.directional && custom.frames.size() == CustomFrameSet::kDirectionalFrames;
			}
		}
	}
	if (custom_mode) {
		// The frame is a cell of the whole sheet
		SetSpriteRect(GetBitmap()->GetRect());
		chara_width = custom_cell_width;
		chara_height = custom_cell_height;
		ApplyCustomFrame();
		Update();
		return;
	}

	auto rect = GetCharacterRect(character_name, character_index, GetBitmap()->GetRect());
	chara_width = rect.width / 3;
	chara_height = rect.height / 4;
	SetOx(chara_width / 2);
	SetOy(chara_height);
	SetSpriteRect(rect);

	Update();
}
