#include "chat_integrated.h"
#include <memory>
#include <vector>
#include <utility>
#include <regex>
#include <algorithm>
#include <chrono>
#include <cmath>
#include "window_base.h"
#include "scene.h"
#include "bitmap.h"
#include "output.h"
#include "drawable_mgr.h"
#include "font.h"
#include "cache.h"
#include "utils.h"
#include "player.h"
#include "compiler.h"
#include "connection.h"
#include "packets/chatmsgpacket.h"
#include "packets/datapacket.h"

#include "options.h"
#include "rand.h"
#include "baseui.h"
#include <SDL3/SDL_events.h>
#include <SDL3/SDL_keyboard.h>
#include <SDL3/SDL_keycode.h>
#include <SDL3/SDL_clipboard.h>
#include "multiplayerstate.h"

#ifdef __EMSCRIPTEN__
#include <emscripten.h>
#endif

namespace {
	using Chat_Integrated::CV_LOCAL;
	using Chat_Integrated::CV_GLOBAL;

	// Draw order: above every game layer (including transitions, so the chat
	// stays visible during screen fades), below the message overlay.
	constexpr Drawable::Z_t Z_CHAT_PANEL = Priority_Transition + 2;
	constexpr Drawable::Z_t Z_CHAT = Priority_Transition + 3;

	// Constants for chat input limits
	const unsigned int MAXCHARSINPUT_MESSAGE = 512;
	const unsigned int MAXMESSAGES = 100;

	// Message log scrolling, in pixels: per arrow key press, per mouse wheel notch
	constexpr int SCROLL_STEP = 12;
	constexpr float WHEEL_STEP = 24.f;

	struct ChatEntry {
		std::string colorA;
		std::string colorB;
		std::string colorC;
		Chat_Integrated::VisibilityType visibility;
		ChatEntry(std::string a, std::string b, std::string c, Chat_Integrated::VisibilityType v) {
			colorA = a;
			colorB = b;
			colorC = c;
			visibility = v;
		}
	};

	////////////////
	////////////////

	class DrawableTypeBox : public Drawable {
		Rect BOUNDS;
		const unsigned int typeBleed = 3;
		const unsigned int typePaddingHorz = 9;
		const unsigned int typePaddingVert = 6;
		const unsigned int labelPaddingHorz = 8;
		const unsigned int labelPaddingVert = 6;
		const unsigned int labelMargin = 40;

		BitmapRef typeText;
		BitmapRef label;
		std::string labelText;
		BitmapRef caret;
		unsigned int caretIndexTail = 0;
		unsigned int caretIndexHead = 0;
		std::vector<unsigned int> typeCharOffsets;
		std::u32string measuredText;  // text typeCharOffsets was measured for
		unsigned int scroll = 0;
		std::u32string currentText;
		bool hasFocus = false;
		bool caretEnabled = true;  // browser: shown but not focused -> no caret
		unsigned int caretBlinkTimer = 0;
		bool caretVisible = true;

		unsigned int getLabelMargin() {
			return (label->GetRect().width > 1) ? labelMargin : 0;
		}
	public:
		DrawableTypeBox(int x, int y, int w, int h) : Drawable(Z_CHAT, Drawable::Flags::Global), BOUNDS(x, y, w, h) {
			DrawableMgr::Register(this);

			std::string caretChar = "|";
			const unsigned int caretLeftKerning = 2;
			auto cRect = Text::GetSize(*Font::Default(), caretChar);
			caret = Bitmap::Create(cRect.width + 1 - caretLeftKerning, cRect.height + 1, true);
			Text::Draw(*caret, -caretLeftKerning, 0, *Font::Default(), *Cache::SystemOrBlack(), 0, caretChar);

			updateTypeText(std::u32string());
			setLabel("");
		}

		void Draw(Bitmap& dst) {
			const unsigned int labelPad = getLabelMargin();
			const unsigned int typeVisibleWidth = BOUNDS.width - typePaddingHorz * 2 - labelPad;
			auto rect = typeText->GetRect();
			Rect cutoffRect = Rect(scroll - typeBleed, rect.y, std::min<int>(typeVisibleWidth, rect.width - scroll) + typeBleed * 2, rect.height);

			dst.Blit(BOUNDS.x + labelPad + typePaddingHorz - typeBleed, BOUNDS.y + typePaddingVert, *typeText, cutoffRect, Opacity::Opaque());

			if (hasFocus && caretEnabled && caretVisible) {
				dst.Blit(BOUNDS.x + labelPad + typePaddingHorz + typeCharOffsets[caretIndexHead] - scroll, BOUNDS.y + typePaddingVert, *caret, caret->GetRect(), Opacity::Opaque());
			}

			dst.Blit(BOUNDS.x + labelPaddingHorz, BOUNDS.y + labelPaddingVert, *label, label->GetRect(), Opacity::Opaque());

			const unsigned int caretStart = std::min<unsigned int>(caretIndexTail, caretIndexHead);
			const unsigned int caretEnd = std::max<unsigned int>(caretIndexTail, caretIndexHead);
			const unsigned int selectStart = BOUNDS.x + labelPad + typePaddingHorz + std::max<int>(typeCharOffsets[caretStart] - scroll, -typeBleed);
			const unsigned int selectEnd = BOUNDS.x + labelPad + typePaddingHorz + std::min<int>(typeCharOffsets[caretEnd] - scroll, typeVisibleWidth + typeBleed);
			Rect selectedRect = Rect(selectStart, BOUNDS.y + typePaddingVert, selectEnd - selectStart, BOUNDS.height - typePaddingVert * 2);
			dst.FillRect(selectedRect, Color(255, 255, 255, 100));
		};

