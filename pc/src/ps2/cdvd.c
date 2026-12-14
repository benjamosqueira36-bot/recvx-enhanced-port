/*
 * libcdvd on the host: reads the player's game disc image (ISO9660) in place.
 * Sector reads complete synchronously; the async API (sceCdRead + sceCdSync)
 * therefore always reports "done".
 */
#include "ps2_platform.h"
#include "../../include/pc_parse.h"
#include <SDL3/SDL.h>
#include <stdio.h>
#include <string.h>
#include <ctype.h>
#include <time.h>

#define SECTOR 2048

static FILE* iso;
static int cd_error;
static int eu;   /* the open image is the European release (SLES-50306): eu_find */

static int find_path(const char* path, uint32_t* lsn, uint32_t* size);

int cdvd_open_image(const char* path)
{
    char pvd[SECTOR];
    uint32_t lsn, size;
    if (iso) fclose(iso);
    eu = 0;
    iso = pc_fopen(path, "rb");
    if (!iso) return 0;
    if (cdvd_read_sectors(16, 1, pvd) != 1 || memcmp(pvd + 1, "CD001", 5) != 0) {
        fclose(iso); iso = NULL;
        return 0;
    }
    if (!find_path("\\SLUS_201.84", &lsn, &size) && find_path("\\SLES_503.06", &lsn, &size) && find_path("\\ENG\\SYSTEM1.AFS", &lsn, &size)) {
        eu = 1;
        host_log("cdvd: the European disc (SLES-50306): the game reads the English files of its ENG folder\n");
    }
    return 1;
}

int cdvd_disc_european(void) { return eu; }

int cdvd_read_sectors(uint32_t lsn, uint32_t count, void* dst)
{
    if (!iso) return 0;
    if (fseeko(iso, (off_t)lsn * SECTOR, SEEK_SET) != 0) return 0;
    { extern void pc_tex_invalidate(const void*, unsigned int); pc_tex_invalidate(dst, count * SECTOR); }   /* native textures */
    return (int)(fread(dst, SECTOR, count, iso) == count ? count : 0);
}

static uint32_t le32(const uint8_t* p) { return p[0] | (p[1] << 8) | (p[2] << 16) | ((uint32_t)p[3] << 24); }

/* Look up one path component in a directory extent. */
static int find_in_dir(uint32_t dir_lsn, uint32_t dir_size, const char* name, uint32_t* lsn, uint32_t* size, int* is_dir)
{
    uint8_t sec[SECTOR];
    size_t nlen = strlen(name);
    for (uint32_t off = 0; off < dir_size; off += SECTOR) {
        if (!cdvd_read_sectors(dir_lsn + off / SECTOR, 1, sec)) return 0;
        for (uint32_t p = 0; p < SECTOR && sec[p];) {
            const uint8_t* rec = sec + p;
            uint8_t len = rec[0], flen;
            const char* fid = (const char*)rec + 33;
            size_t cmp;
            const char* semi;
            if (len < 34 || len > SECTOR - p || 33 + rec[32] > len) break;   /* (the record and its name in the sector) */
            cmp = flen = rec[32];
            semi = memchr(fid, ';', flen);
            if (semi) cmp = (size_t)(semi - fid);
            if (cmp == nlen && SDL_strncasecmp(fid, name, nlen) == 0) {
                *lsn = le32(rec + 2); *size = le32(rec + 10); *is_dir = (rec[25] & 2) != 0;
                return 1;
            }
            p += len;
        }
    }
    return 0;
}

/* path like "\\PS2_DATA\\MODULES\\PADMAN.IRX;1" or "cdrom0:\\SYSTEM.AFS;1" */
static int find_path(const char* path, uint32_t* lsn, uint32_t* size)
{
    uint8_t pvd[SECTOR];
    char comp[256];
    uint32_t cur_lsn, cur_size;
    int is_dir = 1;
    const char* p = strchr(path, ':');
    p = p ? p + 1 : path;

    if (!cdvd_read_sectors(16, 1, pvd)) return 0;
    cur_lsn = le32(pvd + 156 + 2);
    cur_size = le32(pvd + 156 + 10);

    while (*p) {
        size_t n = 0;
        while (*p == '\\' || *p == '/') p++;
        if (!*p) break;
        while (*p && *p != '\\' && *p != '/' && *p != ';' && n < sizeof(comp) - 1) comp[n++] = *p++;
        comp[n] = 0;
        if (*p == ';') while (*p && *p != '\\' && *p != '/') p++;
        if (!is_dir || !find_in_dir(cur_lsn, cur_size, comp, &cur_lsn, &cur_size, &is_dir)) return 0;
    }
    *lsn = cur_lsn; *size = cur_size;
    return 1;
}

