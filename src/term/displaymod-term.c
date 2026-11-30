/*
 * displaymod-term - BigTermCLI for the CardputerZero.
 *
 * A terminal on the ILI9341 EXT display, laid out like the Gh0st OS
 * terminal: a tmux client (socket "displaymod", session "dm") that this
 * program runs in a pty and draws on the EXT display's console. Keys are
 * read straight from the Cardputer keyboard (grabbed, so nothing leaks to
 * the launcher or the Linux console) and sent to that client. The built-in
 * screen shows a clock/status page, or is dark if "Built-in dark in
 * BigTermCLI" is on in DisplayMOD.
 *
 *   Esc tap   the menu (bigterm-menu in a tmux popup)   Fn+Esc  Esc
 *   hold Esc  quit, with a bar that fills for 0.7 s
 *   Fn+Space  scroll mode   Fn+V  select mode   Fn+R/T  text size
 *   Fn+F/X/Z/C arrows, Fn+K/N home/end, Fn+L/M page, Fn+1..0 F1..F10
 * The modes, tabs and top bar live in bigterm.tmux.conf / bigterm-tmux.
 *
 * Store edition: "displaymod-send bigterm on" asks the DisplayMOD service for
 * the EXT display's console (the mirror switches it to text mode, sets the
 * BigTermCLI font and hands the console to this user). "bigterm off" gives
 * it back.
 */
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/fb.h>
#include <linux/input.h>
#include <linux/kd.h>
#include <poll.h>
#include <pty.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

#include "../common/dmdraw.h"

#define SEND      "/usr/lib/displaymod/displaymod-send"
#define CONF_PATH "/etc/displaymod/displaymod.conf"
#define TMUX_CONF "/usr/lib/displaymod/bigterm.tmux.conf"
#define TMUX_SET  "/usr/lib/displaymod/bigterm-tmux"
#define KEYMAP    "/usr/share/keymaps/tca8418_keypad_m5stack_keymap.map"
#ifndef KEY_FN
#define KEY_FN 0x1d0
#endif
/* The CardputerZero's Fn key sends KEY_DVD; its driver applies the Fn layer
 * itself (Fn+F arrives as Up), and the rest arrive as the letter with Fn held. */
#ifndef KEY_DVD
#define KEY_DVD 389
#endif
#define HOLD_MS   700           /* hold Esc this long to quit (as Gh0st) */

/* BigTermCLI fonts and their cols x rows on the 320x240 display: used until
 * the console reports its own size. */
typedef struct { const char *name; unsigned short cols, rows; } font_t;
static const font_t FONTS[] = {
    {"t12", 53, 20}, {"t14", 40, 17}, {"t16", 40, 15}, {"t18", 32, 13}, {"t20", 32, 12},
    {"ct4x7", 80, 34}, {"ct6x10", 53, 24}, {"ct8x14", 40, 17}, {"v8", 40, 30}, {"v16", 40, 15},
};
#define NFONTS (int)(sizeof FONTS / sizeof FONTS[0])

static const font_t *font_find(const char *name)
{
    for (int i = 0; i < NFONTS; i++)
        if (!strcmp(FONTS[i].name, name)) return &FONTS[i];
    return &FONTS[0];
}

static volatile sig_atomic_t g_stop;
static void on_signal(int s) { (void)s; g_stop = 1; }

static uint64_t now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000u + ts.tv_nsec / 1000000u;
}

/* ------------------------------------------------------------- helpers */

static void conf_get(const char *key, char *out, size_t n, const char *def)
{
    snprintf(out, n, "%s", def);
    FILE *f = fopen(CONF_PATH, "r");
    if (!f) return;
    char line[128];
    size_t kl = strlen(key);
    while (fgets(line, sizeof line, f)) {
        if (strncmp(line, key, kl) || line[kl] != '=') continue;
        line[strcspn(line, "\r\n")] = 0;
        snprintf(out, n, "%s", line + kl + 1);
    }
    fclose(f);
}

static int find_fb(const char *needle, char *out, size_t n)
{
    FILE *f = fopen("/proc/fb", "r");
    if (!f) return -1;
    char line[128];
    int num = -1;
    while (fgets(line, sizeof line, f))
        if (strcasestr(line, needle) && sscanf(line, "%d", &num) == 1) break; else num = -1;
    fclose(f);
    if (num < 0) return -1;
    snprintf(out, n, "/dev/fb%d", num);
    return 0;
}

static pid_t spawn(char *const argv[], int wait_for)
{
    pid_t pid = fork();
    if (pid == 0) {
        int dn = open("/dev/null", O_RDWR);
        if (dn >= 0) { dup2(dn, 0); dup2(dn, 1); dup2(dn, 2); }
        execvp(argv[0], argv);
        _exit(127);
    }
    if (wait_for && pid > 0) {
        int st;
        waitpid(pid, &st, 0);
        return WIFEXITED(st) ? WEXITSTATUS(st) : -1;
    }
    return pid;
}


static void builtin_light(int on)
{
    char *argv[] = {SEND, "builtin", on ? "on" : "off", NULL};
    spawn(argv, 1);
}

