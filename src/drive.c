// SPDX-License-Identifier: GPL-2.0-or-later
// Copyright (c) 2026 Parrot Cart contributors
//
// drive.c -- a 1541 at its DOS's level (drive.h): the files, the directory,
// the command and error channel, relative files and blocks read by track and
// sector, from a .d64 image in memory. It answers what the drive's DOS 2.6
// answers, byte for byte where a program can see it (test/drive.c has what a
// real one sent, asked in MAME). The disk is write protected: whatever would
// write gets "26,WRITE PROTECT ON", as with a tab over the disk's notch.
//
// A program for the drive's own processor (M-E and its like) can't run here:
// drive_code_runs counts them, and the plugin tells the person.
#include <string.h>
#include "drive.h"

#define DEVICE   8
#define DOS_RAM  0x800                  // the 1541's memory
#define CMD_MAX  42                     // the 1541's command buffer
#define SP       0xa0                   // what pads a name

static const uint8_t *disk;
// the program loaded last, where the DOS keeps it: LOAD"*" again gets it, and
// a loader may write another one there (M-W)
#define last_t mem[0x7e]
#define last_s mem[0x26f]
static const uint8_t *errs;             // an error byte a sector, or NULL
static int tracks;
static uint8_t *mem;

uint32_t drive_code_runs, drive_bytes;
bool drive_loaded;

// ---- the disk ------------------------------------------------------------------------------
static int sectors_in(int t) { return t < 18 ? 21 : t < 25 ? 19 : t < 31 ? 18 : 17; }

static int block_no(int t, int s)       // -1: not on this disk
{
    if (t < 1 || t > tracks || s >= sectors_in(t)) return -1;
    int n = s;
    for (int i = 1; i < t; i++) n += sectors_in(i);
    return n;
}

bool drive_size_ok(uint32_t size)
{
    for (unsigned n = 683; n <= 802; n = n == 768 ? 802 : n + 85)       // 35, 40, 42 tracks
        if (size == n * 256 || size == n * 257) return true;
    return false;
}

void drive_insert(const uint8_t *img, uint32_t size)
{
    disk = img;
    errs = NULL;
    tracks = 0;
    if (!img) return;
    const unsigned n = size % 257 ? size / 256 : size / 257;
    tracks = n >= 802 ? 42 : n >= 768 ? 40 : 35;
    if (size == n * 257) errs = img + n * 256;
}

static const uint8_t *block(int t, int s)
{
    const int n = block_no(t, s);
    return n < 0 || !disk ? NULL : disk + n * 256;
}

// ---- the error channel -----------------------------------------------------------------------
static uint8_t status[40];
static uint8_t st_len, st_pos;

static const char *text_of(int n)       // (the DOS puts a space before some of them)
{
    switch (n) {
        case 0: return " OK";
        case 1: return " FILES SCRATCHED";
        case 26: return " WRITE PROTECT ON";
        case 29: return " DISK ID MISMATCH";
        case 50: return " RECORD NOT PRESENT";
        case 51: return "OVERFLOW IN RECORD";
        case 60: return " WRITE FILE OPEN";
        case 62: return " FILE NOT FOUND";
        case 63: return " FILE EXISTS";
        case 64: return " FILE TYPE MISMATCH";
        case 66: return "ILLEGAL TRACK OR SECTOR";
        case 70: return "NO CHANNEL";
        case 73: return "CBM DOS V2.6 1541";
        case 74: return "DRIVE NOT READY";
        default: return n < 30 ? "READ ERROR" : "SYNTAX ERROR";
    }
}

static uint8_t *two(uint8_t *p, int n)
{
    *p++ = (uint8_t)('0' + n / 10 % 10);
    *p++ = (uint8_t)('0' + n % 10);
    return p;
}

static void set_status(int n, int t, int s)
{
    uint8_t *p = two(status, n);
    *p++ = ',';
    for (const char *m = text_of(n); *m; m++) *p++ = (uint8_t)*m;
    *p++ = ',';
    p = two(p, t);
    *p++ = ',';
    p = two(p, s);
    *p++ = '\r';
    st_len = (uint8_t)(p - status);
    st_pos = 0;
}

