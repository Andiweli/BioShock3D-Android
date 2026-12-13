/*
 * IFileMgr / IFile mapped onto a host directory.
 */
#include "brew.h"
#include <stdio.h>
#include <stdlib.h>
#include <ctype.h>
#include <dirent.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>
#include <errno.h>

#define _OFM_READ       0x0001
#define _OFM_READWRITE  0x0002
#define _OFM_CREATE     0x0004
#define _OFM_APPEND     0x0008

#define EFILEEXISTS     0x0100
#define EFILENOEXISTS   0x0101

static char g_root[512];
static uint32_t g_fm_vtbl, g_file_vtbl;
static uint32_t g_last_error;

typedef struct {
    BObj base;
    FILE *fp;
    uint32_t mode;
    char path[256];
} BFile;

typedef struct {
    BObj base;
    DIR *dir;
    char dirpath[512];
    char prefix[256];
} BFileMgr;

/* map a BREW path ("fs:/~/x", "x", "/x") to a host path (case-insensitive lookup) */
static void map_path(const char *in, char *out, size_t n)
{
    const char *p = in;
    if (!strncmp(p, "fs:/~/", 6)) p += 6;
    else if (!strncmp(p, "fs:/~", 5)) p += 5;
    else if (!strncmp(p, "fs:/", 4)) p += 4;
    while (*p == '/') p++;
    char rel[256];
    size_t k = 0;
    for (; *p && k < sizeof rel - 1; p++) rel[k++] = (*p == '\\') ? '/' : *p;
    rel[k] = 0;
    snprintf(out, n, "%s/%s", g_root, rel);
    struct stat st;
    if (stat(out, &st) == 0) return;
    /* case-insensitive match of the last component */
    char dirp[512];
    snprintf(dirp, sizeof dirp, "%s", out);
    char *slash = strrchr(dirp, '/');
    if (!slash) return;
    *slash = 0;
    const char *base = slash + 1;
    DIR *d = opendir(dirp);
    if (!d) return;
    struct dirent *e;
    while ((e = readdir(d))) {
        if (!strcasecmp(e->d_name, base)) {
            snprintf(out, n, "%s/%s", dirp, e->d_name);
            break;
        }
    }
    closedir(d);
}

/* ---------------- IFile ---------------- */
static uint64_t f_addref(uint32_t *a) { BFile *f = (BFile *)H(a[0]); return RET(++f->base.refs); }
static uint64_t f_release(uint32_t *a)
{
    BFile *f = (BFile *)H(a[0]);
    if (f->base.refs == 0) return 0;          /* double release by the game */
    if (--f->base.refs == 0) {
        if (f->fp) fclose(f->fp);
        f->fp = NULL;                         /* object memory is kept (zombie) */
        return 0;
    }
    return RET(f->base.refs);
}
static uint64_t f_readable(uint32_t *a)
{
    if (a[1]) brew_defer(a[1], a[2]);
    return 0;
}
static uint64_t f_read(uint32_t *a)
{
    BFile *f = (BFile *)H(a[0]);
    if (!f->fp) return RET(0);
    size_t n = fread(H(a[1]), 1, a[2], f->fp);
    return RET((uint32_t)n);
}
static uint64_t f_cancel(uint32_t *a) { (void)a; return 0; }
static uint64_t f_write(uint32_t *a)
{
    BFile *f = (BFile *)H(a[0]);
    if (!f->fp) return RET(0);
    size_t n = fwrite(H(a[1]), 1, a[2], f->fp);
    fflush(f->fp);
    return RET((uint32_t)n);
}
static void fill_fileinfo(uint32_t fi, const char *name, uint32_t size, int isdir)
{
    memset(H(fi), 0, 76);
    U8(fi) = isdir ? 0x10 : 0;
    wr32(fi + 8, size);
    strncpy((char *)H(fi + 12), name, 63);
}
static uint64_t f_getinfo(uint32_t *a)
{
    BFile *f = (BFile *)H(a[0]);
    struct stat st;
    uint32_t size = 0;
    if (f->fp) { fflush(f->fp); if (fstat(fileno(f->fp), &st) == 0) size = (uint32_t)st.st_size; }
    const char *nm = strrchr(f->path, '/');
    if (a[1]) fill_fileinfo(a[1], nm ? nm + 1 : f->path, size, 0);
    return RET(SUCCESS);
}
static uint64_t f_seek(uint32_t *a)
{
    BFile *f = (BFile *)H(a[0]);
    if (!f->fp) return RET(EFAILED);
    int whence = a[1] == 0 ? SEEK_SET : (a[1] == 1 ? SEEK_END : SEEK_CUR);
    if (fseek(f->fp, (long)(int32_t)a[2], whence) != 0) return RET(EFAILED);
    return RET(SUCCESS);
}
static uint64_t f_truncate(uint32_t *a)
{
    BFile *f = (BFile *)H(a[0]);
    if (!f->fp) return RET(EFAILED);
    fflush(f->fp);
    if (ftruncate(fileno(f->fp), a[1]) != 0) return RET(EFAILED);
    return RET(SUCCESS);
}