		void updateTypeText(std::u32string text) {
			currentText = text;
			// Caret offsets are the widths of every prefix of the text. Prefixes
			// shared with the previously measured text keep their width, so
			// typing at the end only measures the new characters.
			size_t common = 0;
			while (common < measuredText.size() && common < text.size() && measuredText[common] == text[common]) {
				common++;
			}
			typeCharOffsets.resize(std::min(typeCharOffsets.size(), common + 1));
			const size_t nChars = text.size();
			for (size_t k = typeCharOffsets.size(); k <= nChars; k++) {
				typeCharOffsets.push_back(Text::GetSize(*Font::Default(), Utils::EncodeUTF(text.substr(0, k))).width);
			}
			measuredText = text;
			Rect accumulatedRect = Text::GetSize(*Font::Default(), Utils::EncodeUTF(text));

			typeText = Bitmap::Create(accumulatedRect.width + 1, accumulatedRect.height + 1, true);
			Text::Draw(*typeText, 0, 0, *Font::Default(), *Cache::SystemOrBlack(), 0, Utils::EncodeUTF(text));
		}

		void seekCaret(unsigned int seekTail, unsigned int seekHead) {
			caretIndexTail = seekTail;
			caretIndexHead = seekHead;
			const unsigned int labelPad = getLabelMargin();
			const unsigned int typeVisibleWidth = BOUNDS.width - typePaddingHorz * 2 - labelPad;
			const unsigned int caretOffset = typeCharOffsets[caretIndexHead];
			const int relativeOffset = caretOffset - scroll;
			if (relativeOffset < 0) {
				scroll += relativeOffset;
			} else if (relativeOffset >= typeVisibleWidth) {
				scroll += relativeOffset - typeVisibleWidth;
			}
		}

		void setLabel(std::string l) {
			labelText = l;
			std::string prompt = (l != "") ? l + ":" : "";
			auto lRect = Text::GetSize(*Font::Default(), prompt);
			label = Bitmap::Create(lRect.width + 1, lRect.height + 1, true);
			Text::Draw(*label, 0, 0, *Font::Default(), *Cache::SystemOrBlack(), 1, prompt);
		}

		// Text colors come from the system graphic: redraw once it is (re)loaded
		void refreshTheme() {
			setLabel(labelText);
			updateTypeText(currentText);
		}

		Rect getFormBounds() {
			const unsigned int labelPad = getLabelMargin();
			return Rect(BOUNDS.x + labelPad, BOUNDS.y, BOUNDS.width - labelPad, BOUNDS.height);
		}

		void setFocus(bool focus) {
			hasFocus = focus;
			if (focus) {
				SetVisible(true);
				caretBlinkTimer = 0;
				caretVisible = true;
#ifndef __EMSCRIPTEN__
				// Standalone: the player itself receives the typed text
				void* window = DisplayUi ? DisplayUi->GetNativeWindow() : nullptr;
				if (window) {
					SDL_StartTextInput(static_cast<SDL_Window*>(window));
					SDL_Rect rect = {static_cast<int>(BOUNDS.x), static_cast<int>(BOUNDS.y), static_cast<int>(BOUNDS.width), static_cast<int>(BOUNDS.height)};
					SDL_SetTextInputArea(static_cast<SDL_Window*>(window), &rect, 0);
				}
#endif
			} else {

				SetVisible(false);
#ifndef __EMSCRIPTEN__
				void* window = DisplayUi ? DisplayUi->GetNativeWindow() : nullptr;
				if (window) {
					SDL_StopTextInput(static_cast<SDL_Window*>(window));
				}
#endif
			}
		}

		void setCaretEnabled(bool enabled) {
			caretEnabled = enabled;
		}

		// Show a given text, selection and caret (anchor = selection start side, caret = moving side)
		void setState(const std::u32string& text, unsigned int anchor, unsigned int caret) {
			// Re-rendering measures every prefix of the text: only do it when it changed
			if (text != currentText) {
				currentText = text;
				updateTypeText(currentText);
			}
			const unsigned int size = currentText.size();
			seekCaret(std::min(anchor, size), std::min(caret, size));
		}

		void updateCaretBlink() {
			if (!hasFocus) return;
			caretBlinkTimer++;
			if (caretBlinkTimer >= 30) {
				caretVisible = !caretVisible;
				caretBlinkTimer = 0;
			}
		}

#ifndef __EMSCRIPTEN__
		// Standalone only: in the browser the web chat input does all text editing
		void handleTextInput(const char* text) {
			std::u32string utf32 = Utils::DecodeUTF32(text);
			for (char32_t ch : utf32) {
				if (ch == '\n' || ch == '\r') continue;
				if (currentText.size() >= MAXCHARSINPUT_MESSAGE) continue;
				currentText.insert(currentText.begin() + caretIndexHead, ch);
				caretIndexHead++;
				caretIndexTail = caretIndexHead;
			}
			updateTypeText(currentText);
			seekCaret(caretIndexTail, caretIndexHead);
		}

