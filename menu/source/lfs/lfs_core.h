// From nx2-layered (MIT; layered/lfs_core.h of its development, e4708f5), shared with it: changes made here go there too, and
// back. nx2-flow's one change: swap_out_dir, swap_out with the slot's folder given whole (nx2-flow keeps a game's saves in its
// own folder).
//
// What a game's direct program (launcher.c) and the program that puts everything back (restore.c) share: the state of a game in a
// donor's place (/nx2/.layered) and how it is undone, the copies of saves between the console and the card, and a title's
// name from its control data. Included once by each (static functions: one program each).
//
// Two hooks, both NULL in launcher.c: lfs_said gets each line written to the log, lfs_copied each file a copy is at (restore.c
// shows them on screen).
#pragma once
#pragma GCC diagnostic ignored "-Wunused-function"  // (each program uses some of these)
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <dirent.h>
#include <switch.h>

#define ROOT "sdmc:/nx2"                    // (the games' folders, their saves, the donors' saves, the state)
#define STATE ROOT "/.layered"
#define OLD_ROOT "sdmc:/nx2-relink"            // (where these were before nx2-layered was its own tool: a state left there is put
#define OLD_STATE OLD_ROOT "/.layered"         // back too)
#define CONTENTS "sdmc:/kaihen/contents"

static void (*lfs_said)(const char *line);
static void (*lfs_copied)(const char *path);

static FILE *log_file;

static void say(const char *fmt, ...) {
    char line[512];
    va_list a;
    va_start(a, fmt);
    vsnprintf(line, sizeof line, fmt, a);
    va_end(a);
    if (log_file) fputs(line, log_file), fflush(log_file);
    if (lfs_said) lfs_said(line);
}

static int exists(const char *path) {
    struct stat st;
    return stat(path, &st) == 0;
}

static int is_dir(const char *p) {
    struct stat st;
    return stat(p, &st) == 0 && S_ISDIR(st.st_mode);
}
static u64 folder_of(u64 id) { return id & ~0xFFFull; }


