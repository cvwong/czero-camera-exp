#include "../cz-minicam-core.hpp"

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <unistd.h>
#include <vector>

namespace fs = std::filesystem;
using namespace czminicam;

static int failures = 0;

static void check(bool ok, const std::string &name)
{
    if (ok)
        std::printf("PASS: %s\n", name.c_str());
    else {
        std::printf("FAIL: %s\n", name.c_str());
        failures = 1;
    }
}

static void make_fb(const fs::path &dir, const char *size)
{
    fs::create_directories(dir);
    std::ofstream(dir / "virtual_size") << size << "\n";
}

static void test_panel_resolution()
{
    fs::path root =
        fs::temp_directory_path() /
        ("cz-minicam-test-" + std::to_string(static_cast<long>(getpid())));
    fs::remove_all(root);
    fs::create_directories(root);
    make_fb(root / "fb0", "1920,1080");
    make_fb(root / "fb1", "320,170");
    check(resolve_panel_fb(root.string(), "/dev/fbX") == "/dev/fb1",
          "panel resolved by 320x170 size when HDMI holds fb0");

    fs::remove_all(root / "fb1");
    make_fb(root / "fb2", "170,320");
    check(resolve_panel_fb(root.string(), "/dev/fbX") == "/dev/fb2",
          "rotated 170x320 panel is still located");

    fs::path empty = root / "empty";
    fs::create_directories(empty);
    check(resolve_panel_fb(empty.string(), "/dev/fbX") == "/dev/fbX",
          "no matching panel falls back");
    fs::remove_all(root);
}

static void test_colour_conversion()
{
    check(sycc_to_rgb565(255, 128, 128) == 0xFFFF, "sYCC white");
    check(sycc_to_rgb565(0, 128, 128) == 0x0000, "sYCC black");
    check(sycc_to_rgb565(76, 85, 255) == 0xF800, "sYCC red");
    check(sycc_to_rgb565(150, 44, 21) == 0x07E0, "sYCC green");
    check(sycc_to_rgb565(29, 255, 107) == 0x001F, "sYCC blue");
}

static void fill_chroma(std::vector<uint8_t> &frame)
{
    const size_t y_size = static_cast<size_t>(PreviewW) * PreviewH;
    const size_t chroma_size =
        static_cast<size_t>(PreviewW / 2) * (PreviewH / 2);
    std::fill(frame.begin() + y_size, frame.begin() + y_size + chroma_size,
              128);
    std::fill(frame.begin() + y_size + chroma_size,
              frame.begin() + y_size + 2 * chroma_size, 128);
}

static void test_preview_conversion()
{
    std::vector<uint8_t> frame(PreviewFrameBytes, 0);
    std::vector<uint16_t> out(static_cast<size_t>(PanelW) * PanelH, 0);
    fill_chroma(frame);
    uint8_t *Y = frame.data();
    const size_t y_size = static_cast<size_t>(PreviewW) * PreviewH;

    std::fill(Y, Y + y_size, 255);
    sycc420_preview_to_rgb565(frame.data(), out.data());
    check(out.front() == 0xFFFF && out.back() == 0xFFFF,
          "uniform white preview converts to white");

    std::fill(Y, Y + y_size, 0);
    sycc420_preview_to_rgb565(frame.data(), out.data());
    check(out.front() == 0x0000 && out.back() == 0x0000,
          "uniform black preview converts to black");

    for (int y = 0; y < PreviewH; ++y) {
        for (int x = 0; x < PreviewW; ++x)
            Y[static_cast<size_t>(y) * PreviewW + x] = x < 192 ? 0 : 255;
    }
    sycc420_preview_to_rgb565(frame.data(), out.data());
    const int mid_y = 100;
    check(out[static_cast<size_t>(mid_y) * PanelW + 159] == 0x0000 &&
              out[static_cast<size_t>(mid_y) * PanelW + 160] == 0xFFFF,
          "horizontal scale maps source x=192 to panel x=160");

    for (int y = 0; y < PreviewH; ++y) {
        uint8_t v = y < 150 ? 0 : 255;
        std::fill(Y + static_cast<size_t>(y) * PreviewW,
                  Y + static_cast<size_t>(y + 1) * PreviewW, v);
    }
    sycc420_preview_to_rgb565(frame.data(), out.data());
    const int mid_x = 100;
    check(out[static_cast<size_t>(89) * PanelW + mid_x] == 0x0000 &&
              out[static_cast<size_t>(90) * PanelW + mid_x] == 0xFFFF,
          "crop/scale maps source y=150 to panel y=90");
}

static void test_text()
{
    check(text_width("AB", 1) == 11, "text advance for two characters");
    check(text_width("AB", 2) == 22, "text advance scales");

    std::vector<uint16_t> fb(static_cast<size_t>(PanelW) * PanelH, 0);
    bool all_have_pixels = true;
    for (char c = 'A'; c <= 'Z'; ++c) {
        std::fill(fb.begin(), fb.end(), 0);
        char s[2] = {c, '\0'};
        draw_text(fb.data(), PanelW, PanelH, 0, 0, s, 0xFFFF);
        if (std::none_of(fb.begin(), fb.end(),
                         [](uint16_t v) { return v != 0; }))
            all_have_pixels = false;
    }
    for (char c = '0'; c <= '9'; ++c) {
        std::fill(fb.begin(), fb.end(), 0);
        char s[2] = {c, '\0'};
        draw_text(fb.data(), PanelW, PanelH, 0, 0, s, 0xFFFF);
        if (std::none_of(fb.begin(), fb.end(),
                         [](uint16_t v) { return v != 0; }))
            all_have_pixels = false;
    }
    check(all_have_pixels, "every uppercase letter and digit has a glyph");

    std::vector<uint16_t> guarded(static_cast<size_t>(PanelW) * PanelH + 16,
                                  0x1234);
    draw_text(guarded.data(), PanelW, PanelH, PanelW - 2, PanelH - 2, "WWW",
              0xFFFF, 2);
    bool guard_ok = true;
    for (size_t i = static_cast<size_t>(PanelW) * PanelH; i < guarded.size();
         ++i)
        if (guarded[i] != 0x1234)
            guard_ok = false;
    check(guard_ok, "clipped text never writes past the panel");
}

int main()
{
    test_panel_resolution();
    test_colour_conversion();
    test_preview_conversion();
    test_text();
    std::printf("\n");
    if (failures) {
        std::printf("CZ-MINICAM-HOST PROBLEM\n");
        return 1;
    }
    std::printf("CZ-MINICAM-HOST OK\n");
    return 0;
}
