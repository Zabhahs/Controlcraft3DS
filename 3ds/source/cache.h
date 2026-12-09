// SD-card cache of the per-resource-pack assets (font, palette, skin, item
// icons), one file per assets id, so a pack is transferred from the PC once.
//
// Plain C with stdio/dirent only (no libctru): on the 3DS the directory is
// sdmc:/3ds/controlcraft3ds/packs, in the host render test a temp directory.
// Every I/O error degrades to "no cache"; nothing here can fail loudly.
#ifndef CACHE_H
#define CACHE_H

#include <stddef.h>

#include "ui.h"

#define CACHE_MAX_FILES 8
#define CACHE_FLUSH_MS  10000       // write-back interval while something is unsaved

// File layout (little endian, fixed offsets so it is updated in place):
//   0      header, 64 bytes: "CC3P", version, assets id, flags, use counter,
//          icon record count, zero padding
//   64     font     2048 bytes   (valid if flags bit0)
//   2112   palette   768 bytes   (valid if flags bit1)
//   2880   skin    49152 bytes   (valid if flags bit2)
//   52032  logo    32768 bytes   (valid if flags bit3)
//   84800  icon index: 4096 x u16, record number + 1 for each item id, 0 = none
//   92992  icon records, appended: 1024 bytes RGBA + 32 bytes name each
// Version 1 had no logo; such files fail the version check and are replaced.
// Data is always written before the header/index entry that declares it.
#define CACHE_VERSION    2
#define CACHE_HDR_SIZE   64
#define CACHE_FONT_OFF   64
#define CACHE_PAL_OFF    2112
#define CACHE_SKIN_OFF   2880
#define CACHE_LOGO_OFF   52032
#define CACHE_INDEX_OFF  84800
#define CACHE_REC_OFF    92992
#define CACHE_REC_SIZE   1056
#define CACHE_F_FONT     1u
#define CACHE_F_PALETTE  2u
#define CACHE_F_SKIN     4u
#define CACHE_F_LOGO     8u

typedef struct {
	char     dir[128];
	uint32_t id;                    // assets id in use, 0 = cache off
	uint8_t  broken;                // I/O failed: no cache until the id changes
	uint8_t  exists;                // the file for this id exists and is valid
	uint32_t flags;                 // CACHE_F_* stored in the file
	uint32_t useCounter;            // higher = used more recently
	uint16_t count;                 // icon records in the file
	uint16_t index[UI_MAX_ICONS];   // record number + 1, 0 = not stored
	uint32_t lastFlushMs;
} PackCache;

void cache_init(PackCache *c, const char *dir);
// The hello carried assets id `id`. If it differs from the current one: saves
// what is unsaved for the old id, tells the UI (drops font/skin/icons), then
// loads font, palette and skin from the new id's file if there is a valid one
// and makes the UI ask the cache for icons before asking the PC.
void cache_switch(PackCache *c, UiState *ui, uint32_t id, uint32_t nowMs);
// 1 if the UI holds assets the file does not have yet.
int  cache_dirty(const PackCache *c, const UiState *ui);
// Writes everything unsaved. Returns the number of items written (0 = nothing
// to do, or cache off / broken).
int  cache_flush(PackCache *c, const UiState *ui);
// Call every poll: flushes at most every CACHE_FLUSH_MS, only when dirty.
void cache_tick(PackCache *c, const UiState *ui, uint32_t nowMs);
// Builds "<dir>/<id as 8 hex digits>.pak".
void cache_path(const PackCache *c, uint32_t id, char *out, size_t outSize);

// The pair code the user last picked in the chooser (a 6-byte file).
// pair_load: UI_PAIR_NONE if there is no (valid) file. pair_save: 1 if written.
uint16_t pair_load(const char *path);
int      pair_save(const char *path, uint16_t code);

#endif