// ---------------------------------------------------------------- what an earlier start moved, put back
static int swap_out(u64 donor_folder, const char *game, int slot, const char *root);  // (the saves: below)
// A game's saves on the card, one of nine slots (Donor options): slot 1 is /nx2/<game>/save-lfs, slot N save-lfs-N.
static void slot_dir_at(char *out, size_t size, const char *root, const char *game, int slot) {
    if (slot <= 1 || slot > 9) snprintf(out, size, "%s/%s/save-lfs", root, game);
    else snprintf(out, size, "%s/%s/save-lfs-%d", root, game, slot);
}
static void slot_dir(char *out, size_t size, const char *game, int slot) { slot_dir_at(out, size, ROOT, game, slot); }
// The launcher's additions taken out of a game's code in kaiHEN's folder, before the code goes back to the game's folder (home):
// the sdk with the name filter needing no service (the launcher moved it in from home/ngc-sdk.nso and set the game's own aside as
// sdk.nx2): it goes back to home, and the game's own back in place. The main.npdm.srs.<hex> mark (the system resource size, for
// the modified kaiHEN), which the launcher makes anew at each start, is removed. And from the first try at the filter (a module
// in a subsdk slot whose stub was set aside as <slot>.stub.nx2), the module removed and the stub given back. Nothing else.
static void stand_in_out(const char *exefs, const char *home) {
    char sdk[400], aside[400], kept[400];
    snprintf(sdk, sizeof sdk, "%s/sdk", exefs), snprintf(aside, sizeof aside, "%s/sdk.nx2", exefs);
    snprintf(kept, sizeof kept, "%s/ngc-sdk.nso", home);
    if (exists(aside)) {
        if (exists(sdk) && (exists(kept) ? remove(sdk) : rename(sdk, kept))) say("  %s not moved back to %s\n", sdk, kept);
        if (rename(aside, sdk)) say("  %s not put back as %s\n", aside, sdk);
    }
    DIR *d = opendir(exefs);
    if (!d) return;
    char names[10][64];
    int n = 0;
    struct dirent *e;
    while ((e = readdir(d)) && n < 10) {
        const size_t len = strlen(e->d_name);
        if ((len > 9 && !strcmp(e->d_name + len - 9, ".stub.nx2")) || !strncmp(e->d_name, "main.npdm.srs.", 14))
            snprintf(names[n++], sizeof names[0], "%s", e->d_name);
    }
    closedir(d);
    for (int k = 0; k < n; k++) {
        char from[400], to[400];
        snprintf(from, sizeof from, "%s/%s", exefs, names[k]);
        if (!strncmp(names[k], "main.npdm.srs.", 14)) {
            remove(from);
            continue;
        }
        const size_t len = strlen(names[k]);
        snprintf(to, sizeof to, "%s/%.*s", exefs, (int)(len - 9), names[k]);  // (the module: "subsdk9")
        remove(to);
        snprintf(to, sizeof to, "%s/%.*s", exefs, (int)(len - 4), names[k]);  // (its stub: "subsdk9.stub")
        if (rename(from, to)) say("  %s not put back as %s\n", from, to);
    }
}
static int put_back_at(const char *state, const char *root) {
    FILE *f = fopen(state, "r");
    if (!f) return 0;
    char game[64] = {0};
    unsigned long long folder = 0, donor = 0;
    int kept = 0, saves = 0, slot = 1;
    // (game, its folder in kaiHEN's, the donor's mods set aside, the donor, saves swapped, the save slot; the last three and the
    // last one were added later: a state without them is read as no saves, and slot 1)
    const int got = fscanf(f, "%63s %llx %d %llx %d %d", game, &folder, &kept, &donor, &saves, &slot);
    fclose(f);
    if (got != 3 && got != 5 && got != 6) {
        say("the state file %s can't be read: left as it is\n", state);
        return -1;
    }
    if (got == 3) donor = folder, saves = 0;  // (a state written before saves were swapped)
    char at[256], home[256], from[256], to[256];
    snprintf(at, sizeof at, CONTENTS "/%016llx", folder);
    snprintf(home, sizeof home, "%s/%s", root, game);
    int bad = 0;
    snprintf(from, sizeof from, "%s/exefs", at), snprintf(to, sizeof to, "%s/exefs", home);
    stand_in_out(from, home);  // (the launcher's additions to the game's code, out first)
    if (exists(from) && rename(from, to)) say("  %s not moved back to %s\n", from, to), bad = 1;
    snprintf(from, sizeof from, "%s/romfs.bin", at), snprintf(to, sizeof to, "%s/romfs.bin", home);
    if (exists(from) && rename(from, to)) say("  %s not moved back to %s\n", from, to), bad = 1;
    snprintf(from, sizeof from, "%s/romfs.whole", at), snprintf(to, sizeof to, "%s/romfs.whole", home);  // (its mark, when it has one)
    // (an empty mark: when the game's folder has one already, the one in kaiHEN's folder is only taken out. Moved over it, the
    // rename failed and the mark stayed in the title's place, to be set aside as that title's own mods at the next start)
    if (exists(from) && (exists(to) ? remove(from) : rename(from, to))) say("  %s not moved back to %s\n", from, to), bad = 1;
    snprintf(from, sizeof from, "%s/romfs.replace", at), snprintf(to, sizeof to, "%s/romfs.replace", home);  // (its mark, when it has one)
    if (exists(from) && (exists(to) ? remove(from) : rename(from, to))) say("  %s not moved back to %s\n", from, to), bad = 1;
    snprintf(from, sizeof from, "%s/romfs.layer.bin", at), snprintf(to, sizeof to, "%s/romfs.layer.bin", home);  // (its layer)
    if (exists(from) && rename(from, to)) say("  %s not moved back to %s\n", from, to), bad = 1;
    snprintf(from, sizeof from, "%s/romfs", at), snprintf(to, sizeof to, "%s/romfs", home);  // (its loose files)
    if (is_dir(from) && rename(from, to)) say("  %s not moved back to %s\n", from, to), bad = 1;
    if (!bad) {
        rmdir(at);
        if (kept) {
            snprintf(from, sizeof from, "%s.kept", at);
            if (rename(from, at)) say("  the donor's own mods, %s, not put back as %s\n", from, at), bad = 1;
        }
    }
    say("%s's code and files %s from the place of %016llx\n", game, bad ? "NOT all moved back" : "moved back", folder);
    // (the game's saves, played in the donor's: copied to the card, and the donor's own put back. If that fails the state stays,
    // and the next start tries again: the donor's own saves are never left lost)
    if (saves && swap_out(donor, game, slot, root) < 0) bad = 1;
    if (!bad) remove(state);
    return bad ? -1 : 0;
}
// what an earlier start moved, put back: its state, and one left in the old place by an earlier version
static int put_back(void) {
    const int a = put_back_at(STATE, ROOT);
    const int b = put_back_at(OLD_STATE, OLD_ROOT);
    return a < 0 || b < 0 ? -1 : 0;
}
static int state_left(void) { return exists(STATE) || exists(OLD_STATE); }
// nx2-flow (another program) starts games the same way and keeps its own state: while it has a game in a title's place, that
// title's saves are the game's, swapped in by nx2-flow. Nothing here moves or copies anything then (a copy of them would be taken
// as the title's own); nx2-flow puts its state back when it starts.
#define FLOW_STATE "sdmc:/nx2-flow/.layered"
static int flow_busy(void) { return exists(FLOW_STATE); }

