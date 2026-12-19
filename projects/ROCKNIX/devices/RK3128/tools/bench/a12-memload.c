// SPDX-License-Identifier: GPL-2.0-or-later
// Synthetic, silent memory workload for comparing reclaim and swap settings
// (MGLRU, zram, swappiness) without an emulator or a game. Same arguments and
// seed give the same page accesses, so runs differ only in what the kernel
// does. It models the A12 in play:
//   heap   anonymous memory of the "game", read and written every frame;
//   file   a file mapped read-only and read every frame, like core code and
//          data (pass a big core, e.g. fbneo_libretro.so);
//   idle   optional anonymous memory filled once and never touched again.
// A frame touches -p heap pages and -q file pages; -h percent of the touches
// fall in the hot quarter of each region. Frames over 16.7 ms count as slow
// (meaningful on the device only). Each run prints one RESULT line with the
// /proc/vmstat deltas and the disk's read and written sectors.
//
// -A "n y n y" runs one arm per letter in this process: before each arm it
// writes the letter to /sys/kernel/mm/lru_gen/enabled, drops the page cache
// and empties zram, so every arm starts alike; the old setting comes back at
// the end. Built with -DA12_MEMLOAD_SDL, -v shows the run full screen (page
// maps from mincore(), a frame-time graph, counters) and a summary at the
// end; any button except volume stops it (exit status 3). Video only: no
// audio device is opened.
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define PAGE 4096UL
#define MAXARMS 16

static const char *vm_keys[] = {
	"pswpin", "pswpout", "pgmajfault", "workingset_refault_anon",
	"workingset_refault_file", "pgscan_kswapd", "pgscan_direct",
	"pgsteal_kswapd", "pgsteal_direct", "allocstall_normal",
	"allocstall_movable",
};
#define NKEYS (sizeof(vm_keys) / sizeof(vm_keys[0]))
enum { K_SWPIN = 0, K_MAJFLT = 2, K_RFFILE = 4 };

struct snap {
	unsigned long long vm[NKEYS];
	unsigned long long rd, wr;
};

struct result {
	char arm;
	struct snap d;
	unsigned long slow;
	size_t frames;
};

enum { R_HEAP, R_FILE, R_IDLE, NREG };

static volatile sig_atomic_t stop;
static uint64_t rng;

static void on_signal(int s)
{
	(void)s;
	stop = 1;
}

static uint64_t next(void)
{
	rng ^= rng << 13;
	rng ^= rng >> 7;
	rng ^= rng << 17;
	return rng;
}

static double now_ms(void)
{
	struct timespec t;

	clock_gettime(CLOCK_MONOTONIC, &t);
	return t.tv_sec * 1e3 + t.tv_nsec / 1e6;
}

static void take(struct snap *s, const char *disk)
{
	char line[256], path[128], name[64];
	unsigned long long v;
	FILE *f = fopen("/proc/vmstat", "r");

	memset(s, 0, sizeof(*s));
	while (f && fgets(line, sizeof(line), f))
		if (sscanf(line, "%63s %llu", name, &v) == 2)
			for (size_t i = 0; i < NKEYS; i++)
				if (!strcmp(name, vm_keys[i]))
					s->vm[i] = v;
	if (f)
		fclose(f);
	snprintf(path, sizeof(path), "/sys/block/%s/stat", disk);
	f = fopen(path, "r");
	if (f) {
		unsigned long long a, b, c, d, e, g;
		if (fscanf(f, "%llu %llu %llu %llu %llu %llu %llu", &a, &b, &s->rd,
			   &c, &d, &e, &g) == 7)
			s->wr = g;
		fclose(f);
	}
}

static void delta(struct snap *d, const struct snap *a, const struct snap *b)
{
	for (size_t i = 0; i < NKEYS; i++)
		d->vm[i] = b->vm[i] - a->vm[i];
	d->rd = b->rd - a->rd;
	d->wr = b->wr - a->wr;
}

static void read_line(const char *path, char *buf, size_t n)
{
	FILE *f = fopen(path, "r");

	buf[0] = 0;
	if (f) {
		if (fgets(buf, n, f))
			buf[strcspn(buf, "\n")] = 0;
		fclose(f);
	}
}