// a sector as the drive reads it: NULL and the error in the channel if it can't
static const uint8_t *read_block(int t, int s)
{
    if (!disk) { set_status(74, 0, 0); return NULL; }
    const int n = block_no(t, s);
    if (n < 0) { set_status(66, t, s); return NULL; }
    if (errs && errs[n] > 1) {
        const int e = errs[n];
        set_status(e == 15 ? 74 : e <= 11 ? e + 18 : 20, t, s);
        return NULL;
    }
    return disk + n * 256;
}

// ---- the directory ------------------------------------------------------------------------------
typedef struct { uint8_t t, s, k, left; } walk_t;
static void walk_start(walk_t *w) { w->t = 18; w->s = 1; w->k = 0; w->left = 19; }

// the next entry in use, its 30 bytes from the type on; NULL at the end
static const uint8_t *walk_next(walk_t *w)
{
    while (w->t && w->left) {
        const uint8_t *b = block(w->t, w->s);
        if (!b) break;
        while (w->k < 8) {
            const uint8_t *e = b + 32 * w->k++ + 2;
            if (e[0]) return e;
        }
        w->t = b[0];
        w->s = b[1];
        w->k = 0;
        w->left--;
    }
    return NULL;
}

// name (16, padded with $A0) against a pattern, * and ? in it
static bool match(const uint8_t *name, const uint8_t *pat, int n)
{
    int i = 0;
    for (; i < n && i < 16; i++) {
        if (pat[i] == '*') return true;
        if (name[i] == SP) return false;
        if (pat[i] != '?' && pat[i] != name[i]) return false;
    }
    return i == 16 || name[i] == SP;
}

static const uint8_t *find(const uint8_t *pat, int n, int type)     // type 0: any
{
    walk_t w;
    walk_start(&w);
    for (const uint8_t *e; (e = walk_next(&w));)
        if ((!type || (e[0] & 7) == type) && match(e + 3, pat, n)) return e;
    return NULL;
}

bool drive_dir(int n, drive_file_t *f)
{
    walk_t w;
    walk_start(&w);
    const uint8_t *e;
    do {
        if (!(e = walk_next(&w))) return false;
    } while (n--);
    f->type = e[0];
    f->track = e[1];
    f->sector = e[2];
    memcpy(f->name, e + 3, 16);
    f->blocks = (uint16_t)(e[28] | e[29] << 8);
    return true;
}

int drive_head(const drive_file_t *f, uint8_t *buf, int n, uint32_t *length)
{
    int got = 0;
    uint32_t len = 0;
    int t = f->track, s = f->sector;
    for (int left = 802; t && left; left--) {
        const uint8_t *b = block(t, s);
        if (!b) break;
        const int end = b[0] ? 255 : b[1];
        for (int i = 2; i <= end && got < n; i++) buf[got++] = b[i];
        if (end >= 2) len += (uint32_t)end - 1;
        t = b[0];
        s = b[1];
    }
    if (length) *length = len;
    return got;
}

void drive_pick(const drive_file_t *f)
{
    last_t = f->track;
    last_s = f->sector;
}

const uint8_t *drive_disk_name(void)
{
    const uint8_t *b = block(18, 0);
    return b ? b + 0x90 : (const uint8_t *)"\xa0\xa0\xa0\xa0\xa0\xa0\xa0\xa0\xa0\xa0\xa0\xa0\xa0\xa0\xa0\xa0";
}

// ---- the channels ----------------------------------------------------------------------------
enum { FREE, STREAM, LISTING, BUFFER, REL };
typedef struct {
    uint8_t kind;
    const uint8_t *b;                   // STREAM, REL: the sector it's in (NULL: past the end)
    uint8_t pos, end;                   // the next byte, and the last
    uint8_t buf;                        // BUFFER: which (0-4), at mem + 0x300 + 256 * buf
    walk_t w;                           // LISTING
    uint8_t line[32], len, at;
    uint8_t pat[CMD_MAX], npat, ptype;      // names with commas between them, 0: all
    bool last;
    uint8_t rec_len, rec_at, rec_end;   // REL
    uint8_t t0, s0;
    uint16_t rec;
} chan_t;
static chan_t *chan;                    // 15, by secondary address: after the drive's memory
_Static_assert(DOS_RAM + 15 * sizeof(chan_t) <= DRIVE_RAM, "room for them");

