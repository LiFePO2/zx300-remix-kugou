/* SPDX-License-Identifier: MIT. Pure parsers for Kugou's authenticated
 * cloud-list responses. Kept separate from HTTP/UI so host tests can feed
 * synthetic JSON without an account or network. */
#ifndef ZX300_KUGOU_CLOUD_PLAYLIST_H
#define ZX300_KUGOU_CLOUD_PLAYLIST_H
#include "cJSON.h"
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct kua_playlist {
    char id[24], name[256], kind[32], gid[128];
    long count;
    int type, is_def, musiclib_id;
};

struct kua_song {
    char id[32], name[256], artist[256], album[256], cover[640];
    char hash[40], hash320[40], hashflac[40], hashhigh[40], hashsuper[40];
    char album_id[32];
    long duration_ms, privilege, paytype;
};

static const cJSON *kua_item(const cJSON *o, const char *key) {
    return cJSON_IsObject(o) ? cJSON_GetObjectItemCaseSensitive(o, key) : NULL;
}
static const char *kua_str(const cJSON *o, const char *key) {
    const cJSON *v = kua_item(o, key);
    return cJSON_IsString(v) ? v->valuestring : NULL;
}
static double kua_num(const cJSON *o, const char *key) {
    const cJSON *v = kua_item(o, key);
    if (cJSON_IsNumber(v)) return v->valuedouble;
    if (cJSON_IsString(v) && v->valuestring) return strtod(v->valuestring, NULL);
    return 0;
}
static long kua_long(const cJSON *o, const char *key) {
    double n = kua_num(o, key);
    if (!(n > 0) || n > 9000000000000000.0) return 0;
    return (long)n;
}
static int kua_int(const cJSON *o, const char *key) {
    double n = kua_num(o, key);
    if (n < 0 || n > 1000000) return 0;
    return (int)n;
}
static void kua_copy(char *dst, size_t cap, const char *src) {
    if (!cap) return;
    size_t o = 0;
    if (src) for (const unsigned char *p = (const unsigned char *)src; *p && o + 1 < cap;) {
        unsigned c = *p++;
        if (c < 32) continue;
        dst[o++] = (char)c;
    }
    dst[o] = 0;
    while (o && dst[o - 1] == ' ') dst[--o] = 0;
}
static bool kua_digits(const char *s) {
    size_t n = s ? strlen(s) : 0;
    if (!n || n > 18) return false;
    bool nonzero = false;
    for (size_t i = 0; i < n; i++) {
        if (s[i] < '0' || s[i] > '9') return false;
        if (s[i] != '0') nonzero = true;
    }
    return nonzero;
}
/* JSON ids may be strings or numbers. */
static bool kua_text(const cJSON *o, const char *key, char *dst, size_t cap) {
    if (!cap) return false;
    const cJSON *v = kua_item(o, key);
    if (cJSON_IsString(v) && v->valuestring) kua_copy(dst, cap, v->valuestring);
    else if (cJSON_IsNumber(v)) snprintf(dst, cap, "%.0f", v->valuedouble);
    else { dst[0] = 0; return false; }
    return dst[0] != 0;
}
static bool kua_is_hex32(const char *s) {
    if (!s || strlen(s) != 32) return false;
    for (int i = 0; i < 32; i++) {
        char c = s[i];
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'))) return false;
    }
    return true;
}
static void kua_hash(const cJSON *o, const char *key, char *dst, size_t cap) {
    dst[0] = 0;
    const char *s = kua_str(o, key);
    if (!kua_is_hex32(s) || cap < 33) return;
    for (int i = 0; i < 32; i++) dst[i] = (s[i] >= 'A' && s[i] <= 'F') ? (char)(s[i] + 32) : s[i];
    dst[32] = 0;
}
static bool kua_host_ends(const char *host, size_t n, const char *suffix) {
    size_t m = strlen(suffix);
    if (n < m) return false;
    for (size_t i = 0; i < m; i++) {
        char c = host[n - m + i];
        if (c >= 'A' && c <= 'Z') c = (char)(c + 32);
        if (c != suffix[i]) return false;
    }
    return true;
}
static void kua_cover(const char *src, char *dst, size_t cap) {
    if (!cap) return;
    dst[0] = 0;
    if (!src || !*src) return;
    const char *rest = NULL;
    if (!strncmp(src, "https://", 8)) rest = src + 8;
    else if (!strncmp(src, "http://", 7)) rest = src + 7;
    if (!rest) return;
    const char *slash = strchr(rest, '/');
    if (!slash || slash == rest || (size_t)(slash - rest) > 120) return;
    char host[128];
    size_t hn = (size_t)(slash - rest);
    memcpy(host, rest, hn); host[hn] = 0;
    if (!kua_host_ends(host, hn, ".kugou.com") && !kua_host_ends(host, hn, ".kgimg.com")) return;
    size_t o = (size_t)snprintf(dst, cap, "https://");
    if (o >= cap) { dst[0] = 0; return; }
    for (const char *p = rest; *p && o + 1 < cap;) {
        if (!strncmp(p, "{size}", 6)) {
            if (o + 3 >= cap) break;
            memcpy(dst + o, "480", 3); o += 3; p += 6;
        } else {
            unsigned char c = (unsigned char)*p++;
            if (c < 32) continue;
            dst[o++] = (char)c;
        }
    }
    dst[o] = 0;
}
static void kua_append_artist(char *dst, size_t cap, const char *name) {
    if (!name || !*name) return;
    size_t n = strlen(dst);
    if (n && n + 1 < cap) dst[n++] = '/';
    size_t o = n;
    for (const unsigned char *p = (const unsigned char *)name; *p && o + 1 < cap; p++)
        if (*p >= 32) dst[o++] = (char)*p;
    dst[o] = 0;
    while (o && dst[o - 1] == ' ') dst[--o] = 0;
}
/* Some cloud entries use "Artist - Title.mp3" as name; strip only when
 * no explicit songname was supplied and the dash/extension marks a filename. */
