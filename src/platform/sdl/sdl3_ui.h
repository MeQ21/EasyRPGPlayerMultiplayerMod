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

#ifndef EP_SDL3_UI_H
#define EP_SDL3_UI_H

// Headers
#include "baseui.h"
#include "rect.h"
#include "system.h"

#include <SDL3/SDL.h>
#include <array>

extern "C" {
	union SDL_Event;
	struct SDL_Texture;
	struct SDL_Window;
	struct SDL_Renderer;
}

struct AudioInterface;

/**
 * Sdl3Ui class.
 */
class Sdl3Ui final : public BaseUi {
public:
	/**
	 * Constructor.
	 *
	 * @param width window client width.
	 * @param height window client height.
	 * @param cfg config options
	 */
	Sdl3Ui(long width, long height, const Game_Config& cfg);

	/**
	 * Destructor.
	 */
	~Sdl3Ui() override;

	/**
	 * Inherited from BaseUi.
	 */
	/** @{ */
	bool vChangeDisplaySurfaceResolution(int new_width, int new_height) override;
	void ToggleFullscreen() override;
	void ToggleZoom() override;
	void UpdateDisplay() override;
	void SetTitle(const std::string &title) override;
	bool ShowCursor(bool flag) override;
	bool ProcessEvents() override;
	void SetScalingMode(ConfigEnum::ScalingMode) override;
	void ToggleStretch() override;
	void ToggleVsync() override;
	void SetScreenScale(int scale) override;
	void vGetConfig(Game_ConfigVideo& cfg) const override;
	bool OpenURL(std::string_view url) override;
	Rect GetWindowMetrics() const override;
	bool HandleErrorOutput(const std::string &message) override;
	void* GetNativeWindow() override;

#ifdef SUPPORT_AUDIO
	AudioInterface& GetAudio() override;
#endif

	/** @} */

private:
	/**
	 * Refreshes the display mode after it was changed.
	 *
	 * @return whether the change was successful.
	 */
	bool RefreshDisplayMode();

	void BeginDisplayModeChange();
	void EndDisplayModeChange();

	/**
	 * Processes a SDL Event.
	 */
	/** @{ */

	void ProcessEvent(SDL_Event &sdl_event);

	void ProcessWindowEvent(SDL_Event &evnt);
	void ProcessKeyDownEvent(SDL_Event &evnt);
	void ProcessKeyUpEvent(SDL_Event &evnt);
	void ProcessMouseMotionEvent(SDL_Event &evnt);
	void ProcessMouseButtonEvent(SDL_Event &evnt);
	void ProcessMouseWheelEvent(SDL_Event &evnt);
	void ProcessControllerAdded(SDL_Event &evnt);
	void ProcessControllerRemoved(SDL_Event &evnt);
	void ProcessControllerButtonEvent(SDL_Event &evnt);
	void ProcessControllerAxisEvent(SDL_Event &evnt);
	void ProcessFingerEvent(SDL_Event & evnt);

	/** @} */

	/**
	 * Mouse buttons (and the first finger on a touch screen, which acts as the
	 * left button) go through these so a click shorter than one game frame is
	 * never lost: a release is held back until the game has seen the press, and
	 * a new press right after a release waits until the game saw the release.
	 */
	/** @{ */
	void MouseButtonDown(int button);
	void MouseButtonUp(int button);
	void ApplyPendingMouseButtons();
	/** Converts a window position (in render coordinates if possible) to the main surface. */
	Point WindowToSurface(float x, float y, bool render_coordinates) const;
	/** @} */

	struct MouseButtonState {
		bool unread = false;           // pressed, but the game hasn't read it yet
		bool released_unread = false;  // released, but the game hasn't read it yet
		bool release_pending = false;  // release waits for the game to see the press
		bool press_pending = false;    // press waits for the game to see the release
	};
	std::array<MouseButtonState, 3> mouse_buttons = {};

	/** Finger that currently acts as the left mouse button (touch screens). */
	bool primary_finger_down = false;
	SDL_FingerID primary_finger = 0;
	/** Time of the last finger event: browsers send a fake mouse click after a tap. */
	Uint64 last_finger_ticks = 0;

	/**
	 * Two finger tap = B (cancel / open the menu). The first finger's click waits a
	 * moment (kFingerClickDelay) so a second finger landing right after it can turn
	 * the touch into the gesture instead of a click on whatever is under the finger.
	 */
	/** @{ */
	static constexpr Uint64 kFingerClickDelay = 80;
	static constexpr Uint64 kTwoFingerTapMax = 500;
	int fingers_down = 0;
	bool primary_click_deferred = false;
	Uint64 primary_down_ticks = 0;
	bool two_finger_gesture = false;
	/** The first two fingers on the screen, in game pixels, for pinching (BaseUi::GetPinchDistance). */
	SDL_FingerID pinch_ids[2] = { 0, 0 };
	bool pinch_down[2] = { false, false };
	Point pinch_pos[2];
	/** Distance when the second finger came down, and how far it changed since (a pinch, not a tap). */
	float pinch_start_distance = 0.0f;
	float pinch_change = 0.0f;
	static constexpr float kTwoFingerTapMaxPinch = 12.0f;
	void UpdatePinch(SDL_Event& evnt, const Point& pos);
	Uint64 two_finger_start_ticks = 0;
	/** B is held down until the game has read it once */
	bool gesture_cancel_down = false;
	void ApplyDeferredFingerClick();
	/** @} */

	/**
	 * Sets app icon.
	 */
	void SetAppIcon();

	/**
	 * Resets keys states.
	 */
	void ResetKeys();

	void RequestVideoMode(int width, int height, int zoom, bool fullscreen, bool vsync);

	/** Last display mode. */
	DisplayMode last_display_mode;

	/** Main SDL window. */
	SDL_Texture* sdl_texture_game = nullptr;
	SDL_Window* sdl_window = nullptr;
	SDL_Renderer* sdl_renderer = nullptr;
	SDL_Joystick *sdl_joystick = nullptr;

	Rect window_mode_metrics;
	SDL_Rect viewport = {};
	struct {
		int width = 0;
		int height = 0;
		bool size_changed = true;
		float scale = 0.f;
	} window = {};

	SDL_PixelFormat texture_format = SDL_PIXELFORMAT_UNKNOWN;

#ifdef SUPPORT_AUDIO
	std::unique_ptr<AudioInterface> audio_;
#endif
};

#endif