static uint8_t cmd[CMD_MAX + 2];
static uint8_t ncmd;
static bool cmd_long;
static enum { IDLE, LISTEN, TALK } role;
static uint8_t sa;                      // the secondary address in use
static bool opening;                    // a name is on its way
static unsigned mr_left;                // M-R's bytes still to send, from mr_at, and one
static uint16_t mr_at;

// a STREAM's sector: false (and closed for reading) if there is none
static bool to_block(chan_t *c, int t, int s)
{
    c->b = t ? read_block(t, s) : NULL;
    if (!c->b) return false;
    c->pos = 2;
    c->end = c->b[0] ? 255 : c->b[1];
    return true;
}

static bool open_file(chan_t *c, int t, int s)
{
    c->kind = FREE;
    if (!to_block(c, t, s)) return false;
    c->kind = STREAM;
    return true;
}

static bool wanted(const chan_t *c, const uint8_t *e)
{
    if (c->ptype && (e[0] & 7) != c->ptype) return false;
    for (int i = 0, n; i < c->npat; i += n + 1) {
        for (n = 0; i + n < c->npat && c->pat[i + n] != ','; n++) {}
        if (match(e + 3, c->pat + i, n)) return true;
    }
    return !c->npat;
}

// a listing's next line into c->line
static void list_line(chan_t *c)
{
    uint8_t *l = c->line;
    c->at = 0;
    const uint8_t *e = NULL;
    while ((e = walk_next(&c->w)))
        if (wanted(c, e)) break;
    memset(l, ' ', 32);
    l[0] = l[1] = 1;
    c->len = 32;
    l[31] = 0;
    if (!e) {                           // and the last: BLOCKS FREE
        const uint8_t *bam = block(18, 0);
        unsigned n = 0;
        for (int t = 1; bam && t <= 35; t++) if (t != 18) n += bam[4 * t];
        l[2] = (uint8_t)n;
        l[3] = (uint8_t)(n >> 8);
        memcpy(l + 4, "BLOCKS FREE.", 12);
        l[29] = l[30] = l[31] = 0;
        c->last = true;
        return;
    }
    static const char types[8][4] = {"DEL", "SEQ", "PRG", "USR", "REL", "???", "???", "???"};
    const unsigned n = e[28] | (unsigned)e[29] << 8;
    l[2] = (uint8_t)n;
    l[3] = (uint8_t)(n >> 8);
    int p = 4 + (n < 10 ? 3 : n < 100 ? 2 : 1);
    l[p++] = '"';
    bool open = true;
    for (int i = 0; i < 16; i++) {
        uint8_t ch = e[3 + i];
        if (ch == SP) ch = open ? '"' : ' ', open = false;
        l[p + i] = ch;
    }
    if (open) l[p + 16] = '"';
    p += 17;
    l[p] = e[0] & 0x80 ? ' ' : '*';
    memcpy(l + p + 1, types[e[0] & 7], 3);
    if (e[0] & 0x40) l[p + 4] = '<';
}

static void open_listing(chan_t *c, const uint8_t *n, int len)
{
    const uint8_t *bam = read_block(18, 0);
    c->kind = FREE;
    if (!bam) return;
    c->kind = LISTING;
    c->last = false;
    c->npat = 0;
    c->ptype = 0;
    walk_start(&c->w);
    // $, $0, $0:NAME, $NAME, and =P for a type
    int i = 1;
    for (int k = 1; k < len; k++) if (n[k] == ':') { i = k + 1; break; }
    if (i == 1 && len == 2 && (n[1] == '0' || n[1] == '1')) i = 2;
    for (; i < len && n[i] != '='; i++) c->pat[c->npat++] = n[i];
    if (i + 1 < len && n[i] == '=') {
        const char *t = strchr("SPUR", n[i + 1]);
        if (n[i + 1] && t) c->ptype = (uint8_t)(t - "SPUR" + 1);
    }
    uint8_t *l = c->line;
    static const uint8_t head[8] = {1, 4, 1, 1, 0, 0, 0x12, '"'};
    memcpy(l, head, 8);
    for (int k = 0; k < 23; k++) {
        const uint8_t ch = bam[0x90 + k];
        l[8 + k] = ch == SP ? ' ' : ch;
    }
    l[24] = '"';
    l[31] = 0;
    c->len = 32;
    c->at = 0;
}