		void handleKeyDown(SDL_Keycode key, SDL_Keymod mod) {
			bool shift = (mod & SDL_KMOD_SHIFT) != 0;
			bool ctrl = (mod & SDL_KMOD_CTRL) != 0;

			switch (key) {
				case SDLK_SPACE:
					if (currentText.size() < MAXCHARSINPUT_MESSAGE) {
						// Replace selected text if necessary
						if (caretIndexTail != caretIndexHead) {
							unsigned int start = std::min(caretIndexTail, caretIndexHead);
							unsigned int end = std::max(caretIndexTail, caretIndexHead);
						
							currentText.erase(start, end - start);
							caretIndexHead = start;
						}
					
						// Insert space at cursor
						currentText.insert(currentText.begin() + caretIndexHead, U' ');
						caretIndexHead++;
						caretIndexTail = caretIndexHead;
					
						updateTypeText(currentText);
						seekCaret(caretIndexTail, caretIndexHead);
					}
					break;

				case SDLK_LEFT:
					if (caretIndexHead > 0) {
						caretIndexHead--;
						if (!shift) caretIndexTail = caretIndexHead;
						seekCaret(caretIndexTail, caretIndexHead);
					}
					break;
				case SDLK_RIGHT:
					if (caretIndexHead < currentText.size()) {
						caretIndexHead++;
						if (!shift) caretIndexTail = caretIndexHead;
						seekCaret(caretIndexTail, caretIndexHead);
					}
					break;
				case SDLK_HOME:
					caretIndexHead = 0;
					if (!shift) caretIndexTail = caretIndexHead;
					seekCaret(caretIndexTail, caretIndexHead);
					break;
				case SDLK_END:
					caretIndexHead = currentText.size();
					if (!shift) caretIndexTail = caretIndexHead;
					seekCaret(caretIndexTail, caretIndexHead);
					break;
				case SDLK_BACKSPACE:
					if (caretIndexTail != caretIndexHead) {
						unsigned int start = std::min(caretIndexTail, caretIndexHead);
						unsigned int end = std::max(caretIndexTail, caretIndexHead);
						currentText.erase(start, end - start);
						caretIndexHead = start;
						caretIndexTail = start;
					} else if (caretIndexHead > 0) {
						currentText.erase(caretIndexHead - 1, 1);
						caretIndexHead--;
						caretIndexTail = caretIndexHead;
					}
					updateTypeText(currentText);
					seekCaret(caretIndexTail, caretIndexHead);
					break;
				case SDLK_DELETE:
					if (caretIndexTail != caretIndexHead) {
						unsigned int start = std::min(caretIndexTail, caretIndexHead);
						unsigned int end = std::max(caretIndexTail, caretIndexHead);
						currentText.erase(start, end - start);
						caretIndexHead = start;
						caretIndexTail = start;
					} else if (caretIndexHead < currentText.size()) {
						currentText.erase(caretIndexHead, 1);
					}
					updateTypeText(currentText);
					seekCaret(caretIndexTail, caretIndexHead);
					break;
				case SDLK_C:
					if (ctrl && caretIndexTail != caretIndexHead) {
						unsigned int start = std::min(caretIndexTail, caretIndexHead);
						unsigned int end = std::max(caretIndexTail, caretIndexHead);
						std::u32string selected = currentText.substr(start, end - start);
						std::string utf8 = Utils::EncodeUTF(selected);
						SDL_SetClipboardText(utf8.c_str());
					}
					break;
				case SDLK_V:
					if (ctrl) {
						char* clipboard = SDL_GetClipboardText();
						if (clipboard) {
							handleTextInput(clipboard);
							SDL_free(clipboard);
						}
					}
					break;
				case SDLK_X:
					if (ctrl && caretIndexTail != caretIndexHead) {
						unsigned int start = std::min(caretIndexTail, caretIndexHead);
						unsigned int end = std::max(caretIndexTail, caretIndexHead);
						std::u32string selected = currentText.substr(start, end - start);
						std::string utf8 = Utils::EncodeUTF(selected);
						SDL_SetClipboardText(utf8.c_str());
						currentText.erase(start, end - start);
						caretIndexHead = start;
						caretIndexTail = start;
						updateTypeText(currentText);
						seekCaret(caretIndexTail, caretIndexHead);
					}
					break;
				case SDLK_A:
					if (ctrl) {
						caretIndexTail = 0;
						caretIndexHead = currentText.size();
						seekCaret(caretIndexTail, caretIndexHead);
					}
					break;
			}
		}

#endif

		std::u32string getText() const {
			return currentText;
		}

		void setText(std::u32string text) {
			currentText = text;
			caretIndexHead = text.size();
			caretIndexTail = caretIndexHead;
			updateTypeText(currentText);
			seekCaret(caretIndexTail, caretIndexHead);
		}

		void clearText() {
			currentText.clear();
			caretIndexHead = 0;
			caretIndexTail = 0;
			updateTypeText(currentText);
			seekCaret(caretIndexTail, caretIndexHead);
		}

		void setMaxChars(unsigned int maxChars) {
			// This is handled in the chat logic
			(void)maxChars;
		}
	};

	////////////////
	////////////////

	class DrawableOnlineStatus : public Drawable {
		Rect BOUNDS;
		const unsigned int paddingHorz = 8;
		const unsigned int paddingVert = 6;

		BitmapRef connStatus;
		BitmapRef roomStatus;
	public:
		DrawableOnlineStatus(int x, int y, int w, int h) : Drawable(Z_CHAT, Drawable::Flags::Global), BOUNDS(x, y, w, h) {
			DrawableMgr::Register(this);
			setConnectionStatus(false);
			setRoomStatus(0);
		}

		void Draw(Bitmap& dst) {
			dst.Blit(BOUNDS.x + paddingHorz, BOUNDS.y + paddingVert, *connStatus, connStatus->GetRect(), Opacity::Opaque());
			auto rRect = roomStatus->GetRect();
			dst.Blit(BOUNDS.x + BOUNDS.width - paddingHorz - rRect.width, BOUNDS.y + paddingVert, *roomStatus, rRect, Opacity::Opaque());
		};

		void setConnectionStatus(bool status) {
			std::string connLabel = status ? "Connected" : "Disconnected";
			auto cRect = Text::GetSize(*Font::Default(), connLabel);
			connStatus = Bitmap::Create(cRect.width + 1, cRect.height + 1, true);
			Text::Draw(*connStatus, 0, 0, *Font::Default(), *Cache::SystemOrBlack(), 2, connLabel);
		}