/* ---------------- IFileMgr ---------------- */
static uint64_t fm_addref(uint32_t *a) { BObj *o = (BObj *)H(a[0]); return RET(++o->refs); }
static uint64_t fm_release(uint32_t *a)
{
    BFileMgr *m = (BFileMgr *)H(a[0]);
    if (m->base.refs == 0) return 0;
    if (--m->base.refs == 0) {
        if (m->dir) closedir(m->dir);
        m->dir = NULL;
        return 0;
    }
    return RET(m->base.refs);
}
static uint64_t fm_openfile(uint32_t *a)
{
    const char *name = (const char *)H(a[1]);
    uint32_t mode = a[2];
    char path[512];
    map_path(name, path, sizeof path);
    const char *fm;
    struct stat st;
    int exists = stat(path, &st) == 0;
    if (mode & _OFM_CREATE) {
        if (exists) { g_last_error = EFILEEXISTS; return 0; }
        fm = "w+b";
    } else if (mode & (_OFM_READWRITE | _OFM_APPEND)) {
        if (!exists) { g_last_error = EFILENOEXISTS; return 0; }
        fm = "r+b";
    } else {
        if (!exists) { g_last_error = EFILENOEXISTS; if (rt_verbose) LOG("OpenFile(%s) not found", name); return 0; }
        fm = "rb";
    }
    FILE *fp = fopen(path, fm);
    if (!fp) { g_last_error = EFAILED; return 0; }
    if (mode & _OFM_APPEND) fseek(fp, 0, SEEK_END);
    BFile *f = (BFile *)bobj_new(g_file_vtbl, sizeof(BFile), 0x46494c45);
    f->fp = fp;
    f->mode = mode;
    snprintf(f->path, sizeof f->path, "%s", path);
    if (rt_verbose) LOG("OpenFile(%s, %x) -> %08x", name, mode, G(f));
    return RET(G(f));
}
static uint64_t fm_getinfo(uint32_t *a)
{
    char path[512];
    map_path((const char *)H(a[1]), path, sizeof path);
    struct stat st;
    if (stat(path, &st) != 0) { g_last_error = EFILENOEXISTS; return RET(EFILENOEXISTS); }
    if (a[2]) fill_fileinfo(a[2], (const char *)H(a[1]), (uint32_t)st.st_size, S_ISDIR(st.st_mode));
    return RET(SUCCESS);
}
static uint64_t fm_remove(uint32_t *a)
{
    char path[512];
    map_path((const char *)H(a[1]), path, sizeof path);
    if (unlink(path) != 0) return RET(EFILENOEXISTS);
    return RET(SUCCESS);
}
static uint64_t fm_mkdir(uint32_t *a)
{
    char path[512];
    map_path((const char *)H(a[1]), path, sizeof path);
    if (mkdir(path, 0755) != 0 && errno != EEXIST) return RET(EFAILED);
    return RET(SUCCESS);
}
static uint64_t fm_rmdir(uint32_t *a)
{
    char path[512];
    map_path((const char *)H(a[1]), path, sizeof path);
    if (rmdir(path) != 0) return RET(EFAILED);
    return RET(SUCCESS);
}
static uint64_t fm_test(uint32_t *a)
{
    char path[512];
    map_path((const char *)H(a[1]), path, sizeof path);
    struct stat st;
    int ok = stat(path, &st) == 0;
    if (rt_verbose) LOG("FileMgr_Test(%s) -> %s", (const char *)H(a[1]), ok ? "exists" : "missing");
    if (!ok) { g_last_error = EFILENOEXISTS; return RET(EFILENOEXISTS); }
    return RET(SUCCESS);
}
static uint64_t fm_getfreespace(uint32_t *a)
{
    if (a[1]) wr32(a[1], 64u << 20);
    return RET(64u << 20);
}
static uint64_t fm_getlasterror(uint32_t *a) { (void)a; return RET(g_last_error); }
static uint64_t fm_enuminit(uint32_t *a)
{
    BFileMgr *m = (BFileMgr *)H(a[0]);
    if (m->dir) { closedir(m->dir); m->dir = NULL; }
    map_path((const char *)H(a[1]), m->dirpath, sizeof m->dirpath);
    snprintf(m->prefix, sizeof m->prefix, "%s", (const char *)H(a[1]));
    m->base.pad = a[2]; /* bDirs */
    m->dir = opendir(m->dirpath);
    return RET(m->dir ? SUCCESS : EFAILED);
}
static uint64_t fm_enumnext(uint32_t *a)
{
    BFileMgr *m = (BFileMgr *)H(a[0]);
    if (!m->dir) return 0;
    struct dirent *e;
    while ((e = readdir(m->dir))) {
        if (e->d_name[0] == '.') continue;
        char p[1024];
        snprintf(p, sizeof p, "%s/%s", m->dirpath, e->d_name);
        struct stat st;
        if (stat(p, &st) != 0) continue;
        if ((S_ISDIR(st.st_mode) != 0) != (m->base.pad != 0)) continue;
        char nm[300];
        size_t pl = strlen(m->prefix);
        if (pl && m->prefix[pl - 1] != '/') snprintf(nm, sizeof nm, "%s/%s", m->prefix, e->d_name);
        else snprintf(nm, sizeof nm, "%s%s", m->prefix, e->d_name);
        if (a[1]) fill_fileinfo(a[1], nm, (uint32_t)st.st_size, S_ISDIR(st.st_mode));
        return RET(1);
    }
    return 0;
}
static uint64_t fm_rename(uint32_t *a)
{
    char p1[512], p2[512];
    map_path((const char *)H(a[1]), p1, sizeof p1);
    map_path((const char *)H(a[2]), p2, sizeof p2);
    return RET(rename(p1, p2) == 0 ? SUCCESS : EFAILED);
}