/* Ask the service for the EXT console. Returns its tty number, or 0. */
static int bigterm_on(void)
{
    char pidbuf[16];
    snprintf(pidbuf, sizeof pidbuf, "%d", (int)getpid());
    int p[2];
    if (pipe(p) != 0) return 0;
    pid_t pid = fork();
    if (pid == 0) {
        dup2(p[1], 1);
        close(p[0]); close(p[1]);
        execl(SEND, SEND, "bigterm", "on", pidbuf, (char *)NULL);
        _exit(127);
    }
    close(p[1]);
    char out[64] = "";
    ssize_t r = read(p[0], out, sizeof out - 1);
    if (r > 0) out[r] = 0;
    close(p[0]);
    int st = 0;
    waitpid(pid, &st, 0);
    if (!WIFEXITED(st) || WEXITSTATUS(st) != 0) return 0;
    return atoi(out);
}

static void bigterm_off(void)
{
    char *argv[] = {SEND, "bigterm", "off", NULL};
    spawn(argv, 1);
}


/* ------------------------------------------------------------ keyboard */

static int open_keyboard(void)
{
    const char *stable = "/dev/input/by-path/platform-3f804000.i2c-event";
    int fd = open(stable, O_RDONLY | O_NONBLOCK);
    if (fd >= 0) return fd;
    DIR *d = opendir("/dev/input");
    if (!d) return -1;
    struct dirent *e;
    while ((e = readdir(d))) {
        if (strncmp(e->d_name, "event", 5)) continue;
        char p[300];
        snprintf(p, sizeof p, "/dev/input/%s", e->d_name);
        fd = open(p, O_RDONLY | O_NONBLOCK);
        if (fd < 0) continue;
        unsigned long ev[(EV_MAX + 63) / 64] = {0}, keys[(KEY_MAX + 63) / 64] = {0};
        if (ioctl(fd, EVIOCGBIT(0, sizeof ev), ev) >= 0 && (ev[0] & (1UL << EV_KEY)) &&
            !(ev[0] & (1UL << EV_REL)) &&
            ioctl(fd, EVIOCGBIT(EV_KEY, sizeof keys), keys) >= 0 &&
            (keys[KEY_ENTER / 64] & (1UL << (KEY_ENTER % 64)))) {
            closedir(d);
            return fd;
        }
        close(fd);
    }
    closedir(d);
    return -1;
}

/* The Cardputer keyboard sends its own codes for symbols (e.g. code 39 is
 * '#', not ';'). Same table the launcher uses; the device keymap file
 * overrides it when present. */
static char g_sym[256];

static const struct { const char *name; char ch; } SYMNAMES[] = {
    {"exclam", '!'}, {"at", '@'}, {"numbersign", '#'}, {"dollar", '$'}, {"percent", '%'},
    {"asciicircum", '^'}, {"ampersand", '&'}, {"asterisk", '*'}, {"parenleft", '('},
    {"parenright", ')'}, {"asciitilde", '~'}, {"grave", '`'}, {"underscore", '_'},
    {"minus", '-'}, {"plus", '+'}, {"equal", '='}, {"bracketleft", '['},
    {"bracketright", ']'}, {"braceleft", '{'}, {"braceright", '}'}, {"semicolon", ';'},
    {"colon", ':'}, {"apostrophe", '\''}, {"quotedbl", '"'}, {"less", '<'},
    {"greater", '>'}, {"backslash", '\\'}, {"bar", '|'}, {"comma", ','},
    {"period", '.'}, {"slash", '/'}, {"question", '?'}, {"space", ' '},
};

static void load_keymap(void)
{
    static const struct { int code; char ch; } DEF[] = {
        {26, '!'}, {27, '@'}, {39, '#'}, {40, '$'}, {41, '%'}, {43, '^'}, {51, '&'},
        {52, '*'}, {53, '('}, {94, ')'}, {55, '~'}, {69, '`'}, {70, '_'}, {71, '-'},
        {72, '+'}, {73, '='}, {74, '['}, {75, ']'}, {76, '{'}, {77, '}'}, {79, ';'},
        {80, ':'}, {81, '\''}, {82, '"'}, {83, '<'}, {85, '>'}, {86, '\\'}, {89, '|'},
        {90, ','}, {91, '.'}, {92, '/'}, {93, '?'},
    };
    FILE *f = fopen(KEYMAP, "r");
    if (!f) {
        for (unsigned i = 0; i < sizeof DEF / sizeof DEF[0]; i++) g_sym[DEF[i].code] = DEF[i].ch;
        return;
    }
    char line[256], name[64];
    unsigned code;
    while (fgets(line, sizeof line, f)) {
        char *h = strchr(line, '#');
        if (h) *h = 0;
        if (sscanf(line, " keycode %u = %63s", &code, name) != 2 || code > 255) continue;
        for (unsigned i = 0; i < sizeof SYMNAMES / sizeof SYMNAMES[0]; i++)
            if (!strcmp(SYMNAMES[i].name, name)) g_sym[code] = SYMNAMES[i].ch;
    }
    fclose(f);
}

/* US layout for the standard codes (letters, digits, space...). */
static char us_char(int code, int shift)
{
    static const char *row1 = "1234567890", *row1s = "!@#$%^&*()";
    if (code >= KEY_1 && code <= KEY_0) return shift ? row1s[code - KEY_1] : row1[code - KEY_1];
    static const struct { int code; char c; } L[] = {
        {KEY_Q, 'q'}, {KEY_W, 'w'}, {KEY_E, 'e'}, {KEY_R, 'r'}, {KEY_T, 't'}, {KEY_Y, 'y'},
        {KEY_U, 'u'}, {KEY_I, 'i'}, {KEY_O, 'o'}, {KEY_P, 'p'}, {KEY_A, 'a'}, {KEY_S, 's'},
        {KEY_D, 'd'}, {KEY_F, 'f'}, {KEY_G, 'g'}, {KEY_H, 'h'}, {KEY_J, 'j'}, {KEY_K, 'k'},
        {KEY_L, 'l'}, {KEY_Z, 'z'}, {KEY_X, 'x'}, {KEY_C, 'c'}, {KEY_V, 'v'}, {KEY_B, 'b'},
        {KEY_N, 'n'}, {KEY_M, 'm'},
    };
    for (unsigned i = 0; i < sizeof L / sizeof L[0]; i++)
        if (L[i].code == code) return shift ? L[i].c - 32 : L[i].c;
    if (code == KEY_SPACE) return ' ';
    return 0;
}