		void setRoomStatus(unsigned int roomID) {
			std::string roomLabel = "Room #" + std::to_string(roomID);
			auto rRect = Text::GetSize(*Font::Default(), roomLabel);
			roomStatus = Bitmap::Create(rRect.width + 1, rRect.height + 1, true);
			Text::Draw(*roomStatus, 0, 0, *Font::Default(), *Cache::SystemOrBlack(), 2, roomLabel);
		}
	};

	////////////////
	////////////////

	class DrawableChatLog : public Drawable {
		struct DrawableChatEntry {
			ChatEntry* messageData;
			BitmapRef renderGraphic;
			bool dirty;
			DrawableChatEntry(ChatEntry* msg) {
				messageData = msg;
				renderGraphic = nullptr;
				dirty = true;
			}
		};

		Rect BOUNDS;
		const unsigned int messageMargin = 3;
		const unsigned int scrollFrame = 4;
		const unsigned int scrollBleed = 16;

		Window_Base scrollBox;
		std::vector<DrawableChatEntry> messages;
		// Scroll offsets count pixels up from the newest message. scrollPosition
		// (what is drawn) eases towards scrollTarget, see animateScroll().
		int scrollPosition = 0;
		float scrollCurrent = 0;
		float scrollTarget = 0;
		std::chrono::steady_clock::time_point lastScrollFrame;
		bool scrollBarWanted = false;  // chat open: always show the scroll bar
		unsigned int scrollContentHeight = 0;
		unsigned short visibilityFlags = CV_LOCAL | CV_GLOBAL;
		BitmapRef currentTheme;

		void buildMessageGraphic(DrawableChatEntry& msg) {
			struct Glyph {
				Utils::TextRet data;
				Rect dims;
				unsigned short color;
			};
			using GlyphLine = std::vector<Glyph>;
			auto extractGlyphs = [](const std::string& str, unsigned short color, GlyphLine& line, unsigned int& width) {
				const auto* iter = str.data();
				const auto* end = str.data() + str.size();
				while (iter != end) {
					auto resp = Utils::TextNext(iter, end, 0);
					iter = resp.next;

					Rect chRect;
					if (resp.is_exfont) chRect = Text::GetSize(*Font::exfont, " ");
					else chRect = Text::GetSize(*Font::Tiny(), resp.ch, false);

					line.push_back({resp, chRect, color});
					width += chRect.width;
				}
			};
			auto findFirstGlyphOf = [](GlyphLine& line, char32_t ch) -> int {
				unsigned int nGlyphs = line.size();
				for (int i = 0; i < nGlyphs; i++) {
					if (line[i].data.ch == ch) return i;
				}
				return -1;
			};
			auto findLastGlyphOf = [](GlyphLine& line, char32_t ch) -> int {
				unsigned int nGlyphs = line.size();
				for (int i = nGlyphs - 1; i >= 0; i--) {
					if (line[i].data.ch == ch) return i;
				}
				return -1;
			};
			auto moveGlyphsToNext = [](GlyphLine& curr, GlyphLine& next, unsigned int& currWidth, unsigned int& nextWidth, unsigned int amount) {
				for (int i = 0; i < amount; i++) {
					auto& glyph = curr.back();
					unsigned int deltaWidth = glyph.dims.width;
					next.insert(next.begin(), glyph);
					nextWidth += deltaWidth;
					curr.pop_back();
					currWidth -= deltaWidth;
				}
			};
			auto getLineHeight = [](GlyphLine& line) -> unsigned int {
				unsigned int height = 0;
				unsigned int nGlyphs = line.size();
				for (int i = 0; i < nGlyphs; i++) {
					height = std::max<unsigned int>(height, line[i].dims.height);
				}
				return height;
			};

			const unsigned int maxWidth = BOUNDS.width - scrollFrame - messageMargin * 2;

			std::vector<std::pair<GlyphLine, unsigned int>> lines;
			unsigned int totalWidth = 0;
			unsigned int totalHeight = 0;

			GlyphLine glyphsCurrent;
			GlyphLine glyphsNext;
			unsigned int widthCurrent = 0;
			unsigned int widthNext = 0;

			extractGlyphs(msg.messageData->colorA, 1, glyphsCurrent, widthCurrent);
			extractGlyphs(msg.messageData->colorB, 2, glyphsCurrent, widthCurrent);
			extractGlyphs(msg.messageData->colorC, 0, glyphsCurrent, widthCurrent);

			do {
				while (widthCurrent > maxWidth) {
					int lastSpace = findLastGlyphOf(glyphsCurrent, ' ');
					if (lastSpace != -1 && lastSpace < glyphsCurrent.size() - 1) {
						moveGlyphsToNext(glyphsCurrent, glyphsNext, widthCurrent, widthNext, glyphsCurrent.size() - lastSpace - 1);
					} else {
						moveGlyphsToNext(glyphsCurrent, glyphsNext, widthCurrent, widthNext, 1);
					}
				}
				int lineBreak = findFirstGlyphOf(glyphsCurrent, '\n');
				if (lineBreak != -1) {
					moveGlyphsToNext(glyphsCurrent, glyphsNext, widthCurrent, widthNext, glyphsCurrent.size() - lineBreak - 1);
				}
				lines.push_back(std::make_pair(glyphsCurrent, totalHeight));
				totalWidth = std::max<unsigned int>(totalWidth, widthCurrent);
				totalHeight += getLineHeight(glyphsCurrent);
				glyphsCurrent = glyphsNext;
				glyphsNext.clear();
				widthCurrent = widthNext;
				widthNext = 0;
			} while (glyphsCurrent.size() > 0);

			BitmapRef text_img = Bitmap::Create(totalWidth + 1, totalHeight + 1, true);
			int nLines = lines.size();
			for (int i = 0; i < nLines; i++) {
				auto& line = lines[i];
				int glyphOffset = 0;
				for (int j = 0; j < line.first.size(); j++) {
					auto& glyph = line.first[j];
					auto ret = glyph.data;
					if (EP_UNLIKELY(!ret)) continue;
					glyphOffset += Text::Draw(*text_img, glyphOffset, line.second, *Font::Tiny(), *currentTheme, glyph.color, ret.ch, ret.is_exfont).x;
				}
			}
			msg.renderGraphic = text_img;
			msg.dirty = false;
		}