/* ---------------- the European release (SLES-50306) ----------------
   The same game files as the US disc (the same archives with the same entry counts: docs/LANGUAGES.md "The European
   disc"), but the text and pictures in a folder per language: ENG\SYSTEM1.AFS where the US disc has SYSTEM.AFS (FRA 2,
   SPA 4, GER 5), and SYSEFF.ALD only as entry 1 of SYSTEM?.AFS. The game asks for the US names; the English folder's
   files answer them, so it plays the European English data (its text is the US text). Spanish, French and German come
   in through the language import from the same image (EXTRA > IMPORT > LANGUAGES), as with the US disc. */
static const char* const eu_names[][2] = {
    { "SYSMES.ALD", "\\ENG\\SYSMES1.ALD" }, { "SYSTEM.AFS", "\\ENG\\SYSTEM1.AFS" }, { "ADV.AFS", "\\ENG\\ADV1.AFS" },
    { "MRY.AFS", "\\ENG\\MRY1.AFS" }, { "ITEM1.AFS", "\\ENG\\ITEM11.AFS" }, { "ITEM2.AFS", "\\ENG\\ITEM21.AFS" },
    { "RDX_LNK.AFS", "\\ENG\\RDX_LNK1.AFS" }, { "SLUS_201.84", "\\SLES_503.06" },
};

/* entry id of the AFS archive at path, as a file of its own (the entries start on a sector) */
static int afs_entry_file(const char* path, uint32_t id, uint32_t* lsn, uint32_t* size)
{
    uint8_t sec[SECTOR];
    uint32_t alsn, asize, off, len;
    int n;
    if (!find_path(path, &alsn, &asize) || !cdvd_read_sectors(alsn, 1, sec) || (n = pc_afs_count(sec, asize)) < 0 ||
        id >= (uint32_t)n || 8 + 8 * (id + 1) > SECTOR || !pc_afs_entry(sec, id, asize, &off, &len) || off % SECTOR) return 0;
    *lsn = alsn + off / SECTOR; *size = len;
    return 1;
}

/* a file of this name anywhere in the directory at dir_lsn (folders `depth` levels down) */
static int find_anywhere(uint32_t dir_lsn, uint32_t dir_size, const char* name, int depth, uint32_t* lsn, uint32_t* size)
{
    uint8_t sec[SECTOR];
    size_t nlen = strlen(name);
    for (uint32_t off = 0; off < dir_size; off += SECTOR) {
        if (!cdvd_read_sectors(dir_lsn + off / SECTOR, 1, sec)) return 0;
        for (uint32_t p = 0; p < SECTOR && sec[p];) {
            const uint8_t* rec = sec + p;
            uint8_t len = rec[0], flen;
            const char* fid = (const char*)rec + 33;
            const char* semi;
            size_t cmp;
            if (len < 34 || len > SECTOR - p || 33 + rec[32] > len) break;
            cmp = flen = rec[32];
            semi = memchr(fid, ';', flen);
            if (semi) cmp = (size_t)(semi - fid);
            if (rec[25] & 2) {
                if (depth > 0 && flen == 1 && (fid[0] == 0 || fid[0] == 1)) { p += len; continue; }   /* (. and ..) */
                if (depth > 0) {
                    uint32_t sub_lsn = rec[2] | rec[3] << 8 | rec[4] << 16 | (uint32_t)rec[5] << 24;
                    uint32_t sub_size = rec[10] | rec[11] << 8 | rec[12] << 16 | (uint32_t)rec[13] << 24;
                    if (sub_lsn != dir_lsn && find_anywhere(sub_lsn, sub_size, name, depth - 1, lsn, size)) return 1;
                }
            } else if (cmp == nlen && SDL_strncasecmp(fid, name, nlen) == 0) {
                *lsn = rec[2] | rec[3] << 8 | rec[4] << 16 | (uint32_t)rec[5] << 24;
                *size = rec[10] | rec[11] << 8 | rec[12] << 16 | (uint32_t)rec[13] << 24;
                return 1;
            }
            p += len;
        }
    }
    return 0;
}