static int write_str(const char *path, const char *s)
{
	FILE *f = fopen(path, "w");
	int ok = f && fputs(s, f) >= 0;

	if (f && fclose(f))
		ok = 0;
	return ok;
}

static const char *pick_disk(void)
{
	static const char *c[] = { "mmcblk0", "vda", "sda" };

	for (size_t i = 0; i < sizeof(c) / sizeof(c[0]); i++) {
		char p[64];
		snprintf(p, sizeof(p), "/sys/block/%s/stat", c[i]);
		if (!access(p, R_OK))
			return c[i];
	}
	return "none";
}

// Fill each page with `pct` percent random bytes and zeros after them, so
// zram sees roughly the compressibility of a real heap.
static unsigned char *fill(size_t mb, int pct)
{
	size_t len = mb << 20;
	unsigned char *p;

	if (!len)
		return NULL;
	p = mmap(NULL, len, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	if (p == MAP_FAILED) {
		perror("mmap");
		exit(1);
	}
	for (size_t off = 0; off < len && !stop; off += PAGE) {
		size_t rnd = PAGE * pct / 100;
		for (size_t i = 0; i < rnd; i += 8) {
			uint64_t r = next();
			memcpy(p + off + i, &r, rnd - i < 8 ? rnd - i : 8);
		}
		memset(p + off + rnd, 0, PAGE - rnd);
	}
	return p;
}

static unsigned char *map_file(const char *file, size_t *pages)
{
	struct stat st;
	unsigned char *p;
	int fd = open(file, O_RDONLY);

	if (fd < 0 || fstat(fd, &st) < 0) {
		fprintf(stderr, "a12-memload: %s: %s\n", file, strerror(errno));
		exit(1);
	}
	*pages = st.st_size / PAGE;
	p = *pages ? mmap(NULL, *pages * PAGE, PROT_READ, MAP_PRIVATE, fd, 0) : MAP_FAILED;
	close(fd);
	if (p == MAP_FAILED) {
		fprintf(stderr, "a12-memload: cannot map %s\n", file);
		exit(1);
	}
	return p;
}

// Same start for every arm: MGLRU setting, no page cache, empty zram.
static void prepare(char arm)
{
	char s[2] = { arm, 0 }, line[256], dev[64];
	int prio = -1, p;
	FILE *f;

	if (!write_str("/sys/kernel/mm/lru_gen/enabled", s))
		fprintf(stderr, "a12-memload: cannot set lru_gen to %c\n", arm);
	sync();
	write_str("/proc/sys/vm/drop_caches", "3");
	f = fopen("/proc/swaps", "r");
	while (f && fgets(line, sizeof(line), f))
		if (sscanf(line, "%63s %*s %*s %*s %d", dev, &p) == 2 &&
		    !strcmp(dev, "/dev/zram0"))
			prio = p;
	if (f)
		fclose(f);
	if (prio >= 0) {
		snprintf(line, sizeof(line),
			 "swapoff /dev/zram0 && swapon -p %d /dev/zram0", prio);
		if (system(line))
			fprintf(stderr, "a12-memload: zram reset failed\n");
	}
}

static size_t pick(size_t pages, int hot)
{
	size_t hotpages = pages / 4 ? pages / 4 : 1;

	if ((int)(next() % 100) < hot)
		return next() % hotpages;
	return next() % pages;
}

#ifdef A12_MEMLOAD_SDL
#include <SDL2/SDL.h>

#define CW 512
#define CH 300
#define MAPCOLS 256

static const char font_chars[] =
	"0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ=:./-%_()+,>";
static const unsigned char font[][7] = {
	{0x0E,0x11,0x13,0x15,0x19,0x11,0x0E}, {0x04,0x0C,0x04,0x04,0x04,0x04,0x0E},
	{0x0E,0x11,0x01,0x02,0x04,0x08,0x1F}, {0x1F,0x02,0x04,0x02,0x01,0x11,0x0E},
	{0x02,0x06,0x0A,0x12,0x1F,0x02,0x02}, {0x1F,0x10,0x1E,0x01,0x01,0x11,0x0E},
	{0x06,0x08,0x10,0x1E,0x11,0x11,0x0E}, {0x1F,0x01,0x02,0x04,0x08,0x08,0x08},
	{0x0E,0x11,0x11,0x0E,0x11,0x11,0x0E}, {0x0E,0x11,0x11,0x0F,0x01,0x02,0x0C},
	{0x0E,0x11,0x11,0x1F,0x11,0x11,0x11}, {0x1E,0x11,0x11,0x1E,0x11,0x11,0x1E},
	{0x0E,0x11,0x10,0x10,0x10,0x11,0x0E}, {0x1C,0x12,0x11,0x11,0x11,0x12,0x1C},
	{0x1F,0x10,0x10,0x1E,0x10,0x10,0x1F}, {0x1F,0x10,0x10,0x1E,0x10,0x10,0x10},
	{0x0E,0x11,0x10,0x17,0x11,0x11,0x0F}, {0x11,0x11,0x11,0x1F,0x11,0x11,0x11},
	{0x0E,0x04,0x04,0x04,0x04,0x04,0x0E}, {0x07,0x02,0x02,0x02,0x02,0x12,0x0C},
	{0x11,0x12,0x14,0x18,0x14,0x12,0x11}, {0x10,0x10,0x10,0x10,0x10,0x10,0x1F},
	{0x11,0x1B,0x15,0x15,0x11,0x11,0x11}, {0x11,0x11,0x19,0x15,0x13,0x11,0x11},
	{0x0E,0x11,0x11,0x11,0x11,0x11,0x0E}, {0x1E,0x11,0x11,0x1E,0x10,0x10,0x10},
	{0x0E,0x11,0x11,0x11,0x15,0x12,0x0D}, {0x1E,0x11,0x11,0x1E,0x14,0x12,0x11},
	{0x0F,0x10,0x10,0x0E,0x01,0x01,0x1E}, {0x1F,0x04,0x04,0x04,0x04,0x04,0x04},
	{0x11,0x11,0x11,0x11,0x11,0x11,0x0E}, {0x11,0x11,0x11,0x11,0x11,0x0A,0x04},
	{0x11,0x11,0x11,0x15,0x15,0x15,0x0A}, {0x11,0x11,0x0A,0x04,0x0A,0x11,0x11},
	{0x11,0x11,0x11,0x0A,0x04,0x04,0x04}, {0x1F,0x01,0x02,0x04,0x08,0x10,0x1F},
	{0x00,0x00,0x1F,0x00,0x1F,0x00,0x00}, {0x00,0x0C,0x0C,0x00,0x0C,0x0C,0x00},
	{0x00,0x00,0x00,0x00,0x00,0x0C,0x0C}, {0x00,0x01,0x02,0x04,0x08,0x10,0x00},
	{0x00,0x00,0x00,0x1F,0x00,0x00,0x00}, {0x18,0x19,0x02,0x04,0x08,0x13,0x03},
	{0x00,0x00,0x00,0x00,0x00,0x00,0x1F}, {0x02,0x04,0x08,0x08,0x08,0x04,0x02},
	{0x08,0x04,0x02,0x02,0x02,0x04,0x08}, {0x00,0x04,0x04,0x1F,0x04,0x04,0x00},
	{0x00,0x00,0x00,0x00,0x0C,0x04,0x08}, {0x08,0x04,0x02,0x01,0x02,0x04,0x08},
};

#define C_BG    0xff0c1014
#define C_BAR   0xff1c3048
#define C_TEXT  0xffe8e8e8
#define C_DIM   0xff8a96a0
#define C_OFF   0xff5a7fa8
#define C_ON    0xff40c060
#define C_WARN  0xffff5040

static const char *const reg_name[NREG] = { "GAME HEAP", "GAME CODE", "IDLE" };
static const int reg_weight[NREG] = { 4, 3, 2 };

static struct view {
	SDL_Window *win;
	SDL_Renderer *ren;
	SDL_Texture *tex;
	SDL_Joystick *joy[8];
	uint32_t px[CW * CH];
	unsigned char *base[NREG];
	size_t pages[NREG], per_cell[NREG], cells[NREG];
	int rows[NREG];
	unsigned char *vec[NREG], *heat[NREG];
	float ms[CW / 2];
	double opened;
	int quit;
} *v;

static void rect(int x, int y, int w, int h, uint32_t c)
{
	for (int j = y < 0 ? 0 : y; j < y + h && j < CH; j++)
		for (int i = x < 0 ? 0 : x; i < x + w && i < CW; i++)
			v->px[j * CW + i] = c;
}

static int text_w(const char *s, int sc)
{
	return (int)strlen(s) * 6 * sc - sc;
}

static void text(int x, int y, int sc, uint32_t c, const char *s)
{
	for (; *s; s++, x += 6 * sc) {
		int ch = *s >= 'a' && *s <= 'z' ? *s - 32 : *s;
		const char *g = ch == ' ' ? NULL : strchr(font_chars, ch);
		if (!g)
			continue;
		for (int r = 0; r < 7; r++)
			for (int b = 0; b < 5; b++)
				if (font[g - font_chars][r] >> (4 - b) & 1)
					rect(x + b * sc, y + r * sc, sc, sc, c);
	}
}

static void present(void)
{
	SDL_UpdateTexture(v->tex, NULL, v->px, CW * 4);
	SDL_RenderClear(v->ren);
	SDL_RenderCopy(v->ren, v->tex, NULL, NULL);
	SDL_RenderPresent(v->ren);
}

// Any button stops; volume and power keys belong to a12-controls.
static void poll_input(void)
{
	SDL_Event e;

	while (SDL_PollEvent(&e)) {
		int down = e.type == SDL_JOYBUTTONDOWN || e.type == SDL_CONTROLLERBUTTONDOWN;
		if (e.type == SDL_KEYDOWN) {
			SDL_Keycode k = e.key.keysym.sym;
			down = k != SDLK_VOLUMEUP && k != SDLK_VOLUMEDOWN && k != SDLK_MUTE &&
			       k != SDLK_POWER && k != SDLK_UNKNOWN;
		}
		if (e.type == SDL_JOYDEVICEADDED && e.jdevice.which < 8 && !v->joy[e.jdevice.which])
			v->joy[e.jdevice.which] = SDL_JoystickOpen(e.jdevice.which);
		if ((down && now_ms() - v->opened > 800) || e.type == SDL_QUIT)
			v->quit = 1;
	}
	if (stop)
		v->quit = 1;
}

static void view_open(void)
{
	if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_JOYSTICK) < 0) {
		fprintf(stderr, "a12-memload: SDL: %s\n", SDL_GetError());
		return;
	}
	v = calloc(1, sizeof(*v));
	v->win = SDL_CreateWindow("a12-memload", 0, 0, CW * 2, CH * 2,
				  SDL_WINDOW_FULLSCREEN_DESKTOP);
	v->ren = v->win ? SDL_CreateRenderer(v->win, -1, SDL_RENDERER_PRESENTVSYNC) : NULL;
	if (!v->ren) {
		fprintf(stderr, "a12-memload: SDL: %s\n", SDL_GetError());
		SDL_Quit();
		free(v);
		v = NULL;
		return;
	}
	SDL_RenderSetLogicalSize(v->ren, CW, CH);
	v->tex = SDL_CreateTexture(v->ren, SDL_PIXELFORMAT_ARGB8888,
				   SDL_TEXTUREACCESS_STREAMING, CW, CH);
	SDL_ShowCursor(SDL_DISABLE);
	for (int i = 0; i < SDL_NumJoysticks() && i < 8; i++)
		v->joy[i] = SDL_JoystickOpen(i);
	v->opened = now_ms();
}

