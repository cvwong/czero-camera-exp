#include "cz-minicam-core.hpp"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fcntl.h>
#include <filesystem>
#include <linux/fb.h>
#include <linux/input.h>
#include <linux/kd.h>
#include <linux/vt.h>
#include <poll.h>
#include <pwd.h>
#include <stdexcept>
#include <string>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <termios.h>
#include <unistd.h>
#include <vector>

namespace fs = std::filesystem;
using namespace czminicam;

namespace {

constexpr size_t PanelPixels = static_cast<size_t>(PanelW) * PanelH;
constexpr uint16_t Black = 0x0000;
constexpr uint16_t White = 0xFFFF;
constexpr uint16_t Green = 0x07E0;
constexpr uint16_t Yellow = 0xFFE0;
constexpr uint16_t Red = 0xF800;

volatile sig_atomic_t g_stop = 0;

void handle_signal(int)
{
    g_stop = 1;
}

std::string env_string(const char *name)
{
    const char *v = std::getenv(name);
    return v && *v ? std::string(v) : std::string();
}

int env_int(const char *name, int fallback)
{
    const char *v = std::getenv(name);
    if (!v || !*v)
        return fallback;
    char *end = nullptr;
    long n = std::strtol(v, &end, 10);
    if (end == v || n <= 0 || n > 100000)
        return fallback;
    return static_cast<int>(n);
}

std::string home_directory()
{
    std::string home = env_string("HOME");
    if (!home.empty())
        return home;
    if (const passwd *pw = getpwuid(getuid()))
        return pw->pw_dir;
    return ".";
}

std::string save_directory()
{
    std::string dir = env_string("CZ_MINICAM_DIR");
    if (!dir.empty())
        return dir;
    return home_directory() + "/Pictures/czminicam";
}

std::string resolve_panel_path()
{
    std::string forced = env_string("CZ_MINICAM_FB");
    if (!forced.empty())
        return forced;
    std::string sysfs = env_string("CZ_MINICAM_SYSFS");
    if (sysfs.empty())
        sysfs = "/sys/class/graphics";
    return resolve_panel_fb(sysfs, "/dev/fb0");
}

int active_vt()
{
    struct vt_stat st {};
    if (ioctl(STDIN_FILENO, VT_GETSTATE, &st) == 0)
        return st.v_active;
    int fd = open("/dev/tty0", O_RDWR | O_CLOEXEC);
    if (fd >= 0) {
        int rc = ioctl(fd, VT_GETSTATE, &st);
        close(fd);
        if (rc == 0)
            return st.v_active;
    }
    return 1;
}

void set_vt_mode(bool graphics)
{
    char path[32];
    std::snprintf(path, sizeof(path), "/dev/tty%d", active_vt());
    int fd = open(path, O_RDWR | O_CLOEXEC);
    if (fd < 0) {
        std::fprintf(stderr, "cz-minicam: open %s: %s\n", path,
                     std::strerror(errno));
        return;
    }
    if (!graphics)
        tcflush(fd, TCIFLUSH);
    if (ioctl(fd, KDSETMODE, graphics ? KD_GRAPHICS : KD_TEXT) < 0)
        std::fprintf(stderr, "cz-minicam: KDSETMODE %s: %s\n", path,
                     std::strerror(errno));
    close(fd);
}

class Framebuffer {
public:
    explicit Framebuffer(const std::string &path) : path_(path)
    {
        fd_ = open(path.c_str(), O_RDWR | O_CLOEXEC);
        if (fd_ < 0)
            throw std::runtime_error("open " + path + ": " +
                                     std::strerror(errno));
        try {
            struct fb_var_screeninfo var {};
            struct fb_fix_screeninfo fix {};
            if (ioctl(fd_, FBIOGET_VSCREENINFO, &var) < 0)
                throw std::runtime_error("FBIOGET_VSCREENINFO " + path + ": " +
                                         std::strerror(errno));
            if (ioctl(fd_, FBIOGET_FSCREENINFO, &fix) < 0)
                throw std::runtime_error("FBIOGET_FSCREENINFO " + path + ": " +
                                         std::strerror(errno));
            if (var.xres != PanelW || var.yres != PanelH)
                throw std::runtime_error(
                    path + " is " + std::to_string(var.xres) + "x" +
                    std::to_string(var.yres) + ", expected " +
                    std::to_string(PanelW) + "x" + std::to_string(PanelH));
            if (var.bits_per_pixel != 16 || var.red.offset != 11 ||
                var.red.length != 5 || var.green.offset != 5 ||
                var.green.length != 6 || var.blue.offset != 0 ||
                var.blue.length != 5)
                throw std::runtime_error(path +
                                         " is not 16bpp RGB565");
            if (fix.line_length < static_cast<unsigned>(PanelW * 2))
                throw std::runtime_error(
                    path + " line length " + std::to_string(fix.line_length) +
                    " is too short for " + std::to_string(PanelW) + " pixels");
            stride_ = fix.line_length;
            maplen_ = static_cast<size_t>(stride_) * PanelH;
            void *p = mmap(nullptr, maplen_, PROT_READ | PROT_WRITE,
                           MAP_SHARED, fd_, 0);
            if (p == MAP_FAILED)
                throw std::runtime_error("mmap " + path + ": " +
                                         std::strerror(errno));
            mem_ = static_cast<uint8_t *>(p);
        } catch (...) {
            if (mem_) {
                munmap(mem_, maplen_);
                mem_ = nullptr;
            }
            close(fd_);
            fd_ = -1;
            throw;
        }
    }