		void assertScrollBounds() {
			const float maxScroll = std::max<int>(0, int(scrollContentHeight) - int(BOUNDS.height));
			scrollTarget = std::clamp(scrollTarget, 0.f, maxScroll);
			scrollCurrent = std::clamp(scrollCurrent, 0.f, maxScroll);
			scrollPosition = std::lround(scrollCurrent);
		}

		// Called every drawn frame. Time based, so it scrolls at the same speed
		// at any frame rate: covers most of the way in about 0.15 seconds.
		void animateScroll() {
			const auto now = std::chrono::steady_clock::now();
			const float dt = std::min(std::chrono::duration<float>(now - lastScrollFrame).count(), 0.1f);
			lastScrollFrame = now;
			if (scrollCurrent == scrollTarget) return;
			scrollCurrent += (scrollTarget - scrollCurrent) * (1.f - std::exp(-dt * 20.f));
			if (std::abs(scrollTarget - scrollCurrent) < 0.5f) {
				scrollCurrent = scrollTarget;
			}
			scrollPosition = std::lround(scrollCurrent);
			updateScrollBar();
		}

		void updateScrollBar() {
			// Shown while the chat is open, or while the log isn't at the newest message
			scrollBox.SetVisible(scrollBarWanted || scrollTarget > 0 || scrollPosition > 0);
			if (scrollContentHeight <= BOUNDS.height) {
				scrollBox.SetX(BOUNDS.x + BOUNDS.width);
				return;
			}
			scrollBox.SetX(BOUNDS.x + BOUNDS.width - scrollFrame);
			const float ratio = BOUNDS.height / float(scrollContentHeight);
			const unsigned int barHeight = BOUNDS.height * ratio;
			const unsigned int barY = scrollPosition * ratio;
			scrollBox.SetHeight(barHeight);
			scrollBox.SetY(BOUNDS.y + BOUNDS.height - barY - barHeight);
		}

		void refreshScroll() {
			assertScrollBounds();
			updateScrollBar();
		}

		bool messageVisible(DrawableChatEntry& msg, unsigned short v) {
			return (msg.messageData->visibility & v) > 0;
		}
	public:
		DrawableChatLog(int x, int y, int w, int h) : Drawable(Z_CHAT, Drawable::Flags::Global), BOUNDS(x, y, w, h), scrollBox(0, 0, scrollFrame + scrollBleed, 0, Drawable::Flags::Global) {
			DrawableMgr::Register(this);
			scrollBox.SetZ(Z_CHAT);
			scrollBox.SetVisible(false);
			currentTheme = Cache::SystemOrBlack();
		}

		void setHeight(unsigned int h) {
			BOUNDS.height = h;
			refreshScroll();
		}

		void Draw(Bitmap& dst) {
			animateScroll();
			int nextHeight = -scrollPosition;
			unsigned int nMessages = messages.size();
			for (int i = nMessages - 1; i >= 0; i--) {
				DrawableChatEntry& dmsg = messages[i];
				if (!messageVisible(dmsg, visibilityFlags)) continue;
				auto rect = dmsg.renderGraphic->GetRect();
				nextHeight += rect.height;
				if (nextHeight <= 0) continue;
				const unsigned int topOffscreen = std::max<int>(nextHeight - BOUNDS.height, 0);
				Rect cutoffRect = Rect(rect.x, rect.y + topOffscreen, rect.width, std::min<unsigned int>(rect.height, nextHeight) - topOffscreen);
				if (messages[i].dirty) buildMessageGraphic(dmsg);
				dst.Blit(BOUNDS.x + messageMargin, BOUNDS.y + BOUNDS.height - nextHeight + topOffscreen, *(dmsg.renderGraphic), cutoffRect, Opacity::Opaque());
				if (nextHeight > BOUNDS.height) break;
			}
		};

		void refreshTheme() {
			auto newTheme = Cache::SystemOrBlack();
			if (newTheme == currentTheme) return;
			currentTheme = newTheme;
			scrollBox.SetWindowskin(currentTheme);
			for (int i = 0; i < messages.size(); i++) {
				messages[i].dirty = true;
			}
		}

		void addChatEntry(ChatEntry* messageData) {
			DrawableChatEntry dMsg = DrawableChatEntry(messageData);
			buildMessageGraphic(dMsg);
			messages.push_back(dMsg);

			if (messageVisible(dMsg, visibilityFlags)) {
				const unsigned int height = dMsg.renderGraphic->GetRect().height;
				scrollContentHeight += height;
				if (scrollTarget > 0) {
					// Scrolled up to read older messages: keep them in place
					scrollTarget += height;
					scrollCurrent += height;
				}
				refreshScroll();
			}
		}

		void removeChatEntry(ChatEntry* messageData) {
			unsigned int nMsgs = messages.size();
			for (int i = 0; i < nMsgs; i++) {
				DrawableChatEntry& dMsg = messages[i];
				if (dMsg.messageData == messageData) {
					if (messageVisible(dMsg, visibilityFlags)) {
						scrollContentHeight -= dMsg.renderGraphic->GetRect().height;
						refreshScroll();
					}
					messages.erase(messages.begin() + i);
					break;
				}
			}
		}