static void title(const char *run, char arm)
{
	char s[32];

	rect(0, 0, CW, 20, C_BAR);
	text(6, 3, 2, C_TEXT, "MEMORY BENCH");
	if (arm) {
		snprintf(s, sizeof(s), arm == '-' ? "%s" : "%s  MGLRU %s", run,
			 arm == 'n' ? "OFF" : "ON");
		text(CW - 6 - text_w(s, 2), 3, 2, arm == 'n' ? C_OFF : C_ON, s);
	}
}

static void view_message(const char *run, char arm, const char *msg)
{
	if (!v)
		return;
	poll_input();
	rect(0, 0, CW, CH, C_BG);
	title(run, arm);
	text((CW - text_w(msg, 2)) / 2, 130, 2, C_TEXT, msg);
	text((CW - text_w("ANY BUTTON: STOP", 2)) / 2, CH - 20, 2, C_DIM, "ANY BUTTON: STOP");
	present();
}

static void view_regions(unsigned char *base[NREG], size_t pages[NREG])
{
	int wsum = 0, maprows = 66;

	if (!v)
		return;
	for (int r = 0; r < NREG; r++)
		if (pages[r])
			wsum += reg_weight[r];
	memset(v->ms, 0, sizeof(v->ms));
	for (int r = 0; r < NREG; r++) {
		free(v->vec[r]);
		free(v->heat[r]);
		v->vec[r] = v->heat[r] = NULL;
		v->base[r] = base[r];
		v->pages[r] = pages[r];
		if (!pages[r])
			continue;
		v->rows[r] = maprows * reg_weight[r] / wsum;
		size_t want = (size_t)MAPCOLS * v->rows[r];
		v->per_cell[r] = (pages[r] + want - 1) / want;
		v->cells[r] = (pages[r] + v->per_cell[r] - 1) / v->per_cell[r];
		v->rows[r] = (v->cells[r] + MAPCOLS - 1) / MAPCOLS;
		v->vec[r] = calloc(pages[r], 1);
		v->heat[r] = calloc(v->cells[r], 1);
	}
}