    ~Framebuffer()
    {
        if (mem_)
            munmap(mem_, maplen_);
        if (fd_ >= 0)
            close(fd_);
    }

    Framebuffer(const Framebuffer &) = delete;
    Framebuffer &operator=(const Framebuffer &) = delete;

    void unblank()
    {
        if (fd_ >= 0 && ioctl(fd_, FBIOBLANK, VESA_NO_BLANKING) < 0)
            std::fprintf(stderr, "cz-minicam: FBIOBLANK %s: %s\n",
                         path_.c_str(), std::strerror(errno));
    }

    void blit(const uint16_t *pixels)
    {
        if (stride_ == static_cast<size_t>(PanelW) * 2) {
            std::memcpy(mem_, pixels, PanelPixels * sizeof(uint16_t));
        } else {
            for (int y = 0; y < PanelH; ++y)
                std::memcpy(mem_ + static_cast<size_t>(y) * stride_,
                            pixels + static_cast<size_t>(y) * PanelW,
                            static_cast<size_t>(PanelW) * 2);
        }
    }

private:
    std::string path_;
    int fd_ = -1;
    uint8_t *mem_ = nullptr;
    size_t maplen_ = 0;
    size_t stride_ = 0;
};

class Keypad {
public:
    Keypad()
    {
        std::string path = env_string("CZ_MINICAM_KEYPAD");
        if (path.empty())
            path = "/dev/input/by-path/platform-3f804000.i2c-event";
        fd_ = open(path.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        if (fd_ < 0)
            throw std::runtime_error("open " + path + ": " +
                                     std::strerror(errno));
        if (ioctl(fd_, EVIOCGRAB, reinterpret_cast<void *>(1)) == 0) {
            grabbed_ = true;
        } else {
            std::fprintf(stderr, "cz-minicam: EVIOCGRAB %s: %s\n",
                         path.c_str(), std::strerror(errno));
        }
    }

    ~Keypad()
    {
        if (fd_ >= 0) {
            if (grabbed_)
                ioctl(fd_, EVIOCGRAB, reinterpret_cast<void *>(0));
            close(fd_);
        }
    }

    Keypad(const Keypad &) = delete;
    Keypad &operator=(const Keypad &) = delete;

    int fd() const { return fd_; }

private:
    int fd_ = -1;
    bool grabbed_ = false;
};

class ConsoleSession {
public:
    explicit ConsoleSession(Framebuffer &fb) : fb_(fb)
    {
        set_vt_mode(true);
        fb_.unblank();
    }

    ~ConsoleSession()
    {
        set_vt_mode(false);
        fb_.unblank();
        std::fputs("\033c", stdout);
        std::fflush(stdout);
    }

private:
    Framebuffer &fb_;
};

std::vector<std::string> preview_command()
{
    return {
        "rpicam-vid",
        "--codec", "yuv420",
        "--width", std::to_string(PreviewW),
        "--height", std::to_string(PreviewH),
        "--framerate", "30",
        "--rotation", "180",
        "--nopreview",
        "--timeout", "0",
        "--flush",
        "--output", "-",
    };
}

std::vector<std::string> still_command(const std::string &path, int width,
                                       int height)
{
    return {
        "rpicam-still",
        "--immediate",
        "--nopreview",
        "--width", std::to_string(width),
        "--height", std::to_string(height),
        "--quality", "92",
        "--rotation", "180",
        "--output", path,
    };
}

std::vector<char *> make_argv(const std::vector<std::string> &args)
{
    std::vector<char *> argv;
    argv.reserve(args.size() + 1);
    for (const std::string &a : args)
        argv.push_back(const_cast<char *>(a.c_str()));
    argv.push_back(nullptr);
    return argv;
}

class Child {
public:
    Child() = default;
    ~Child() { stop(); }
    Child(const Child &) = delete;
    Child &operator=(const Child &) = delete;