static const char *fkey(int n)   /* xterm F1..F10 */
{
    static const char *F[] = {"\033OP", "\033OQ", "\033OR", "\033OS", "\033[15~",
                              "\033[17~", "\033[18~", "\033[19~", "\033[20~", "\033[21~"};
    return (n >= 1 && n <= 10) ? F[n - 1] : NULL;
}

/* ------------------------------------------------------- status screen */

typedef struct { int fd; uint8_t *mem; int w, h, bpp, stride; size_t len; } fb_t;

static int open_fb(fb_t *fb, const char *path)
{
    memset(fb, 0, sizeof *fb);
    fb->fd = open(path, O_RDWR);
    if (fb->fd < 0) return -1;
    struct fb_var_screeninfo v;
    struct fb_fix_screeninfo x;
    if (ioctl(fb->fd, FBIOGET_VSCREENINFO, &v) || ioctl(fb->fd, FBIOGET_FSCREENINFO, &x)) return -1;
    fb->w = v.xres; fb->h = v.yres; fb->bpp = v.bits_per_pixel;
    fb->stride = x.line_length; fb->len = x.smem_len;
    if (fb->bpp != 16 && fb->bpp != 32) return -1;
    fb->mem = mmap(NULL, fb->len, PROT_READ | PROT_WRITE, MAP_SHARED, fb->fd, 0);
    return fb->mem == MAP_FAILED ? -1 : 0;
}

static void put_row(fb_t *fb, int y, const uint16_t *px)
{
    uint8_t *p = fb->mem + (size_t)y * fb->stride;
    if (fb->bpp == 16) { memcpy(p, px, fb->w * 2); return; }
    for (int x = 0; x < fb->w; x++, p += 4) {
        uint16_t c = px[x];
        p[0] = (c & 0x1F) << 3; p[1] = ((c >> 5) & 0x3F) << 2; p[2] = (c >> 11) << 3; p[3] = 0xFF;
    }
}


static void render_status(canvas_t *c, int hold_pc, int info_tick)
{
    static char bat[32], ip[48], ram[32], cpu[32];
    if (info_tick || !bat[0]) {
        battery_text(bat, sizeof bat); ip_text(ip, sizeof ip);
        ram_text(ram, sizeof ram); cpu_text(cpu, sizeof cpu);
    }
    const uint16_t BG = rgb(0x0D, 0x11, 0x17), FG = rgb(0xF0, 0xF6, 0xFC);
    const uint16_t DIMC = rgb(0x6E, 0x76, 0x81), ACC = rgb(0x39, 0xC5, 0xCF), LINE = rgb(0x30, 0x36, 0x3D);
    for (int i = 0; i < c->w * c->h; i++) c->px[i] = BG;

    char hm[12], ampm[4], date[24], clk[4];
    time_t t = time(NULL);
    struct tm tm;
    localtime_r(&t, &tm);
    conf_get("CLOCK", clk, sizeof clk, "24");           /* read live: the app changes it */
    clock_text(hm, sizeof hm, ampm, sizeof ampm, atoi(clk) == 12);
    strftime(date, sizeof date, "%a %d %b", &tm);

    draw_small(c, 10, 6, "BigTermCLI", ACC);
    draw_small(c, 10 + 11 * DM_SMALL_W, 6, "on EXT display", DIMC);
    for (int x = 0; x < c->w; x++) c->px[26 * c->w + x] = LINE;

    draw_clock(c, 10, 36, hm, ampm, FG);
    draw_small(c, 12, 82, date, DIMC);

    const char *lab[4] = {"BAT", "IP", "RAM", "CPU"};
    const char *val[4] = {bat, ip, ram, cpu};
    int x0 = c->w - 8 - 18 * DM_SMALL_W;
    for (int i = 0; i < 4; i++) {
        draw_small(c, x0, 36 + i * DM_SMALL_H, lab[i], i == 0 ? ACC : DIMC);
        draw_small(c, x0 + 5 * DM_SMALL_W, 36 + i * DM_SMALL_H, val[i], FG);
    }
    for (int x = 0; x < c->w; x++) c->px[(c->h - 26) * c->w + x] = LINE;
    draw_small(c, 10, c->h - 20, "Esc menu   fn+H keys   hold Esc quit", DIMC);
    if (hold_pc >= 0) draw_hold_toast(c, c->h - 2, "Hold to exit", hold_pc);   /* as Gh0st OS */
}

/* ------------------------------------------------------ the EXT console */

/* What passes from tmux to the console:
 *  - tmux shows the cursor with the console's "normal" shape (ESC [ ? 0 c):
 *    the chosen shape goes in instead, or none in scroll mode and find,
 *    where the view moves and the cursor stays (off screen, as in Gh0st).
 *  - tmux reports the mode in the window title (ESC ] 0 ; dm:MODE BEL); it
 *    is read here and not passed on (the console would print it).
 * A sequence split across reads is held back until the rest comes. */