static inline void view_touch(int r, size_t page)
{
	if (v)
		v->heat[r][page / v->per_cell[r]] = 255;
}

static void view_frame(const char *run, char arm, size_t f, size_t frames, double ms,
		       unsigned long slow, const struct snap *d)
{
	char s[64];
	int y = 24;

	if (!v)
		return;
	poll_input();
	memmove(v->ms, v->ms + 1, sizeof(v->ms) - sizeof(v->ms[0]));
	v->ms[CW / 2 - 1] = ms;
	rect(0, 0, CW, CH, C_BG);
	title(run, arm);
	for (int r = 0; r < NREG; r++) {
		size_t res = 0;
		if (!v->pages[r])
			continue;
		if (f % 6 == 0 || f + 1 == frames)
			mincore(v->base[r], v->pages[r] * PAGE, v->vec[r]);
		for (size_t c = 0; c < v->cells[r]; c++) {
			size_t p0 = c * v->per_cell[r], n = 0, k;
			for (k = p0; k < p0 + v->per_cell[r] && k < v->pages[r]; k++)
				n += v->vec[r][k] & 1;
			res += n;
			unsigned h = v->heat[r][c];
			uint32_t col;
			if (n) {
				unsigned g = 90 + 110 * n / (k - p0);
				col = 0xff000000 | (h * 3 / 4) << 16 |
				      (g + (h * (255 - g) >> 8)) << 8 | h * 3 / 4;
			} else {
				col = h ? C_WARN : 0xff401818;
			}
			rect((int)(c % MAPCOLS) * 2, y + 16 + (int)(c / MAPCOLS) * 2, 2, 2, col);
			v->heat[r][c] = h > 20 ? h - 20 : 0;
		}
		snprintf(s, sizeof(s), "%s %zu MB", reg_name[r],
			 (size_t)(v->pages[r] * PAGE >> 20));
		text(6, y, 2, C_TEXT, s);
		snprintf(s, sizeof(s), "%zu%% IN RAM", 100 * res / v->pages[r]);
		text(CW - 6 - text_w(s, 2), y, 2, C_DIM, s);
		y += 20 + v->rows[r] * 2;
	}
	snprintf(s, sizeof(s), "FRAME %zu/%zu", f + 1, frames);
	text(6, y, 2, C_TEXT, s);
	snprintf(s, sizeof(s), "SLOW %lu", slow);
	text(CW - 6 - text_w(s, 2), y, 2, slow ? C_WARN : C_DIM, s);
	int gy = y + 58;
	for (int x = 0; x < CW / 2; x++) {
		int hgt = (int)(v->ms[x] * 2.0f);
		if (hgt > 40)
			hgt = 40;
		rect(x * 2, gy - hgt, 2, hgt, v->ms[x] > 16.7f ? C_WARN : C_OFF);
	}
	for (int x = 0; x < CW; x += 4)
		rect(x, gy - 33, 2, 1, C_DIM);
	snprintf(s, sizeof(s), "SWAP-IN %llu  RE-READ %llu  SD %llu MB",
		 d->vm[K_SWPIN], d->vm[K_RFFILE], d->rd >> 11);
	text(6, CH - 38, 2, 0xffffe080, s);
	text(6, CH - 18, 2, C_DIM, "ANY BUTTON: STOP");
	present();
}