    void start(const std::vector<std::string> &args)
    {
        stop();
        int p[2];
        if (pipe(p) < 0)
            throw std::runtime_error(std::string("pipe: ") +
                                     std::strerror(errno));
        pid_t pid = fork();
        if (pid < 0) {
            close(p[0]);
            close(p[1]);
            throw std::runtime_error(std::string("fork: ") +
                                     std::strerror(errno));
        }
        if (pid == 0) {
            if (dup2(p[1], STDOUT_FILENO) < 0)
                _exit(127);
            close(p[0]);
            close(p[1]);
            std::vector<char *> argv = make_argv(args);
            execvp(argv[0], argv.data());
            std::fprintf(stderr, "cz-minicam: exec %s: %s\n", argv[0],
                         std::strerror(errno));
            _exit(127);
        }
        close(p[1]);
        if (fcntl(p[0], F_SETFL, O_NONBLOCK) < 0 ||
            fcntl(p[0], F_SETFD, FD_CLOEXEC) < 0) {
            int e = errno;
            close(p[0]);
            kill(pid, SIGKILL);
            waitpid(pid, nullptr, 0);
            throw std::runtime_error(std::string("fcntl: ") +
                                     std::strerror(e));
        }
        fd_ = p[0];
        pid_ = pid;
    }

    int fd() const { return fd_; }