static NsApplicationControlData *ctl;
static const size_t ctl_size = 0x4000 + (4u << 20);  // (a Switch 2 title's is larger than a Switch's: runtime/control.c)
static int control_of(u64 id, NsApplicationControlSource src) {
    if (!ctl && !(ctl = malloc(ctl_size))) return 0;
    u64 size = 0;
    u32 unknown = 0;
    Result rc = nsGetApplicationControlData2(src, id, ctl, ctl_size, 0, 1, &size, &unknown);  // (the Switch 2 Edition's first)
    if (R_FAILED(rc) || size < sizeof ctl->nacp) size = 0, rc = nsGetApplicationControlData2(src, id, ctl, ctl_size, 0, 0, &size, &unknown);
    if (R_FAILED(rc) || size < sizeof ctl->nacp) size = 0, rc = nsGetApplicationControlData(src, id, ctl, ctl_size, &size);
    return R_SUCCEEDED(rc) && size >= sizeof ctl->nacp;
}

// Raw DEFLATE (RFC 1951), only to read a game's name: a newer game keeps its names in its control data compressed so
// (TitlesDataFormat 1). After Mark Adler's puff.
typedef struct {
    const u8 *in;
    size_t inlen, inpos;
    u32 bitbuf, bitcnt;
    u8 *out;
    size_t outlen, outpos;
    int err;
} Inf;
typedef struct {
    short count[16], symbol[288];
} Huff;
static int inf_bits(Inf *s, u32 need) {
    u32 val = s->bitbuf;
    while (s->bitcnt < need) {
        if (s->inpos >= s->inlen) return s->err = 1, 0;
        val |= (u32)s->in[s->inpos++] << s->bitcnt;
        s->bitcnt += 8;
    }
    s->bitbuf = val >> need, s->bitcnt -= need;
    return (int)(val & ((1u << need) - 1));
}
static int inf_construct(Huff *h, const short *length, int n) {
    short offs[16];
    for (int len = 0; len < 16; len++) h->count[len] = 0;
    for (int sym = 0; sym < n; sym++) h->count[length[sym]]++;
    if (h->count[0] == n) return 0;
    int left = 1;
    for (int len = 1; len < 16; len++) {
        left <<= 1, left -= h->count[len];
        if (left < 0) return left;
    }
    offs[1] = 0;
    for (int len = 1; len < 15; len++) offs[len + 1] = offs[len] + h->count[len];
    for (int sym = 0; sym < n; sym++)
        if (length[sym]) h->symbol[offs[length[sym]]++] = (short)sym;
    return left;
}
static int inf_decode(Inf *s, const Huff *h) {
    int code = 0, first = 0, index = 0;
    for (int len = 1; len < 16; len++) {
        code |= inf_bits(s, 1);
        const int count = h->count[len];
        if (code - count < first) return h->symbol[index + (code - first)];
        index += count, first += count, first <<= 1, code <<= 1;
    }
    return s->err = 1, -1;
}
static int inf_codes(Inf *s, const Huff *lencode, const Huff *distcode) {
    static const short lbase[29] = {3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
    static const short lext[29] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
    static const short dbase[30] = {1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097,
                                    6145, 8193, 12289, 16385, 24577};
    static const short dext[30] = {0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};
    for (;;) {
        int sym = inf_decode(s, lencode);
        if (s->err || sym < 0) return -1;
        if (sym < 256) {
            if (s->outpos >= s->outlen) return -1;
            s->out[s->outpos++] = (u8)sym;
        } else if (sym == 256) {
            return 0;
        } else {
            sym -= 257;
            if (sym >= 29) return -1;
            const int len = lbase[sym] + inf_bits(s, lext[sym]);
            const int dsym = inf_decode(s, distcode);
            if (s->err || dsym < 0 || dsym >= 30) return -1;
            const size_t dist = (size_t)(dbase[dsym] + inf_bits(s, dext[dsym]));
            if (s->err || dist > s->outpos || s->outpos + (size_t)len > s->outlen) return -1;
            for (int k = 0; k < len; k++, s->outpos++) s->out[s->outpos] = s->out[s->outpos - dist];
        }
    }
}
static int inflate_raw(const u8 *in, size_t inlen, u8 *out, size_t outlen) {
    Inf s = {in, inlen, 0, 0, 0, out, outlen, 0, 0};
    static Huff lencode, distcode;
    static short lengths[320];
    int last;
    do {
        last = inf_bits(&s, 1);
        const int type = inf_bits(&s, 2);
        if (s.err) return -1;
        if (type == 0) {  // stored
            s.bitbuf = 0, s.bitcnt = 0;
            if (s.inpos + 4 > s.inlen) return -1;
            const u32 len = s.in[s.inpos] | (u32)s.in[s.inpos + 1] << 8;
            s.inpos += 4;
            if (s.inpos + len > s.inlen || s.outpos + len > s.outlen) return -1;
            memcpy(s.out + s.outpos, s.in + s.inpos, len);
            s.inpos += len, s.outpos += len;
        } else if (type == 1) {  // fixed codes
            int k = 0;
            for (; k < 144; k++) lengths[k] = 8;
            for (; k < 256; k++) lengths[k] = 9;
            for (; k < 280; k++) lengths[k] = 7;
            for (; k < 288; k++) lengths[k] = 8;
            inf_construct(&lencode, lengths, 288);
            for (k = 0; k < 30; k++) lengths[k] = 5;
            inf_construct(&distcode, lengths, 30);
            if (inf_codes(&s, &lencode, &distcode)) return -1;
        } else if (type == 2) {  // dynamic codes
            static const short order[19] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};
            const int nlen = inf_bits(&s, 5) + 257, ndist = inf_bits(&s, 5) + 1, ncode = inf_bits(&s, 4) + 4;
            if (s.err || nlen > 286 || ndist > 30) return -1;
            int k = 0;
            for (; k < ncode; k++) lengths[order[k]] = (short)inf_bits(&s, 3);
            for (; k < 19; k++) lengths[order[k]] = 0;
            if (inf_construct(&lencode, lengths, 19) != 0) return -1;
            for (k = 0; k < nlen + ndist;) {
                int sym = inf_decode(&s, &lencode);
                if (s.err || sym < 0) return -1;
                if (sym < 16) {
                    lengths[k++] = (short)sym;
                } else {
                    int len = 0;
                    if (sym == 16) {
                        if (!k) return -1;
                        len = lengths[k - 1], sym = 3 + inf_bits(&s, 2);
                    } else if (sym == 17) {
                        sym = 3 + inf_bits(&s, 3);
                    } else {
                        sym = 11 + inf_bits(&s, 7);
                    }
                    if (k + sym > nlen + ndist) return -1;
                    while (sym--) lengths[k++] = (short)len;
                }
            }
            if (lengths[256] == 0) return -1;
            if (inf_construct(&lencode, lengths, nlen) < 0 || inf_construct(&distcode, lengths + nlen, ndist) < 0) return -1;
            if (inf_codes(&s, &lencode, &distcode)) return -1;
        } else {
            return -1;
        }
    } while (!last);
    return (int)s.outpos;
}