static char g_cur_seq[8] = "\033[?6c";
static int g_hide_cursor;
static char g_out_hold[256];
static size_t g_out_held;
static int g_con_fd = -1;

static const char *cursor_seq(void) { return g_hide_cursor ? "\033[?1c" : g_cur_seq; }

static void title_seen(const char *t, size_t n)
{
    int hide = (n == 9 && !memcmp(t, "dm:scroll", 9)) || (n == 7 && !memcmp(t, "dm:find", 7));
    if (hide == g_hide_cursor) return;
    g_hide_cursor = hide;
    const char *s = cursor_seq();
    if (g_con_fd >= 0 && write(g_con_fd, s, strlen(s)) < 0) {}
}

static void console_write(int fd, const char *buf, size_t n)
{
    static const char PAT[] = "\033[?0c";
    const size_t PL = sizeof PAT - 1;
    char out[8192 + 64];
    size_t o = 0;
    char all[8192 + 256];
    size_t m = 0;
    g_con_fd = fd;
    memcpy(all, g_out_hold, g_out_held); m = g_out_held; g_out_held = 0;
    if (n > sizeof all - m) n = sizeof all - m;
    memcpy(all + m, buf, n); m += n;
    for (size_t i = 0; i < m;) {
        if (all[i] == '\033') {
            /* the title: ESC ] 0 ; ... BEL (or ESC \) */
            if (i + 1 < m && all[i + 1] == ']') {
                if (i + 3 >= m) { memcpy(g_out_hold, all + i, m - i); g_out_held = m - i; break; }
                if ((all[i + 2] == '0' || all[i + 2] == '2') && all[i + 3] == ';') {
                    size_t e = i + 4;
                    while (e < m && all[e] != '\007' && !(all[e] == '\033' && e + 1 < m && all[e + 1] == '\\')) e++;
                    if (e >= m || (all[e] == '\033' && e + 1 >= m)) {      /* not all here yet */
                        if (m - i <= sizeof g_out_hold) { memcpy(g_out_hold, all + i, m - i); g_out_held = m - i; }
                        break;
                    }
                    title_seen(all + i + 4, e - (i + 4));
                    i = e + (all[e] == '\007' ? 1 : 2);
                    continue;
                }
            }
            size_t k = 0;
            while (k < PL && i + k < m && all[i + k] == PAT[k]) k++;
            if (k == PL) {
                const char *s = cursor_seq();
                size_t sl = strlen(s);
                memcpy(out + o, s, sl); o += sl; i += PL;
                continue;
            }
            if (i + k == m) {                      /* maybe the start of it: wait */
                memcpy(g_out_hold, all + i, k); g_out_held = k;
                break;
            }
        }
        out[o++] = all[i++];
        if (o >= 8192) { if (write(fd, out, o) < 0) {} o = 0; }
    }
    if (o && write(fd, out, o) < 0) {}
}

static void set_cursor_shape(const char *name)
{
    const char *n = !strcmp(name, "underline") ? "2" : !strcmp(name, "half") ? "4" : "6";
    snprintf(g_cur_seq, sizeof g_cur_seq, "\033[?%sc", n);
}

/* The "hold Esc" bar on the console's bottom row, over tmux's screen */
static void draw_hold_bar(int fd, int cols, int rows, int pc)
{
    const char *label = " Hold Esc to quit ";
    int bw = cols - 18 - 4;
    if (bw > 20) bw = 20;
    if (bw < 4) bw = 4;
    char buf[512];
    int n = snprintf(buf, sizeof buf, "\0337\033[%d;1H\033[0;30;46m%s", rows, label);
    int fill = bw * pc / 100;
    for (int i = 0; i < bw && n < (int)sizeof buf - 16; i++)
        n += snprintf(buf + n, sizeof buf - n, "%s", i < fill ? "\xE2\x96\x88" : "\xE2\x96\x91");
    n += snprintf(buf + n, sizeof buf - n, " \033[K\033[0m\0338");
    if (write(fd, buf, n) < 0) {}
}

static void tmux_run(char *const argv[]) { spawn(argv, 1); }

/* The EXT display's framebuffer, for the hold toast and screenshots */
static fb_t g_ext;
static int g_ext_ok;

static void ext_toast(int pc)
{
    canvas_t c = {(uint16_t *)g_ext.mem, g_ext.stride / 2, g_ext.h};
    draw_hold_toast(&c, g_ext.h - 2, "Hold to exit", pc);
}

/* ---- Fn+J: the EXT display to ~/Pictures/Screenshots (PNG, as Gh0st OS) */
static uint32_t crc_tab[256];
static uint32_t crc(uint32_t c, const uint8_t *b, size_t n)
{
    if (!crc_tab[1])
        for (uint32_t i = 0; i < 256; i++) {
            uint32_t v = i;
            for (int k = 0; k < 8; k++) v = v & 1 ? 0xEDB88320u ^ (v >> 1) : v >> 1;
            crc_tab[i] = v;
        }
    c ^= 0xFFFFFFFFu;
    while (n--) c = crc_tab[(c ^ *b++) & 0xFF] ^ (c >> 8);
    return c ^ 0xFFFFFFFFu;
}

static void put32(uint8_t *p, uint32_t v) { p[0] = v >> 24; p[1] = v >> 16; p[2] = v >> 8; p[3] = v; }