static int buffer_free(void)
{
    for (int b = 3; b >= 0; b--) {      // (the drive's own order; its fifth has the BAM)
        bool used = false;
        for (int i = 0; i < 15; i++) used |= chan[i].kind == BUFFER && chan[i].buf == b;
        if (!used) return b;
    }
    return -1;
}

static bool rel_seek(chan_t *c, unsigned rec, unsigned at)      // rec from 1, at from 0
{
    unsigned off = (rec - 1) * c->rec_len;
    c->rec = (uint16_t)rec;
    int t = c->t0, s = c->s0;
    for (int left = 720; off >= 254 && t && left; left--, off -= 254) {
        const uint8_t *b = block(t, s);
        if (!b) return false;
        t = b[0];
        s = b[1];
    }
    if (!to_block(c, t, s)) return false;
    c->pos = (uint8_t)(2 + off);
    if (c->pos + c->rec_len - 1 > c->end && !c->b[0]) { c->b = NULL; return false; }
    // what's in it: up to the last byte that isn't 0
    uint8_t p = c->pos;
    const uint8_t *b = c->b;
    c->rec_end = 0;
    for (int i = 0; i < c->rec_len; i++) {
        if (b[p]) c->rec_end = (uint8_t)i;
        if (++p == 0) {
            if (!b[0] || !(b = block(b[0], b[1]))) break;
            p = 2;
        }
    }
    for (c->rec_at = 0; c->rec_at < at; c->rec_at++)
        if (++c->pos == 0 && !to_block(c, c->b[0], c->b[1])) return false;
    if (c->rec_end < at) c->rec_end = (uint8_t)at;
    return true;
}

static void do_open(int ch, const uint8_t *n, int len)
{
    chan_t *c = &chan[ch];
    c->kind = FREE;
    set_status(0, 0, 0);
    if (!len) { set_status(34, 0, 0); return; }
    if (n[0] == '$') {
        if (ch == 0) open_listing(c, n, len);
        else open_file(c, 18, 0);
        return;
    }
    if (n[0] == '#') {
        int b = len > 1 && n[1] >= '0' && n[1] <= '4' ? n[1] - '0' : buffer_free();
        for (int i = 0; b >= 0 && i < 15; i++) if (chan[i].kind == BUFFER && chan[i].buf == b) b = -1;
        if (b < 0) { set_status(70, 0, 0); return; }
        c->kind = BUFFER;
        c->buf = (uint8_t)b;
        c->pos = 0;
        c->end = 255;
        mem[0x300 + 256 * b] = (uint8_t)b;
        return;
    }
    if (ch == 0 && n[0] == '*' && len == 1 && last_t) {     // the last program again
        open_file(c, last_t, last_s);
        return;
    }
    if (!disk) { set_status(74, 0, 0); return; }
    const bool at = n[0] == '@';
    int i = 0, e;
    for (int k = 0; k < len && n[k] != ','; k++) if (n[k] == ':') { i = k + 1; break; }
    for (e = i; e < len && n[e] != ','; e++) {}
    int type = 0, rec = 0;
    char mode = 0;
    for (int k = e; k + 1 < len; k++) {
        if (n[k] != ',') continue;
        const uint8_t o = n[k + 1];
        if (o == 'R' || o == 'W' || o == 'A' || o == 'M') mode = (char)o;
        else if (o == 'S') type = 1;
        else if (o == 'P') type = 2;
        else if (o == 'U') type = 3;
        else if (o == 'L') { type = 4; if (k + 3 < len) rec = n[k + 3]; break; }
    }
    if (ch == 0) type = 2, mode = 'R';
    if (ch == 1) mode = 'W';
    if (e == i) { set_status(34, 0, 0); return; }
    // the first name that matches, whatever it is: a wrong type is an error
    const uint8_t *f = find(n + i, e - i, ch == 0 && n[i] == '*' && e == i + 1 ? 2 : 0);
    if (mode == 'W') {
        bool wild = false;
        for (int k = i; k < e; k++) wild |= n[k] == '*' || n[k] == '?';
        if (f && !at) set_status(wild ? 33 : 63, 0, 0);
        else if (wild) set_status(33, 0, 0);
        else set_status(26, 18, f ? 0 : 1);
        return;
    }
    if (!f) {
        if (type == 4 && rec) set_status(26, 18, 1);
        else set_status(62, 0, 0);
        return;
    }
    if (type && (f[0] & 7) != type) { set_status(64, 0, 0); return; }
    if (!(f[0] & 0x80) && mode != 'M') { set_status(60, 0, 0); return; }
    if (mode == 'A') { set_status(26, 18, 1); return; }
    if ((f[0] & 7) == 4) {
        if (rec && rec != f[21]) { set_status(50, 0, 0); return; }
        c->rec_len = f[21];
        c->t0 = f[1];
        c->s0 = f[2];
        if (!c->rec_len) { set_status(50, 0, 0); return; }
        c->kind = REL;
        if (!rel_seek(c, 1, 0)) set_status(50, 0, 0);
        return;
    }
    if (open_file(c, f[1], f[2]) && ch == 0) {
        last_t = f[1];
        last_s = f[2];
    }
}