		/** Smoothly scroll to an offset (0 = newest message at the bottom) */
		void scrollTo(float s) {
			scrollTarget = s;
			refreshScroll();
		}

		/** Smoothly scroll by an amount of pixels, positive goes up */
		void scroll(float delta) {
			scrollTo(scrollTarget + delta);
		}

		void showScrollBar(bool v) {
			scrollBarWanted = v;
			updateScrollBar();
		}

		void toggleVisibilityFlag(Chat_Integrated::VisibilityType v) {
			unsigned short newVisibilityFlags = visibilityFlags ^ v;
			unsigned int newContentHeight = 0;
			int preAnchorY = -scrollPosition;
			int postAnchorY = -scrollPosition;
			bool anchored = false;

			for (int i = messages.size() - 1; i >= 0; i--) {
				bool preVis = messageVisible(messages[i], visibilityFlags);
				bool postVis = messageVisible(messages[i], newVisibilityFlags);
				unsigned int msgHeight = messages[i].renderGraphic->GetRect().height;
				if (postVis) newContentHeight += msgHeight;

				if (!anchored) {
					if (preVis) preAnchorY += msgHeight;
					if (postVis) postAnchorY += msgHeight;
					bool validAnchor = preVis && postVis;
					if (validAnchor && preAnchorY > 0) {
						anchored = true;
					}
				}
			}
			scrollContentHeight = newContentHeight;
			int scrollDelta = postAnchorY - preAnchorY;
			scrollTarget += scrollDelta;
			scrollCurrent += scrollDelta;
			refreshScroll();
			visibilityFlags = newVisibilityFlags;
		}
	};

	////////////////
	////////////////

	class DrawableChat : public Drawable {
		const unsigned int panelBleed = 16;
		const unsigned int panelFrame = 4;
		const unsigned int statusHeight = 24;
		const unsigned int typeHeight = 24;
		const unsigned int fullscreenIconMargin = 10;

		DrawableChatLog dLog;
		DrawableTypeBox dType;
		DrawableOnlineStatus dStatus;
		Window_Base backPanel;

		void updateTypePanel() {
			if (dType.IsVisible()) {
				const int f = -8;
				const auto formRect = dType.getFormBounds();
				backPanel.SetCursorRect(Rect(f + formRect.x - SCREEN_TARGET_WIDTH, f + formRect.y + panelBleed, formRect.width, formRect.height));
			} else {
				backPanel.SetCursorRect(Rect(0, 0, 0, 0));
			}
		}
	public:
		DrawableChat() : Drawable(Z_CHAT, Drawable::Flags::Global),
			backPanel(SCREEN_TARGET_WIDTH, -panelBleed, CHAT_WIDTH + panelBleed, SCREEN_TARGET_HEIGHT + panelBleed * 2, Drawable::Flags::Global),
			dLog(SCREEN_TARGET_WIDTH + panelFrame, statusHeight, CHAT_WIDTH - panelFrame, SCREEN_TARGET_HEIGHT - statusHeight),
			dType(SCREEN_TARGET_WIDTH + panelFrame, SCREEN_TARGET_HEIGHT - typeHeight, CHAT_WIDTH - panelFrame, typeHeight),
			dStatus(SCREEN_TARGET_WIDTH + panelFrame, 0, CHAT_WIDTH - panelFrame - fullscreenIconMargin, statusHeight) {
			DrawableMgr::Register(this);
			backPanel.SetZ(Z_CHAT_PANEL);
			dType.SetVisible(false);
		}

		void Draw(Bitmap& dst) { }

		void addLogEntry(ChatEntry* msg) {
			dLog.addChatEntry(msg);
		}

		void removeLogEntry(ChatEntry* msg) {
			dLog.removeChatEntry(msg);
		}

		void setStatusConnection(bool conn) {
			dStatus.setConnectionStatus(conn);
		}

		void setStatusRoom(unsigned int roomID) {
			dStatus.setRoomStatus(roomID);
		}

		void refreshTheme() {
			backPanel.SetWindowskin(Cache::SystemOrBlack());
			dLog.refreshTheme();
			dType.refreshTheme();
		}

		void updateTypeText(std::u32string text, unsigned int caretSeekTail, unsigned int caretSeekHead) {
			dType.updateTypeText(text);
			dType.seekCaret(caretSeekTail, caretSeekHead);
		}

		void updateTypeCaret(unsigned int caretSeekTail, unsigned int caretSeekHead) {
			dType.seekCaret(caretSeekTail, caretSeekHead);
		}

		void showTypeLabel(std::string label) {
			dType.setLabel(label);
			updateTypePanel();
		}

		// Called once per key press (and key repeat)
		void scrollUp() {
			dLog.scroll(+SCROLL_STEP);
		}

		void scrollDown() {
			dLog.scroll(-SCROLL_STEP);
		}

		/** Positive goes up (older messages) */
		void scrollBy(float pixels) {
			dLog.scroll(pixels);
		}

		void setFocus(bool focused) {
			dType.setFocus(focused);
			updateTypePanel();
			dLog.showScrollBar(focused);
			if (focused) {
				dLog.setHeight(SCREEN_TARGET_HEIGHT - statusHeight - typeHeight);
			} else {
				dLog.setHeight(SCREEN_TARGET_HEIGHT - statusHeight);
				// Closing the chat glides back down to the newest message
				dLog.scrollTo(0);
			}
		}

		void toggleVisibilityFlag(Chat_Integrated::VisibilityType v) {
			dLog.toggleVisibilityFlag(v);
		}

