// SD-card asset cache. See cache.h for the file layout and the rules.

#include "cache.h"

#include <dirent.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

static uint8_t io[UI_MAX_ICONS * 2];   // scratch: index image / zero fill / header

static void put32(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}

static uint32_t get32(const uint8_t *p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

void cache_path(const PackCache *c, uint32_t id, char *out, size_t outSize)
{
	snprintf(out, outSize, "%s/%08lx.pak", c->dir, (unsigned long)id);
}

void cache_init(PackCache *c, const char *dir)
{
	memset(c, 0, sizeof(*c));
	snprintf(c->dir, sizeof(c->dir), "%s", dir ? dir : "");
}

// mkdir -p (errors are found out when the file cannot be opened).
static void make_dirs(const char *dir)
{
	char path[160];
	size_t n = strlen(dir);
	if (n >= sizeof(path)) return;
	for (size_t i = 1; i <= n; i++) {
		if (dir[i] != '/' && dir[i] != 0) continue;
		if (dir[i - 1] == ':' || dir[i - 1] == '/') continue;   // "sdmc:/", "C:/"
		memcpy(path, dir, i);
		path[i] = 0;
		mkdir(path, 0777);
	}
}

// ---- remembered pair code: "CCPR" + u16, 6 bytes ----
uint16_t pair_load(const char *path)
{
	uint8_t b[6];
	uint16_t code = UI_PAIR_NONE;
	FILE *f = fopen(path, "rb");
	if (!f) return code;
	if (fread(b, 1, sizeof(b), f) == sizeof(b) && memcmp(b, "CCPR", 4) == 0) {
		code = (uint16_t)(b[4] | (b[5] << 8));
		if (!ui_pair_valid(code)) code = UI_PAIR_NONE;
	}
	fclose(f);
	return code;
}

int pair_save(const char *path, uint16_t code)
{
	uint8_t b[6] = {'C', 'C', 'P', 'R', (uint8_t)code, (uint8_t)(code >> 8)};
	char dir[160];
	const char *slash = strrchr(path, '/');
	if (slash && (size_t)(slash - path) < sizeof(dir)) {
		memcpy(dir, path, (size_t)(slash - path));
		dir[slash - path] = 0;
		make_dirs(dir);
	}
	FILE *f = fopen(path, "wb");
	if (!f) return 0;
	int ok = fwrite(b, 1, sizeof(b), f) == sizeof(b);
	if (fclose(f) != 0) ok = 0;
	if (!ok) remove(path);
	return ok;
}

typedef struct {
	uint32_t id, flags, useCounter, count;
} PakHeader;

static void header_build(uint8_t *h, const PakHeader *ph)
{
	memset(h, 0, CACHE_HDR_SIZE);
	memcpy(h, "CC3P", 4);
	put32(h + 4, CACHE_VERSION);
	put32(h + 8, ph->id);
	put32(h + 12, ph->flags);
	put32(h + 16, ph->useCounter);
	put32(h + 20, ph->count);
}

// Reads and validates a header (magic, version, id, flags, count, file size).
static int header_read(FILE *f, uint32_t wantId, PakHeader *ph)
{
	uint8_t h[CACHE_HDR_SIZE];
	long size;
	if (fseek(f, 0, SEEK_END) != 0) return 0;
	size = ftell(f);
	if (size < CACHE_REC_OFF) return 0;
	if (fseek(f, 0, SEEK_SET) != 0 || fread(h, 1, sizeof(h), f) != sizeof(h)) return 0;
	if (memcmp(h, "CC3P", 4) != 0 || get32(h + 4) != CACHE_VERSION) return 0;
	ph->id = get32(h + 8);
	ph->flags = get32(h + 12);
	ph->useCounter = get32(h + 16);
	ph->count = get32(h + 20);
	if (ph->id != wantId || ph->id == 0) return 0;
	if (ph->flags & ~(CACHE_F_FONT | CACHE_F_PALETTE | CACHE_F_SKIN | CACHE_F_LOGO)) return 0;
	if (ph->count >= UI_MAX_ICONS) return 0;
	if (size < (long)CACHE_REC_OFF + (long)ph->count * CACHE_REC_SIZE) return 0;
	return 1;
}

// "xxxxxxxx.pak" -> id; 0 if the name is not one of ours.
static uint32_t name_to_id(const char *name)
{
	uint32_t id = 0;
	if (strlen(name) != 12 || strcmp(name + 8, ".pak") != 0) return 0;
	for (int i = 0; i < 8; i++) {
		char ch = name[i];
		int v = ch >= '0' && ch <= '9' ? ch - '0' : ch >= 'a' && ch <= 'f' ? ch - 'a' + 10 : -1;
		if (v < 0) return 0;
		id = (id << 4) | (uint32_t)v;
	}
	return id;
}

// Looks at every pack file in the directory. Invalid ones are deleted.
// Reports, for the files other than skipId's: how many valid ones there are,
// their highest use counter, and the least recently used id.
static void scan_dir(const PackCache *c, uint32_t skipId, int *count, uint32_t *maxCounter, uint32_t *lruId)
{
	char path[sizeof(c->dir) + 16];
	uint32_t lruCounter = 0xFFFFFFFFu;
	*count = 0;
	*maxCounter = 0;
	*lruId = 0;
	DIR *d = opendir(c->dir);
	if (!d) return;
	struct dirent *e;
	while ((e = readdir(d)) != NULL) {
		uint32_t id = name_to_id(e->d_name);
		PakHeader ph;
		int ok = 0;
		if (!id) continue;
		cache_path(c, id, path, sizeof(path));
		FILE *f = fopen(path, "rb");
		if (f) {
			ok = header_read(f, id, &ph);
			fclose(f);
		}
		if (!ok) {
			remove(path);
			continue;
		}
		if (id == skipId) continue;
		if (ph.useCounter > *maxCounter) *maxCounter = ph.useCounter;
		(*count)++;
		if (ph.useCounter < lruCounter) { lruCounter = ph.useCounter; *lruId = id; }
	}
	closedir(d);
}

static int write_at(FILE *f, long off, const void *data, size_t n)
{
	return fseek(f, off, SEEK_SET) == 0 && fwrite(data, 1, n, f) == n;
}

static int read_at(FILE *f, long off, void *data, size_t n)
{
	return fseek(f, off, SEEK_SET) == 0 && fread(data, 1, n, f) == n;
}

// Icon source for the UI: one record straight from the file, no scanning.
static int cache_load_icon(void *ctx, int id, uint8_t *rgba, char *name32)
{
	PackCache *c = (PackCache *)ctx;
	char path[sizeof(c->dir) + 16];
	if (!c->id || c->broken || !c->exists || id <= 0 || id >= UI_MAX_ICONS || !c->index[id]) return 0;
	long off = (long)CACHE_REC_OFF + (long)(c->index[id] - 1) * CACHE_REC_SIZE;
	int ok = 0;
	cache_path(c, c->id, path, sizeof(path));
	FILE *f = fopen(path, "rb");
	if (f) {
		ok = read_at(f, off, rgba, 1024) && fread(name32, 1, 32, f) == 32;
		fclose(f);
	}
	if (!ok) c->index[id] = 0;   // unreadable: ask the PC, store it again later
	return ok;
}

void cache_switch(PackCache *c, UiState *ui, uint32_t id, uint32_t nowMs)
{
	char path[sizeof(c->dir) + 16];
	if (id == c->id && id == ui->assetsId) return;

	cache_flush(c, ui);                      // save what the old id still owes
	ui_set_assets(ui, id);

	c->id = id;
	c->broken = 0;
	c->exists = 0;
	c->flags = 0;
	c->useCounter = 0;
	c->count = 0;
	memset(c->index, 0, sizeof(c->index));
	c->lastFlushMs = nowMs;
	ui->iconLoader = id ? cache_load_icon : NULL;
	ui->iconLoaderCtx = c;
	if (!id) return;                         // assets id 0: no SD use at all

	cache_path(c, id, path, sizeof(path));
	FILE *f = fopen(path, "rb");
	if (!f) return;                          // nothing stored yet (or no SD card)

	PakHeader ph;
	int ok = header_read(f, id, &ph);
	if (ok) ok = read_at(f, CACHE_INDEX_OFF, io, sizeof(io));
	if (ok) {
		static uint8_t skin[UI_SKIN_BYTES];
		uint8_t small[2048];
		for (int i = 1; i < UI_MAX_ICONS; i++) {
			unsigned rec = io[i * 2] | ((unsigned)io[i * 2 + 1] << 8);
			c->index[i] = rec <= ph.count ? (uint16_t)rec : 0;   // entry without data: ignore
		}
		// A block that cannot be read is simply treated as not stored.
		if ((ph.flags & CACHE_F_FONT) && read_at(f, CACHE_FONT_OFF, small, 2048)) {
			ui_install_font(ui, small);
			c->flags |= CACHE_F_FONT;
		}
		if ((ph.flags & CACHE_F_PALETTE) && read_at(f, CACHE_PAL_OFF, small, 768)) {
			ui_install_palette(ui, small);
			c->flags |= CACHE_F_PALETTE;
		}
		if ((ph.flags & CACHE_F_SKIN) && read_at(f, CACHE_SKIN_OFF, skin, sizeof(skin))) {
			ui_install_skin(ui, skin);
			c->flags |= CACHE_F_SKIN;
		}
		// (the skin buffer is big enough for the logo and no longer needed)
		if ((ph.flags & CACHE_F_LOGO) && read_at(f, CACHE_LOGO_OFF, skin, UI_LOGO_BYTES)) {
			ui_install_logo(ui, skin);
			c->flags |= CACHE_F_LOGO;
		}
		c->count = (uint16_t)ph.count;
		c->exists = 1;
	}
	fclose(f);
	if (!ok) {
		remove(path);                        // corrupt / truncated / foreign: start fresh
		return;
	}

	// Mark it most recently used.
	int count;
	uint32_t maxCounter, lru;
	scan_dir(c, id, &count, &maxCounter, &lru);
	// Already the most recently used file (the usual case: the same pack as
	// last time): nothing to write.
	c->useCounter = ph.useCounter > maxCounter ? ph.useCounter : maxCounter + 1;
	if (ph.useCounter != c->useCounter || ph.flags != c->flags) {
		uint8_t h[CACHE_HDR_SIZE];
		ph.useCounter = c->useCounter;
		ph.flags = c->flags;
		header_build(h, &ph);
		f = fopen(path, "r+b");
		if (f) {
			write_at(f, 0, h, sizeof(h));
			fclose(f);
		}
	}
}

int cache_dirty(const PackCache *c, const UiState *ui)
{
	if (!c->id || c->broken || ui->assetsId != c->id) return 0;
	if (ui->fontReady && !(c->flags & CACHE_F_FONT)) return 1;
	if (ui->havePalette && !(c->flags & CACHE_F_PALETTE)) return 1;
	if (ui->skinReady && !(c->flags & CACHE_F_SKIN)) return 1;
	if (ui->logoReady && !(c->flags & CACHE_F_LOGO)) return 1;
	if (c->count >= UI_MAX_ICONS - 1) return 0;   // icon table full: nothing more can be stored
	for (int i = 1; i < UI_MAX_ICONS; i++)
		if (ui->icons[i] && ui->icons[i]->have && !c->index[i]) return 1;
	return 0;
}

// Creates an empty, valid file for c->id, evicting the least recently used
// one(s) first so that at most CACHE_MAX_FILES exist.
static int create_file(PackCache *c, const char *path)
{
	char victim[sizeof(c->dir) + 16];
	int count;
	uint32_t maxCounter, lru;
	make_dirs(c->dir);
	for (int guard = 0; guard < 64; guard++) {
		scan_dir(c, c->id, &count, &maxCounter, &lru);
		if (count < CACHE_MAX_FILES || !lru) break;
		cache_path(c, lru, victim, sizeof(victim));
		if (remove(victim) != 0) break;
	}
	c->useCounter = maxCounter + 1;

	FILE *f = fopen(path, "wb");
	if (!f) return 0;
	PakHeader ph = {c->id, 0, c->useCounter, 0};
	uint8_t h[CACHE_HDR_SIZE];
	header_build(h, &ph);
	int ok = fwrite(h, 1, sizeof(h), f) == sizeof(h);
	memset(io, 0, sizeof(io));
	for (long left = CACHE_REC_OFF - CACHE_HDR_SIZE; ok && left > 0;) {
		size_t n = left > (long)sizeof(io) ? sizeof(io) : (size_t)left;
		ok = fwrite(io, 1, n, f) == n;
		left -= (long)n;
	}
	if (fclose(f) != 0) ok = 0;
	if (!ok) remove(path);
	return ok;
}

int cache_flush(PackCache *c, const UiState *ui)
{
	char path[sizeof(c->dir) + 16];
	if (!cache_dirty(c, ui)) return 0;
	cache_path(c, c->id, path, sizeof(path));

	if (!c->exists) {
		if (!create_file(c, path)) { c->broken = 1; return 0; }
		c->exists = 1;
		c->flags = 0;
		c->count = 0;
	}

	FILE *f = fopen(path, "r+b");
	if (!f) { c->broken = 1; return 0; }

	int ok = 1, written = 0;
	uint32_t flags = c->flags;
	unsigned count = c->count;

	// 1. data
	if (ok && ui->fontReady && !(flags & CACHE_F_FONT)) {
		ok = write_at(f, CACHE_FONT_OFF, ui->font, 2048);
		flags |= CACHE_F_FONT; written++;
	}
	if (ok && ui->havePalette && !(flags & CACHE_F_PALETTE)) {
		ok = write_at(f, CACHE_PAL_OFF, ui->palette, 768);
		flags |= CACHE_F_PALETTE; written++;
	}
	if (ok && ui->skinReady && !(flags & CACHE_F_SKIN)) {
		ok = write_at(f, CACHE_SKIN_OFF, ui->skin, UI_SKIN_BYTES);
		flags |= CACHE_F_SKIN; written++;
	}
	if (ok && ui->logoReady && !(flags & CACHE_F_LOGO)) {
		ok = write_at(f, CACHE_LOGO_OFF, ui->logo, UI_LOGO_BYTES);
		flags |= CACHE_F_LOGO; written++;
	}
	for (int i = 1; ok && i < UI_MAX_ICONS; i++) {
		const UiIcon *ic = ui->icons[i];
		char name[32];
		if (!ic || !ic->have || c->index[i] || count >= UI_MAX_ICONS - 1) continue;
		memset(name, 0, sizeof(name));
		memcpy(name, ic->name, strnlen(ic->name, 32));
		ok = write_at(f, (long)CACHE_REC_OFF + (long)count * CACHE_REC_SIZE, ic->rgba, 1024)
			&& fwrite(name, 1, 32, f) == 32;
		if (ok) { c->index[i] = (uint16_t)(++count); written++; }
	}
	if (ok) ok = fflush(f) == 0;

	// 2. only now the index and the header that declare the data present
	if (ok) {
		for (int i = 0; i < UI_MAX_ICONS; i++) {
			io[i * 2] = (uint8_t)c->index[i];
			io[i * 2 + 1] = (uint8_t)(c->index[i] >> 8);
		}
		ok = write_at(f, CACHE_INDEX_OFF, io, sizeof(io)) && fflush(f) == 0;
	}
	if (ok) {
		PakHeader ph = {c->id, flags, c->useCounter, count};
		uint8_t h[CACHE_HDR_SIZE];
		header_build(h, &ph);
		ok = write_at(f, 0, h, sizeof(h));
	}
	if (fclose(f) != 0) ok = 0;

	if (!ok) {
		// Card full, write-protected, pulled...: carry on without a cache.
		c->broken = 1;
		return 0;
	}
	c->flags = flags;
	c->count = (uint16_t)count;
	return written;
}

void cache_tick(PackCache *c, const UiState *ui, uint32_t nowMs)
{
	if (!c->id || c->broken) return;
	if ((uint32_t)(nowMs - c->lastFlushMs) < CACHE_FLUSH_MS) return;
	c->lastFlushMs = nowMs;
	cache_flush(c, ui);
}