static void chunk(FILE *f, const char *type, const uint8_t *data, uint32_t n)
{
    uint8_t h[8];
    put32(h, n);
    memcpy(h + 4, type, 4);
    fwrite(h, 1, 8, f);
    if (n) fwrite(data, 1, n, f);
    uint32_t c = crc(crc(0, (const uint8_t *)type, 4), data, n);
    put32(h, c);
    fwrite(h, 1, 4, f);
}

/* An uncompressed PNG (zlib stored blocks): small code, a 230 KB file */
static int save_png(const char *path, const fb_t *fb)
{
    int w = fb->w, h = fb->h;
    size_t raw_n = (size_t)h * (1 + w * 3);
    uint8_t *raw = malloc(raw_n);
    if (!raw) return -1;
    uint8_t *r = raw;
    for (int y = 0; y < h; y++) {
        *r++ = 0;                                          /* filter: none */
        const uint8_t *row = fb->mem + (size_t)y * fb->stride;
        for (int x = 0; x < w; x++) {
            if (fb->bpp == 16) {
                uint16_t v = ((const uint16_t *)row)[x];
                int R = v >> 11, G = (v >> 5) & 0x3F, B = v & 0x1F;
                *r++ = R << 3 | R >> 2; *r++ = G << 2 | G >> 4; *r++ = B << 3 | B >> 2;
            } else {
                *r++ = row[x * 4 + 2]; *r++ = row[x * 4 + 1]; *r++ = row[x * 4];
            }
        }
    }
    size_t blocks = (raw_n + 65534) / 65535;
    size_t z_n = 2 + raw_n + blocks * 5 + 4;
    uint8_t *z = malloc(z_n), *q = z;
    if (!z) { free(raw); return -1; }
    *q++ = 0x78; *q++ = 0x01;
    uint32_t a = 1, b = 0;
    for (size_t i = 0; i < raw_n; i++) { a = (a + raw[i]) % 65521; b = (b + a) % 65521; }
    for (size_t off = 0; off < raw_n; off += 65535) {
        size_t n = raw_n - off < 65535 ? raw_n - off : 65535;
        *q++ = off + n >= raw_n;
        *q++ = n & 0xFF; *q++ = n >> 8; *q++ = ~n & 0xFF; *q++ = (~n >> 8) & 0xFF;
        memcpy(q, raw + off, n); q += n;
    }
    put32(q, b << 16 | a); q += 4;
    FILE *f = fopen(path, "wb");
    int rc = -1;
    if (f) {
        static const uint8_t SIG[8] = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n'};
        uint8_t ihdr[13] = {0};
        put32(ihdr, w); put32(ihdr + 4, h);
        ihdr[8] = 8; ihdr[9] = 2;                          /* 8-bit RGB */
        fwrite(SIG, 1, 8, f);
        chunk(f, "IHDR", ihdr, 13);
        chunk(f, "IDAT", z, (uint32_t)(q - z));
        chunk(f, "IEND", NULL, 0);
        rc = fclose(f) == 0 ? 0 : -1;
    }
    free(raw); free(z);
    return rc;
}

static void screenshot(void)
{
    if (!g_ext_ok) return;
    const char *home = getenv("HOME");
    char dir[256], path[320], msg[360];
    snprintf(dir, sizeof dir, "%s/Pictures", home ? home : "/tmp");
    mkdir(dir, 0755);
    snprintf(dir, sizeof dir, "%s/Pictures/Screenshots", home ? home : "/tmp");
    mkdir(dir, 0755);
    snprintf(path, sizeof path, "%s/displaymod-%ld.png", dir, (long)time(NULL));
    if (save_png(path, &g_ext) == 0) snprintf(msg, sizeof msg, "Screenshot: %s", path);
    else snprintf(msg, sizeof msg, "Screenshot failed");
    char *argv[] = {"tmux", "-L", "displaymod", "display-message", msg, NULL};
    tmux_run(argv);
}

/* The console's size from its font and the EXT display, set if the kernel's
 * idea of it is behind (a smaller font must give tmux more rows and columns) */
static void fit_console(int con)
{
    if (!g_ext_ok) return;
    struct console_font_op op = {.op = KD_FONT_OP_GET, .charcount = 512};
    if (ioctl(con, KDFONTOP, &op) != 0 || !op.width || !op.height) return;
    struct winsize cur, want = {.ws_row = g_ext.h / op.height, .ws_col = g_ext.w / op.width};
    if (ioctl(con, TIOCGWINSZ, &cur) == 0 && (cur.ws_row != want.ws_row || cur.ws_col != want.ws_col))
        ioctl(con, TIOCSWINSZ, &want);
}

/* ----------------------------------------------------------------- main */