		DrawableTypeBox& getTypeBox() {
			return dType;
		}
	};

	////////////////
	////////////////

	bool chatFocused = false;

#ifdef CHAT_INTEGRATED_DEFAULT
	bool chatEnabled = true;
#else
	bool chatEnabled = false;
#endif

	std::unique_ptr<DrawableChat> chatBox;
	std::vector<std::unique_ptr<ChatEntry>> chatLog;

	// Entries are kept even before the chat box exists and shown once it is created
	void addLogEntry(std::string a, std::string b, std::string c, Chat_Integrated::VisibilityType v) {
		chatLog.push_back(std::make_unique<ChatEntry>(a, b, c, v));
		if (chatBox) chatBox->addLogEntry(chatLog.back().get());
		if (chatLog.size() > MAXMESSAGES) {
			if (chatBox) chatBox->removeLogEntry(chatLog.front().get());
			chatLog.erase(chatLog.begin());
		}
	}

	void clearLog() {
		for (auto& entry : chatLog) {
			if (chatBox) chatBox->removeLogEntry(entry.get());
		}
		chatLog.clear();
	}

	bool connected = false;

	void setFocus(bool focused);

#ifdef __EMSCRIPTEN__
	////////////////
	// Browser build: the web chat (frontend) owns input, submission, the
	// username prompt and networking. The player only displays the state the
	// frontend forwards (see integrated-chat.js).
	////////////////

	struct InputState {
		bool visible = false;   // the web chat shows this input (e.g. its username form)
		bool focused = false;   // the web input has the keyboard
		std::string label;
		std::u32string text;
		unsigned int anchor = 0;
		unsigned int caret = 0;
	} inputState;

	bool labelApplied = false;
	std::string appliedLabel;

	void applyInputState() {
		if (!chatBox) return;
		if (!labelApplied || appliedLabel != inputState.label) {
			chatBox->showTypeLabel(inputState.label);
			appliedLabel = inputState.label;
			labelApplied = true;
		}
		chatBox->getTypeBox().setState(inputState.text, inputState.anchor, inputState.caret);
		chatBox->getTypeBox().setCaretEnabled(inputState.focused);
		const bool shown = inputState.visible || inputState.focused;
		if (shown != chatFocused) {
			setFocus(shown);
		}
	}
#else
	////////////////
	// Standalone build: no browser, the integrated chat is self-contained.
	// It handles typing, the username prompt and sends packets itself.
	////////////////

	// Guest username prompt, shown whenever no name is set
	bool promptVisible = false;
	bool promptLabelSet = false;
	bool promptAsked = false;

	// Same rules and messages as the web chat (frontend auth.js)
	std::string validateUsername(const std::string& name) {
		if (name.empty()) return "Please enter a username.";
		bool ok = name.size() < max_nametag_byte_length;
		for (char c : name) {
			ok = ok && ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_');
		}
		return ok ? "" : "Username may only contain letters, numbers, dashes (-) and underscores (_).";
	}

	void chooseUsername(const std::string& name) {
		// Like the web form, a name can only be submitted while connected
		if (!connected) return;
		std::string error = validateUsername(name);
		if (!error.empty()) {
			addLogEntry("", error, "", CV_LOCAL);
			return;
		}
		// The server identifies players without an account by the nametag they send
		setClientUsername(name);
		ONametagPacket nametagPacket(name);
		sendMessage((unsigned char*)&nametagPacket, sizeof(nametagPacket));
		chatBox->getTypeBox().clearText();
	}

	void updateUsernamePrompt() {
		const bool wanted = getClientUsername().empty();
		if (wanted != promptVisible || !promptLabelSet) {
			chatBox->showTypeLabel(wanted ? "Name" : "");
			promptLabelSet = true;
			promptVisible = wanted;
			promptAsked = false;
		}
		// Open the chat to ask for a name once connected, like the web chat prompt
		if (promptVisible && connected && !promptAsked) {
			promptAsked = true;
			setFocus(true);
		}
	}

	void processAndSendMessage(std::u32string text) {
		std::string utf8text = Utils::EncodeUTF(text);

		if (promptVisible) {
			chooseUsername(utf8text);
			return;
		}
		if (utf8text.empty()) return;

		// Send chat message. Starting it with "!" sends it to the global chat.
		if (utf8text[0] == '!') {
			utf8text = utf8text.substr(1);
			if (utf8text.empty()) return;
			// Global chat
			OChatMsgPacket msgPacket(utf8text, getClientUsername(), DataPacketFlag::broadcastForGame);
			sendMessage((unsigned char*)&msgPacket, msgPacket.ByteLength());
		} else {
			// Local chat
			OChatMsgPacket msgPacket(utf8text, getClientUsername(), DataPacketFlag::broadcastForMap);
			sendMessage((unsigned char*)&msgPacket, msgPacket.ByteLength());
		}
		chatBox->getTypeBox().clearText();
	}
#endif

	void initialize() {
		chatBox = std::make_unique<DrawableChat>();
		// Show messages received before the chat box existed
		for (auto& entry : chatLog) {
			chatBox->addLogEntry(entry.get());
		}
#ifdef __EMSCRIPTEN__
		applyInputState();
#endif
	}

	void setFocus(bool focused) {
		chatFocused = focused;
		chatBox->setFocus(focused);
	}

	void processInputs() {
		if (chatFocused) {
			chatBox->getTypeBox().updateCaretBlink();
		}
	}
}

bool Chat_Integrated::IsEnabled() {
	return chatEnabled;
}

void Chat_Integrated::SetEnabled(bool enabled) {
	chatEnabled = enabled;
}

void Chat_Integrated::refresh() {
	if (!chatEnabled) return;
	if (chatBox == nullptr) {
		initialize();
	} else {
		chatBox->refreshTheme();
	}
}

