// text_bubble.h
#ifndef TEXT_BUBBLE_H
#define TEXT_BUBBLE_H

#include <memory>
#include <string>
#include <vector>

#include "sprite.h"
#include "game_character.h"

class TextBubble {
public:
    TextBubble(const std::string& text, const Game_Character* character);
    ~TextBubble();

    void Update();
    bool GetShouldBeDestroyed();
    void FadeNow();
private:
    Sprite sprite;
    std::string text;
    int frame;
    int originalY;
    const Game_Character* character;
};

class TextBubbleList {
public:
	void Add(const std::string& text, const Game_Character* character);
	void Update();
	void Clear();

private:
	std::vector<std::unique_ptr<TextBubble>> bubbles;
};

void CreateOwnTextBubble(const std::string& text);
void UpdateOwnTextBubbles();

#endif // TEXT_BUBBLE_H