static bool kua_strip_audio_ext(char *s) {
    static const char *ext[] = {".mp3", ".flac", ".ogg", ".m4a", ".ape", ".wav"};
    size_t n = strlen(s);
    for (unsigned i = 0; i < sizeof(ext) / sizeof(ext[0]); i++) {
        size_t m = strlen(ext[i]);
        bool same = n > m;
        for (size_t j = 0; same && j < m; j++) {
            char c = s[n - m + j];
            if (c >= 'A' && c <= 'Z') c = (char)(c + 32);
            same = c == ext[i][j];
        }
        if (same) { s[n - m] = 0; return true; }
    }
    return false;
}
static bool kua_parse_song(const cJSON *s, struct kua_song *out) {
    if (!cJSON_IsObject(s) || !out) return false;
    memset(out, 0, sizeof(*out));
    const char *idkeys[] = {"album_audio_id", "audio_id", "audioid", "Audioid", "MixSongID", "mixsongid", "ID"};
    char id[32];
    for (unsigned i = 0; i < sizeof(idkeys) / sizeof(idkeys[0]); i++)
        if (kua_text(s, idkeys[i], id, sizeof(id)) && kua_digits(id)) { snprintf(out->id, sizeof(out->id), "%s", id); break; }
    if (!out->id[0]) return false;

    const char *filename = kua_str(s, "filename"); if (!filename) filename = kua_str(s, "FileName");
    const char *songname = kua_str(s, "songname");
    const char *raw = songname && *songname ? songname : kua_str(s, "name");
    if (!raw || !*raw) raw = filename;
    char title[256]; kua_copy(title, sizeof(title), raw);
    if (!title[0]) return false;

    const cJSON *singers = kua_item(s, "singerinfo");
    if (cJSON_IsArray(singers)) {
        const cJSON *v;
        cJSON_ArrayForEach(v, singers) {
            const char *n = kua_str(v, "name");
            if (!n) n = cJSON_IsString(v) ? v->valuestring : NULL;
            kua_append_artist(out->artist, sizeof(out->artist), n);
        }
    }
    if (!out->artist[0]) {
        const cJSON *authors = kua_item(s, "authors");
        if (cJSON_IsArray(authors)) {
            const cJSON *v; cJSON_ArrayForEach(v, authors) kua_append_artist(out->artist, sizeof(out->artist), kua_str(v, "author_name"));
        }
    }
    if (!out->artist[0]) {
        const char *an = kua_str(s, "SingerName"); if (!an) an = kua_str(s, "author_name"); if (!an) an = kua_str(s, "artist");
        kua_append_artist(out->artist, sizeof(out->artist), an);
    }

    const bool had_songname = songname && *songname;
    if (!had_songname) {
        bool had_ext = kua_strip_audio_ext(title);
        char *dash = strstr(title, " - ");
        if (dash && (had_ext || !out->artist[0])) {
            if (!out->artist[0]) { char before[256]; size_t n = (size_t)(dash - title); if (n >= sizeof(before)) n = sizeof(before) - 1; memcpy(before, title, n); before[n] = 0; kua_copy(out->artist, sizeof(out->artist), before); }
            memmove(title, dash + 3, strlen(dash + 3) + 1);
        }
    }
    kua_copy(out->name, sizeof(out->name), title);
    if (!out->artist[0] && filename) {
        char work[256]; kua_copy(work, sizeof(work), filename); kua_strip_audio_ext(work);
        char *dash = strstr(work, " - ");
        if (dash) { *dash = 0; kua_copy(out->artist, sizeof(out->artist), work); }
    }

    const cJSON *alb = kua_item(s, "albuminfo");
    const char *album = alb ? kua_str(alb, "name") : NULL;
    if (!album) album = kua_str(s, "album_name");
    if (!album) { const cJSON *ai = kua_item(s, "album_info"); if (ai) album = kua_str(ai, "album_name"); }
    kua_copy(out->album, sizeof(out->album), album);
    const cJSON *cover = kua_item(s, "cover");
    const char *cv = cJSON_IsString(cover) ? cover->valuestring : NULL;
    if (!cv) { const cJSON *tp = kua_item(s, "trans_param"); if (tp) cv = kua_str(tp, "union_cover"); }
    kua_cover(cv, out->cover, sizeof(out->cover));

    double dur = kua_num(s, "timelen");
    if (dur <= 0) dur = kua_num(s, "duration_ms");
    if (dur <= 0) dur = kua_num(s, "duration");
    if (dur > 0 && dur <= 3600) dur *= 1000; /* cloud-list seconds vs ms compatibility */
    if (dur > 0 && dur < 90000000) out->duration_ms = (long)dur;

    kua_hash(s, "FileHash", out->hash, sizeof(out->hash));
    if (!out->hash[0]) kua_hash(s, "hash", out->hash, sizeof(out->hash));
    kua_hash(s, "HQFileHash", out->hash320, sizeof(out->hash320));
    kua_hash(s, "SQFileHash", out->hashflac, sizeof(out->hashflac));
    kua_hash(s, "ResFileHash", out->hashhigh, sizeof(out->hashhigh));
    kua_hash(s, "SuperFileHash", out->hashsuper, sizeof(out->hashsuper));
    const cJSON *rel = kua_item(s, "relate_goods");
    if (cJSON_IsArray(rel)) {
        const cJSON *v; cJSON_ArrayForEach(v, rel) {
            char h[40]; kua_hash(v, "hash", h, sizeof(h));
            long rate = kua_long(v, "bitrate");
            if (!h[0] || !rate) continue;
            if (rate >= 700) { if (!out->hashflac[0]) memcpy(out->hashflac, h, sizeof(out->hashflac)); }
            else if (rate >= 300) { if (!out->hash320[0]) memcpy(out->hash320, h, sizeof(out->hash320)); }
            else if (!out->hash[0]) memcpy(out->hash, h, sizeof(out->hash));
        }
    }
    if (!out->hash[0]) return false;
    const char *aidkeys[] = {"album_id", "AlbumID", "AlbumIDLegacy"};
    for (unsigned i = 0; i < sizeof(aidkeys) / sizeof(aidkeys[0]); i++)
        if (kua_text(s, aidkeys[i], out->album_id, sizeof(out->album_id))) break;
    if (!out->album_id[0] && alb) kua_text(alb, "id", out->album_id, sizeof(out->album_id));
    out->privilege = kua_long(s, "media_privilege"); if (!out->privilege) out->privilege = kua_long(s, "privilege");
    out->paytype = kua_long(s, "pay_type"); if (!out->paytype) out->paytype = kua_long(s, "PayType");
    return out->name[0] != 0;
}
static unsigned kua_songs(const cJSON *root, unsigned offset, struct kua_song *rows, unsigned cap, unsigned *total_out) {
    if (total_out) *total_out = 0;
    const cJSON *data = kua_item(root, "data");
    if (!cJSON_IsObject(data)) return 0;
    const cJSON *arr = kua_item(data, "info");
    if (!cJSON_IsArray(arr)) arr = kua_item(data, "songs");
    if (!cJSON_IsArray(arr)) return 0;
    long total = kua_long(data, "count");
    if (!total) total = kua_long(data, "total");
    if (!total) { const cJSON *li = kua_item(data, "list_info"); if (li) total = kua_long(li, "count"); }
    unsigned n = 0;
    const cJSON *v; cJSON_ArrayForEach(v, arr) {
        if (n >= cap) break;
        if (kua_parse_song(v, &rows[n])) n++;
    }
    if (total < 0) total = 0;
    if (total_out) *total_out = total ? (unsigned)total : (unsigned)(offset + n);
    return n;
}
static bool kua_playlist_item(const cJSON *o, struct kua_playlist *out) {
    memset(out, 0, sizeof(*out));
    char id[24];
    if (!kua_text(o, "listid", id, sizeof(id)) && !kua_text(o, "id", id, sizeof(id))) return false;
    if (!kua_digits(id)) return false;
    snprintf(out->id, sizeof(out->id), "%s", id);
    const char *name = kua_str(o, "name"); if (!name) name = kua_str(o, "listname");
    kua_copy(out->name, sizeof(out->name), name ? name : "未命名歌单");
    out->type = kua_int(o, "type"); if (!kua_int(o, "type")) out->type = kua_int(o, "list_type");
    out->is_def = kua_int(o, "is_def");
    out->musiclib_id = kua_int(o, "musiclib_id");
    out->count = kua_long(o, "count"); if (!out->count) out->count = kua_long(o, "source_count");
    if (!out->count) out->count = kua_long(o, "songcount"); if (!out->count) out->count = kua_long(o, "song_count");
    const char *gid = kua_str(o, "list_create_gid");
    if (!gid || !*gid) gid = kua_str(o, "global_collection_id");
    kua_copy(out->gid, sizeof(out->gid), gid);
    if (out->is_def == 2) snprintf(out->kind, sizeof(out->kind), "我喜欢");
    else if (out->type == 1) snprintf(out->kind, sizeof(out->kind), "收藏歌单");
    else if (out->is_def == 1) snprintf(out->kind, sizeof(out->kind), "默认收藏");
    else snprintf(out->kind, sizeof(out->kind), "自建歌单");
    return true;
}
static unsigned kua_playlists(const cJSON *root, unsigned offset, unsigned limit, struct kua_playlist *rows, unsigned cap, unsigned *total_out) {
    if (total_out) *total_out = 0;
    const cJSON *data = kua_item(root, "data");
    if (!cJSON_IsObject(data)) return 0;
    struct kua_playlist all[500]; unsigned total = 0;
    const cJSON *info = kua_item(data, "info");
    if (cJSON_IsArray(info)) {
        const cJSON *v; cJSON_ArrayForEach(v, info) {
            if (total >= sizeof(all) / sizeof(all[0])) break;
            struct kua_playlist p;
            if (!kua_playlist_item(v, &p)) continue;
            /* cloud-list mixes collected albums (musiclib_id>0/type=2); only playlists. */
            if (p.musiclib_id > 0 || p.type == 2) continue;
            all[total++] = p;
        }
    } else {
        const char *keys[] = {"self_list", "collect_list"};
        for (unsigned k = 0; k < 2; k++) {
            const cJSON *arr = kua_item(data, keys[k]);
            if (!cJSON_IsArray(arr)) continue;
            const cJSON *v; cJSON_ArrayForEach(v, arr) {
                if (total >= sizeof(all) / sizeof(all[0])) break;
                struct kua_playlist p; if (!kua_playlist_item(v, &p)) continue;
                if (p.musiclib_id > 0 || p.type == 2) continue;
                all[total++] = p;
            }
        }
    }
    if (total_out) *total_out = total;
    unsigned n = 0;
    for (unsigned i = offset; i < total && n < limit && n < cap; i++) rows[n++] = all[i];
    return n;
}
#endif