static double mean(const struct result *res, int n, char arm, int metric)
{
	double sum = 0;
	int cnt = 0;

	for (int i = 0; i < n; i++) {
		if (res[i].arm != arm || res[i].frames == 0)
			continue;
		cnt++;
		sum += metric == -1 ? (double)(res[i].d.rd >> 11) :
		       metric == -2 ? (double)res[i].slow : (double)res[i].d.vm[metric];
	}
	return cnt ? sum / cnt : -1;
}

// Bars for MGLRU off and on, means over the completed runs of each.
static void view_summary(const struct result *res, int n)
{
	static const struct { const char *name; int metric; } m[] = {
		{ "SWAP-INS", K_SWPIN }, { "GAME CODE RE-READS", K_RFFILE },
		{ "SD CARD READ MB", -1 }, { "SLOW FRAMES", -2 },
	};
	char s[64];
	int noff = 0, non = 0;

	if (!v)
		return;
	for (int i = 0; i < n; i++)
		noff += res[i].arm == 'n', non += res[i].arm == 'y';
	rect(0, 0, CW, CH, C_BG);
	title("", 0);
	snprintf(s, sizeof(s), "MGLRU OFF (%d RUNS) VS ON (%d RUNS)", noff, non);
	text(6, 28, 2, C_TEXT, s);
	for (int i = 0; i < 4; i++) {
		double off = mean(res, n, 'n', m[i].metric), on = mean(res, n, 'y', m[i].metric);
		double mx = off > on ? off : on;
		int y = 56 + i * 56;
		text(6, y, 2, C_DIM, m[i].name);
		if (off >= 0 && on >= 0 && off > 0) {
			snprintf(s, sizeof(s), "%+.0f%%", (on - off) * 100 / off);
			text(CW - 6 - text_w(s, 2), y, 2, on <= off ? C_ON : C_WARN, s);
		}
		for (int k = 0; k < 2; k++) {
			double val = k ? on : off;
			int by = y + 18 + k * 17;
			text(6, by + 1, 2, k ? C_ON : C_OFF, k ? "ON" : "OFF");
			if (val < 0)
				continue;
			int w = mx > 0 ? (int)(val * 330 / mx) : 0;
			rect(54, by, w, 15, k ? C_ON : C_OFF);
			snprintf(s, sizeof(s), "%.0f", val);
			text(54 + w + 6, by + 1, 2, C_TEXT, s);
		}
	}
	text(6, CH - 18, 2, C_DIM, "ANY BUTTON: BACK");
	present();
	for (double t0 = now_ms(); now_ms() - t0 < (getenv("A12_MEMLOAD_SUMMARY_MS") ? atof(getenv("A12_MEMLOAD_SUMMARY_MS")) : 30000) && !v->quit;) {
		SDL_Delay(50);
		poll_input();
	}
}