// ---- commands ------------------------------------------------------------------------------
// up to max numbers after the : or the letters
static int numbers(int i, int *v, int max)
{
    int n = 0;
    memset(v, 0, (size_t)max * sizeof *v);
    while (i < ncmd && n < max) {
        while (i < ncmd && (cmd[i] < '0' || cmd[i] > '9')) i++;
        if (i == ncmd) break;
        int x = 0;
        while (i < ncmd && cmd[i] >= '0' && cmd[i] <= '9') x = (x * 10 + cmd[i++] - '0') & 0xfff;
        v[n++] = x;
    }
    return n;
}

static void runs_code(void) { drive_code_runs++; }

// block n of the drive's memory from the disk, U1 and B-R: ch, drive, track, sector
static void block_read(int i, bool whole)
{
    int v[4];
    numbers(i, v, 4);                   // (one that isn't there is 0)
    if (v[0] > 14 || chan[v[0]].kind != BUFFER) { set_status(70, 0, 0); return; }
    chan_t *c = &chan[v[0]];
    const uint8_t *b = read_block(v[2], v[3]);
    if (!b) {
        // (a bad checksum or header still leaves what was read)
        const int n = block_no(v[2], v[3]);
        if (n >= 0 && disk && errs && errs[n] == 5) memcpy(mem + 0x300 + 256 * c->buf, disk + n * 256, 256);
        return;
    }
    memcpy(mem + 0x300 + 256 * c->buf, b, 256);
    c->pos = whole ? 0 : 1;
    c->end = whole ? 255 : b[0];
}

// the drive's memory for M-R: its RAM, and the few bytes of its ROM that
// programs look at to see which drive it is
static uint8_t peek(uint16_t a)
{
    static const uint8_t dos[] = {0xc3, 'B', 'M', ' ', 'D', 'O', 'S', ' ', 'V', '2', '.', '6', ' ', '1', '5', '4', 0xb1};
    static const uint8_t vec[] = {0xa0, 0xea, 0x67, 0xfe};
    if (a < 0x1000) return mem[a & 0x7ff];
    if (a >= 0xe5b7 && a < 0xe5b7 + sizeof dos) return dos[a - 0xe5b7];
    if (a >= 0xfffc) return vec[a - 0xfffc];
    if (a == 0xfea0) return 0x0d;
    return 0;
}

// a job written into the drive's queue ($0000-$0004): reads are done here
static void job(int n)
{
    const uint8_t code = mem[n];
    if (!(code & 0x80)) return;
    const int t = mem[6 + 2 * n], s = mem[7 + 2 * n];
    switch (code & 0xf0) {
        case 0x80: case 0xa0: {
            const int b = block_no(t, s);
            if (b < 0 || !disk) { mem[n] = 2; return; }
            memcpy(mem + 0x300 + 256 * n, disk + b * 256, 256);
            mem[n] = errs && errs[b] > 1 ? errs[b] : 1;
            return;
        }
        case 0x90: mem[n] = 8; return;          // write: protected
        case 0xd0: case 0xe0: mem[n] = 1; runs_code(); return;
        default: mem[n] = 1; return;
    }
}