    void stop()
    {
        if (fd_ >= 0) {
            close(fd_);
            fd_ = -1;
        }
        if (pid_ <= 0)
            return;
        kill(pid_, SIGTERM);
        for (int i = 0; i < 100; ++i) {
            int status = 0;
            pid_t r = waitpid(pid_, &status, WNOHANG);
            if (r == pid_) {
                pid_ = -1;
                return;
            }
            if (r < 0 && errno != EINTR)
                break;
            usleep(10000);
        }
        kill(pid_, SIGKILL);
        while (waitpid(pid_, nullptr, 0) < 0 && errno == EINTR) {
        }
        pid_ = -1;
    }

private:
    int fd_ = -1;
    pid_t pid_ = -1;
};

int run_sync(const std::vector<std::string> &args)
{
    pid_t pid = fork();
    if (pid < 0)
        return -1;
    if (pid == 0) {
        std::vector<char *> argv = make_argv(args);
        execvp(argv[0], argv.data());
        std::fprintf(stderr, "cz-minicam: exec %s: %s\n", argv[0],
                     std::strerror(errno));
        _exit(127);
    }
    int status = 0;
    for (;;) {
        pid_t r = waitpid(pid, &status, 0);
        if (r == pid)
            break;
        if (r < 0 && errno == EINTR) {
            if (g_stop) {
                kill(pid, SIGTERM);
                while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {
                }
                return -1;
            }
            continue;
        }
        return -1;
    }
    return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

std::string photo_path(const std::string &dir)
{
    std::time_t now = std::time(nullptr);
    std::tm tm {};
    localtime_r(&now, &tm);
    char base[64];
    std::strftime(base, sizeof(base), "czminicam_%Y%m%d_%H%M%S", &tm);
    std::string path = dir + "/" + base + ".jpg";
    for (int n = 2; access(path.c_str(), F_OK) == 0; ++n)
        path = dir + "/" + base + "_" + std::to_string(n) + ".jpg";
    return path;
}

bool capture_photo(const std::string &dir, int width, int height)
{
    std::error_code ec;
    fs::create_directories(dir, ec);
    if (ec) {
        std::fprintf(stderr, "cz-minicam: create %s: %s\n", dir.c_str(),
                     ec.message().c_str());
        return false;
    }
    std::string path = photo_path(dir);
    int rc = run_sync(still_command(path, width, height));
    if (rc != 0) {
        std::fprintf(stderr, "cz-minicam: rpicam-still exited %d\n", rc);
        return false;
    }
    if (access(path.c_str(), R_OK) != 0) {
        std::fprintf(stderr, "cz-minicam: %s was not created\n", path.c_str());
        return false;
    }
    std::fprintf(stderr, "cz-minicam: saved %s\n", path.c_str());
    return true;
}

void draw_hint(uint16_t *canvas, const std::string &status, bool show_status,
               bool live, uint16_t status_color)
{
    fill_rect(canvas, PanelW, PanelH, 0, 0, PanelW, 12, Black);
    draw_text(canvas, PanelW, PanelH, 4, 2, "CZ MINICAM", White, 1);
    if (live) {
        const char *text = "LIVE";
        draw_text(canvas, PanelW, PanelH,
                  PanelW - text_width(text, 1) - 4, 2, text, Green, 1);
    }
    fill_rect(canvas, PanelW, PanelH, 0, PanelH - 12, PanelW, 12, Black);
    if (show_status)
        draw_text(canvas, PanelW, PanelH, 4, PanelH - 10, status.c_str(),
                  status_color, 1);
    else
        draw_text(canvas, PanelW, PanelH, 4, PanelH - 10,
                  "ENTER PHOTO   ESC QUIT", White, 1);
}

void draw_start_screen(uint16_t *canvas, const char *message)
{
    std::fill(canvas, canvas + PanelPixels, Black);
    draw_hint(canvas, std::string(), false, false, White);
    draw_text_centered(canvas, PanelW, PanelH, 72, message, White, 2);
}

int run_app()
{
    std::string fb_path = resolve_panel_path();
    Framebuffer fb(fb_path);
    Keypad keypad;
    ConsoleSession console(fb);

    std::vector<uint16_t> canvas(PanelPixels, Black);
    draw_start_screen(canvas.data(), "STARTING CAMERA");
    fb.blit(canvas.data());

    Child preview;
    preview.start(preview_command());

    std::vector<uint8_t> frame(PreviewFrameBytes);
    size_t frame_pos = 0;
    bool have_frame = false;
    auto started = std::chrono::steady_clock::now();
    std::string status;
    uint16_t status_color = White;
    std::chrono::steady_clock::time_point status_until {};
    const int still_w = env_int("CZ_MINICAM_STILL_WIDTH", 1640);
    const int still_h = env_int("CZ_MINICAM_STILL_HEIGHT", 1232);
    const std::string photo_dir = save_directory();

    while (!g_stop) {
        auto now = std::chrono::steady_clock::now();
        if (!have_frame && now - started > std::chrono::seconds(15))
            throw std::runtime_error("camera startup timed out");

        struct pollfd fds[2] {};
        fds[0].fd = preview.fd();
        fds[0].events = POLLIN;
        fds[1].fd = keypad.fd();
        fds[1].events = POLLIN;
        int pr = poll(fds, 2, 100);
        if (pr < 0) {
            if (errno == EINTR)
                continue;
            throw std::runtime_error(std::string("poll: ") +
                                     std::strerror(errno));
        }

        bool want_capture = false;

        if (fds[0].revents) {
            bool camera_eof = false;
            for (;;) {
                ssize_t r = read(preview.fd(), frame.data() + frame_pos,
                                 PreviewFrameBytes - frame_pos);
                if (r > 0) {
                    frame_pos += static_cast<size_t>(r);
                    if (frame_pos == PreviewFrameBytes) {
                        sycc420_preview_to_rgb565(frame.data(), canvas.data());
                        have_frame = true;
                        now = std::chrono::steady_clock::now();
                        bool show_status =
                            !status.empty() && now < status_until;
                        draw_hint(canvas.data(), status, show_status, true,
                                  status_color);
                        fb.blit(canvas.data());
                        frame_pos = 0;
                        break; // handle keys between frames
                    }
                } else if (r == 0) {
                    camera_eof = true;
                    break;
                } else if (errno == EAGAIN || errno == EWOULDBLOCK) {
                    break;
                } else if (errno == EINTR) {
                    continue;
                } else {
                    throw std::runtime_error(std::string("camera read: ") +
                                             std::strerror(errno));
                }
            }
            if (camera_eof) {
                preview.stop();
                if (g_stop)
                    break;
                throw std::runtime_error("camera preview ended");
            }
        }

        if (fds[1].revents & POLLIN) {
            for (;;) {
                struct input_event ev {};
                ssize_t r = read(keypad.fd(), &ev, sizeof(ev));
                if (r == static_cast<ssize_t>(sizeof(ev))) {
                    if (ev.type == EV_KEY && ev.value == 1) {
                        if (ev.code == KEY_ESC)
                            g_stop = 1;
                        else if (ev.code == KEY_ENTER ||
                                 ev.code == KEY_KPENTER ||
                                 ev.code == KEY_SPACE)
                            want_capture = true;
                    }
                } else if (r < 0 && errno == EINTR) {
                    continue;
                } else {
                    break;
                }
            }
        }

        if (g_stop)
            break;
        if (!want_capture)
            continue;

        preview.stop();
        draw_hint(canvas.data(), "CAPTURING...", true, false, Yellow);
        fb.blit(canvas.data());
        bool ok = capture_photo(photo_dir, still_w, still_h);
        if (g_stop)
            break;
        status = ok ? "PHOTO SAVED" : "CAPTURE FAILED";
        status_color = ok ? Green : Red;
        status_until =
            std::chrono::steady_clock::now() + std::chrono::seconds(2);

        preview.start(preview_command());
        frame_pos = 0;
        started = std::chrono::steady_clock::now();
    }
    return 0;
}

} // namespace

int main()
{
    std::signal(SIGINT, handle_signal);
    std::signal(SIGTERM, handle_signal);
    try {
        return run_app();
    } catch (const std::exception &e) {
        std::fprintf(stderr, "cz-minicam: %s\n", e.what());
        return 1;
    }
}