static int view_quit(void)
{
	return v && v->quit;
}

static void view_dump(const char *prefix, const char *what)
{
	char path[256];
	FILE *f;

	if (!v || !prefix)
		return;
	snprintf(path, sizeof(path), "%s-%s.ppm", prefix, what);
	if (!(f = fopen(path, "wb")))
		return;
	fprintf(f, "P6\n%d %d\n255\n", CW, CH);
	for (int i = 0; i < CW * CH; i++) {
		unsigned char rgb[3] = { v->px[i] >> 16, v->px[i] >> 8, v->px[i] };
		fwrite(rgb, 1, 3, f);
	}
	fclose(f);
}

static void view_close(void)
{
	if (v)
		SDL_Quit();
}
#else
static void view_open(void) {}
static void view_message(const char *run, char arm, const char *msg)
{ (void)run; (void)arm; (void)msg; }
static void view_regions(unsigned char *base[NREG], size_t pages[NREG])
{ (void)base; (void)pages; }
static inline void view_touch(int r, size_t page) { (void)r; (void)page; }
static void view_frame(const char *run, char arm, size_t f, size_t frames, double ms,
		       unsigned long slow, const struct snap *d)
{ (void)run; (void)arm; (void)f; (void)frames; (void)ms; (void)slow; (void)d; }
static void view_summary(const struct result *res, int n) { (void)res; (void)n; }
static int view_quit(void) { return 0; }
static void view_dump(const char *prefix, const char *what) { (void)prefix; (void)what; }
static void view_close(void) {}
#endif