void Chat_Integrated::update() {
	if (chatBox == nullptr) return;
#ifndef __EMSCRIPTEN__
	updateUsernamePrompt();
#endif
	processInputs();
}

void Chat_Integrated::gotMessage(std::string name, std::string trip, std::string msg, std::string src) {
	addLogEntry(
		(src == "G" ? "G←" : src == "P" ? "P←" : "") + name,
		":\n",
		"\u00A0" + msg,
		src == "G" ? CV_GLOBAL : CV_LOCAL
	);
}

void Chat_Integrated::showInfo(std::string msg) {
	if (msg.empty()) return;
	addLogEntry("", msg, "", CV_LOCAL);
}

void Chat_Integrated::clearMessages() {
	clearLog();
}

#ifdef __EMSCRIPTEN__
void Chat_Integrated::addMessage(std::string author, std::string message, bool isGlobal, bool isPersonal) {
	if(author == "[info]") 
	{
		showInfo(message);
	}
	else 
	{
		gotMessage(author, "", message, isPersonal ? "P" : isGlobal ? "G" : "L");
	}
}

void Chat_Integrated::setInputState(bool visible, bool focused, std::string label, std::string text, int anchor, int caret) {
	inputState.visible = visible;
	inputState.focused = focused;
	inputState.label = label;
	inputState.text = Utils::DecodeUTF32(text);
	inputState.anchor = std::max(anchor, 0);
	inputState.caret = std::max(caret, 0);
	applyInputState();
}

void Chat_Integrated::RequestInputFocus() {
	// The web chat input takes over the keyboard; its state comes back via setInputState
	EM_ASM({
		const api = window.parent.EasyRPGMultiplayer;
		if (api && api.focusChatInput) api.focusChatInput();
	});
}
#endif

void Chat_Integrated::setStatusConnection(bool status) {
	connected = status;
	if (chatBox == nullptr) return;
	chatBox->setStatusConnection(status);
}

void Chat_Integrated::setStatusRoom(unsigned int roomID) {
	if (chatBox == nullptr) return;
	chatBox->setStatusRoom(roomID);
}

void Chat_Integrated::toggleGlobalChat() {
	if (chatBox == nullptr) return;
	chatBox->toggleVisibilityFlag(CV_GLOBAL);
}

void Chat_Integrated::ScrollLog(int steps) {
	if (chatBox == nullptr) return;
	chatBox->scrollBy(float(steps * SCROLL_STEP));
}

bool Chat_Integrated::ProcessMouseWheel(int x, float notches) {
	if (chatBox == nullptr) return false;
	if (x < SCREEN_TARGET_WIDTH || x >= SCREEN_TARGET_WIDTH + CHAT_WIDTH) return false;
	chatBox->scrollBy(notches * WHEEL_STEP);
	return true;
}

bool Chat_Integrated::ProcessTouchDrag(int phase, long long fingerId, int x, int y) {
	// A finger that goes down on the chat panel belongs to the chat until it
	// lifts: every event of it is reported as handled, so the game never sees half
	// a touch. Moving it up or down scrolls the log.
	constexpr int DRAG_SLOP = 6;
	static bool tracking = false;
	static bool dragging = false;
	static long long trackedFinger = 0;
	static int lastY = 0;
	static int startY = 0;

	if (chatBox == nullptr) {
		tracking = dragging = false;
		return false;
	}
	if (phase == 0) {
		if (x >= SCREEN_TARGET_WIDTH && x < SCREEN_TARGET_WIDTH + CHAT_WIDTH) {
			// A new touch always starts fresh, so a lost "finger up" can't leave the
			// chat stuck on a finger that is gone
			tracking = true;
			dragging = false;
			trackedFinger = fingerId;
			lastY = startY = y;
			return true;
		}
		return false;
	}
	if (!tracking || fingerId != trackedFinger) {
		return false;
	}
	if (phase == 1) {
		if (!dragging && std::abs(y - startY) >= DRAG_SLOP) {
			dragging = true;
			lastY = y;
		}
		if (dragging) {
			// Dragging down shows older messages (the log scrolls up from the newest)
			chatBox->scrollBy(float(y - lastY));
			lastY = y;
		}
		return true;
	}
	tracking = dragging = false;
	return true;
}

bool Chat_Integrated::HasInstance() {
	return chatBox != nullptr;
}

bool Chat_Integrated::GetFocus() {
	return chatFocused;
}

void Chat_Integrated::SetFocus(bool focused) {
	setFocus(focused);
}

#ifndef __EMSCRIPTEN__
void Chat_Integrated::ProcessTextInput(SDL_Event& evnt) {
	if (chatBox == nullptr) return;
	chatBox->getTypeBox().handleTextInput(evnt.text.text);
}

void Chat_Integrated::ProcessKeyDown(SDL_Event& evnt) {
	if (chatBox == nullptr) return;
	bool shift = (evnt.key.mod & SDL_KMOD_SHIFT) != 0;
	if((evnt.key.key == SDLK_RETURN || evnt.key.key == SDLK_KP_ENTER) && !shift)
	{
		processAndSendMessage(chatBox->getTypeBox().getText());
		return;
	}
	// While typing, keys only reach the chat, so log controls are handled here
	switch (evnt.key.key) {
		case SDLK_UP:
			chatBox->scrollUp();
			return;
		case SDLK_DOWN:
			chatBox->scrollDown();
			return;
		case SDLK_F8:
			chatBox->toggleVisibilityFlag(CV_GLOBAL);
			return;
		default:
			break;
	}
	chatBox->getTypeBox().handleKeyDown(evnt.key.key, evnt.key.mod);
}
#endif