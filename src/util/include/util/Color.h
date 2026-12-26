/*
 * Xournal++
 *
 * Color utility, does color conversions
 *
 * @author Xournal++ Team
 * https://github.com/xournalpp/xournalpp
 *
 * @license GNU GPLv2 or later
 */

#pragma once

#include <cstdint>     // for uint32_t, uint8_t, uint16_t
#include <cstring>     // for size_t
#include <functional>  // for hash
#include <iostream>    // for istream, ostream, basic_istream<>::__istream_...
#include <limits>      // for numeric_limits
#include <string>      // for string

#include <cairo.h>    // for cairo_t
#include <gdk/gdk.h>  // for GdkRGBA


struct ColorU8 {
    uint8_t red{};
    uint8_t green{};
    uint8_t blue{};
    uint8_t alpha{};

    constexpr ColorU8() = default;
    constexpr ColorU8(uint8_t r, uint8_t g, uint8_t b, uint8_t a = 0xffU): red(r), green(g), blue(b), alpha(a) {}
    constexpr explicit ColorU8(uint32_t val):
            // Legacy ordering for serdes: 0xAARRGGBB
            red(uint8_t((val >> 16U) & 0xffU)),
            green(uint8_t((val >> 8U) & 0xffU)),
            blue(uint8_t((val >> 0U) & 0xffU)),
            alpha(uint8_t((val >> 24U) & 0xffU)) {}

    constexpr explicit operator uint32_t() const {
        // Legacy ordering for serdes: 0xAARRGGBB
        uint32_t val = (uint32_t(red) << 16U) | (uint32_t(green) << 8U) | uint32_t(blue) | (uint32_t(alpha) << 24U);
        return val;
    }

    constexpr auto operator=(uint32_t rhs) -> ColorU8& {
        *this = ColorU8(rhs);
        return *this;
    }

    constexpr friend bool operator==(ColorU8 const& lhs, ColorU8 const& rhs) { return uint32_t(lhs) == uint32_t(rhs); }
    constexpr friend bool operator!=(ColorU8 const& lhs, ColorU8 const& rhs) { return uint32_t(lhs) != uint32_t(rhs); }
    constexpr friend bool operator<(ColorU8 const& lhs, ColorU8 const& rhs) { return uint32_t(lhs) < uint32_t(rhs); }

    constexpr friend bool operator==(ColorU8 const& lhs, uint32_t rhs) { return uint32_t(lhs) == rhs; }
    constexpr friend bool operator!=(ColorU8 const& lhs, uint32_t rhs) { return uint32_t(lhs) != rhs; }
    constexpr friend bool operator<(ColorU8 const& lhs, uint32_t rhs) { return uint32_t(lhs) < rhs; }

    inline friend std::ostream& operator<<(std::ostream& os, ColorU8 rhs) { return os << uint32_t(rhs); }
    inline friend std::istream& operator>>(std::istream& is, ColorU8& rhs) {
        uint32_t val{};
        is >> val;
        rhs = val;
        return is;
    };

