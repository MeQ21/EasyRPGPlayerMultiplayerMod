// text_bubble.cpp
#include "textbubble.h"
#include "game_character.h"
#include "sprite.h"
#include "game_player.h"
#include "main_data.h"
#include "drawable_mgr.h"
#include "scene_map.h"
#include "scene.h"
#include "game_system.h"
#include "game_screen.h"
#include "cache.h"
#include "multiplayercharacter.h"
#include "settings.h"
#include "utils.h"
#include <algorithm>
#include <memory>
#include <vector>

const int textBubbleOffset = 42;

namespace {

bool IsAsciiLetter(char c) {
	return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

bool IsAsciiNumber(char c) 
{
	return c >= '0' && c <= '9';
}

bool IsAsciiWhitespace(char c) {
	return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\v' || c == '\f';
}

bool IsScreenshotTag(const std::string& input, size_t pos) {
	constexpr size_t tagIdLength = 14;
	constexpr size_t tagTotalLength = tagIdLength + 2; // '[' + 14 letters + ']'
	if (pos + tagTotalLength > input.size() || input[pos] != '[' || input[pos + tagTotalLength - 1] != ']') {
		return false;
	}
	for (size_t i = 1; i <= tagIdLength; ++i) {
		if (!IsAsciiLetter(input[pos + i]) && !IsAsciiNumber(input[pos + i])) {
			return false;
		}
	}
	return true;
}

size_t FindEmojiTagEnd(const std::string& input, size_t pos) {
	if (pos >= input.size() || input[pos] != ':') {
		return std::string::npos;
	}
	for (size_t i = pos + 1; i < input.size(); ++i) {
		if (input[i] == ':') {
			// Require at least one character between colons.
			return (i > pos + 1) ? (i + 1) : std::string::npos;
		}
		if (IsAsciiWhitespace(input[i])) {
			return std::string::npos;
		}
	}
	return std::string::npos;
}

std::string PreprocessText(const std::string& input) {
	std::string output;
	output.reserve(input.size());
	bool removedAnyTag = false;

	size_t i = 0;
	while (i < input.size()) {
		size_t nextPos = std::string::npos;
		if (IsScreenshotTag(input, i)) {
			nextPos = i + 16;
		} else {
			nextPos = FindEmojiTagEnd(input, i);
		}

		if (nextPos != std::string::npos) {
			removedAnyTag = true;
			i = nextPos;
			// Collapse a single space adjacent to the removed tag.
			if ((output.empty() || output.back() == ' ' || output.back() == '\n') &&
				i < input.size() && input[i] == ' ') {
				++i;
			}
			continue;
		}

		output.push_back(input[i]);
		++i;
	}

	if (removedAnyTag) {
		while (!output.empty() && output.back() == ' ') {
			output.pop_back();
		}
	}

	return output;
}

} // namespace

TextBubble::TextBubble(const std::string& textUntruncated, const Game_Character* character)
	: sprite(), text(PreprocessText(textUntruncated)), frame(0), character(character) {

	const int maxTextBubbleLength = Settings::maxChatBubbleLength;
	const int maxLineCharLength = Settings::maxChatBubbleWidthBeforeWrapping;
	const int lineHeight = 10;

	std::vector<std::string> lines;
	std::string currentLine;
	int totalChars = 0;
	int lineChars = 0;

	const char* iter = text.data();
	const char* const end = iter + text.size();
	while (iter < end && totalChars < maxTextBubbleLength) {
		const char* start = iter;
		auto ret = Utils::UTF8Next(iter, end);
		iter = ret.next;
		if (!ret) {
			continue;
		}
		if (ret.ch == U'\n') {
			lines.push_back(currentLine);
			currentLine.clear();
			lineChars = 0;
			totalChars++;
			continue;
		}
		currentLine.append(start, ret.next - start);
		totalChars++;
		lineChars++;
		if (lineChars >= maxLineCharLength) {
			lines.push_back(currentLine);
			currentLine.clear();
			lineChars = 0;
		}
	}
	bool truncated = (iter < end);
	if (truncated) {
		currentLine += "...";
	}
	if (!currentLine.empty()) {
		lines.push_back(currentLine);
	}
	if (lines.empty()) {
		lines.push_back("");
	}

	FontRef font = Font::Tiny();
	if (!font) {
		return;
	}

	// Compute bitmap size from lines.
	int maxLineWidth = 0;
	for (const auto& l : lines) {
		Rect r = Text::GetSize(*font, l);
		if (r.width > maxLineWidth) {
			maxLineWidth = r.width;
		}
	}
	constexpr int padding = 0;
	int w = maxLineWidth + padding * 2;
	int h = (int)lines.size() * lineHeight + padding * 2;
	if (w <= 0 || h <= 0) {
		return;
	}

	BitmapRef bmp = Bitmap::Create(w, h, Color(0, 0, 0, 0));
	if (!bmp) {
		return;
	}

	const MultiplayerCharacter* MPChar = dynamic_cast<const MultiplayerCharacter*>(character);
	BitmapRef system = nullptr;
	if (MPChar && MPChar->IsSystemGraphicReady() && !MPChar->GetSystem().empty()) {
		system = Cache::System(MPChar->GetSystem());
	}
	if (!system) {
		system = Cache::SystemOrBlack();
	}

	for (size_t i = 0; i < lines.size(); i++) {
		Rect r = Text::GetSize(*font, lines[i]);
		int x = (w - r.width) / 2 + padding;
		int y = (int)i * lineHeight + padding;
		Text::Draw(*bmp, x, y, *font, *system, 0, lines[i]);
	}

	sprite.SetBitmap(bmp);
	sprite.SetOx(w / 2);
	sprite.SetOy(h);
	sprite.SetX(character->GetScreenX());
	sprite.SetY(character->GetScreenY() - textBubbleOffset);
	originalY = sprite.GetY();
	sprite.SetZ(Priority_EventsAbove + 1000);
	sprite.SetTone(Main_Data::game_screen->GetTone());
	sprite.SetFlashEffect(character->GetFlashColor());
}

TextBubble::~TextBubble() {}

void TextBubble::Update() 
{
	frame++;
	if(frame == Settings::chatBubbleFramesBeforeFade) 
	{
		originalY = sprite.GetY();
	}
	if(frame > Settings::chatBubbleFramesBeforeFade) 
	{
		int framesFading = frame - Settings::chatBubbleFramesBeforeFade;
		sprite.SetY(originalY - framesFading * Settings::chatBubbleFloatSpeed / 8);
		if(Settings::chatBubbleFadeFrames > 0)
		{
			// Kept inside 0-255, the last frames of a fade can round past it
			sprite.SetOpacity(std::clamp(255 - framesFading * 255 / Settings::chatBubbleFadeFrames, 0, 255));
		}
		else
		{
			sprite.SetOpacity(0);
		}
	}
	else 
	{
		sprite.SetY(character->GetScreenY() - textBubbleOffset);
		sprite.SetX(character->GetScreenX());
	}
}

bool TextBubble::GetShouldBeDestroyed() 
{
	return frame > Settings::chatBubbleFadeFrames + Settings::chatBubbleFramesBeforeFade;
}

void TextBubble::FadeNow() 
{
	originalY = sprite.GetY();
	this->frame = frame < Settings::chatBubbleFramesBeforeFade ? Settings::chatBubbleFramesBeforeFade : frame;
	// A float speed of 0 means the bubble doesn't float: nothing to skip ahead
	if (Settings::chatBubbleFloatSpeed > 0) {
		this->frame += 4 * 8 / Settings::chatBubbleFloatSpeed;
	}
}

void TextBubbleList::Add(const std::string& text, const Game_Character* character)
{
	if (!bubbles.empty()) {
		bubbles.back()->FadeNow();
	}
	auto old_list = &DrawableMgr::GetLocalList();
	auto scene_map = Scene::Find(Scene::SceneType::Map);
	if (scene_map) {
		DrawableMgr::SetLocalList(&scene_map->GetDrawableList());
	}
	bubbles.push_back(std::make_unique<TextBubble>(text, character));
	if (scene_map) {
		DrawableMgr::SetLocalList(old_list);
	}
}

void TextBubbleList::Update()
{
	auto old_list = &DrawableMgr::GetLocalList();
	auto scene_map = Scene::Find(Scene::SceneType::Map);
	if (scene_map) {
		DrawableMgr::SetLocalList(&scene_map->GetDrawableList());
	}
	for (auto it = bubbles.begin(); it != bubbles.end();) {
		(*it)->Update();
		if ((*it)->GetShouldBeDestroyed()) {
			it = bubbles.erase(it);
		} else {
			++it;
		}
	}
	if (scene_map) {
		DrawableMgr::SetLocalList(old_list);
	}
}

void TextBubbleList::Clear()
{
	auto old_list = &DrawableMgr::GetLocalList();
	auto scene_map = Scene::Find(Scene::SceneType::Map);
	if (scene_map) {
		DrawableMgr::SetLocalList(&scene_map->GetDrawableList());
	}
	bubbles.clear();
	if (scene_map) {
		DrawableMgr::SetLocalList(old_list);
	}
}

namespace {
TextBubbleList ownTextBubbles;
}

void CreateOwnTextBubble(const std::string& text)
{
	ownTextBubbles.Add(text, Main_Data::game_player.get());
}

void UpdateOwnTextBubbles()
{
	ownTextBubbles.Update();
}