static void do_command(void)
{
    if (ncmd && cmd[ncmd - 1] == '\r') ncmd--;
    else if (ncmd > 1 && cmd[ncmd - 2] == '\r') ncmd -= 2;
    if (!ncmd) return;
    set_status(0, 0, 0);
    if (cmd_long) { set_status(32, 0, 0); return; }
    int v[4];
    switch (cmd[0]) {
        case 'I':
            if (read_block(18, 0)) set_status(0, 0, 0);
            return;
        case 'U':
            switch (ncmd > 1 ? cmd[1] & 15 : 0) {
                case 1: block_read(2, true); return;
                case 2: numbers(2, v, 4); set_status(26, v[2], v[3]); return;
                case 9: if (ncmd > 2 && (cmd[2] == '+' || cmd[2] == '-')) return;
                    set_status(73, 0, 0); return;
                case 10: drive_reset(); return;
                case 0: return;
                default: runs_code(); return;
            }
        case 'M': {
            if (ncmd < 5 || cmd[1] != '-') { set_status(31, 0, 0); return; }
            const uint16_t a = (uint16_t)(cmd[3] | cmd[4] << 8);
            if (cmd[2] == 'R') {
                mr_at = a;
                mr_left = (ncmd > 5 && cmd[5] ? cmd[5] : 1) + 1;
            } else if (cmd[2] == 'W') {
                for (int i = 0; i < (ncmd > 5 ? cmd[5] : 0) && 6 + i < (int)sizeof cmd; i++) {
                    const uint16_t to = (uint16_t)(a + i);
                    if (to >= 0x1000) continue;
                    mem[to & 0x7ff] = cmd[6 + i];
                }
                for (int i = 0; i < 5; i++) if (a <= i && a + cmd[5] > i) job(i);
            } else if (cmd[2] == 'E') {
                if (a == 0xeaa0) drive_reset();
                else if (a < 0xc000) runs_code();
            } else set_status(31, 0, 0);
            return;
        }
        case 'B': {
            int i = 1;
            while (i < ncmd && cmd[i] != '-') i++;
            const uint8_t w = i + 1 < ncmd ? cmd[i + 1] : 0;
            while (i < ncmd && cmd[i] != ':' && (cmd[i] < '0' || cmd[i] > '9')) i++;
            if (w == 'R') block_read(i, false);
            else if (w == 'P') {
                numbers(i, v, 2);
                if (v[0] > 14 || chan[v[0]].kind != BUFFER) set_status(70, 0, 0);
                else chan[v[0]].pos = (uint8_t)v[1];
            } else if (w == 'E') { block_read(i, true); runs_code(); }
            else if (w == 'A' || w == 'F' || w == 'W') set_status(26, 18, 0);
            else set_status(31, 0, 0);
            return;
        }
        case 'P':
            if (ncmd < 3 || (cmd[1] & 15) > 14 || chan[cmd[1] & 15].kind != REL) { set_status(70, 0, 0); return; }
            else {
                chan_t *c = &chan[cmd[1] & 15];
                unsigned rec = cmd[2] | (ncmd > 3 ? (unsigned)cmd[3] << 8 : 0), at = ncmd > 4 ? cmd[4] : 1;
                if (!rec) rec = 1;
                if (at) at--;
                if (at >= c->rec_len) { rel_seek(c, rec, 0); set_status(51, 0, 0); }
                else if (!rel_seek(c, rec, at)) set_status(50, 0, 0);
            }
            return;
        case 'S': {
            int i = 1, e;
            while (i < ncmd && cmd[i] != ':') i++;
            if (i >= ncmd) { set_status(34, 0, 0); return; }
            for (e = ++i; e < ncmd && cmd[e] != ','; e++) {}
            if (find(cmd + i, e - i, 0)) set_status(26, 18, 1);
            else set_status(1, 0, 0);
            return;
        }
        case 'N': case 'V': case 'R': case 'C': set_status(26, 18, 1); return;
        case '&': runs_code(); return;
        default: set_status(31, 0, 0); return;
    }
}