// a title's name as the console keeps it (its cached control data), or empty
static void name_of(u64 id, char *out, size_t size) {
    out[0] = 0;
    if (!control_of(id, NsApplicationControlSource_CacheOnly) && !control_of(id, NsApplicationControlSource_Storage)) return;
    static NacpLanguageEntry names[32];
    const NacpLanguageEntry *list = ctl->nacp.lang_data.lang;
    int count = 16;
    if (ctl->nacp.titles_data_format == 1) {
        const u32 packed = ctl->nacp.lang_data.compressed_data.buffer_size;
        if (packed > sizeof ctl->nacp.lang_data.compressed_data.buffer) return;
        const int got = inflate_raw(ctl->nacp.lang_data.compressed_data.buffer, packed, (u8 *)names, sizeof names);
        if (got < (int)sizeof(NacpLanguageEntry)) return;
        list = names, count = got / (int)sizeof(NacpLanguageEntry);
    }
    for (int k = 0; k < count; k++)
        if (list[k].name[0]) {
            snprintf(out, size, "%.*s", (int)sizeof list[k].name, list[k].name);
            return;
        }
}

// ---------------------------------------------------------------- the donor's saves, copied read-only
static u8 buf[1 << 20];
static int copy_errors;  // (counted by the copies below: a copy with any is not trusted)
static void copy_dir(FsFileSystem *fs, const char *from, const char *to, int depth) {
    if (depth > 16) return;
    mkdir(to, 0777);
    FsDir d;
    if (R_FAILED(fsFsOpenDirectory(fs, from, FsDirOpenMode_ReadDirs | FsDirOpenMode_ReadFiles, &d))) {
        copy_errors++;
        return;
    }
    static FsDirectoryEntry list[128];
    s64 total = 0, n = 0;
    FsDirectoryEntry e[32];
    while (R_SUCCEEDED(fsDirRead(&d, &n, 32, e)) && n > 0)
        for (s64 k = 0; k < n; k++)
            if (total < 128) list[total++] = e[k];
            else copy_errors++;  // (more than this copies: not trusted)
    fsDirClose(&d);
    FsDirectoryEntry mine[128];
    memcpy(mine, list, sizeof(FsDirectoryEntry) * total);
    for (s64 k = 0; k < total; k++) {
        char src[FS_MAX_PATH], dst[FS_MAX_PATH];
        snprintf(src, sizeof src, "%s%s%s", from, from[strlen(from) - 1] == '/' ? "" : "/", mine[k].name);
        snprintf(dst, sizeof dst, "%s/%s", to, mine[k].name);
        if (mine[k].type == FsDirEntryType_Dir) {
            copy_dir(fs, src, dst, depth + 1);
            continue;
        }
        if (lfs_copied) lfs_copied(src);
        FsFile f;
        if (R_FAILED(fsFsOpenFile(fs, src, FsOpenMode_Read, &f))) {
            copy_errors++;
            continue;
        }
        FILE *out = fopen(dst, "wb");
        s64 size = 0, at = 0;
        fsFileGetSize(&f, &size);
        while (out && at < size) {
            u64 got = 0;
            const u64 take = (u64)(size - at) < sizeof buf ? (u64)(size - at) : sizeof buf;
            if (R_FAILED(fsFileRead(&f, at, buf, take, FsReadOption_None, &got)) || !got) break;
            if (fwrite(buf, 1, got, out) != got) break;
            at += (s64)got;
        }
        if (!out || at != size) copy_errors++;
        if (out) fclose(out);
        fsFileClose(&f);
    }
}