int main(void)
{
    char dim[8], boff[8], val[16];
    conf_get("DIM_BUILTIN", dim, sizeof dim, "1");
    conf_get("BUILTIN_OFF", boff, sizeof boff, "0");
    load_keymap();

    signal(SIGTERM, on_signal);
    signal(SIGINT, on_signal);
    signal(SIGHUP, on_signal);
    signal(SIGPIPE, SIG_IGN);

    /* Built-in screen */
    char fb0path[32] = "/dev/fb0", big[32];
    find_fb("st7789", fb0path, sizeof fb0path);
    fb_t fb0;
    int have_fb0 = open_fb(&fb0, fb0path) == 0;
    uint16_t *cur = NULL, *prev = NULL;
    canvas_t cv = {0};
    if (have_fb0) {
        cur = calloc((size_t)fb0.w * fb0.h, 2);
        prev = calloc((size_t)fb0.w * fb0.h, 2);
        cv = (canvas_t){cur, fb0.w, fb0.h};
    }

    int panel = find_fb("ili9341", big, sizeof big) == 0;
    const char *once = getenv("DM_STATUS_ONCE");      /* test hook: render to a raw file */
    if (once) {
        static uint16_t px[320 * 170];
        canvas_t tc = {px, 320, 170};
        const char *h = getenv("DM_HOLD_PC");
        render_status(&tc, h ? atoi(h) : -1, 1);
        FILE *o = fopen(once, "wb");
        if (o) { fwrite(px, 2, 320 * 170, o); fclose(o); }
        return 0;
    }
    if (!panel) {
        if (have_fb0) {
            for (int i = 0; i < fb0.w * fb0.h; i++) cur[i] = rgb(0x0D, 0x11, 0x17);
            draw_small(&cv, 10, 60, "BigTermCLI needs the EXT display.", rgb(0xF0, 0xF6, 0xFC));
            draw_small(&cv, 10, 80, "Open DisplayMOD to check it.", rgb(0x6E, 0x76, 0x81));
            for (int y = 0; y < fb0.h; y++) put_row(&fb0, y, cur + y * fb0.w);
        }
        sleep(3);
        return 1;
    }

    /* Keyboard: take it for this app only */
    int kfd = open_keyboard();
    if (kfd < 0) { fprintf(stderr, "displaymod-term: no keyboard\n"); return 1; }
    ioctl(kfd, EVIOCGRAB, 1);

    /* The EXT display's console, from the service */
    int ext_tty = bigterm_on();
    int con = -1;
    if (ext_tty) {
        char dev[32];
        snprintf(dev, sizeof dev, "/dev/tty%d", ext_tty);
        con = open(dev, O_RDWR | O_NOCTTY);
    }
    if (con < 0) {
        if (ext_tty) bigterm_off();
        if (have_fb0) {
            for (int i = 0; i < fb0.w * fb0.h; i++) cur[i] = rgb(0x0D, 0x11, 0x17);
            draw_small(&cv, 10, 60, "The EXT display is not running.", rgb(0xF0, 0xF6, 0xFC));
            draw_small(&cv, 10, 80, "Open DisplayMOD to check it.", rgb(0x6E, 0x76, 0x81));
            for (int y = 0; y < fb0.h; y++) put_row(&fb0, y, cur + y * fb0.w);
        }
        ioctl(kfd, EVIOCGRAB, 0);
        sleep(3);
        return 1;
    }
    /* Raw output (tmux draws with exact sequences), UTF-8, the CLI app's colors */
    struct termios con_saved, raw;
    int have_saved = tcgetattr(con, &con_saved) == 0;
    if (have_saved) { raw = con_saved; cfmakeraw(&raw); tcsetattr(con, TCSANOW, &raw); }
    {
        static const char *PAL[16] = {"0D1117", "FF5F56", "27C93F", "FFBD2E", "2F81F7", "BC8CFF", "39C5CF", "F0F6FC",
                                      "6E7681", "FFA198", "56D364", "E3B341", "79C0FF", "D2A8FF", "56D4DD", "FFFFFF"};
        char init[256];
        int n = snprintf(init, sizeof init, "\033%%G");
        for (int i = 0; i < 16; i++) n += snprintf(init + n, sizeof init - n, "\033]P%x%s", i, PAL[i]);
        n += snprintf(init + n, sizeof init - n, "\033[0m\033[H\033[2J");
        if (write(con, init, n) < 0) {}
    }
    conf_get("CURSOR", val, sizeof val, "block");
    set_cursor_shape(val);
    conf_get("ALT_ESC", val, sizeof val, "1");
    int alt_esc = strcmp(val, "0") != 0;
    g_ext_ok = open_fb(&g_ext, big) == 0;
    fit_console(con);

    /* The tmux client, at the console's size */
    char font[8];
    conf_get("FONT", font, sizeof font, "t12");
    const font_t *fo = font_find(font);
    struct winsize ws = {.ws_row = fo->rows, .ws_col = fo->cols};
    struct winsize cws;
    if (ioctl(con, TIOCGWINSZ, &cws) == 0 && cws.ws_row && cws.ws_col) ws = cws;
    char pidbuf[16];
    snprintf(pidbuf, sizeof pidbuf, "%d", (int)getpid());
    int pty;
    pid_t child = forkpty(&pty, NULL, NULL, &ws);
    if (child < 0) { perror("forkpty"); return 1; }
    if (child == 0) {
        setenv("TERM", "linux", 1);
        execlp("tmux", "tmux", "-u", "-T", "title", "-L", "displaymod", "-f", TMUX_CONF,
               "new-session", "-A", "-s", "dm", "/usr/lib/displaymod/bigterm-shell",
               ";", "set", "-g", "@dm_term_pid", pidbuf,
               ";", "run-shell", "-b", TMUX_SET, (char *)NULL);
        _exit(127);
    }
    fcntl(pty, F_SETFL, O_NONBLOCK);
    char client[64] = "";
    if (ptsname_r(pty, client, sizeof client) != 0) client[0] = 0;

    /* "Built-in off while mirroring" does not apply here: the built-in
     * follows DIM_BUILTIN only. The mirror stops forcing it off once the
     * flag above exists, and forces it off again after we leave. */
    int dimmed = 0, lightctl = strcmp(boff, "1") != 0;
    long lvl = 0;
    uint64_t relight_at = 0;
    if (!strcmp(dim, "1")) {
        dimmed = 1;
        if (lightctl) builtin_light(0);
        else { FILE *b = fopen("/sys/class/backlight/backlight/brightness", "w"); if (b) { fputs("0", b); fclose(b); } }
    } else if (!lightctl) {
        FILE *f = fopen("/run/displaymod/builtin-level", "r");
        if (f) { if (fscanf(f, "%ld", &lvl) != 1) lvl = 0; fclose(f); }
        if (lvl <= 0) read_int("/sys/class/backlight/backlight/max_brightness", &lvl);
        FILE *b = fopen("/sys/class/backlight/backlight/brightness", "w");
        if (b) { fprintf(b, "%ld", lvl); fclose(b); }
        relight_at = now_ms() + 700;   /* once more, after the mirror has seen the flag */
    }

    int shift = 0, ctrl = 0, alt = 0, fn = 0;
    uint64_t esc_down = 0, last_draw = 0, last_info = 0, last_conf = 0;
    int hold_drawn = 0;
    /* Holding a key repeats it with the launcher's timing: after 500 ms, every 50 ms.
     * The keyboard driver sends no repeats, so they are made here. */
    int rep_code = 0;
    uint64_t rep_next = 0;
    int force = 1, quit = 0;

    while (!g_stop && !quit) {
        struct pollfd pf[2] = {{kfd, POLLIN, 0}, {pty, POLLIN, 0}};
        poll(pf, 2, esc_down ? 40 : rep_code ? 20 : 500);
        uint64_t t = now_ms();

        if (relight_at && t >= relight_at) {
            long cur_bl = 0;
            relight_at = 0;
            if (read_int("/sys/class/backlight/backlight/brightness", &cur_bl) == 0 && cur_bl == 0) {
                FILE *b = fopen("/sys/class/backlight/backlight/brightness", "w");
                if (b) { fprintf(b, "%ld", lvl); fclose(b); }
                force = 1;
            }
        }

        /* The tmux client's screen goes to the EXT console */
        char obuf[8192];
        ssize_t r;
        while ((r = read(pty, obuf, sizeof obuf)) > 0) console_write(con, obuf, r);
        if (r == 0 || (r < 0 && errno == EIO)) break;
        int st;
        pid_t w;
        while ((w = waitpid(-1, &st, WNOHANG)) > 0)
            if (w == child) g_stop = 1;

        /* Settings the menu changes; a new font changes the console's size */
        if (t - last_conf >= 1000) {
            last_conf = t;
            conf_get("CURSOR", val, sizeof val, "block");
            set_cursor_shape(val);
            conf_get("ALT_ESC", val, sizeof val, "1");
            alt_esc = strcmp(val, "0") != 0;
            fit_console(con);
        }
        if (ioctl(con, TIOCGWINSZ, &cws) == 0 && cws.ws_row && cws.ws_col &&
            (cws.ws_row != ws.ws_row || cws.ws_col != ws.ws_col)) {
            ws = cws;
            ioctl(pty, TIOCSWINSZ, &ws);
            /* once tmux has seen the new size: fit the windows to it (or keep magnify's) */
            char *argv[] = {"sh", "-c", "sleep 0.3; exec " TMUX_SET, NULL};
            spawn(argv, 0);
        }

        struct input_event ev;
        for (;;) {
            if (read(kfd, &ev, sizeof ev) == (ssize_t)sizeof ev) {
                if (ev.type != EV_KEY || ev.value == 2) continue;   /* repeats are made below */
                switch (ev.code) {
                case KEY_LEFTSHIFT: case KEY_RIGHTSHIFT: case KEY_LEFTCTRL: case KEY_RIGHTCTRL:
                case KEY_LEFTALT: case KEY_RIGHTALT: case KEY_FN: case KEY_DVD: case KEY_ESC: break;
                default:
                    if (ev.value) { rep_code = ev.code; rep_next = t + 500; }
                    else if (ev.code == rep_code) rep_code = 0;
                }
            } else if (rep_code && t >= rep_next) {
                ev.type = EV_KEY;                 /* the held key again */
                ev.code = rep_code;
                ev.value = 2;
                rep_next = t + 50;
            } else break;
            int down = ev.value != 0, code = ev.code;
            switch (code) {
            case KEY_LEFTSHIFT: case KEY_RIGHTSHIFT: shift = down; continue;
            case KEY_LEFTCTRL: case KEY_RIGHTCTRL: ctrl = down; continue;
            case KEY_LEFTALT: case KEY_RIGHTALT: alt = down; continue;
            case KEY_FN: case KEY_DVD: fn = down; continue;
            }

            /* Esc: a tap opens the menu (tmux binds Esc), held it quits,
             * Fn+Esc is Esc for the program */
            if (code == KEY_ESC) {
                if (ev.value == 1) {
                    if (fn) { if (write(pty, "\033[9900~", 7) < 0) {} }
                    else esc_down = t;
                } else if (ev.value == 0 && esc_down) {
                    esc_down = 0;
                    if (write(pty, "\033", 1) < 0) {}
                }
                continue;
            }
            if (!down) continue;

            const char *seq = NULL;
            char buf[4] = {0};
            int sb_mods = shift || (ctrl && alt);           /* scrollback, as in the CLI app */
            if (sb_mods && ((fn && code == KEY_L) || code == KEY_PAGEUP)) seq = "\033[9906~";
            else if (sb_mods && ((fn && code == KEY_M) || code == KEY_PAGEDOWN)) seq = "\033[9907~";
            /* Fn+Shift+F/X/Z/C (the driver may already make them arrows):
             * scroll up / down, pan left / right */
            else if (shift && (code == KEY_UP || (fn && code == KEY_F))) seq = "\033[9909~";
            else if (shift && (code == KEY_DOWN || (fn && code == KEY_X))) seq = "\033[9910~";
            else if (shift && (code == KEY_LEFT || (fn && code == KEY_Z))) seq = "\033[9911~";
            else if (shift && (code == KEY_RIGHT || (fn && code == KEY_C))) seq = "\033[9912~";
            else if (code == KEY_F6 || (fn && code == KEY_6)) seq = ev.value == 1 ? "\033[9908~" : NULL;
            else if (code == KEY_HELP) seq = ev.value == 1 ? "\033[9905~" : NULL;
            else if (code == KEY_SYSRQ || code == KEY_PRINT || (fn && code == KEY_J)) {
                if (ev.value == 1) screenshot();
                continue;
            }
            else if (fn) {
                switch (code) {
                case KEY_F: seq = "\033[A"; break;
                case KEY_X: seq = "\033[B"; break;
                case KEY_C: seq = "\033[C"; break;
                case KEY_Z: seq = "\033[D"; break;
                case KEY_K: seq = "\033[H"; break;
                case KEY_N: seq = "\033[F"; break;
                case KEY_L: seq = "\033[5~"; break;   /* page up / down */
                case KEY_M: seq = "\033[6~"; break;
                case KEY_BACKSPACE: seq = "\033[3~"; break;
                case KEY_SPACE: seq = ev.value == 1 ? "\033[9901~" : NULL; break;   /* scroll mode */
                case KEY_V: seq = ev.value == 1 ? "\033[9902~" : NULL; break;       /* select mode */
                case KEY_R: seq = "\033[9903~"; break;                              /* smaller text */
                case KEY_T: seq = "\033[9904~"; break;                              /* larger text */
                case KEY_H: seq = ev.value == 1 ? "\033[9905~" : NULL; break;       /* keys */
                default:
                    if (code >= KEY_1 && code <= KEY_0) seq = fkey(code - KEY_1 + 1);
                }
            }
            if (!seq) {
                switch (code) {
                case KEY_UP: seq = "\033[A"; break;
                case KEY_DOWN: seq = "\033[B"; break;
                case KEY_RIGHT: seq = "\033[C"; break;
                case KEY_LEFT: seq = "\033[D"; break;
                case KEY_HOME: seq = "\033[H"; break;
                case KEY_END: seq = "\033[F"; break;
                case KEY_PAGEUP: seq = "\033[5~"; break;
                case KEY_PAGEDOWN: seq = "\033[6~"; break;
                case KEY_DELETE: seq = "\033[3~"; break;
                case KEY_ENTER: case KEY_KPENTER: seq = ev.value == 1 ? "\r" : NULL; break;
                case KEY_BACKSPACE: seq = "\177"; break;
                case KEY_TAB: seq = "\t"; break;
                default:
                    if (code >= KEY_F1 && code <= KEY_F10) { seq = fkey(code - KEY_F1 + 1); break; }
                    {
                        char ch = (code < 256 && g_sym[code]) ? g_sym[code] : us_char(code, shift);
                        if (!ch) break;
                        if (ctrl && ch >= '@' && ch <= '~') ch &= 0x1F;
                        int n = 0;
                        if (alt && alt_esc) buf[n++] = '\033';
                        buf[n++] = ch;
                        seq = buf;
                    }
                }
            }
            if (seq && write(pty, seq, strlen(seq)) < 0) {}
        }

        /* Hold Esc to quit: a bar fills on both screens */
        int hold_pc = -1;
        if (esc_down) {
            uint64_t held = t - esc_down;
            if (held >= HOLD_MS) { quit = 1; break; }
            if (held >= 120) {                       /* not for a quick tap */
                hold_pc = (int)(held * 100 / HOLD_MS);
                if (g_ext_ok && g_ext.bpp == 16) ext_toast(hold_pc);
                else draw_hold_bar(con, ws.ws_col, ws.ws_row, hold_pc);
                hold_drawn = 1;
                force = 1;
            }
        } else if (hold_drawn) {                     /* let go early: tmux redraws */
            hold_drawn = 0;
            force = 1;
            if (client[0]) {
                char *argv[] = {"tmux", "-L", "displaymod", "refresh-client", "-t", client, NULL};
                tmux_run(argv);
            }
        }

        /* built-in status page, redrawn only when something changed */
        if (have_fb0 && !dimmed && (force || t - last_draw >= 1000)) {
            last_draw = t;
            int info = t - last_info >= 5000;
            if (info) last_info = t;
            render_status(&cv, hold_pc, info);
            for (int y = 0; y < fb0.h; y++) {
                const uint16_t *a = cur + y * fb0.w, *b = prev + y * fb0.w;
                if (force || memcmp(a, b, fb0.w * 2)) put_row(&fb0, y, a);
            }
            memcpy(prev, cur, (size_t)fb0.w * fb0.h * 2);
            force = 0;
        }
    }

    /* Leave: detach (the session keeps running), give the screens back */
    kill(child, SIGTERM);
    waitpid(child, NULL, 0);
    {
        static const char BYE[] = "\033[?0c\033[0m\033[H\033[2J";
        if (write(con, BYE, sizeof BYE - 1) < 0) {}
    }
    if (have_saved) tcsetattr(con, TCSANOW, &con_saved);
    close(con);
    bigterm_off();
    if (dimmed && lightctl) builtin_light(1);
    ioctl(kfd, EVIOCGRAB, 0);
    return 0;
}