static void usage(void)
{
	fprintf(stderr,
		"usage: a12-memload [-i IDLE_MB] [-a ACTIVE_MB] [-f FILE] [-n FRAMES]\n"
		"                   [-p HEAP_PAGES] [-q FILE_PAGES] [-h HOT_PCT]\n"
		"                   [-c RANDOM_PCT] [-s SEED] [-l LABEL] [-d DISK]\n"
		"                   [-A \"n y ...\"] [-v] [-P PREFIX]\n"
		"defaults: -i 0 -a 80 -n 3000 -p 256 -q 128 -h 90 -c 35 -s 1\n"
		"-n 0 fills the memory and holds it until killed\n");
	exit(2);
}

static void print_result(const char *label, const struct result *r, const char *disk)
{
	char lru[32], zram[160], line[256];
	unsigned long long rss = 0, swp = 0;
	FILE *st = fopen("/proc/self/status", "r");

	while (st && fgets(line, sizeof(line), st)) {
		sscanf(line, "VmRSS: %llu", &rss);
		sscanf(line, "VmSwap: %llu", &swp);
	}
	if (st)
		fclose(st);
	read_line("/sys/kernel/mm/lru_gen/enabled", lru, sizeof(lru));
	read_line("/sys/block/zram0/mm_stat", zram, sizeof(zram));
	{
		char *rp = zram, *wp = zram;
		while (*rp == ' ')
			rp++;
		for (; *rp; rp++)
			if (*rp != ' ' || (rp[1] && rp[1] != ' '))
				*wp++ = *rp == ' ' ? ',' : *rp;
		*wp = 0;
	}
	printf("RESULT label=%s lru_gen=%s frames=%zu slow_frames=%lu disk=%s "
	       "disk_rd_sect=%llu disk_wr_sect=%llu", label, lru[0] ? lru : "none",
	       r->frames, r->slow, disk, r->d.rd, r->d.wr);
	for (size_t i = 0; i < NKEYS; i++)
		printf(" %s=%llu", vm_keys[i], r->d.vm[i]);
	printf(" rss_kb=%llu swap_kb=%llu zram_mm_stat=%s\n", rss, swp,
	       zram[0] ? zram : "none");
	fflush(stdout);
}

