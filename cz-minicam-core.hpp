#ifndef CZ_MINICAM_CORE_HPP
#define CZ_MINICAM_CORE_HPP

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstring>
#include <dirent.h>
#include <fstream>
#include <string>
#include <vector>

namespace czminicam {

constexpr int PanelW = 320;
constexpr int PanelH = 170;

// YUV420 stride is aligned to 128 pixels by the Raspberry Pi ISP, so ask for a
// width that is already aligned and account for the 4:3 frame explicitly.
constexpr int PreviewW = 384;
constexpr int PreviewH = 288;
constexpr int ScaledH = 240;
constexpr int CropTop = (ScaledH - PanelH) / 2;
constexpr size_t PreviewFrameBytes =
    static_cast<size_t>(PreviewW) * PreviewH * 3 / 2;

static_assert(PreviewW % 128 == 0, "YUV420 width must be a multiple of 128");
static_assert(PreviewH % 2 == 0, "YUV420 height must be even");
static_assert(CropTop >= 0 && CropTop + PanelH <= ScaledH,
              "panel crop must stay inside the preview");

inline int clamp255(int v)
{
    return v < 0 ? 0 : (v > 255 ? 255 : v);
}

// rpicam-vid's raw (yuv420) codec uses the JPEG/sYCC colour space: full-range
// YCbCr, not the limited-range BT.601 of a normal H.264 stream.
inline uint16_t sycc_to_rgb565(int y, int u, int v)
{
    int d = u - 128;
    int e = v - 128;
    int r = clamp255(y + (359 * e) / 256);
    int g = clamp255(y - (88 * d + 183 * e) / 256);
    int b = clamp255(y + (454 * d) / 256);
    return static_cast<uint16_t>(((r & 0xF8) << 8) | ((g & 0xFC) << 3) |
                                 (b >> 3));
}

inline int preview_source_x(int x)
{
    return x * PreviewW / PanelW;
}

inline int preview_source_y(int y)
{
    return (CropTop + y) * PreviewH / ScaledH;
}

// Scale the full 384x288 4:3 frame to 320x240, then crop its central 320x170.
inline void sycc420_preview_to_rgb565(const uint8_t *src, uint16_t *dst)
{
    const size_t y_size = static_cast<size_t>(PreviewW) * PreviewH;
    const int chroma_w = PreviewW / 2;
    const size_t chroma_size =
        static_cast<size_t>(chroma_w) * (PreviewH / 2);
    const uint8_t *Y = src;
    const uint8_t *U = src + y_size;
    const uint8_t *V = U + chroma_size;

    for (int y = 0; y < PanelH; ++y) {
        int sy = preview_source_y(y);
        int cy = sy / 2;
        const uint8_t *yrow = Y + static_cast<size_t>(sy) * PreviewW;
        const uint8_t *urow = U + static_cast<size_t>(cy) * chroma_w;
        const uint8_t *vrow = V + static_cast<size_t>(cy) * chroma_w;
        uint16_t *orow = dst + static_cast<size_t>(y) * PanelW;
        for (int x = 0; x < PanelW; ++x) {
            int sx = preview_source_x(x);
            orow[x] = sycc_to_rgb565(yrow[sx], urow[sx / 2], vrow[sx / 2]);
        }
    }
}

struct Glyph {
    char ch;
    uint8_t rows[7];
};

// Small 5x7 bitmap font. Bits 4..0 are the five columns, left to right.
inline const Glyph &glyph_for(char c)
{
    static const Glyph glyphs[] = {
        {' ', {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}},
        {'A', {0x0E, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x11}},
        {'B', {0x1E, 0x11, 0x11, 0x1E, 0x11, 0x11, 0x1E}},
        {'C', {0x0F, 0x10, 0x10, 0x10, 0x10, 0x10, 0x0F}},
        {'D', {0x1E, 0x11, 0x11, 0x11, 0x11, 0x11, 0x1E}},
        {'E', {0x1F, 0x10, 0x10, 0x1E, 0x10, 0x10, 0x1F}},
        {'F', {0x1F, 0x10, 0x10, 0x1E, 0x10, 0x10, 0x10}},
        {'G', {0x0F, 0x10, 0x10, 0x17, 0x11, 0x11, 0x0F}},
        {'H', {0x11, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x11}},
        {'I', {0x1F, 0x04, 0x04, 0x04, 0x04, 0x04, 0x1F}},
        {'J', {0x07, 0x02, 0x02, 0x02, 0x12, 0x12, 0x0C}},
        {'K', {0x11, 0x12, 0x14, 0x18, 0x14, 0x12, 0x11}},
        {'L', {0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x1F}},
        {'M', {0x11, 0x1B, 0x15, 0x15, 0x11, 0x11, 0x11}},
        {'N', {0x11, 0x19, 0x15, 0x13, 0x11, 0x11, 0x11}},
        {'O', {0x0E, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0E}},
        {'P', {0x1E, 0x11, 0x11, 0x1E, 0x10, 0x10, 0x10}},
        {'Q', {0x0E, 0x11, 0x11, 0x11, 0x15, 0x12, 0x0D}},
        {'R', {0x1E, 0x11, 0x11, 0x1E, 0x14, 0x12, 0x11}},
        {'S', {0x0F, 0x10, 0x10, 0x0E, 0x01, 0x01, 0x1E}},
        {'T', {0x1F, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04}},
        {'U', {0x11, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0E}},
        {'V', {0x11, 0x11, 0x11, 0x11, 0x11, 0x0A, 0x04}},
        {'W', {0x11, 0x11, 0x11, 0x15, 0x15, 0x1B, 0x11}},
        {'X', {0x11, 0x11, 0x0A, 0x04, 0x0A, 0x11, 0x11}},
        {'Y', {0x11, 0x11, 0x0A, 0x04, 0x04, 0x04, 0x04}},
        {'Z', {0x1F, 0x01, 0x02, 0x04, 0x08, 0x10, 0x1F}},
        {'0', {0x0E, 0x11, 0x13, 0x15, 0x19, 0x11, 0x0E}},
        {'1', {0x04, 0x0C, 0x04, 0x04, 0x04, 0x04, 0x0E}},
        {'2', {0x0E, 0x11, 0x01, 0x02, 0x04, 0x08, 0x1F}},
        {'3', {0x1E, 0x01, 0x01, 0x0E, 0x01, 0x01, 0x1E}},
        {'4', {0x02, 0x06, 0x0A, 0x12, 0x1F, 0x02, 0x02}},
        {'5', {0x1F, 0x10, 0x10, 0x1E, 0x01, 0x01, 0x0E}},
        {'6', {0x06, 0x08, 0x10, 0x1E, 0x11, 0x11, 0x0E}},
        {'7', {0x1F, 0x01, 0x02, 0x04, 0x08, 0x08, 0x08}},
        {'8', {0x0E, 0x11, 0x11, 0x0E, 0x11, 0x11, 0x0E}},
        {'9', {0x0E, 0x11, 0x11, 0x0F, 0x01, 0x02, 0x0C}},
        {':', {0x00, 0x04, 0x04, 0x00, 0x04, 0x04, 0x00}},
        {'-', {0x00, 0x00, 0x00, 0x1F, 0x00, 0x00, 0x00}},
        {'.', {0x00, 0x00, 0x00, 0x00, 0x00, 0x0C, 0x0C}},
        {'/', {0x01, 0x01, 0x02, 0x04, 0x08, 0x10, 0x10}},
        {'!', {0x04, 0x04, 0x04, 0x04, 0x04, 0x00, 0x04}},
        {'?', {0x0E, 0x11, 0x01, 0x02, 0x04, 0x00, 0x04}},
        {'_', {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x1F}},
    };
    if (c >= 'a' && c <= 'z')
        c = static_cast<char>(c - 'a' + 'A');
    for (const Glyph &g : glyphs)
        if (g.ch == c)
            return g;
    return glyphs[0];
}

inline void fill_rect(uint16_t *fb, int fw, int fh, int x, int y, int w, int h,
                      uint16_t color)
{
    int x0 = std::max(0, x);
    int y0 = std::max(0, y);
    int x1 = std::min(fw, x + w);
    int y1 = std::min(fh, y + h);
    if (x1 <= x0 || y1 <= y0)
        return;
    for (int yy = y0; yy < y1; ++yy)
        std::fill(fb + static_cast<size_t>(yy) * fw + x0,
                  fb + static_cast<size_t>(yy) * fw + x1, color);
}

inline int text_width(const char *s, int scale = 1)
{
    if (!s || !*s)
        return 0;
    return static_cast<int>(std::strlen(s)) * 6 * scale - scale;
}

inline void draw_text(uint16_t *fb, int fw, int fh, int x, int y,
                      const char *s, uint16_t color, int scale = 1)
{
    if (!s || scale < 1)
        return;
    int cx = x;
    for (const unsigned char *p = reinterpret_cast<const unsigned char *>(s);
         *p; ++p) {
        const Glyph &g = glyph_for(static_cast<char>(*p));
        for (int row = 0; row < 7; ++row) {
            uint8_t bits = g.rows[row];
            for (int col = 0; col < 5; ++col) {
                if (bits & (1u << (4 - col)))
                    fill_rect(fb, fw, fh, cx + col * scale, y + row * scale,
                              scale, scale, color);
            }
        }
        cx += 6 * scale;
    }
}

inline void draw_text_centered(uint16_t *fb, int fw, int fh, int y,
                               const char *s, uint16_t color, int scale = 1)
{
    draw_text(fb, fw, fh, (fw - text_width(s, scale)) / 2, y, s, color, scale);
}

inline std::string trim_trailing(std::string s)
{
    while (!s.empty() &&
           (s.back() == '\n' || s.back() == '\r' || s.back() == ' ' ||
            s.back() == '\t'))
        s.pop_back();
    return s;
}

// The panel's fb index is not stable across boots (HDMI may own fb0), so find
// it by virtual_size rather than by index.  A rotated 170,320 panel is still
// located for unblanking, but the caller only draws to a 320,170 one.
inline std::string resolve_panel_fb(const std::string &sysfs,
                                    const std::string &fallback = "/dev/fb0")
{
    DIR *dir = opendir(sysfs.c_str());
    if (!dir)
        return fallback;
    std::vector<std::string> names;
    while (dirent *ent = readdir(dir)) {
        std::string name = ent->d_name;
        if (name.size() <= 2 || name.compare(0, 2, "fb") != 0)
            continue;
        bool digits = true;
        for (size_t i = 2; i < name.size(); ++i) {
            if (!std::isdigit(static_cast<unsigned char>(name[i]))) {
                digits = false;
                break;
            }
        }
        if (digits)
            names.push_back(name);
    }
    closedir(dir);
    std::sort(names.begin(), names.end());

    std::string portrait;
    for (const std::string &name : names) {
        std::ifstream in(sysfs + "/" + name + "/virtual_size");
        std::string size;
        if (!std::getline(in, size))
            continue;
        size = trim_trailing(size);
        if (size == "320,170")
            return "/dev/" + name;
        if (size == "170,320" && portrait.empty())
            portrait = "/dev/" + name;
    }
    return portrait.empty() ? fallback : portrait;
}

} // namespace czminicam

#endif