// ---------------------------------------------------------------- the game's saves, kept on the card (EXPERIMENTAL)
// LayeredFS serves a game's code and files, not its saves: the console knows the game as the donor, and the game saves into the
// donor's saves. So, around each run in a donor's place (never when the game runs in its own: its saves are its own):
//   before: the donor's saves, user by user, copied to the card (.donor-saves/<donor>/current/), and only if every copy is whole,
//           each one emptied and given the game's saves from /nx2/<game>/save-lfs/<user>/ (empty: the game starts anew);
//   after (the next start of any of these programs, put_back): each donor save copied to the game's folder on the card (to a new
//           folder, which then takes the old one's place), and the donor's own put back from .donor-saves/<donor>/current/.
// A user with no save of the donor's yet gets one when the game makes it; it is copied out the same way. Files are committed one
// by one (a save's journal holds only so much). <folder>/nosaveswap in the game's folder turns this off.
static void rm_tree(const char *path) {
    struct stat st;
    if (stat(path, &st)) return;
    if (!S_ISDIR(st.st_mode)) {
        remove(path);
        return;
    }
    for (int guard = 0; guard < 4096; guard++) {  // (one entry at a time: a folder isn't changed while it is being read)
        DIR *d = opendir(path);
        if (!d) break;
        char next[FS_MAX_PATH] = {0};
        struct dirent *e;
        while ((e = readdir(d)))
            if (strcmp(e->d_name, ".") && strcmp(e->d_name, "..")) {
                snprintf(next, sizeof next, "%s/%s", path, e->d_name);
                break;
            }
        closedir(d);
        if (!next[0]) break;
        rm_tree(next);
    }
    rmdir(path);
}
static void copy_in(FsFileSystem *fs, const char *from, const char *to, int depth) {
    if (depth > 16) return;
    DIR *d = opendir(from);
    if (!d) {
        copy_errors++;
        return;
    }
    struct dirent *e;
    while ((e = readdir(d))) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        char src[FS_MAX_PATH], dst[FS_MAX_PATH];
        snprintf(src, sizeof src, "%s/%s", from, e->d_name);
        snprintf(dst, sizeof dst, "%s%s%s", to, to[strlen(to) - 1] == '/' ? "" : "/", e->d_name);
        struct stat st;
        if (stat(src, &st)) {
            copy_errors++;
            continue;
        }
        if (S_ISDIR(st.st_mode)) {
            fsFsCreateDirectory(fs, dst);
            copy_in(fs, src, dst, depth + 1);
            continue;
        }
        if (lfs_copied) lfs_copied(src);
        FILE *in = fopen(src, "rb");
        FsFile f;
        if (!in || (fsFsDeleteFile(fs, dst), R_FAILED(fsFsCreateFile(fs, dst, st.st_size, 0))) ||
            R_FAILED(fsFsOpenFile(fs, dst, FsOpenMode_Write, &f))) {
            copy_errors++;
            if (in) fclose(in);
            continue;
        }
        s64 at = 0;
        size_t n;
        while ((n = fread(buf, 1, sizeof buf, in)) > 0) {
            if (R_FAILED(fsFileWrite(&f, at, buf, n, FsWriteOption_None))) {
                copy_errors++;
                break;
            }
            at += (s64)n;
        }
        if (at != st.st_size) copy_errors++;
        fsFileClose(&f);
        fclose(in);
        if (R_FAILED(fsFsCommit(fs))) copy_errors++;
    }
    closedir(d);
}
// the donor's account saves (one per user), or how many there are
static int donor_saves(u64 donor_folder, FsSaveDataInfo *out, int max) {
    FsSaveDataInfoReader reader;
    if (R_FAILED(fsOpenSaveDataInfoReader(&reader, FsSaveDataSpaceId_User))) return -1;
    FsSaveDataInfo info[32];
    int found = 0;
    for (;;) {
        s64 n = 0;
        if (R_FAILED(fsSaveDataInfoReaderRead(&reader, info, 32, &n)) || n <= 0) break;
        for (s64 k = 0; k < n; k++)
            if (folder_of(info[k].application_id) == folder_of(donor_folder) && info[k].save_data_type == FsSaveDataType_Account && found < max)
                out[found++] = info[k];
    }
    fsSaveDataInfoReaderClose(&reader);
    return found;
}
static Result open_save(const FsSaveDataInfo *i, int writable, FsFileSystem *fs) {
    FsSaveDataAttribute attr = {0};
    attr.application_id = i->application_id, attr.uid = i->uid, attr.save_data_type = FsSaveDataType_Account;
    attr.save_data_rank = FsSaveDataRank_Primary, attr.save_data_index = i->save_data_index;
    return writable ? fsOpenSaveDataFileSystem(fs, FsSaveDataSpaceId_User, &attr) : fsOpenReadOnlySaveDataFileSystem(fs, FsSaveDataSpaceId_User, &attr);
}
static void user_dir(char *out, size_t size, const char *base, const FsSaveDataInfo *i) {
    snprintf(out, size, "%s/%016llx%016llx", base, (unsigned long long)i->uid.uid[1], (unsigned long long)i->uid.uid[0]);
}