// ---- the bus -------------------------------------------------------------------------------
void drive_init(uint8_t *m)
{
    mem = m;
    chan = (chan_t *)(void *)(m + DOS_RAM);
    disk = NULL;
    drive_code_runs = 0;
    drive_reset();
}

void drive_reset(void)
{
    memset(mem, 0, DRIVE_RAM);
    mem[0x77] = DEVICE | 0x20;
    mem[0x78] = DEVICE | 0x40;
    role = IDLE;
    opening = false;
    ncmd = 0;
    mr_left = 0;
    last_t = 0;
    set_status(73, 0, 0);
}

void drive_atn(uint8_t b)
{
    if (b == 0x3f || b == 0x5f || (b & 0xe0) == 0x20 || (b & 0xe0) == 0x40) {
        if (role == LISTEN && (opening || (sa == 15 && ncmd))) {        // what it was sent is all there
            if (sa != 15) do_open(sa, cmd, ncmd);
            else do_command();
        }
        opening = false;
        ncmd = 0;
        cmd_long = false;
        role = b == mem[0x77] ? LISTEN : b == mem[0x78] ? TALK : IDLE;
        sa = 0;
        return;
    }
    if (role == IDLE) return;
    sa = b & 15;
    switch (b & 0xf0) {
        case 0xf0: opening = true; ncmd = 0; cmd_long = false; break;
        case 0xe0:
            if (sa == 15) for (int i = 0; i < 15; i++) chan[i].kind = FREE;
            else chan[sa].kind = FREE;
            break;
    }
}

bool drive_put(uint8_t b, bool eoi)
{
    (void)eoi;
    if (role != LISTEN) return false;
    if (!opening && sa != 15) return false;     // (no file is ever open for writing)
    if (ncmd < CMD_MAX) cmd[ncmd++] = b;
    else cmd_long = true;
    drive_bytes++;
    return true;
}

bool drive_talking(void) { return role == TALK; }

int drive_get(bool *eoi)
{
    *eoi = false;
    if (role != TALK) return -1;
    if (sa == 15) {
        drive_bytes++;
        if (mr_left > 1) { mr_left--; return peek(mr_at++); }
        if (mr_left) {                  // (M-R's bytes end with a RETURN)
            mr_left = 0;
            *eoi = true;
            return '\r';
        }
        const uint8_t b = status[st_pos++];
        if (st_pos >= st_len) {
            *eoi = true;
            set_status(0, 0, 0);
        }
        return b;
    }
    chan_t *c = &chan[sa];
    uint8_t b;
    switch (c->kind) {
        case STREAM:
            if (!c->b) return -1;
            b = c->b[c->pos];
            if (c->pos++ >= c->end) {
                if (!c->b[0]) {
                    *eoi = true;
                    c->b = NULL;
                    if (sa == 0) drive_loaded = true;
                } else if (!to_block(c, c->b[0], c->b[1])) *eoi = true;
            }
            break;
        case LISTING:
            if (c->at >= c->len) return -1;
            b = c->line[c->at++];
            if (c->at >= c->len) {
                if (c->last) *eoi = true;
                else list_line(c);
            }
            break;
        case BUFFER:
            b = mem[0x300 + 256 * c->buf + c->pos];
            *eoi = c->pos == c->end;
            c->pos++;
            break;
        case REL:
            if (!c->b) { *eoi = true; b = '\r'; break; }         // (a record that isn't there)
            b = c->b[c->pos];
            if (c->rec_at++ == c->rec_end) {
                *eoi = true;
                rel_seek(c, c->rec + 1u, 0);
            } else if (++c->pos == 0) to_block(c, c->b[0], c->b[1]);
            break;
        default: return -1;
    }
    drive_bytes++;
    return b;
}

int drive_peek_run(void)
{
    if (role != TALK || sa > 14 || chan[sa].kind != STREAM || !chan[sa].b) return 0;
    const chan_t *c = &chan[sa];
    return c->pos < c->end ? c->end - c->pos : 0;       // (never the last: it can have EOI)
}