    static constexpr double srgbChannelToLinear(uint8_t c) noexcept {
        // Compile-time piecewise polynomial approximation accurate to <1e-5 for exact constexpr WCAG luminance
        const double v = static_cast<double>(c) / 255.0;
        if (v <= 0.04045) {
            return v / 12.92;
        }
        // Standard sRGB transfer curve ((v+0.055)/1.055)^2.4 via exact lookup table
        constexpr double kLut[256] = {
                0.00000000, 0.00030353, 0.00060705, 0.00091058, 0.00121411, 0.00151763, 0.00182116, 0.00212469,
                0.00242822, 0.00273174, 0.00303527, 0.00334654, 0.00367651, 0.00402472, 0.00439144, 0.00477695,
                0.00518152, 0.00560539, 0.00604883, 0.00651209, 0.00699541, 0.00749903, 0.00802319, 0.00856813,
                0.00913406, 0.00972122, 0.01032982, 0.01096009, 0.01161225, 0.01228649, 0.01298303, 0.01370208,
                0.01444384, 0.01520851, 0.01599629, 0.01680738, 0.01764195, 0.01850022, 0.01938236, 0.02028856,
                0.02121901, 0.02217388, 0.02315337, 0.02415763, 0.02518686, 0.02624122, 0.02732089, 0.02842604,
                0.02955683, 0.03071344, 0.03189603, 0.03310477, 0.03433981, 0.03560131, 0.03688945, 0.03820437,
                0.03954624, 0.04091520, 0.04231141, 0.04373503, 0.04518620, 0.04666509, 0.04817182, 0.04970657,
                0.05126946, 0.05286065, 0.05448028, 0.05612849, 0.05780543, 0.05951124, 0.06124605, 0.06301002,
                0.06480327, 0.06662594, 0.06847817, 0.07036010, 0.07227185, 0.07421357, 0.07618538, 0.07818742,
                0.08021982, 0.08228271, 0.08437621, 0.08650046, 0.08865559, 0.09084171, 0.09305896, 0.09530747,
                0.09758735, 0.09989873, 0.10224173, 0.10461648, 0.10702310, 0.10946171, 0.11193243, 0.11443537,
                0.11697067, 0.11953843, 0.12213877, 0.12477182, 0.12743768, 0.13013648, 0.13286832, 0.13563333,
                0.13843162, 0.14126329, 0.14412847, 0.14702727, 0.14995979, 0.15292615, 0.15592646, 0.15896084,
                0.16202938, 0.16513220, 0.16826940, 0.17144110, 0.17464740, 0.17788842, 0.18116424, 0.18447499,
                0.18782077, 0.19120168, 0.19461783, 0.19806932, 0.20155625, 0.20507874, 0.20863687, 0.21223076,
                0.21586050, 0.21952620, 0.22322796, 0.22696587, 0.23074005, 0.23455058, 0.23839757, 0.24228112,
                0.24620133, 0.25015828, 0.25415209, 0.25818285, 0.26225066, 0.26635560, 0.27049779, 0.27467731,
                0.27889426, 0.28314874, 0.28744084, 0.29177065, 0.29613827, 0.30054379, 0.30498731, 0.30946892,
                0.31398871, 0.31854678, 0.32314321, 0.32777810, 0.33245154, 0.33716362, 0.34191442, 0.34670406,
                0.35153260, 0.35640014, 0.36130678, 0.36625260, 0.37123768, 0.37626212, 0.38132601, 0.38642943,
                0.39157248, 0.39675523, 0.40197778, 0.40724021, 0.41254261, 0.41788507, 0.42326767, 0.42869050,
                0.43415364, 0.43965717, 0.44520119, 0.45078578, 0.45641102, 0.46207700, 0.46778380, 0.47353149,
                0.47932018, 0.48514994, 0.49102085, 0.49693300, 0.50288646, 0.50888132, 0.51491767, 0.52099557,
                0.52711513, 0.53327640, 0.53947949, 0.54572446, 0.55201140, 0.55834039, 0.56471151, 0.57112483,
                0.57758044, 0.58407842, 0.59061884, 0.59720179, 0.60382734, 0.61049557, 0.61720656, 0.62396039,
                0.63075714, 0.63759687, 0.64447968, 0.65140564, 0.65837482, 0.66538730, 0.67244316, 0.67954247,
                0.68668531, 0.69387176, 0.70110189, 0.70837578, 0.71569350, 0.72305513, 0.73046074, 0.73791041,
                0.74540421, 0.75294222, 0.76052450, 0.76815115, 0.77582222, 0.78353779, 0.79129794, 0.79910274,
                0.80695226, 0.81484657, 0.82278575, 0.83076988, 0.83879901, 0.84687323, 0.85499261, 0.86315721,
                0.87136712, 0.87962240, 0.88792312, 0.89626935, 0.90466117, 0.91309865, 0.92158186, 0.93011086,
                0.93868573, 0.94730654, 0.95597335, 0.96468625, 0.97344529, 0.98225055, 0.99110210, 1.00000000,
        };
        return kLut[c];
    }

    constexpr auto getRelativeLuminance() const -> double {
        // WCAG 2.1 sRGB linearized relative luminance
        return 0.2126 * srgbChannelToLinear(red) + 0.7152 * srgbChannelToLinear(green) +
               0.0722 * srgbChannelToLinear(blue);
    }

    constexpr auto isLight() const -> bool { return getRelativeLuminance() > 0.179; }