/* a US file name on the European disc: 1 found */
static int eu_find(const char* path, uint32_t* lsn, uint32_t* size)
{
    char base[64];
    const char* b = path;
    size_t n = 0;
    uint8_t pvd[SECTOR];
    for (const char* q = path; *q; q++) if (*q == '\\' || *q == '/' || *q == ':') b = q + 1;
    while (b[n] && b[n] != ';' && n < sizeof(base) - 1) { base[n] = b[n]; n++; }
    base[n] = 0;
    if (!n) return 0;
    for (size_t i = 0; i < SDL_arraysize(eu_names); i++)
        if (!SDL_strcasecmp(base, eu_names[i][0])) return find_path(eu_names[i][1], lsn, size);
    if (!SDL_strcasecmp(base, "SYSEFF.ALD")) {   /* (the effects' textures, the font: SYSTEM1.AFS entry 1) */
        if (afs_entry_file("\\ENG\\SYSTEM1.AFS", 1, lsn, size)) return 1;
        host_log("cdvd: SYSEFF.ALD is not entry 1 of ENG\\SYSTEM1.AFS on this disc\n");
        return 0;
    }
    /* another place on this disc (a module, a folder of its own): the first file of the name, at most 3 folders deep */
    if (!cdvd_read_sectors(16, 1, pvd)) return 0;
    if (find_anywhere(pvd[158] | pvd[159] << 8 | pvd[160] << 16 | (uint32_t)pvd[161] << 24,
                      pvd[166] | pvd[167] << 8 | pvd[168] << 16 | (uint32_t)pvd[169] << 24, base, 3, lsn, size)) {
        host_log("cdvd: %s: found elsewhere on the European disc\n", path);
        return 1;
    }
    return 0;
}

int cdvd_find_file(const char* path, uint32_t* lsn, uint32_t* size)
{
    if (find_path(path, lsn, size)) return 1;
    return eu && eu_find(path, lsn, size);
}

/* ---------------- libcdvd API ---------------- */
int sceCdInit(int mode)   { (void)mode; ps2_poll_interrupts(); return 1; }
int sceCdMmode(int media) { (void)media; return 1; }
int sceCdDiskReady(int mode) { (void)mode; return 2; /* SCECdComplete */ }
int sceCdSync(int mode)   { (void)mode; ps2_poll_interrupts(); return 0; }
int sceCdGetError(void)   { return cd_error; }
int sceCdBreak(void)      { return 1; }
int sceCdPause(void)      { return 1; }

int sceCdSearchFile(sceCdlFILE* fp, const char* name)
{
    uint32_t lsn, size;
    if (!cdvd_find_file(name, &lsn, &size)) {
        host_log("cdvd: file not found: %s\n", name);
        return 0;
    }
    memset(fp, 0, sizeof(*fp));
    fp->lsn = lsn; fp->size = size;
    {
        const char* base = strrchr(name, '\\');
        SDL_strlcpy(fp->name, base ? base + 1 : name, sizeof(fp->name));
    }
    return 1;
}

int sceCdRead(u_int lbn, u_int sectors, void* buf, sceCdRMode* mode)
{
    (void)mode;
    cd_error = cdvd_read_sectors(lbn, sectors, buf) ? 0 : 0x30 /* SCECdErREAD */;
    ps2_poll_interrupts();
    return 1;
}

int sceCdReadClock(sceCdCLOCK* rtc)
{
    time_t t = time(NULL);
    struct tm tmv;
#ifdef _WIN32
    localtime_s(&tmv, &t);
#else
    localtime_r(&t, &tmv);
#endif
#define BCD(v) (u_char)((((v) / 10) << 4) | ((v) % 10))
    rtc->stat = 0;
    rtc->second = BCD(tmv.tm_sec);
    rtc->minute = BCD(tmv.tm_min);
    rtc->hour = BCD(tmv.tm_hour);
    rtc->pad = 0;
    rtc->day = BCD(tmv.tm_mday);
    rtc->month = BCD(tmv.tm_mon + 1);
    rtc->year = BCD(tmv.tm_year % 100);
#undef BCD
    return 1;
}

/* ---------------- streaming (sceCdSt*): sequential reads for movies ---------------- */
static uint32_t st_lsn;

int sceCdStInit(u_int bufmax, u_int bankmax, u_int iop_bufaddr) { (void)bufmax; (void)bankmax; (void)iop_bufaddr; return 1; }
int sceCdStStart(u_int lbn, sceCdRMode* mode) { (void)mode; st_lsn = lbn; return 1; }
int sceCdStStop(void) { return 1; }
int sceCdStRead(u_int size, u_int* buf, u_int mode, u_int* err)
{
    (void)mode;
    int n = cdvd_read_sectors(st_lsn, size, buf);
    st_lsn += (uint32_t)n;
    if (err) *err = n ? 0 : 0x32; /* SCECdErEOM */
    return n;
}