// after the run (from put_back): the game's saves to the card, the donor's own back
static int swap_out_dir(u64 donor_folder, const char *home, const char *root);
static int swap_out(u64 donor_folder, const char *game, int slot, const char *root) {
    char home[256];
    slot_dir_at(home, sizeof home, root, game, slot);
    return swap_out_dir(donor_folder, home, root);
}
// (nx2-flow: the same, with the slot's folder given whole. root holds .donor-saves/)
static int swap_out_dir(u64 donor_folder, const char *home, const char *root) {
    static FsSaveDataInfo users[16];
    const int n = donor_saves(donor_folder, users, 16);
    if (n < 0) {
        say("saves: the system's list of saves can't be read: the swap stays, to be undone on the next start\n");
        return -1;
    }
    char cur[256];
    snprintf(cur, sizeof cur, "%s/.donor-saves/%016llx/current", root, (unsigned long long)folder_of(donor_folder));
    mkdir(home, 0777);
    int bad = 0;
    for (int k = 0; k < n; k++) {
        char to[256], fresh[272], was[256];
        user_dir(to, sizeof to, home, &users[k]);
        snprintf(fresh, sizeof fresh, "%s.new", to);
        user_dir(was, sizeof was, cur, &users[k]);
        FsFileSystem fs;
        rm_tree(fresh);
        copy_errors = 0;
        if (R_FAILED(open_save(&users[k], 0, &fs))) copy_errors++;
        else copy_dir(&fs, "/", fresh, 0), fsFsClose(&fs);
        if (copy_errors) {
            say("saves: the game's save of a user couldn't be copied out whole: kept in the donor's for now\n");
            rm_tree(fresh);
            bad = 1;
            continue;
        }
        // (the save the card had before is kept one more time, <user>.prev: a run that went wrong doesn't take the last good one)
        char prev[280];
        snprintf(prev, sizeof prev, "%s.prev", to);
        rm_tree(prev);
        if (exists(to) && rename(to, prev)) {
            say("saves: %s couldn't be set aside as %s\n", to, prev);
            rm_tree(fresh);
            bad = 1;
            continue;
        }
        if (rename(fresh, to)) {
            say("saves: %s couldn't take the place of %s\n", fresh, to);
            if (exists(prev)) rename(prev, to);
            bad = 1;
            continue;
        }
        // the donor's own back (empty if the user had none before: the game made it)
        if (R_FAILED(open_save(&users[k], 1, &fs))) {
            say("saves: the donor's save of a user can't be opened to write: its own isn't put back yet\n");
            bad = 1;
            continue;
        }
        copy_errors = 0;
        fsFsCleanDirectoryRecursively(&fs, "/");
        if (exists(was)) copy_in(&fs, was, "/", 0);
        fsFsCommit(&fs);
        fsFsClose(&fs);
        if (copy_errors) say("saves: the donor's own save of a user went back with %d errors (its copy is in %s)\n", copy_errors, was), bad = 1;
    }
    say("saves: %s for %d user(s): the game's copied to %s, the donor's own put back\n", bad ? "NOT all done" : "done", n, home);
    return bad ? -1 : 0;
}