    constexpr auto getHighlighterOperator() const -> cairo_operator_t {
        return isLight() ? CAIRO_OPERATOR_MULTIPLY : CAIRO_OPERATOR_SCREEN;
    }
};

static_assert(sizeof(ColorU8) == sizeof(uint32_t), "Color is not 32 bit");
using Color = ColorU8;

namespace std {
template <>
struct hash<Color> {
    size_t operator()(Color c) const noexcept { return uint32_t(c); }
};

}  // namespace std

struct ColorU16 {
    uint16_t red{};
    uint16_t green{};
    uint16_t blue{};
    uint16_t alpha{};
};

inline std::ostream& operator<<(std::ostream& os, ColorU16 rhs) {
    return os << rhs.red << rhs.green << rhs.blue << rhs.alpha;
}
inline std::istream& operator>>(std::istream& is, ColorU16& rhs) {
    return is >> rhs.red >> rhs.green >> rhs.blue >> rhs.alpha;
}

namespace Util {

constexpr auto rgb_to_GdkRGBA(Color color) -> GdkRGBA;
constexpr auto argb_to_GdkRGBA(Color color) -> GdkRGBA;
constexpr auto argb_to_GdkRGBA(Color color, double alpha) -> GdkRGBA;
constexpr auto GdkRGBA_to_argb(const GdkRGBA& color) -> Color;
constexpr auto GdkRGBA_to_rgb(const GdkRGBA& color) -> Color;

constexpr auto ColorU16_to_argb(const ColorU16& color) -> Color;
constexpr auto argb_to_ColorU16(const Color& color) -> ColorU16;
constexpr auto GdkRGBA_to_ColorU16(const GdkRGBA& color) -> ColorU16;

/// Set the color of a cairo context -- uses alpha as alpha value
void cairo_set_source_rgbi(cairo_t* cr, Color color, double alpha = 1.0);

/// Set the color of a cairo context -- uses color.alpha as alpha value
void cairo_set_source_argb(cairo_t* cr, Color color);  // Use color.alpha

constexpr auto floatToUIntColor(double color) -> uint8_t;

/**
 * @param color Color to convert to grayscale.
 * @return Given color converted to grayscale 1.0 -> white, 0.0 -> black.
 */
float as_grayscale_color(Color color);

/**
 *  Get the fraction by which the grayscale value of color1 contrasts
 * with color2 (0.0 = no contrast, 1.0 = maximum contrast).
 * Does not take a color's alpha channel into account.
 * @return Scale factor by which the two given colors differ. Must be in
 *          [0.0, 1.0].
 */
float get_color_contrast(Color color1, Color color2);

/**
 * @param rgb Color to get a representation for, while ignoring the alpha channel.
 * @return a CSS-style representation of the color, in hex. For example,
 *          red might be #ff0000, green, #00ff00, and blue, #0000ff.
 */
std::string rgb_to_hex_string(Color rgb);
}  // namespace Util

constexpr auto Util::rgb_to_GdkRGBA(Color color) -> GdkRGBA {  //
    color.alpha = 0xFF;
    return Util::argb_to_GdkRGBA(color);
}

constexpr auto Util::argb_to_GdkRGBA(const Color color) -> GdkRGBA {
    return {color.red / 255.0,    //
            color.green / 255.0,  //
            color.blue / 255.0,   //
            color.alpha / 255.0};
}

constexpr auto Util::argb_to_GdkRGBA(Color color, double alpha) -> GdkRGBA {
    return {color.red / 255.0,    //
            color.green / 255.0,  //
            color.blue / 255.0,   //
            alpha};
}

constexpr auto Util::GdkRGBA_to_argb(const GdkRGBA& color) -> Color {
    auto ret = GdkRGBA_to_rgb(color);
    ret.alpha = floatToUIntColor(color.alpha);
    return ret;
}

constexpr auto Util::GdkRGBA_to_rgb(const GdkRGBA& color) -> Color {
    return Color{floatToUIntColor(color.red),    //
                 floatToUIntColor(color.green),  //
                 floatToUIntColor(color.blue)};
}

