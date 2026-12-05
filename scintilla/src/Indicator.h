// Scintilla source code edit control
/** @file Indicator.h
 ** Defines the style of indicators which are text decorations such as underlining.
 **/
// Copyright 1998-2001 by Neil Hodgson <neilh@scintilla.org>
// The License.txt file describes the conditions under which this software may be distributed.

#ifndef INDICATOR_H
#define INDICATOR_H

namespace Scintilla::Internal {

struct StyleAndColour {
	Scintilla::IndicatorStyle style = Scintilla::IndicatorStyle::Plain;
	ColourRGBA fore = black;
	StyleAndColour() noexcept = default;
	explicit StyleAndColour(Scintilla::IndicatorStyle style_, ColourRGBA fore_ = black) noexcept : style(style_), fore(fore_) {
	}
	constexpr bool operator==(const StyleAndColour &other) const noexcept = default;
};

constexpr int strokeWidthScale = 100;
constexpr int strokeWidthMax = 10 * strokeWidthScale;

/**
 */
class Indicator {
public:
	static constexpr int fillAlphaDefault = 30;
	static constexpr int outlineAlphaDefault = 50;
	enum class State { normal, hover };
	StyleAndColour sacNormal;
	StyleAndColour sacHover;
	bool under = false;
	int fillAlpha = fillAlphaDefault;
	int outlineAlpha = outlineAlphaDefault;
	Scintilla::IndicFlag attributes = Scintilla::IndicFlag::None;
	XYPOSITION strokeWidth = 1.0f;
	Indicator() noexcept = default;
	explicit Indicator(Scintilla::IndicatorStyle style_, ColourRGBA fore_=black, bool under_=false,
		int fillAlpha_=fillAlphaDefault, int outlineAlpha_=outlineAlphaDefault) noexcept :
		sacNormal(style_, fore_), sacHover(style_, fore_), under(under_), fillAlpha(fillAlpha_), outlineAlpha(outlineAlpha_) {
	}
	void Draw(Surface *surface, const PRectangle &rc, const PRectangle &rcLine, const PRectangle &rcCharacter, State drawState, int value) const;
	[[nodiscard]] bool IsDynamic() const noexcept {
		return !(sacNormal == sacHover);
	}
	[[nodiscard]] bool OverridesTextFore() const noexcept {
		return sacNormal.style == Scintilla::IndicatorStyle::TextFore || sacHover.style == Scintilla::IndicatorStyle::TextFore || sacNormal.style == Scintilla::IndicatorStyle::ExplorerLink || sacHover.style == Scintilla::IndicatorStyle::ExplorerLink;
	}
	[[nodiscard]] Scintilla::IndicFlag Flags() const noexcept {
		return attributes;
	}
	bool SetStyle(Scintilla::IndicatorStyle style) noexcept;
	bool SetFore(ColourRGBA fore) noexcept;
};

}

#endif