int main(int argc, char **argv)
{
	size_t idle_mb = 0, active_mb = 80, frames = 3000, hp = 256, fp = 128;
	int hot = 90, pct = 35, video = 0, narms = 0, o;
	const char *file = NULL, *label = "run", *disk = NULL, *dump = NULL;
	const char *armspec = "-";
	unsigned long long seed = 1;
	char arms[MAXARMS], lru_was[32];
	struct result res[MAXARMS];
	volatile unsigned long sink = 0;

	while ((o = getopt(argc, argv, "i:a:f:n:p:q:h:c:s:l:d:A:vP:")) != -1) {
		switch (o) {
		case 'i': idle_mb = strtoul(optarg, NULL, 0); break;
		case 'a': active_mb = strtoul(optarg, NULL, 0); break;
		case 'f': file = optarg; break;
		case 'n': frames = strtoul(optarg, NULL, 0); break;
		case 'p': hp = strtoul(optarg, NULL, 0); break;
		case 'q': fp = strtoul(optarg, NULL, 0); break;
		case 'h': hot = atoi(optarg); break;
		case 'c': pct = atoi(optarg); break;
		case 's': seed = strtoull(optarg, NULL, 0); break;
		case 'l': label = optarg; break;
		case 'd': disk = optarg; break;
		case 'A': armspec = optarg; break;
		case 'v': video = 1; break;
		case 'P': dump = optarg; break;
		default: usage();
		}
	}
	if (hot < 0 || hot > 100 || pct < 0 || pct > 100)
		usage();
	for (const char *a = armspec; *a && narms < MAXARMS; a++)
		if (*a == 'n' || *a == 'y' || *a == '-')
			arms[narms++] = *a;
	if (!narms)
		usage();
	if (!disk)
		disk = pick_disk();
	signal(SIGTERM, on_signal);
	signal(SIGINT, on_signal);
	rng = 88172645463325252ULL ^ seed * 0x9E3779B97F4A7C15ULL;

	if (!frames) {
		fill(idle_mb, pct);
		fill(active_mb, pct);
		printf("holding %zu MB idle + %zu MB heap, pid %d\n", idle_mb, active_mb, getpid());
		fflush(stdout);
		while (!stop)
			pause();
		return 0;
	}

	read_line("/sys/kernel/mm/lru_gen/enabled", lru_was, sizeof(lru_was));
	if (video)
		view_open();
	unsigned char *idle = NULL, *heap = NULL, *fmap = NULL;
	size_t fpages = 0, heappages = (active_mb << 20) / PAGE;
	int done = 0;

	for (int k = 0; k < narms && !stop && !view_quit(); k++) {
		char run[24], lab[64];
		struct snap a, b;
		struct result *r = &res[done];

		snprintf(run, sizeof(run), "RUN %d/%d", k + 1, narms);
		view_message(run, arms[k], "PREPARING...");
		if (heap)
			munmap(heap, active_mb << 20);
		if (fmap)
			munmap(fmap, fpages * PAGE);
		heap = fmap = NULL;
		if (arms[k] != '-')
			prepare(arms[k]);
		// every arm makes the same accesses
		rng = 88172645463325252ULL ^ seed * 0x9E3779B97F4A7C15ULL;
		if (file)
			fmap = map_file(file, &fpages);
		if (!idle)
			idle = fill(idle_mb, pct);
		view_message(run, arms[k], "FILLING MEMORY...");
		heap = fill(active_mb, pct);
		{
			unsigned char *base[NREG] = { heap, fmap, idle };
			size_t pages[NREG] = { heappages, fpages, (idle_mb << 20) / PAGE };
			view_regions(base, pages);
		}
		memset(r, 0, sizeof(*r));
		r->arm = arms[k];
		take(&a, disk);
		b = a;
		for (size_t f = 0; f < frames && !stop && !view_quit(); f++) {
			double fs = now_ms(), fe;
			for (size_t i = 0; heappages && i < hp; i++) {
				size_t pg = pick(heappages, hot);
				unsigned long *w = (unsigned long *)(heap + pg * PAGE +
					(next() % (PAGE / sizeof(long))) * sizeof(long));
				sink += *w;
				*w = sink;
				view_touch(R_HEAP, pg);
			}
			for (size_t i = 0; fpages && i < fp; i++) {
				size_t pg = pick(fpages, hot);
				sink += fmap[pg * PAGE + next() % PAGE];
				view_touch(R_FILE, pg);
			}
			fe = now_ms() - fs;
			r->slow += fe > 16.7;
			r->frames++;
			if (video) {
				if (f % 6 == 0)
					take(&b, disk);
				delta(&r->d, &a, &b);
				view_frame(run, arms[k], f, frames, fe, r->slow, &r->d);
			}
		}
		take(&b, disk);
		delta(&r->d, &a, &b);
		snprintf(lab, sizeof(lab), "%s-%c", label, arms[k]);
		if (r->frames == frames) {
			print_result(lab, r, disk);
			done++;
		}
	}
	if (lru_was[0] && strcmp(armspec, "-"))
		write_str("/sys/kernel/mm/lru_gen/enabled", lru_was);
	int quit = view_quit() || stop, both = 0;
	view_dump(dump, "run");
	for (int i = 0; i < done; i++)
		both |= res[i].arm == 'n' ? 1 : res[i].arm == 'y' ? 2 : 0;
	if (video && !quit && both == 3) {
		view_summary(res, done);
		view_dump(dump, "summary");
	}
	view_close();
	(void)sink;
	return quit ? 3 : 0;
}
