#pragma once
#include <algorithm>
#include <string>
#include <string_view>
#include <utility>
#include <vector>
#include "customframes.h"

// Sprite overrides: rules that swap the sprite the game gives the local player for
// one of your own, e.g. "sheet abc #3 -> sheet mine #0" for a sitting pose.
// A rule can name one sprite of a sheet (index 0-7) or the whole sheet (index -1);
// the target can keep the same index (-1) or name one.
//
// The swap happens when the game sets the player's graphic, so every other player
// gets the replaced sheet through the normal sprite packet and sees it too.
// Rules come from the web page as text, one rule per line:
//     from_sheet <TAB> from_index <TAB> to_sheet <TAB> to_index [<TAB> frames]
// With frames ("col,row;col,row", see CustomFrameSet::ParseSpec) the replacement is a
// saved frame set: those frames of to_sheet, shown as custom frames.
// The first rule that matches wins; a rule for one sprite beats a whole-sheet rule.

struct SpriteOverride
{
	std::string from_sheet;
	int from_index = -1; // -1: every sprite of the sheet
	std::string to_sheet;
	int to_index = -1; // -1: same index as the original
	// Not empty: show these frames of to_sheet (custom frames) in place of a sprite
	std::vector<CustomFrame> frames;
	// The frames are a multi-directional set ("dir:" in front of them)
	bool frames_directional = false;
};

struct SpriteOverrideSet
{
	static constexpr size_t kMaxRules = 128;
	// Sheet names travel in the sprite packet, which holds 63 characters
	static constexpr size_t kMaxSheetName = 63;

	std::vector<SpriteOverride> rules;

	static bool IsValidIndex(int index, bool allow_any)
	{
		return (allow_any && index == -1) || (index >= 0 && index <= 7);
	}

	// Sheet names are compared the way the game finds its files: the letters A-Z
	// in any case (a game can write one sheet as "Hero_A004" and "hero_a004").
	static bool SameSheet(std::string_view a, std::string_view b)
	{
		if (a.size() != b.size())
		{
			return false;
		}
		for (size_t i = 0; i < a.size(); ++i)
		{
			if (Fold(a[i]) != Fold(b[i]))
			{
				return false;
			}
		}
		return true;
	}

	// Replaces all rules. A line that is not usable is skipped; returns how many rules were kept.
	size_t Parse(std::string_view spec)
	{
		rules.clear();
		size_t start = 0;
		while (start <= spec.size() && rules.size() < kMaxRules)
		{
			size_t end = spec.find('\n', start);
			if (end == std::string_view::npos)
			{
				end = spec.size();
			}
			AddLine(spec.substr(start, end - start));
			start = end + 1;
		}
		return rules.size();
	}

	// Returns the rule that applies (and changes name/index), or nullptr
	const SpriteOverride* Resolve(std::string& name, int& index) const
	{
		const SpriteOverride* whole_sheet = nullptr;
		for (const auto& rule : rules)
		{
			if (!SameSheet(rule.from_sheet, name))
			{
				continue;
			}
			if (rule.from_index == index)
			{
				Apply(rule, name, index);
				return &rule;
			}
			if (rule.from_index == -1 && !whole_sheet)
			{
				whole_sheet = &rule;
			}
		}
		if (whole_sheet)
		{
			Apply(*whole_sheet, name, index);
			return whole_sheet;
		}
		return nullptr;
	}

private:
	static char Fold(char c)
	{
		return (c >= 'A' && c <= 'Z') ? static_cast<char>(c + ('a' - 'A')) : c;
	}

	static void Apply(const SpriteOverride& rule, std::string& name, int& index)
	{
		name = rule.to_sheet;
		if (rule.to_index >= 0)
		{
			index = rule.to_index;
		}
	}

	// Splits at tabs into four fields, or five with frames
	void AddLine(std::string_view line)
	{
		if (!line.empty() && line.back() == '\r')
		{
			line.remove_suffix(1);
		}
		std::string_view fields[5];
		size_t count = 0;
		size_t start = 0;
		while (count < 5)
		{
			const size_t tab = line.find('\t', start);
			if (tab == std::string_view::npos)
			{
				fields[count++] = line.substr(start);
				start = line.size() + 1;
				break;
			}
			fields[count++] = line.substr(start, tab - start);
			start = tab + 1;
		}
		if ((count != 4 && count != 5) || start <= line.size())
		{
			return; // too few or too many fields
		}

		SpriteOverride rule;
		rule.from_sheet = std::string(fields[0]);
		rule.to_sheet = std::string(fields[2]);
		if (rule.from_sheet.empty() || rule.to_sheet.empty() ||
			rule.from_sheet.size() > kMaxSheetName || rule.to_sheet.size() > kMaxSheetName)
		{
			return;
		}
		if (!ParseInt(fields[1], rule.from_index) || !IsValidIndex(rule.from_index, true) ||
			!ParseInt(fields[3], rule.to_index) || !IsValidIndex(rule.to_index, true))
		{
			return;
		}
		if (count == 5 && !CustomFrameSet::ParseSpec(fields[4], rule.frames, &rule.frames_directional))
		{
			return;
		}
		if (rule.frames.empty() && SameSheet(rule.from_sheet, rule.to_sheet) &&
			(rule.to_index == -1 || rule.to_index == rule.from_index))
		{
			return; // swaps a sprite for itself
		}
		rules.push_back(std::move(rule));
	}

	static bool ParseInt(std::string_view text, int& out)
	{
		if (text.empty() || text.size() > 3)
		{
			return false;
		}
		bool negative = false;
		size_t i = 0;
		if (text[0] == '-')
		{
			negative = true;
			i = 1;
		}
		if (i >= text.size())
		{
			return false;
		}
		int value = 0;
		for (; i < text.size(); ++i)
		{
			if (text[i] < '0' || text[i] > '9')
			{
				return false;
			}
			value = value * 10 + (text[i] - '0');
		}
		out = negative ? -value : value;
		return true;
	}
};

// The latest sprites (sheet, index) the game gave the local player. The overrides window
// shows them, so the player can see which sprites the game uses for a pose. Only the last
// kMax are kept: a new sprite pushes the oldest out, and one that comes again is the
// newest again. Oldest first.
struct RecentSpriteList
{
	static constexpr size_t kMax = 2;

	std::vector<std::pair<std::string, int>> sprites;

	// False for a sprite that does not belong in the list (no sheet, a sheet name a rule
	// cannot hold, no such index in a sheet)
	bool Remember(const std::string& sheet, int index)
	{
		if (sheet.empty() || sheet.size() > SpriteOverrideSet::kMaxSheetName ||
			!SpriteOverrideSet::IsValidIndex(index, false))
		{
			return false;
		}
		for (auto it = sprites.begin(); it != sprites.end(); ++it)
		{
			if (it->second == index && SpriteOverrideSet::SameSheet(it->first, sheet))
			{
				it->first = sheet;
				std::rotate(it, it + 1, sprites.end());
				return true;
			}
		}
		if (sprites.size() >= kMax)
		{
			sprites.erase(sprites.begin());
		}
		sprites.emplace_back(sheet, index);
		return true;
	}

	void Clear()
	{
		sprites.clear();
	}

	// One sprite per line, "sheet <TAB> index", oldest first
	std::string ToText() const
	{
		std::string text;
		for (const auto& sprite : sprites)
		{
			if (!text.empty())
			{
				text += '\n';
			}
			text += sprite.first + '\t' + std::to_string(sprite.second);
		}
		return text;
	}
};