void brew_files_init(const char *root)
{
    snprintf(g_root, sizeof g_root, "%s", root);
    static const HleSlot fs[] = {
        { 0, f_addref, "AddRef" }, { 1, f_release, "Release" }, { 2, f_readable, "Readable" },
        { 3, f_read, "Read" }, { 4, f_cancel, "Cancel" }, { 5, f_write, "Write" },
        { 6, f_getinfo, "GetInfo" }, { 7, f_seek, "Seek" }, { 8, f_truncate, "Truncate" },
        { 0, NULL, NULL }
    };
    g_file_vtbl = hle_vtbl("IFile", fs, 16);
    static const HleSlot ms[] = {
        { 0, fm_addref, "AddRef" }, { 1, fm_release, "Release" }, { 2, fm_openfile, "OpenFile" },
        { 3, fm_getinfo, "GetInfo" }, { 4, fm_remove, "Remove" }, { 5, fm_mkdir, "MkDir" },
        { 6, fm_rmdir, "RmDir" }, { 7, fm_test, "Test" }, { 8, fm_getfreespace, "GetFreeSpace" },
        { 9, fm_getlasterror, "GetLastError" }, { 10, fm_enuminit, "EnumInit" },
        { 11, fm_enumnext, "EnumNext" }, { 12, fm_rename, "Rename" },
        { 0, NULL, NULL }
    };
    g_fm_vtbl = hle_vtbl("IFileMgr", ms, 24);
}

uint32_t brew_new_filemgr(void)
{
    return G(bobj_new(g_fm_vtbl, sizeof(BFileMgr), 0x0102d575));
}