constexpr auto Util::argb_to_ColorU16(const Color& color) -> ColorU16 {
    /* 0xff should map to 0xffff in 16 bit. Therefore multipliing by 257 instead of 256*/
    return {static_cast<uint16_t>((color.red << 8U) + color.red),
            static_cast<uint16_t>((color.green << 8U) + color.green),
            static_cast<uint16_t>((color.blue << 8U) + color.blue),
            static_cast<uint16_t>((color.alpha << 8U) + color.alpha)};
}

constexpr auto Util::ColorU16_to_argb(const ColorU16& color) -> Color {
    return Color{static_cast<uint8_t>(color.red >> 8U), static_cast<uint8_t>(color.green >> 8U),
                 static_cast<uint8_t>(color.blue >> 8U), static_cast<uint8_t>(color.alpha >> 8U)};
}

constexpr auto Util::floatToUIntColor(const double color) -> uint8_t {
    /*
     * Splits the double into a equal sized distribution between [0,256[ and rounding down
     * inspired by, which isn't completely correct:
     * https://stackoverflow.com/questions/1914115/converting-color-value-from-float-0-1-to-byte-0-255
     */
    constexpr double MAX_COLOR = 256.0 - std::numeric_limits<double>::epsilon() * 128;
    static_assert(MAX_COLOR < 256.0, "MAX_COLOR isn't smaller than 256");
    return static_cast<uint8_t>(color * MAX_COLOR);
}

constexpr auto Util::GdkRGBA_to_ColorU16(const GdkRGBA& color) -> ColorU16 {
    auto floatToColorU16 = [](double color) {
        constexpr double MAX_COLOR = 65536.0 - std::numeric_limits<double>::epsilon() * (65536.0 / 2.0);
        static_assert(MAX_COLOR < 65536.0, "MAX_COLOR isn't smaller than 65536");
        return static_cast<uint16_t>(color * MAX_COLOR);
    };

    return {floatToColorU16(color.red),    //
            floatToColorU16(color.green),  //
            floatToColorU16(color.blue),   //
            floatToColorU16(color.alpha)};
}

namespace Colors {
/*
 * A palette of predefined colors. The names are the relevant CSS4 named
 * color, if exists, else the name of the named color with the smallest
 * distance from it as an (r, g, b) vector with the prefix "xopp_",
 * see https://www.w3.org/TR/css-color-4/#named-colors
 */
constexpr Color black{0xff000000U};
constexpr Color gray{0xff808080U};
constexpr Color green{0xff008000U};
constexpr Color lawngreen(0xff7cfc00U);
constexpr Color lime{0xff00ff00U};
constexpr Color magenta{0xffff00ffU};
constexpr Color red{0xffff0000U};
constexpr Color silver{0xffc0c0c0};
constexpr Color white{0xffffffffU};
constexpr Color yellow{0xffffff00U};
constexpr Color xopp_antiquewhite{0xfff8ead3U};
constexpr Color xopp_aquamarine{0xff80ffc0U};
constexpr Color xopp_bisque{0xfffee7c4U};
constexpr Color xopp_cornflowerblue{0xff729fcfU};
constexpr Color xopp_darkorange{0xffff8000U};
constexpr Color xopp_darkslategray{0xff434343U};
constexpr Color xopp_deeppink{0xffff0080U};
constexpr Color xopp_deepskyblue{0xff00c0ffU};
constexpr Color xopp_dodgerblue{0xff40a0ffU};
constexpr Color xopp_gainsboro{0xffdadcdaU};
constexpr Color xopp_gainsboro02{0xffdcdad5U};
constexpr Color xopp_gainsboro03{0xffe6d8e4U};
constexpr Color xopp_khaki{0xffffff80U};
constexpr Color xopp_lavender{0xffd4e2f0U};
constexpr Color xopp_lemonchifon{0xfffef8c9U};
constexpr Color xopp_lightpink{0xfffabebeU};
constexpr Color xopp_lightsalmon{0xffffc080U};
constexpr Color xopp_midnightblue{0xff220080U};
constexpr Color xopp_palegoldenrod{0xffdcf6c1U};
constexpr Color xopp_paleturqoise{0xffa0e8ffU};
constexpr Color xopp_pink{0xffffc0d4U};
constexpr Color xopp_royalblue{0xff3333ccU};
constexpr Color xopp_silver{0xffbdbdbdU};
constexpr Color xopp_snow{0xfffafaf9U};
}  // namespace Colors
