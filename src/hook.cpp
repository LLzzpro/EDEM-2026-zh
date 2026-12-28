#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <psapi.h>
#include <stdint.h>
#include <stddef.h>
#include <string.h>

#define MSABI __attribute__((ms_abi))

struct ByteView {
    long long size;        // verified: offset 0 = size
    const char* data;      // offset 8 = data ptr
};

struct DictHeader {
    char magic[8];
    uint32_t global_cap;
    uint32_t ctx_cap;
    uint32_t pool_off;
    uint32_t total_size;
    uint32_t global_used;
    uint32_t ctx_used;
};

struct DictSlot {
    uint32_t hash;
    uint32_t key_off;
    uint32_t val_off;
    uint32_t pad;
};

using TranslateFn = void* (MSABI*)(void* ret, const char* ctx, const char* src, const char* dis, int n);
using FromViewFn = void* (MSABI*)(void* ret, const ByteView* view);
using FromUtf8StrFn = void* (MSABI*)(void* ret, const char* s, long long len);
using QsCstrCtorFn = void* (MSABI*)(void* self, const char* s);
using QsUtf16Fn = const unsigned short* (MSABI*)(const void* self);
using QsSizeFn = long long (MSABI*)(const void* self);
using QsDtorFn = void (MSABI*)(void* self);
using QsDefaultCtorFn = void* (MSABI*)(void* self);
using QTranslatorCtorFn = void* (MSABI*)(void* self, void* parent);
using QTranslatorLoadMemFn = bool (MSABI*)(void* self, const unsigned char* data, int len, const void* dir_qs);
using InstallTranslatorFn = bool (MSABI*)(void* translator);
using Set1Fn = void (MSABI*)(void* self, const void* qs);
using Set3Fn = void (MSABI*)(void* self, int col, const void* qs);

static TranslateFn p_orig_translate = nullptr;
static FromViewFn p_orig_fromlatin1 = nullptr;
static FromViewFn p_orig_fromutf8_bv = nullptr;
static QsCstrCtorFn p_orig_qs_cstr = nullptr;

static FromUtf8StrFn p_qs_fromutf8_str = nullptr;
static QsUtf16Fn p_qs_utf16 = nullptr;
static QsSizeFn p_qs_size = nullptr;
static QsDtorFn p_qs_dtor = nullptr;
static QsDefaultCtorFn p_qs_default_ctor = nullptr;
static QTranslatorCtorFn p_tr_ctor = nullptr;
static QTranslatorLoadMemFn p_tr_load_mem = nullptr;
static InstallTranslatorFn p_install_tr = nullptr;

static volatile void* g_dict_base = nullptr;
static wchar_t g_dict_path[MAX_PATH] = {0};
static wchar_t g_wl_path[MAX_PATH] = {0};
static wchar_t g_log_dir[MAX_PATH] = {0};
static FILETIME g_dict_last_write = {0,0};
static FILETIME g_wl_last_write = {0,0};

static int g_obs_fl_enabled = 0;
static int g_obs_qs_enabled = 0;

struct WlHeader { char magic[8]; uint32_t count; uint32_t pool_off; };
struct WlEntry { uint32_t mod_idx; uint32_t rva; uint32_t str_off; };
static volatile const uint8_t* g_wl_map_base = nullptr;
static uintptr_t g_mod_base[2] = {0, 0};
static size_t g_mod_size[2] = {0, 0};

static volatile LONG g_tr_calls = 0;
static volatile LONG g_tr_hits = 0;
static volatile LONG g_set_calls = 0;
static volatile LONG g_set_hits = 0;
static volatile LONG g_fl_calls = 0;
static volatile LONG g_fl_wl_hits = 0;
static volatile LONG g_fu_calls = 0;
static volatile LONG g_qs_calls = 0;
static volatile LONG g_qs_wl_hits = 0;
static volatile LONG g_patched_core = 0;
static volatile LONG g_patched_set = 0;
static volatile LONG g_hooks_installed = 0;
static volatile LONG g_qt_tr_installed = 0;
static volatile LONG g_qt_ptrs_ok = 0;
static volatile LONG g_dict_ok = 0;
static int g_channels = 10;

struct ObsRecord {
    uint32_t kind;       // 1=tr miss, 2=set miss, 3=fromLatin1 obs, 4=fromUtf8 obs, 5=qs_cstr obs
    uint32_t rva;
    uint32_t mod_idx;
    uint32_t len;
    char text[200];
};
#define OBS_CAP 65536
static ObsRecord* g_obs_ring = nullptr;
static volatile LONG g_obs_seq = 0;
static CRITICAL_SECTION g_obs_cs;

struct RateSlot { volatile LONG key; volatile LONG count; };
#define RATE_CAP 16384
static RateSlot g_rate[RATE_CAP];

struct SampleRecord { char src[128]; char zh[128]; };
#define SAMPLE_CAP 1024
static SampleRecord g_samples[SAMPLE_CAP];
static volatile LONG g_sample_count = 0;

static void record_sample(const char* src, const char* zh) {
    if (!src || !zh) return;
    LONG idx = InterlockedIncrement(&g_sample_count) - 1;
    if (idx < 0 || idx >= SAMPLE_CAP) return;
    strncpy(g_samples[idx].src, src, sizeof(g_samples[idx].src) - 1);
    strncpy(g_samples[idx].zh, zh, sizeof(g_samples[idx].zh) - 1);
}

static bool allow_rate(uint32_t kind, uint32_t rva, int max_per_window) {
    uint32_t key = ((rva * 2654435761u) ^ (kind * 97u)) | 1u;
    uint32_t idx = key & (RATE_CAP - 1);
    for (int probe = 0; probe < 4; ++probe) {
        LONG cur = g_rate[idx].key;
        if (cur == 0) {
            LONG got = InterlockedCompareExchange(&g_rate[idx].key, (LONG)key, 0);
            if (got == 0) {
                InterlockedExchange(&g_rate[idx].count, 1);
                return true;
            }
            cur = got;
        }
        if ((uint32_t)cur == key) {
            LONG c = InterlockedIncrement(&g_rate[idx].count);
            return c <= max_per_window;
        }
        idx = (idx + 1) & (RATE_CAP - 1);
    }
    return false;
}

static bool looks_like_ui_text(const char* s, int n) {
    if (n < 2 || n > 190) return false;
    bool has_alpha = false;
    for (int i = 0; i < n; ++i) {
        unsigned char c = (unsigned char)s[i];
        if (c < 32 || c > 126) return false;
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z')) has_alpha = true;
    }
    if (!has_alpha) return false;
    if (s[0] == '/' || s[0] == '\\' || (n > 2 && s[1] == ':')) return false;
    if (strstr(s, ".htm") || strstr(s, ".html") || strstr(s, "://") || strstr(s, "%2F") || strstr(s, "__")) return false;
    if (s[0] == '*' || s[0] == '.') return false;
    return true;
}

static void record_obs(uint32_t kind, const char* src, int len, uint32_t rva, uint32_t mod_idx) {
    if (!g_obs_ring || !src) return;
    if (!allow_rate(kind, rva ? rva : 1u, (kind == 3 || kind == 4 || kind == 5) ? 8 : 40)) return;
    if (len > 198) len = 198;
    EnterCriticalSection(&g_obs_cs);
    LONG seq = InterlockedIncrement(&g_obs_seq);
    LONG idx = (LONG)((uint32_t)seq % OBS_CAP);
    ObsRecord* r = &g_obs_ring[idx];
    memset(r, 0, sizeof(ObsRecord));
    r->kind = kind;
    r->rva = rva;
    r->mod_idx = mod_idx;
    r->len = (uint32_t)len;
    memcpy(r->text, src, len);
    r->text[len] = 0;
    LeaveCriticalSection(&g_obs_cs);
}

static uint32_t fnv1a32_bytes(const char* data, size_t len) {
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < len; ++i) {
        h ^= (unsigned char)data[i];
        h *= 16777619u;
    }
    return h | 1u;
}

static const char* lookup_in_table(const uint8_t* base, const DictSlot* slots, uint32_t cap, const char* key, size_t key_len) {
    if (!base || !slots || cap == 0 || !key) return nullptr;
    uint32_t h = fnv1a32_bytes(key, key_len);
    uint32_t idx = h & (cap - 1);
    uint32_t pool_off = ((const DictHeader*)base)->pool_off;
    for (uint32_t i = 0; i < cap; ++i) {
        const DictSlot& s = slots[idx];
        if (s.key_off == 0) return nullptr;
        if (s.hash == h) {
            const char* sk = (const char*)(base + pool_off + s.key_off);
            size_t j = 0;
            for (; j < key_len; ++j) {
                if (sk[j] != key[j]) break;
            }
            if (j == key_len && sk[key_len] == '\0') {
                return (const char*)(base + pool_off + s.val_off);
            }
        }
        idx = (idx + 1) & (cap - 1);
    }
    return nullptr;
}

static const char* lookup_global(const uint8_t* base, const char* key, size_t key_len) {
    if (!base) return nullptr;
    const DictHeader* hdr = (const DictHeader*)base;
    if (memcmp(hdr->magic, "EDEMZH01", 8) != 0) return nullptr;
    const DictSlot* slots = (const DictSlot*)(base + 32);
    return lookup_in_table(base, slots, hdr->global_cap, key, key_len);
}

static const char* lookup_ctx(const uint8_t* base, const char* ctx, const char* src) {
    if (!base || !ctx || !src) return nullptr;
    const DictHeader* hdr = (const DictHeader*)base;
    if (memcmp(hdr->magic, "EDEMZH01", 8) != 0) return nullptr;
    char buf[2048];
    size_t cl = strlen(ctx);
    size_t sl = strlen(src);
    if (cl == 0 || cl > 300 || sl > 1500 || cl + sl + 1 >= sizeof(buf)) return nullptr;
    memcpy(buf, ctx, cl);
    buf[cl] = '\x1f';
    memcpy(buf + cl + 1, src, sl);
    size_t total = cl + 1 + sl;
    const DictSlot* cslots = (const DictSlot*)(base + 32 + (size_t)hdr->global_cap * 16);
    return lookup_in_table(base, cslots, hdr->ctx_cap, buf, total);
}

static const char* lookup_safe_table(const uint8_t* base, const char* key, size_t key_len) {
    if (!base) return nullptr;
    const DictHeader* hdr = (const DictHeader*)base;
    if (memcmp(hdr->magic, "EDEMZH01", 8) != 0) return nullptr;
    size_t slots_off = 32 + (size_t)(hdr->global_cap + hdr->ctx_cap) * 16;
    if (hdr->pool_off <= slots_off) return nullptr;
    uint32_t cap = (uint32_t)((hdr->pool_off - slots_off) / 16);
    if (cap == 0 || cap > 1048576) return nullptr;
    const DictSlot* slots = (const DictSlot*)(base + slots_off);
    return lookup_in_table(base, slots, cap, key, key_len);
}

struct PatternEntry { const char* src; const char* zh; const char* lit0; int lit0_len; };
#include "patterns.inc"

static bool match_one_pattern(const PatternEntry& pe, const char* src, size_t sl, const char* caps[10], size_t cap_lens[10]) {
    const char* p = pe.src;
    const char* s = src;
    const char* end = src + sl;
    bool setf[10] = {false};
    for (int i = 0; i < 10; ++i) { caps[i] = nullptr; cap_lens[i] = 0; }

    while (*p && !(p[0] == '%' && p[1] >= '1' && p[1] <= '9')) {
        if (s >= end || *s != *p) return false;
        ++s; ++p;
    }
    while (*p) {
        if (!(p[0] == '%' && p[1] >= '1' && p[1] <= '9')) return false;
        int d = p[1] - '0';
        p += 2;
        const char* lit = p;
        while (*p && !(p[0] == '%' && p[1] >= '1' && p[1] <= '9')) ++p;
        size_t llen = (size_t)(p - lit);
        if (llen == 0) {
            if (*p != '\0') return false; // adjacent placeholders intentionally unsupported
            size_t rem = (size_t)(end - s);
            if (rem > 300) return false;
            if (setf[d]) { if (cap_lens[d] != rem || memcmp(caps[d], s, rem) != 0) return false; }
            else { caps[d] = s; cap_lens[d] = rem; setf[d] = true; }
            s += rem;
        } else {
            const char* f = s;
            size_t rem = (size_t)(end - f);
            while (rem >= llen && memcmp(f, lit, llen) != 0) { ++f; --rem; }
            if (rem < llen) return false;
            size_t clen = (size_t)(f - s);
            if (clen > 300) return false;
            if (setf[d]) { if (cap_lens[d] != clen || memcmp(caps[d], s, clen) != 0) return false; }
            else { caps[d] = s; cap_lens[d] = clen; setf[d] = true; }
            s = f + llen;
        }
    }
    return s == end;
}

static const char* match_dynamic_templates(const char* src, char* out_buf, size_t out_cap) {
    if (!src || !out_buf || out_cap < 64) return nullptr;
    size_t sl = strlen(src);
    if (sl < 20 || sl > 600) return nullptr;
    for (int i = 0; i < kPatternCount; ++i) {
        const PatternEntry& pe = kPatternEntries[i];
        if (pe.lit0_len > 0) {
            if ((size_t)pe.lit0_len > sl) continue;
            if (memcmp(src, pe.lit0, (size_t)pe.lit0_len) != 0) continue;
        }
        const char* caps[10] = {0};
        size_t cap_lens[10] = {0};
        if (!match_one_pattern(pe, src, sl, caps, cap_lens)) continue;
        size_t o = 0;
        const char* zp = pe.zh;
        while (*zp) {
            if (zp[0] == '%' && zp[1] >= '1' && zp[1] <= '9') {
                int d = zp[1] - '0';
                const char* cp = caps[d] ? caps[d] : "";
                size_t cl = caps[d] ? cap_lens[d] : 0;
                if (o + cl >= out_cap) return nullptr;
                memcpy(out_buf + o, cp, cl);
                o += cl;
                zp += 2;
            } else {
                if (o + 1 >= out_cap) return nullptr;
                out_buf[o++] = *zp++;
            }
        }
        out_buf[o] = '\0';
        return out_buf;
    }
    return nullptr;
}

static const char* translate_lookup(const char* src, char* out_buf, size_t out_cap) {
    if (!src) return nullptr;
    const uint8_t* base = (const uint8_t*)g_dict_base;
    if (!base) return nullptr;
    size_t sl = strlen(src);
    if (sl == 0 || sl > 1800) return nullptr;

    const char* v = lookup_global(base, src, sl);
    if (v) return v;

    // Whitespace-normalized lookup: trim leading/trailing spaces and collapse internal runs of spaces/newlines into one space.
    if (sl < 1800) {
        char norm[1800];
        size_t ni = 0;
        bool in_space = false;
        for (size_t i = 0; i < sl; ++i) {
            char c = src[i];
            if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
                if (ni > 0) in_space = true;
            } else {
                if (in_space) { if (ni < sizeof(norm) - 1) norm[ni++] = ' '; in_space = false; }
                if (ni < sizeof(norm) - 1) norm[ni++] = c;
            }
        }
        norm[ni] = '\0';
        if (ni > 0 && (ni != sl || memcmp(norm, src, sl) != 0)) {
            const char* nv = lookup_global(base, norm, ni);
            if (nv) return nv;
        }
    }

    const char* amp = nullptr;
    bool has_amp = false;
    char clean[2048];
    if (sl < sizeof(clean)) {
        size_t ci = 0;
        for (size_t i = 0; i < sl; ++i) {
            if (src[i] == '&') {
                if (i + 1 < sl && src[i+1] == '&') {
                    if (ci < sizeof(clean) - 1) clean[ci++] = '&';
                    ++i;
                    continue;
                }
                has_amp = true;
                if (!amp && i + 1 < sl && ((src[i+1] >= 'A' && src[i+1] <= 'Z') || (src[i+1] >= 'a' && src[i+1] <= 'z') || (src[i+1] >= '0' && src[i+1] <= '9'))) {
                    amp = src + i + 1;
                }
                continue;
            }
            clean[ci++] = src[i];
        }
        clean[ci] = '\0';
        if (ci > 0 && ci < out_cap - 16) {
            const char* v2 = lookup_global(base, clean, ci);
            if (v2) {
                if (has_amp && amp && strstr(v2, "(&") == nullptr) {
                    size_t vl = strlen(v2);
                    if (vl + 8 < out_cap) {
                        memcpy(out_buf, v2, vl);
                        out_buf[vl++] = '(';
                        out_buf[vl++] = '&';
                        out_buf[vl++] = amp[0];
                        out_buf[vl++] = ')';
                        out_buf[vl] = '\0';
                        return out_buf;
                    }
                }
                return v2;
            }
        }
    }
    if (sl > 4 && src[0] == 'E' && src[1] == 'D' && src[2] == 'E' && src[3] == 'M' && sl < 900) {
        static const char* const tsrc[3] = { "EDEM Creator - ", "EDEM Analyst - ", "EDEM Simulator - " };
        static const char* const tzh[3] = { "EDEM 前处理 - ", "EDEM 后处理 - ", "EDEM 求解器 - " };
        for (int i = 0; i < 3; ++i) {
            size_t pl = strlen(tsrc[i]);
            if (sl > pl && memcmp(src, tsrc[i], pl) == 0) {
                size_t zl = strlen(tzh[i]);
                size_t rest = sl - pl;
                if (zl + rest + 1 < out_cap) {
                    memcpy(out_buf, tzh[i], zl);
                    memcpy(out_buf + zl, src + pl, rest);
                    out_buf[zl + rest] = '\0';
                    return out_buf;
                }
            }
        }
    }
    const char* pv = match_dynamic_templates(src, out_buf, out_cap);
    if (pv) return pv;

    // Display-only "Label: value" translation when prefix matches dict and value contains a digit (numeric readout).
    if (sl < 1500 && strchr(src, ':')) {
        size_t o = 0;
        int matched = 0;
        size_t pos = 0;
        while (pos < sl) {
            size_t le = pos;
            while (le < sl && src[le] != '\n' && src[le] != '\r') ++le;
            size_t line_len = le - pos;
            const char* colon = line_len ? (const char*)memchr(src + pos, ':', line_len) : nullptr;
            bool used = false;
            if (colon && line_len > 3) {
                size_t lab_end = (size_t)(colon - (src + pos));
                while (lab_end > 0 && src[pos + lab_end - 1] == ' ') --lab_end;
                size_t tail_off = pos + (size_t)(colon - (src + pos));
                size_t tail_len = line_len - (tail_off - pos);
                bool has_digit = false;
                for (size_t k = 1; k < tail_len; ++k) {
                    char vc = src[tail_off + k];
                    if (vc >= '0' && vc <= '9') { has_digit = true; break; }
                }
                if (has_digit && lab_end >= 2 && lab_end <= 60) {
                    const char* lv = lookup_global(base, src + pos, lab_end);
                    if (lv) {
                        size_t vlen = strlen(lv);
                        if (o + vlen + tail_len + 2 < out_cap) {
                            memcpy(out_buf + o, lv, vlen); o += vlen;
                            memcpy(out_buf + o, src + tail_off, tail_len); o += tail_len;
                            used = true; matched++;
                        }
                    }
                }
            }
            if (!used) {
                if (o + line_len + 2 < out_cap) { memcpy(out_buf + o, src + pos, line_len); o += line_len; }
            }
            if (le < sl && src[le] == '\r') le++;
            if (le < sl && src[le] == '\n') le++;
            if (le < sl && o + 1 < out_cap) out_buf[o++] = '\n';
            pos = le;
        }
        if (matched > 0 && o < out_cap) {
            out_buf[o] = '\0';
            return out_buf;
        }
    }
    return nullptr;
}

static void map_caller_info(uintptr_t ret_addr, uint32_t* mod_idx, uint32_t* rva) {
    *mod_idx = 0xFFFFFFFFu;
    *rva = 0;
    for (int i = 0; i < 2; ++i) {
        if (g_mod_base[i] && ret_addr >= g_mod_base[i] && ret_addr < g_mod_base[i] + g_mod_size[i]) {
            *mod_idx = (uint32_t)i;
            *rva = (uint32_t)(ret_addr - g_mod_base[i]);
            return;
        }
    }
}

static const char* wl_lookup_expected(uint32_t mod_idx, uint32_t rva) {
    const uint8_t* base = (const uint8_t*)g_wl_map_base;
    if (!base) return nullptr;
    const WlHeader* hdr = (const WlHeader*)base;
    if (memcmp(hdr->magic, "EDMWL002", 8) != 0 || hdr->count == 0) return nullptr;
    const WlEntry* ents = (const WlEntry*)(base + 16);
    uint32_t lo = 0, hi = hdr->count;
    uint64_t want = ((uint64_t)mod_idx << 32) | rva;
    while (lo < hi) {
        uint32_t mid = (lo + hi) >> 1;
        uint64_t k = ((uint64_t)ents[mid].mod_idx << 32) | ents[mid].rva;
        if (k < want) lo = mid + 1;
        else if (k > want) hi = mid;
        else return (const char*)(base + ents[mid].str_off);
    }
    return nullptr;
}

static void* map_wl_file(const wchar_t* path, FILETIME* out_ft) {
    WIN32_FILE_ATTRIBUTE_DATA fad;
    if (GetFileAttributesExW(path, GetFileExInfoStandard, &fad)) *out_ft = fad.ftLastWriteTime;
    HANDLE hf = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (hf == INVALID_HANDLE_VALUE) return nullptr;
    HANDLE hm = CreateFileMappingW(hf, nullptr, PAGE_READONLY, 0, 0, nullptr);
    if (!hm) { CloseHandle(hf); return nullptr; }
    void* view = MapViewOfFile(hm, FILE_MAP_READ, 0, 0, 0);
    if (!view) { CloseHandle(hm); CloseHandle(hf); return nullptr; }
    const WlHeader* hdr = (const WlHeader*)view;
    if (memcmp(hdr->magic, "EDMWL002", 8) != 0) { UnmapViewOfFile(view); CloseHandle(hm); CloseHandle(hf); return nullptr; }
    return view;
}

static void load_whitelist_bits(void) {
    if (!g_wl_path[0]) return;
    FILETIME ft = {0,0};
    void* view = map_wl_file(g_wl_path, &ft);
    if (view) {
        InterlockedExchangePointer((volatile PVOID*)&g_wl_map_base, view);
        g_wl_last_write = ft;
    }
}

static void* MSABI __attribute__((noinline)) hook_translate(void* ret, const char* ctx, const char* src, const char* dis, int n) {
    if (!(g_channels & 1)) return p_orig_translate(ret, ctx, src, dis, n);
    InterlockedIncrement(&g_tr_calls);
    if (src && (uintptr_t)src > 0x10000) {
        char out_buf[4096];
        const char* zh = translate_lookup(src, out_buf, sizeof(out_buf));
        if (ctx && (uintptr_t)ctx > 0x10000) {
            const uint8_t* base = (const uint8_t*)g_dict_base;
            if (base) {
                const char* cv = lookup_ctx(base, ctx, src);
                if (cv) zh = cv;
            }
        }
        if (zh && p_qs_fromutf8_str) {
            InterlockedIncrement(&g_tr_hits);
            record_sample(src, zh);
            return p_qs_fromutf8_str(ret, zh, -1);
        }
        uint32_t mod_idx, rva;
        map_caller_info((uintptr_t)__builtin_return_address(0), &mod_idx, &rva);
        record_obs(1, src, (int)strlen(src), rva, mod_idx);
    }
    return p_orig_translate(ret, ctx, src, dis, n);
}

static void* __attribute__((noinline)) handle_from_view(FromViewFn orig, void* ret, const ByteView* view, uint32_t kind, volatile LONG* counter, volatile LONG* hits_counter, uintptr_t ra) {
    if (!(g_channels & 4)) return orig(ret, view);
    if (counter) InterlockedIncrement(counter);
    uint32_t mod_idx, rva;
    map_caller_info(ra, &mod_idx, &rva);

    if (view && view->size >= 1 && view->size <= 1800 && view->data && (uintptr_t)view->data > 0x10000) {
        const char* exp = wl_lookup_expected(mod_idx, rva);
        if (exp) {
            size_t n = (size_t)view->size;
            size_t el = strlen(exp);
            if (n == el && memcmp(view->data, exp, n) == 0) {
                char out_buf[4096];
                const char* zh = translate_lookup(exp, out_buf, sizeof(out_buf));
                if (zh && p_qs_fromutf8_str) {
                    if (hits_counter) InterlockedIncrement(hits_counter);
                    record_sample(exp, zh);
                    return p_qs_fromutf8_str(ret, zh, -1);
                } else {
                    record_obs(6, exp, (int)el, rva, mod_idx);
                }
            }
        } else if (kind == 3 && g_obs_fl_enabled) {
            if (looks_like_ui_text(view->data, (int)view->size)) {
                record_obs(kind, view->data, (int)view->size, rva, mod_idx);
            }
        }
    }
    return orig(ret, view);
}

static void* MSABI __attribute__((noinline)) hook_fromlatin1(void* ret, const ByteView* view) {
    uintptr_t ra = (uintptr_t)__builtin_return_address(0);
    return handle_from_view(p_orig_fromlatin1, ret, view, 3, &g_fl_calls, &g_fl_wl_hits, ra);
}

static void* MSABI __attribute__((noinline)) hook_fromutf8_bv(void* ret, const ByteView* view) {
    uintptr_t ra = (uintptr_t)__builtin_return_address(0);
    return handle_from_view(p_orig_fromutf8_bv, ret, view, 4, &g_fu_calls, nullptr, ra);
}

static void* MSABI __attribute__((noinline)) hook_qs_cstr(void* self, const char* str) {
    if (!(g_channels & 4)) return p_orig_qs_cstr(self, str);
    InterlockedIncrement(&g_qs_calls);
    uintptr_t ra = (uintptr_t)__builtin_return_address(0);
    uint32_t mod_idx, rva;
    map_caller_info(ra, &mod_idx, &rva);
    if (str && (uintptr_t)str > 0x10000 && p_orig_qs_cstr) {
        const char* exp = wl_lookup_expected(mod_idx, rva);
        if (exp) {
            if (strcmp(exp, str) == 0) {
                char out_buf[4096];
                const char* zh = translate_lookup(exp, out_buf, sizeof(out_buf));
                if (zh) {
                    InterlockedIncrement(&g_qs_wl_hits);
                    record_sample(str, zh);
                    return p_orig_qs_cstr(self, zh);
                } else {
                    record_obs(6, exp, (int)strlen(exp), rva, mod_idx);
                }
            }
        } else if (g_obs_qs_enabled) {
            int l = (int)strlen(str);
            if (looks_like_ui_text(str, l)) record_obs(5, str, l, rva, mod_idx);
        }
    }
    return p_orig_qs_cstr(self, str);
}

static bool build_tmp_qs(const void* qs, void* tmp_out, char* src_out, int src_cap) {
    if (!(g_channels & 2)) return false;
    if (!qs || !p_qs_size || !p_qs_utf16 || !p_qs_fromutf8_str || !p_qs_dtor) return false;
    long long ulen = p_qs_size(qs);
    if (ulen < 1 || ulen > 2000) return false;
    const unsigned short* u16 = p_qs_utf16(qs);
    if (!u16) return false;
    char buf[8192];
    int n = WideCharToMultiByte(CP_UTF8, 0, (LPCWSTR)u16, (int)ulen, buf, (int)sizeof(buf) - 1, nullptr, nullptr);
    if (n <= 0) return false;
    buf[n] = '\0';
    char out_buf[16384];
    const char* zh = translate_lookup(buf, out_buf, sizeof(out_buf));
    if (!zh) {
        if (src_out && src_cap > 1) {
            int m = n < src_cap - 1 ? n : src_cap - 1;
            memcpy(src_out, buf, m);
            src_out[m] = '\0';
        }
        return false;
    }
    record_sample(buf, zh);
    p_qs_fromutf8_str(tmp_out, zh, -1);
    return true;
}

static Set1Fn g_orig_s1[64] = {0};
static Set3Fn g_orig_s3[16] = {0};

static bool is_chart_type_tab_string(const char* b) {
    if (!b) return false;
    return strcmp(b, "Histogram") == 0 || strcmp(b, "Line") == 0 || strcmp(b, "Scatter") == 0 ||
           strcmp(b, "Pie") == 0 || strcmp(b, "Frequency Spectra") == 0 || strcmp(b, "Spectra") == 0;
}

static bool qs_is_protected_tab_label(const void* qs) {
    if (!qs || !p_qs_size || !p_qs_utf16) return false;
    long long ulen = p_qs_size(qs);
    if (ulen < 3 || ulen > 40) return false;
    const unsigned short* u16 = p_qs_utf16(qs);
    if (!u16) return false;
    // ASCII-only check (English source labels)
    char a[64];
    for (long long i = 0; i < ulen; ++i) {
        if (u16[i] > 127) return false;
        a[i] = (char)u16[i];
    }
    a[ulen] = '\0';
    return is_chart_type_tab_string(a);
}

static void setter_common_ex(Set1Fn orig, void* self, const void* qs, uintptr_t ra, bool is_item_text) {
    if (is_item_text ? !(g_channels & 8) : !(g_channels & 2)) { orig(self, qs); return; }
    InterlockedIncrement(&g_set_calls);
    alignas(16) unsigned char tmp[64];
    char srcbuf[512];
    srcbuf[0] = 0;
    if (build_tmp_qs(qs, tmp, srcbuf, sizeof(srcbuf))) {
        InterlockedIncrement(&g_set_hits);
        orig(self, tmp);
        p_qs_dtor(tmp);
        return;
    }
    if (srcbuf[0]) {
        uint32_t mod_idx, rva;
        map_caller_info(ra, &mod_idx, &rva);
        record_obs(2, srcbuf, (int)strlen(srcbuf), rva, mod_idx);
    }
    orig(self, qs);
}

static void item_common_ex(Set3Fn orig, void* self, int col, const void* qs, uintptr_t ra, bool is_item_text) {
    if (is_item_text ? !(g_channels & 8) : !(g_channels & 2)) { orig(self, col, qs); return; }
    if (qs_is_protected_tab_label(qs)) { orig(self, col, qs); return; }
    InterlockedIncrement(&g_set_calls);
    alignas(16) unsigned char tmp[64];
    if (build_tmp_qs(qs, tmp, nullptr, 0)) {
        InterlockedIncrement(&g_set_hits);
        orig(self, col, tmp);
        p_qs_dtor(tmp);
        return;
    }
    orig(self, col, qs);
}

#define GEN_S1(N) static void MSABI __attribute__((noinline)) set1_hook_##N(void* self, const void* qs) { setter_common_ex(g_orig_s1[N], self, qs, (uintptr_t)__builtin_return_address(0), (N == 11)); }
GEN_S1(0) GEN_S1(1) GEN_S1(2) GEN_S1(3) GEN_S1(4) GEN_S1(5) GEN_S1(6) GEN_S1(7)
GEN_S1(8) GEN_S1(9) GEN_S1(10) GEN_S1(11) GEN_S1(12) GEN_S1(13) GEN_S1(14) GEN_S1(15)
GEN_S1(16) GEN_S1(17) GEN_S1(18) GEN_S1(19) GEN_S1(20) GEN_S1(21) GEN_S1(22) GEN_S1(23)
GEN_S1(24) GEN_S1(25) GEN_S1(26) GEN_S1(27) GEN_S1(28) GEN_S1(29) GEN_S1(30) GEN_S1(31)
GEN_S1(32) GEN_S1(33) GEN_S1(34) GEN_S1(35) GEN_S1(36) GEN_S1(37) GEN_S1(38) GEN_S1(39)
GEN_S1(40) GEN_S1(41) GEN_S1(42) GEN_S1(43) GEN_S1(44) GEN_S1(45) GEN_S1(46) GEN_S1(47)
GEN_S1(48) GEN_S1(49) GEN_S1(50) GEN_S1(51) GEN_S1(52) GEN_S1(53) GEN_S1(54) GEN_S1(55)
GEN_S1(56) GEN_S1(57) GEN_S1(58) GEN_S1(59) GEN_S1(60) GEN_S1(61) GEN_S1(62) GEN_S1(63)

static Set1Fn g_set1_hooks[64] = {
    set1_hook_0, set1_hook_1, set1_hook_2, set1_hook_3, set1_hook_4, set1_hook_5, set1_hook_6, set1_hook_7,
    set1_hook_8, set1_hook_9, set1_hook_10, set1_hook_11, set1_hook_12, set1_hook_13, set1_hook_14, set1_hook_15,
    set1_hook_16, set1_hook_17, set1_hook_18, set1_hook_19, set1_hook_20, set1_hook_21, set1_hook_22, set1_hook_23,
    set1_hook_24, set1_hook_25, set1_hook_26, set1_hook_27, set1_hook_28, set1_hook_29, set1_hook_30, set1_hook_31,
    set1_hook_32, set1_hook_33, set1_hook_34, set1_hook_35, set1_hook_36, set1_hook_37, set1_hook_38, set1_hook_39,
    set1_hook_40, set1_hook_41, set1_hook_42, set1_hook_43, set1_hook_44, set1_hook_45, set1_hook_46, set1_hook_47,
    set1_hook_48, set1_hook_49, set1_hook_50, set1_hook_51, set1_hook_52, set1_hook_53, set1_hook_54, set1_hook_55,
    set1_hook_56, set1_hook_57, set1_hook_58, set1_hook_59, set1_hook_60, set1_hook_61, set1_hook_62, set1_hook_63
};

#define GEN_S3(N) static void MSABI __attribute__((noinline)) set3_hook_##N(void* self, int col, const void* qs) { item_common_ex(g_orig_s3[N], self, col, qs, (uintptr_t)__builtin_return_address(0), (N == 0 || N == 3)); }
GEN_S3(0) GEN_S3(1) GEN_S3(2) GEN_S3(3) GEN_S3(4) GEN_S3(5) GEN_S3(6) GEN_S3(7)
GEN_S3(8) GEN_S3(9) GEN_S3(10) GEN_S3(11) GEN_S3(12) GEN_S3(13) GEN_S3(14) GEN_S3(15)
static Set3Fn g_set3_hooks[16] = {
    set3_hook_0, set3_hook_1, set3_hook_2, set3_hook_3, set3_hook_4, set3_hook_5, set3_hook_6, set3_hook_7,
    set3_hook_8, set3_hook_9, set3_hook_10, set3_hook_11, set3_hook_12, set3_hook_13, set3_hook_14, set3_hook_15
};

static void* g_orig_ex[64] = {0};
static void* g_extra_hooks[64] = {0};

using CtorQS_P_P_Fn = void* (MSABI*)(void* self, const void* qs, void* p, uint32_t f);
using CtorQS_P_P2_Fn = void* (MSABI*)(void* self, const void* qs, void* p);
using QS_Only_Fn = void* (MSABI*)(void* self, const void* qs);
using CtorIconQS_P_Fn = void* (MSABI*)(void* self, void* icon, const void* qs, void* p);
using AddActionIconQS_Fn = void* (MSABI*)(void* self, void* icon, const void* qs);
using AddActionQSKS_Fn = void* (MSABI*)(void* self, const void* qs, void* ks);
using AddTabW_QS_Fn = int (MSABI*)(void* self, void* w, const void* qs);
using AddTabW_Icon_QS_Fn = int (MSABI*)(void* self, void* w, void* icon, const void* qs);
using MsgBoxCtorFn = void* (MSABI*)(void* self, int icon, const void* text_qs, const void* title_qs, uint32_t buttons, void* parent, uint32_t flags);

static void* MSABI __attribute__((noinline)) ex0_ctor_lbl(void* self, const void* qs, void* p, uint32_t f) {
    alignas(16) unsigned char tmp[64];
    InterlockedIncrement(&g_set_calls);
    bool hit = build_tmp_qs(qs, tmp, nullptr, 0);
    void* r = hit ? ((CtorQS_P_P_Fn)g_orig_ex[0])(self, tmp, p, f) : ((CtorQS_P_P_Fn)g_orig_ex[0])(self, qs, p, f);
    if (hit) { InterlockedIncrement(&g_set_hits); p_qs_dtor(tmp); }
    return r;
}
static void* MSABI __attribute__((noinline)) ex1_ctor_btn(void* self, const void* qs, void* p) {
    alignas(16) unsigned char tmp[64];
    InterlockedIncrement(&g_set_calls);
    bool hit = build_tmp_qs(qs, tmp, nullptr, 0);
    void* r = hit ? ((CtorQS_P_P2_Fn)g_orig_ex[1])(self, tmp, p) : ((CtorQS_P_P2_Fn)g_orig_ex[1])(self, qs, p);
    if (hit) { InterlockedIncrement(&g_set_hits); p_qs_dtor(tmp); }
    return r;
}
static void* MSABI __attribute__((noinline)) ex2_ctor_btn_icon(void* self, void* icon, const void* qs, void* p) {
    alignas(16) unsigned char tmp[64];
    InterlockedIncrement(&g_set_calls);
    bool hit = build_tmp_qs(qs, tmp, nullptr, 0);
    void* r = hit ? ((CtorIconQS_P_Fn)g_orig_ex[2])(self, icon, tmp, p) : ((CtorIconQS_P_Fn)g_orig_ex[2])(self, icon, qs, p);
    if (hit) { InterlockedIncrement(&g_set_hits); p_qs_dtor(tmp); }
    return r;
}
static void* MSABI __attribute__((noinline)) ex3_ctor_act(void* self, const void* qs, void* p) {
    alignas(16) unsigned char tmp[64];
    InterlockedIncrement(&g_set_calls);
    bool hit = build_tmp_qs(qs, tmp, nullptr, 0);
    void* r = hit ? ((CtorQS_P_P2_Fn)g_orig_ex[3])(self, tmp, p) : ((CtorQS_P_P2_Fn)g_orig_ex[3])(self, qs, p);
    if (hit) { InterlockedIncrement(&g_set_hits); p_qs_dtor(tmp); }
    return r;
}
static void* MSABI __attribute__((noinline)) ex4_ctor_act_icon(void* self, void* icon, const void* qs, void* p) {
    alignas(16) unsigned char tmp[64];
    InterlockedIncrement(&g_set_calls);
    bool hit = build_tmp_qs(qs, tmp, nullptr, 0);
    void* r = hit ? ((CtorIconQS_P_Fn)g_orig_ex[4])(self, icon, tmp, p) : ((CtorIconQS_P_Fn)g_orig_ex[4])(self, icon, qs, p);
    if (hit) { InterlockedIncrement(&g_set_hits); p_qs_dtor(tmp); }
    return r;
}
static void* MSABI __attribute__((noinline)) ex5_addaction_qs(void* self, const void* qs) {
    alignas(16) unsigned char tmp[64];
    InterlockedIncrement(&g_set_calls);
    bool hit = build_tmp_qs(qs, tmp, nullptr, 0);
    void* r = hit ? ((QS_Only_Fn)g_orig_ex[5])(self, tmp) : ((QS_Only_Fn)g_orig_ex[5])(self, qs);
    if (hit) { InterlockedIncrement(&g_set_hits); p_qs_dtor(tmp); }
    return r;
}
static void* MSABI __attribute__((noinline)) ex6_addaction_icon_qs(void* self, void* icon, const void* qs) {
    alignas(16) unsigned char tmp[64];
    InterlockedIncrement(&g_set_calls);
    bool hit = build_tmp_qs(qs, tmp, nullptr, 0);
    void* r = hit ? ((AddActionIconQS_Fn)g_orig_ex[6])(self, icon, tmp) : ((AddActionIconQS_Fn)g_orig_ex[6])(self, icon, qs);
    if (hit) { InterlockedIncrement(&g_set_hits); p_qs_dtor(tmp); }
    return r;
}
static void* MSABI __attribute__((noinline)) ex7_addaction_qs_ks(void* self, const void* qs, void* ks) {
    alignas(16) unsigned char tmp[64];
    InterlockedIncrement(&g_set_calls);
    bool hit = build_tmp_qs(qs, tmp, nullptr, 0);
    void* r = hit ? ((AddActionQSKS_Fn)g_orig_ex[7])(self, tmp, ks) : ((AddActionQSKS_Fn)g_orig_ex[7])(self, qs, ks);
    if (hit) { InterlockedIncrement(&g_set_hits); p_qs_dtor(tmp); }
    return r;
}
static void* MSABI __attribute__((noinline)) ex8_addtoolbar_qs(void* self, const void* qs) {
    alignas(16) unsigned char tmp[64];
    InterlockedIncrement(&g_set_calls);
    bool hit = build_tmp_qs(qs, tmp, nullptr, 0);
    void* r = hit ? ((QS_Only_Fn)g_orig_ex[8])(self, tmp) : ((QS_Only_Fn)g_orig_ex[8])(self, qs);
    if (hit) { InterlockedIncrement(&g_set_hits); p_qs_dtor(tmp); }
    return r;
}
static int MSABI __attribute__((noinline)) ex9_addtab_w_qs(void* self, void* w, const void* qs) {
    if (qs_is_protected_tab_label(qs)) return ((AddTabW_QS_Fn)g_orig_ex[9])(self, w, qs);
    alignas(16) unsigned char tmp[64];
    InterlockedIncrement(&g_set_calls);
    bool hit = build_tmp_qs(qs, tmp, nullptr, 0);
    int r = hit ? ((AddTabW_QS_Fn)g_orig_ex[9])(self, w, tmp) : ((AddTabW_QS_Fn)g_orig_ex[9])(self, w, qs);
    if (hit) { InterlockedIncrement(&g_set_hits); p_qs_dtor(tmp); }
    return r;
}
static int MSABI __attribute__((noinline)) ex10_addtab_w_icon_qs(void* self, void* w, void* icon, const void* qs) {
    if (qs_is_protected_tab_label(qs)) return ((AddTabW_Icon_QS_Fn)g_orig_ex[10])(self, w, icon, qs);
    alignas(16) unsigned char tmp[64];
    InterlockedIncrement(&g_set_calls);
    bool hit = build_tmp_qs(qs, tmp, nullptr, 0);
    int r = hit ? ((AddTabW_Icon_QS_Fn)g_orig_ex[10])(self, w, icon, tmp) : ((AddTabW_Icon_QS_Fn)g_orig_ex[10])(self, w, icon, qs);
    if (hit) { InterlockedIncrement(&g_set_hits); p_qs_dtor(tmp); }
    return r;
}
static void translate_mb_buttons(void* box);

static void* MSABI __attribute__((noinline)) ex11_msgbox_ctor(void* self, int icon, const void* tq, const void* sq, uint32_t btns, void* parent, uint32_t flags) {
    alignas(16) unsigned char tmp1[64];
    alignas(16) unsigned char tmp2[64];
    InterlockedIncrement(&g_set_calls);
    bool h1 = build_tmp_qs(tq, tmp1, nullptr, 0);
    bool h2 = build_tmp_qs(sq, tmp2, nullptr, 0);
    void* r = ((MsgBoxCtorFn)g_orig_ex[11])(self, icon, h1 ? (const void*)tmp1 : tq, h2 ? (const void*)tmp2 : sq, btns, parent, flags);
    translate_mb_buttons(self);
    if (h1) { p_qs_dtor(tmp1); InterlockedIncrement(&g_set_hits); }
    if (h2) { p_qs_dtor(tmp2); InterlockedIncrement(&g_set_hits); }
    return r;
}

static bool build_tmp_qs_safe_cell(const void* qs, void* tmp_out) {
    if (!(g_channels & 8)) return false;
    if (!qs || !p_qs_size || !p_qs_utf16 || !p_qs_fromutf8_str || !p_qs_dtor) return false;
    long long ulen = p_qs_size(qs);
    if (ulen < 2 || ulen > 2000) return false;
    const unsigned short* u16 = p_qs_utf16(qs);
    if (!u16) return false;
    char buf[8192];
    int n = WideCharToMultiByte(CP_UTF8, 0, (LPCWSTR)u16, (int)ulen, buf, (int)sizeof(buf) - 1, nullptr, nullptr);
    if (n <= 0) return false;
    buf[n] = '\0';
    char out_buf[16384];
    const char* zh = lookup_safe_table((const uint8_t*)g_dict_base, buf, (size_t)n);
    if (!zh) zh = match_dynamic_templates(buf, out_buf, sizeof(out_buf));
    if (!zh) return false;
    record_sample(buf, zh);
    p_qs_fromutf8_str(tmp_out, zh, -1);
    return true;
}

// Helpers resolved via GetProcAddress on Qt6Widgets.dll (real Qt functions, never our IAT hooks)
using IntSelfFn = int (MSABI*)(void* self);
using ItemByColFn = void* (MSABI*)(void* self, int col);
using HeaderItemFn = void* (MSABI*)(void* self);
using QsRetSelfFn = void* (MSABI*)(void* self, void* ret);
using QsRetSelfIntFn = void* (MSABI*)(void* self, void* ret, int col);
using BtnByStdFn = void* (MSABI*)(void* self, uint32_t sb);
using MsgBoxFlagsFn = void (MSABI*)(void* self, uint32_t flags);
using MsgBoxStatic5Fn = uint32_t (MSABI*)(void* parent, const void* t, const void* b, uint32_t a4, uint32_t a5);
using MsgBoxAboutFn = void (MSABI*)(void* parent, const void* t, const void* b);
using StatusBarMsgFn = void (MSABI*)(void* self, const void* qs, int timeout_ms);
using ItemTextCtorFn = void* (MSABI*)(void* self, const void* qs, int type);

static IntSelfFn p_qtable_colcount = nullptr, p_qtree_colcount = nullptr;
static ItemByColFn p_qtable_hitem = nullptr;
static HeaderItemFn p_qtree_headeritem = nullptr;
static QsRetSelfFn p_twi_text = nullptr;
static QsRetSelfIntFn p_twit_text_col = nullptr;
static Set1Fn p_twi_settext_real = nullptr;
static void (MSABI* p_twit_settext_col_real)(void*, int, const void*) = nullptr;
static BtnByStdFn p_dbb_button = nullptr, p_mb_button = nullptr;
static QsRetSelfFn p_abtn_text = nullptr;
static Set1Fn p_abtn_settext_real = nullptr;

static void translate_header_item_qtable(void* item) {
    if (!item || !p_twi_text || !p_twi_settext_real || !p_qs_dtor || !p_qs_size || !p_qs_utf16 || !p_qs_fromutf8_str) return;
    alignas(16) unsigned char ibuf[64];
    memset(ibuf, 0, sizeof(ibuf));
    p_twi_text(item, ibuf);
    long long ulen = p_qs_size(ibuf);
    if (ulen >= 1 && ulen < 400) {
        const unsigned short* u16 = p_qs_utf16(ibuf);
        char buf[2048];
        int n = u16 ? WideCharToMultiByte(CP_UTF8, 0, (LPCWSTR)u16, (int)ulen, buf, (int)sizeof(buf) - 1, nullptr, nullptr) : 0;
        if (n > 0) {
            buf[n] = '\0';
            char outb[16384];
            const char* zh = translate_lookup(buf, outb, sizeof(outb));
            if (zh) {
                alignas(16) unsigned char tmp[64];
                p_qs_fromutf8_str(tmp, zh, -1);
                p_twi_settext_real(item, tmp);
                p_qs_dtor(tmp);
                InterlockedIncrement(&g_set_hits);
            }
        }
    }
    p_qs_dtor(ibuf);
}

static void translate_header_item_qtree(void* item, int col) {
    if (!item || !p_twit_text_col || !p_twit_settext_col_real || !p_qs_dtor || !p_qs_size || !p_qs_utf16 || !p_qs_fromutf8_str) return;
    alignas(16) unsigned char ibuf[64];
    memset(ibuf, 0, sizeof(ibuf));
    p_twit_text_col(item, ibuf, col);
    long long ulen = p_qs_size(ibuf);
    if (ulen >= 1 && ulen < 400) {
        const unsigned short* u16 = p_qs_utf16(ibuf);
        char buf[2048];
        int n = u16 ? WideCharToMultiByte(CP_UTF8, 0, (LPCWSTR)u16, (int)ulen, buf, (int)sizeof(buf) - 1, nullptr, nullptr) : 0;
        if (n > 0) {
            buf[n] = '\0';
            char outb[16384];
            const char* zh = translate_lookup(buf, outb, sizeof(outb));
            if (zh) {
                alignas(16) unsigned char tmp[64];
                p_qs_fromutf8_str(tmp, zh, -1);
                p_twit_settext_col_real(item, col, tmp);
                p_qs_dtor(tmp);
                InterlockedIncrement(&g_set_hits);
            }
        }
    }
    p_qs_dtor(ibuf);
}

static void set_button_text_if_needed(void* btn, const char* zh_utf8) {
    if (!btn || !p_abtn_text || !p_abtn_settext_real || !p_qs_dtor || !p_qs_size || !p_qs_utf16 || !p_qs_fromutf8_str) return;
    alignas(16) unsigned char ibuf[64];
    memset(ibuf, 0, sizeof(ibuf));
    p_abtn_text(btn, ibuf);
    long long ulen = p_qs_size(ibuf);
    if (ulen >= 1 && ulen < 80) {
        const unsigned short* u16 = p_qs_utf16(ibuf);
        char cur[256];
        int n = u16 ? WideCharToMultiByte(CP_UTF8, 0, (LPCWSTR)u16, (int)ulen, cur, (int)sizeof(cur) - 1, nullptr, nullptr) : 0;
        if (n >= 0) {
            cur[n] = '\0';
            if (strcmp(cur, zh_utf8) != 0) {
                alignas(16) unsigned char tmp[64];
                p_qs_fromutf8_str(tmp, zh_utf8, -1);
                p_abtn_settext_real(btn, tmp);
                p_qs_dtor(tmp);
            }
        }
    }
    p_qs_dtor(ibuf);
}

static const uint32_t kStdButtonIds[] = {
    0x00000400u, 0x00000800u, 0x00001000u, 0x00002000u,
    0x00004000u, 0x00008000u, 0x00010000u, 0x00020000u,
    0x00040000u, 0x00080000u, 0x00100000u, 0x00200000u,
    0x00400000u, 0x00800000u, 0x01000000u, 0x02000000u,
    0x04000000u, 0x08000000u
};
static const char* const kStdButtonZh[] = {
    "确定", "保存", "全部保存", "打开",
    "是", "全部是", "否", "全部否",
    "中止", "重试", "忽略", "关闭",
    "取消", "不保存", "帮助", "应用",
    "重置", "恢复默认值"
};

static void translate_dbb_buttons(void* box) {
    if (!(g_channels & 2) || !box || !p_dbb_button) return;
    for (int i = 0; i < 18; ++i) {
        void* b = p_dbb_button(box, kStdButtonIds[i]);
        if (b) set_button_text_if_needed(b, kStdButtonZh[i]);
    }
}

static void translate_mb_buttons(void* box) {
    if (!(g_channels & 2) || !box || !p_mb_button) return;
    for (int i = 0; i < 18; ++i) {
        void* b = p_mb_button(box, kStdButtonIds[i]);
        if (b) set_button_text_if_needed(b, kStdButtonZh[i]);
    }
}

// --- New HK_EXTRA handlers (slots 12..26) ---
static void* MSABI __attribute__((noinline)) ex12_ctor_menu(void* self, const void* qs, void* p) {
    alignas(16) unsigned char tmp[64];
    InterlockedIncrement(&g_set_calls);
    bool hit = build_tmp_qs(qs, tmp, nullptr, 0);
    void* r = hit ? ((CtorQS_P_P2_Fn)g_orig_ex[12])(self, tmp, p) : ((CtorQS_P_P2_Fn)g_orig_ex[12])(self, qs, p);
    if (hit) { InterlockedIncrement(&g_set_hits); p_qs_dtor(tmp); }
    return r;
}

static void MSABI __attribute__((noinline)) ex13_statusbar_msg(void* self, const void* qs, int timeout_ms) {
    alignas(16) unsigned char tmp[64];
    bool hit = build_tmp_qs(qs, tmp, nullptr, 0);
    if (hit) { ((StatusBarMsgFn)g_orig_ex[13])(self, tmp, timeout_ms); p_qs_dtor(tmp); InterlockedIncrement(&g_set_hits); }
    else ((StatusBarMsgFn)g_orig_ex[13])(self, qs, timeout_ms);
}

static void MSABI __attribute__((noinline)) ex14_twi_settext(void* self, const void* qs) {
    alignas(16) unsigned char tmp[64];
    if (build_tmp_qs_safe_cell(qs, tmp)) {
        ((Set1Fn)g_orig_ex[14])(self, tmp);
        p_qs_dtor(tmp);
        InterlockedIncrement(&g_set_hits);
    } else {
        ((Set1Fn)g_orig_ex[14])(self, qs);
    }
}

static void* MSABI __attribute__((noinline)) ex15_twi_ctor(void* self, const void* qs, int type) {
    alignas(16) unsigned char tmp[64];
    if (build_tmp_qs_safe_cell(qs, tmp)) {
        void* r = ((ItemTextCtorFn)g_orig_ex[15])(self, tmp, type);
        p_qs_dtor(tmp);
        InterlockedIncrement(&g_set_hits);
        return r;
    }
    return ((ItemTextCtorFn)g_orig_ex[15])(self, qs, type);
}

static void MSABI __attribute__((noinline)) ex16_qtable_hlabels(void* self, const void* list) {
    ((void (MSABI*)(void*, const void*))g_orig_ex[16])(self, list);
    if (!(g_channels & 2) || !p_qtable_colcount || !p_qtable_hitem) return;
    int n = p_qtable_colcount(self);
    if (n < 1 || n > 500) return;
    for (int i = 0; i < n; ++i) {
        void* it = p_qtable_hitem(self, i);
        if (it) translate_header_item_qtable(it);
    }
}

static void MSABI __attribute__((noinline)) ex17_qtree_hlabels(void* self, const void* list) {
    ((void (MSABI*)(void*, const void*))g_orig_ex[17])(self, list);
    if (!(g_channels & 2) || !p_qtree_colcount || !p_qtree_headeritem) return;
    void* it = p_qtree_headeritem(self);
    if (!it) return;
    int n = p_qtree_colcount(self);
    if (n < 1 || n > 200) return;
    for (int i = 0; i < n; ++i) translate_header_item_qtree(it, i);
}

static void MSABI __attribute__((noinline)) ex18_dbb_setstd(void* self, uint32_t flags) {
    ((MsgBoxFlagsFn)g_orig_ex[18])(self, flags);
    translate_dbb_buttons(self);
}

static void MSABI __attribute__((noinline)) ex19_mb_setstd(void* self, uint32_t flags) {
    ((MsgBoxFlagsFn)g_orig_ex[19])(self, flags);
    translate_mb_buttons(self);
}

static void* MSABI __attribute__((noinline)) ex20_dbb_ctor_p(void* self, void* p) {
    void* r = ((QS_Only_Fn)g_orig_ex[20])(self, p);
    translate_dbb_buttons(self);
    return r;
}

static void* MSABI __attribute__((noinline)) ex21_mb_ctor_p(void* self, void* p) {
    void* r = ((QS_Only_Fn)g_orig_ex[21])(self, p);
    translate_mb_buttons(self);
    return r;
}

static uint32_t MSABI __attribute__((noinline)) mb_static5_common(int slot, void* parent, const void* tq, const void* bq, uint32_t a4, uint32_t a5) {
    alignas(16) unsigned char tmp1[64], tmp2[64];
    bool h1 = build_tmp_qs(tq, tmp1, nullptr, 0);
    bool h2 = build_tmp_qs(bq, tmp2, nullptr, 0);
    uint32_t r = ((MsgBoxStatic5Fn)g_orig_ex[slot])(parent, h1 ? (const void*)tmp1 : tq, h2 ? (const void*)tmp2 : bq, a4, a5);
    if (h1) p_qs_dtor(tmp1);
    if (h2) p_qs_dtor(tmp2);
    if (h1 || h2) InterlockedIncrement(&g_set_hits);
    return r;
}
static uint32_t MSABI __attribute__((noinline)) ex22_mb_warning(void* p, const void* t, const void* b, uint32_t a, uint32_t d) { return mb_static5_common(22, p, t, b, a, d); }
static uint32_t MSABI __attribute__((noinline)) ex23_mb_critical(void* p, const void* t, const void* b, uint32_t a, uint32_t d) { return mb_static5_common(23, p, t, b, a, d); }
static uint32_t MSABI __attribute__((noinline)) ex24_mb_info(void* p, const void* t, const void* b, uint32_t a, uint32_t d) { return mb_static5_common(24, p, t, b, a, d); }
static uint32_t MSABI __attribute__((noinline)) ex25_mb_question(void* p, const void* t, const void* b, uint32_t a, uint32_t d) { return mb_static5_common(25, p, t, b, a, d); }
static uint32_t MSABI __attribute__((noinline)) ex26_mb_info2(void* p, const void* t, const void* b, uint32_t a, uint32_t d) { return mb_static5_common(26, p, t, b, a, d); }
static uint32_t MSABI __attribute__((noinline)) ex27_mb_question2(void* p, const void* t, const void* b, uint32_t a, uint32_t d) { return mb_static5_common(27, p, t, b, a, d); }

static void MSABI __attribute__((noinline)) ex28_mb_about(void* parent, const void* tq, const void* bq) {
    alignas(16) unsigned char tmp1[64], tmp2[64];
    bool h1 = build_tmp_qs(tq, tmp1, nullptr, 0);
    bool h2 = build_tmp_qs(bq, tmp2, nullptr, 0);
    ((MsgBoxAboutFn)g_orig_ex[28])(parent, h1 ? (const void*)tmp1 : tq, h2 ? (const void*)tmp2 : bq);
    if (h1) p_qs_dtor(tmp1);
    if (h2) p_qs_dtor(tmp2);
}

using ItemSLCtorFn = void* (MSABI*)(void* self, void* parent, const void* slist, int type);
using ItemQSCtorFn = void* (MSABI*)(void* self, const void* qs, void* parent, int type);
static QsRetSelfFn p_li_text = nullptr;
static Set1Fn p_li_settext_real = nullptr;

static void translate_treeitem_cols_safe(void* item) {
    if (!item || !(g_channels & 8)) return;
    if (!p_twit_text_col || !p_twit_settext_col_real || !p_qs_dtor || !p_qs_size || !p_qs_utf16 || !p_qs_fromutf8_str) return;
    for (int col = 0; col < 4; ++col) {
        alignas(16) unsigned char ibuf[64];
        memset(ibuf, 0, sizeof(ibuf));
        p_twit_text_col(item, ibuf, col);
        long long ulen = p_qs_size(ibuf);
        if (ulen >= 2 && ulen < 200) {
            const unsigned short* u16 = p_qs_utf16(ibuf);
            char buf[1024];
            int n = u16 ? WideCharToMultiByte(CP_UTF8, 0, (LPCWSTR)u16, (int)ulen, buf, (int)sizeof(buf) - 1, nullptr, nullptr) : 0;
            if (n > 0) {
                buf[n] = '\0';
                char outb[8192];
                const char* zh = lookup_safe_table((const uint8_t*)g_dict_base, buf, (size_t)n);
                if (!zh) zh = match_dynamic_templates(buf, outb, sizeof(outb));
                if (zh) {
                    alignas(16) unsigned char tmp[64];
                    p_qs_fromutf8_str(tmp, zh, -1);
                    p_twit_settext_col_real(item, col, tmp);
                    p_qs_dtor(tmp);
                    InterlockedIncrement(&g_set_hits);
                }
            }
        }
        p_qs_dtor(ibuf);
    }
}

static void translate_listitem_safe(void* item) {
    if (!item || !(g_channels & 8) || !p_li_text || !p_li_settext_real) return;
    alignas(16) unsigned char ibuf[64];
    memset(ibuf, 0, sizeof(ibuf));
    p_li_text(item, ibuf);
    long long ulen = p_qs_size(ibuf);
    if (ulen >= 2 && ulen < 200) {
        const unsigned short* u16 = p_qs_utf16(ibuf);
        char buf[1024];
        int n = u16 ? WideCharToMultiByte(CP_UTF8, 0, (LPCWSTR)u16, (int)ulen, buf, (int)sizeof(buf) - 1, nullptr, nullptr) : 0;
        if (n > 0) {
            buf[n] = '\0';
            char outb[8192];
            const char* zh = lookup_safe_table((const uint8_t*)g_dict_base, buf, (size_t)n);
            if (!zh) zh = match_dynamic_templates(buf, outb, sizeof(outb));
            if (zh) {
                alignas(16) unsigned char tmp[64];
                p_qs_fromutf8_str(tmp, zh, -1);
                p_li_settext_real(item, tmp);
                p_qs_dtor(tmp);
                InterlockedIncrement(&g_set_hits);
            }
        }
    }
    p_qs_dtor(ibuf);
}

static void* MSABI __attribute__((noinline)) ex29_qtreeitem_sl1(void* self, void* parent, const void* sl, int type) {
    void* r = ((ItemSLCtorFn)g_orig_ex[29])(self, parent, sl, type);
    translate_treeitem_cols_safe(self);
    return r;
}
static void* MSABI __attribute__((noinline)) ex30_qtreeitem_sl2(void* self, void* parent, const void* sl, int type) {
    void* r = ((ItemSLCtorFn)g_orig_ex[30])(self, parent, sl, type);
    translate_treeitem_cols_safe(self);
    return r;
}
static void* MSABI __attribute__((noinline)) ex31_qlistitem_qs(void* self, const void* qs, void* parent, int type) {
    void* r = ((ItemQSCtorFn)g_orig_ex[31])(self, qs, parent, type);
    translate_listitem_safe(self);
    return r;
}
static void* MSABI __attribute__((noinline)) ex32_qlistitem_icon_qs(void* self, void* icon, const void* qs, void* parent, int type) {
    using F = void* (MSABI*)(void*, void*, const void*, void*, int);
    void* r = ((F)g_orig_ex[32])(self, icon, qs, parent, type);
    translate_listitem_safe(self);
    return r;
}

static void* MSABI __attribute__((noinline)) ex33_qdock_ctor(void* self, const void* qs, void* p, uint32_t f) {
    alignas(16) unsigned char tmp[64];
    InterlockedIncrement(&g_set_calls);
    bool hit = build_tmp_qs(qs, tmp, nullptr, 0);
    void* r = hit ? ((CtorQS_P_P_Fn)g_orig_ex[33])(self, tmp, p, f) : ((CtorQS_P_P_Fn)g_orig_ex[33])(self, qs, p, f);
    if (hit) { InterlockedIncrement(&g_set_hits); p_qs_dtor(tmp); }
    return r;
}

enum HookKind { HK_TRANSLATE = 0, HK_FROM_LATIN1, HK_FROM_UTF8_BV, HK_QS_CSTR, HK_SET1, HK_SET3, HK_EXTRA };
struct HookSpec { const char* dll_name; const char* sym_name; int kind; int slot; };

static const HookSpec g_specs[] = {
    { "Qt6Core.dll", "?translate@QCoreApplication@@SA?AVQString@@PEBD00H@Z", HK_TRANSLATE, 0 },
    { "Qt6Core.dll", "?fromLatin1@QString@@SA?AV1@VQByteArrayView@@@Z", HK_FROM_LATIN1, 0 },
    { "Qt6Core.dll", "?fromUtf8@QString@@SA?AV1@VQByteArrayView@@@Z", HK_FROM_UTF8_BV, 0 },
    { "Qt6Core.dll", "??0QString@@QEAA@PEBD@Z", HK_QS_CSTR, 0 },

    { nullptr, "?setText@QLabel@@QEAAXAEBVQString@@@Z", HK_SET1, 0 },
    { nullptr, "?setText@QAbstractButton@@QEAAXAEBVQString@@@Z", HK_SET1, 1 },
    { nullptr, "?setText@QAction@@QEAAXAEBVQString@@@Z", HK_SET1, 2 },
    { nullptr, "?setWindowTitle@QWidget@@QEAAXAEBVQString@@@Z", HK_SET1, 3 },
    { nullptr, "?setToolTip@QWidget@@QEAAXAEBVQString@@@Z", HK_SET1, 4 },
    { nullptr, "?setToolTip@QAction@@QEAAXAEBVQString@@@Z", HK_SET1, 5 },
    { nullptr, "?setTitle@QGroupBox@@QEAAXAEBVQString@@@Z", HK_SET1, 6 },
    { nullptr, "?setTitle@QWizardPage@@QEAAXAEBVQString@@@Z", HK_SET1, 7 },
    { nullptr, "?setText@QMessageBox@@QEAAXAEBVQString@@@Z", HK_SET1, 8 },
    { nullptr, "?setWindowTitle@QMessageBox@@QEAAXAEBVQString@@@Z", HK_SET1, 9 },
    { nullptr, "?setLabelText@QProgressDialog@@QEAAXAEBVQString@@@Z", HK_SET1, 10 },
    { nullptr, "?setText@QListWidgetItem@@QEAAXAEBVQString@@@Z", HK_SET1, 11 },
    { nullptr, "?setTitle@QChart@@QEAAXAEBVQString@@@Z", HK_SET1, 12 },

    { nullptr, "?setText@QTreeWidgetItem@@QEAAXHAEBVQString@@@Z", HK_SET3, 0 },
    { nullptr, "?setToolTip@QTreeWidgetItem@@QEAAXHAEBVQString@@@Z", HK_SET3, 1 },
    { nullptr, "?setTabText@QTabWidget@@QEAAXHAEBVQString@@@Z", HK_SET3, 2 },
    // QComboBox::setItemText deliberately NOT hooked: dropdown text can be read back via currentText() into settings

    { nullptr, "??0QLabel@@QEAA@AEBVQString@@PEAVQWidget@@V?$QFlags@W4WindowType@Qt@@@@@Z", HK_EXTRA, 0 },
    { nullptr, "??0QPushButton@@QEAA@AEBVQString@@PEAVQWidget@@@Z", HK_EXTRA, 1 },
    { nullptr, "??0QPushButton@@QEAA@AEBVQIcon@@AEBVQString@@PEAVQWidget@@@Z", HK_EXTRA, 2 },
    { nullptr, "??0QAction@@QEAA@AEBVQString@@PEAVQObject@@@Z", HK_EXTRA, 3 },
    { nullptr, "??0QAction@@QEAA@AEBVQIcon@@AEBVQString@@PEAVQObject@@@Z", HK_EXTRA, 4 },
    { nullptr, "?addAction@QWidget@@QEAAPEAVQAction@@AEBVQString@@@Z", HK_EXTRA, 5 },
    { nullptr, "?addAction@QWidget@@QEAAPEAVQAction@@AEBVQIcon@@AEBVQString@@@Z", HK_EXTRA, 6 },
    { nullptr, "?addAction@QWidget@@QEAAPEAVQAction@@AEBVQString@@AEBVQKeySequence@@@Z", HK_EXTRA, 7 },
    { nullptr, "?addToolBar@QMainWindow@@QEAAPEAVQToolBar@@AEBVQString@@@Z", HK_EXTRA, 8 },
    { nullptr, "?addTab@QTabWidget@@QEAAHPEAVQWidget@@AEBVQString@@@Z", HK_EXTRA, 9 },
    { nullptr, "?addTab@QTabWidget@@QEAAHPEAVQWidget@@AEBVQIcon@@AEBVQString@@@Z", HK_EXTRA, 10 },
    { nullptr, "??0QMessageBox@@QEAA@W4Icon@0@AEBVQString@@1V?$QFlags@W4StandardButton@QMessageBox@@@@PEAVQWidget@@V?$QFlags@W4WindowType@Qt@@@@@Z", HK_EXTRA, 11 },

    { nullptr, "?setPlaceholderText@QLineEdit@@QEAAXAEBVQString@@@Z", HK_SET1, 13 },
    { nullptr, "?setDetailedText@QMessageBox@@QEAAXAEBVQString@@@Z", HK_SET1, 14 },
    { nullptr, "?setStatusTip@QWidget@@QEAAXAEBVQString@@@Z", HK_SET1, 15 },
    { nullptr, "?setWhatsThis@QWidget@@QEAAXAEBVQString@@@Z", HK_SET1, 16 },
    { nullptr, "?setFormat@QProgressBar@@QEAAXAEBVQString@@@Z", HK_SET1, 17 },

    { nullptr, "??0QMenu@@QEAA@AEBVQString@@PEAVQWidget@@@Z", HK_EXTRA, 12 },
    { nullptr, "?showMessage@QStatusBar@@QEAAXAEBVQString@@H@Z", HK_EXTRA, 13 },
    { nullptr, "?setText@QTableWidgetItem@@QEAAXAEBVQString@@@Z", HK_EXTRA, 14 },
    { nullptr, "??0QTableWidgetItem@@QEAA@AEBVQString@@H@Z", HK_EXTRA, 15 },
    { nullptr, "?setHorizontalHeaderLabels@QTableWidget@@QEAAXAEBV?$QList@VQString@@@@@Z", HK_EXTRA, 16 },
    { nullptr, "?setHeaderLabels@QTreeWidget@@QEAAXAEBV?$QList@VQString@@@@@Z", HK_EXTRA, 17 },
    { nullptr, "?setStandardButtons@QDialogButtonBox@@QEAAXV?$QFlags@W4StandardButton@QDialogButtonBox@@@@@Z", HK_EXTRA, 18 },
    { nullptr, "?setStandardButtons@QMessageBox@@QEAAXV?$QFlags@W4StandardButton@QMessageBox@@@@@Z", HK_EXTRA, 19 },
    { nullptr, "??0QDialogButtonBox@@QEAA@PEAVQWidget@@@Z", HK_EXTRA, 20 },
    { nullptr, "??0QMessageBox@@QEAA@PEAVQWidget@@@Z", HK_EXTRA, 21 },
    { nullptr, "?warning@QMessageBox@@SA?AW4StandardButton@1@PEAVQWidget@@AEBVQString@@1V?$QFlags@W4StandardButton@QMessageBox@@@@W421@@Z", HK_EXTRA, 22 },
    { nullptr, "?critical@QMessageBox@@SA?AW4StandardButton@1@PEAVQWidget@@AEBVQString@@1V?$QFlags@W4StandardButton@QMessageBox@@@@W421@@Z", HK_EXTRA, 23 },
    { nullptr, "?information@QMessageBox@@SA?AW4StandardButton@1@PEAVQWidget@@AEBVQString@@1V?$QFlags@W4StandardButton@QMessageBox@@@@W421@@Z", HK_EXTRA, 24 },
    { nullptr, "?question@QMessageBox@@SA?AW4StandardButton@1@PEAVQWidget@@AEBVQString@@1V?$QFlags@W4StandardButton@QMessageBox@@@@W421@@Z", HK_EXTRA, 25 },
    { nullptr, "?information@QMessageBox@@SA?AW4StandardButton@1@PEAVQWidget@@AEBVQString@@1W421@2@Z", HK_EXTRA, 26 },
    { nullptr, "?question@QMessageBox@@SA?AW4StandardButton@1@PEAVQWidget@@AEBVQString@@1W4StandardButton@1@2@Z", HK_EXTRA, 27 },
    { nullptr, "?about@QMessageBox@@SAXPEAVQWidget@@AEBVQString@@1@Z", HK_EXTRA, 28 },
    { nullptr, "??0QTreeWidgetItem@@QEAA@PEAVQTreeWidget@@AEBV?$QList@VQString@@@@H@Z", HK_EXTRA, 29 },
    { nullptr, "??0QTreeWidgetItem@@QEAA@PEAV0@AEBV?$QList@VQString@@@@H@Z", HK_EXTRA, 30 },
    { nullptr, "??0QListWidgetItem@@QEAA@AEBVQString@@PEAVQListWidget@@H@Z", HK_EXTRA, 31 },
    { nullptr, "??0QListWidgetItem@@QEAA@AEBVQIcon@@AEBVQString@@PEAVQListWidget@@H@Z", HK_EXTRA, 32 },
    { nullptr, "??0QDockWidget@@QEAA@AEBVQString@@PEAVQWidget@@V?$QFlags@W4WindowType@Qt@@@@@Z", HK_EXTRA, 33 },
};

static void init_extra_hooks() {
    g_extra_hooks[0] = (void*)ex0_ctor_lbl;
    g_extra_hooks[1] = (void*)ex1_ctor_btn;
    g_extra_hooks[2] = (void*)ex2_ctor_btn_icon;
    g_extra_hooks[3] = (void*)ex3_ctor_act;
    g_extra_hooks[4] = (void*)ex4_ctor_act_icon;
    g_extra_hooks[5] = (void*)ex5_addaction_qs;
    g_extra_hooks[6] = (void*)ex6_addaction_icon_qs;
    g_extra_hooks[7] = (void*)ex7_addaction_qs_ks;
    g_extra_hooks[8] = (void*)ex8_addtoolbar_qs;
    g_extra_hooks[9] = (void*)ex9_addtab_w_qs;
    g_extra_hooks[10] = (void*)ex10_addtab_w_icon_qs;
    g_extra_hooks[11] = (void*)ex11_msgbox_ctor;
    g_extra_hooks[12] = (void*)ex12_ctor_menu;
    g_extra_hooks[13] = (void*)ex13_statusbar_msg;
    g_extra_hooks[14] = (void*)ex14_twi_settext;
    g_extra_hooks[15] = (void*)ex15_twi_ctor;
    g_extra_hooks[16] = (void*)ex16_qtable_hlabels;
    g_extra_hooks[17] = (void*)ex17_qtree_hlabels;
    g_extra_hooks[18] = (void*)ex18_dbb_setstd;
    g_extra_hooks[19] = (void*)ex19_mb_setstd;
    g_extra_hooks[20] = (void*)ex20_dbb_ctor_p;
    g_extra_hooks[21] = (void*)ex21_mb_ctor_p;
    g_extra_hooks[22] = (void*)ex22_mb_warning;
    g_extra_hooks[23] = (void*)ex23_mb_critical;
    g_extra_hooks[24] = (void*)ex24_mb_info;
    g_extra_hooks[25] = (void*)ex25_mb_question;
    g_extra_hooks[26] = (void*)ex26_mb_info2;
    g_extra_hooks[27] = (void*)ex27_mb_question2;
    g_extra_hooks[28] = (void*)ex28_mb_about;
    g_extra_hooks[29] = (void*)ex29_qtreeitem_sl1;
    g_extra_hooks[30] = (void*)ex30_qtreeitem_sl2;
    g_extra_hooks[31] = (void*)ex31_qlistitem_qs;
    g_extra_hooks[32] = (void*)ex32_qlistitem_icon_qs;
    g_extra_hooks[33] = (void*)ex33_qdock_ctor;
}

static int find_spec_for_import(const char* dll_name, const char* sym_name) {
    for (size_t i = 0; i < sizeof(g_specs)/sizeof(g_specs[0]); ++i) {
        if (g_specs[i].dll_name && _stricmp(g_specs[i].dll_name, dll_name) != 0) continue;
        if (strcmp(g_specs[i].sym_name, sym_name) == 0) return (int)i;
    }
    return -1;
}

static void install_iat_hooks_for_module(void* mod_base_ptr) {
    if (!mod_base_ptr) return;
    uint8_t* base = (uint8_t*)mod_base_ptr;
    IMAGE_DOS_HEADER* dos = (IMAGE_DOS_HEADER*)base;
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) return;
    IMAGE_NT_HEADERS64* nt = (IMAGE_NT_HEADERS64*)(base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE) return;
    IMAGE_DATA_DIRECTORY imp_dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    if (imp_dir.VirtualAddress == 0 || imp_dir.Size == 0) return;

    IMAGE_IMPORT_DESCRIPTOR* desc = (IMAGE_IMPORT_DESCRIPTOR*)(base + imp_dir.VirtualAddress);
    for (; desc->Name != 0; ++desc) {
        const char* dll_name = (const char*)(base + desc->Name);
        uint32_t oft_rva = desc->OriginalFirstThunk ? desc->OriginalFirstThunk : desc->FirstThunk;
        IMAGE_THUNK_DATA64* orig_thunk = (IMAGE_THUNK_DATA64*)(base + oft_rva);
        IMAGE_THUNK_DATA64* first_thunk = (IMAGE_THUNK_DATA64*)(base + desc->FirstThunk);
        for (uint32_t j = 0; orig_thunk[j].u1.AddressOfData != 0; ++j) {
            if (orig_thunk[j].u1.AddressOfData & IMAGE_ORDINAL_FLAG64) continue;
            IMAGE_IMPORT_BY_NAME* ibn = (IMAGE_IMPORT_BY_NAME*)(base + orig_thunk[j].u1.AddressOfData);
            const char* sym_name = (const char*)ibn->Name;
            int si = find_spec_for_import(dll_name, sym_name);
            if (si < 0) continue;
            const HookSpec& sp = g_specs[si];
            ULONG_PTR* slot_ptr = (ULONG_PTR*)&first_thunk[j].u1.Function;
            ULONG_PTR old_val = *slot_ptr;
            void* hook_ptr = nullptr;
            if (sp.kind == HK_TRANSLATE) {
                if (!p_orig_translate) p_orig_translate = (TranslateFn)old_val;
                hook_ptr = (void*)&hook_translate;
            } else if (sp.kind == HK_FROM_LATIN1) {
                if (!p_orig_fromlatin1) p_orig_fromlatin1 = (FromViewFn)old_val;
                hook_ptr = (void*)&hook_fromlatin1;
            } else if (sp.kind == HK_FROM_UTF8_BV) {
                if (!p_orig_fromutf8_bv) p_orig_fromutf8_bv = (FromViewFn)old_val;
                hook_ptr = (void*)&hook_fromutf8_bv;
            } else if (sp.kind == HK_QS_CSTR) {
                if (!p_orig_qs_cstr) p_orig_qs_cstr = (QsCstrCtorFn)old_val;
                hook_ptr = (void*)&hook_qs_cstr;
            } else if (sp.kind == HK_SET1) {
                if (!g_orig_s1[sp.slot]) g_orig_s1[sp.slot] = (Set1Fn)old_val;
                hook_ptr = (void*)g_set1_hooks[sp.slot];
            } else if (sp.kind == HK_SET3) {
                if (!g_orig_s3[sp.slot]) g_orig_s3[sp.slot] = (Set3Fn)old_val;
                hook_ptr = (void*)g_set3_hooks[sp.slot];
            } else if (sp.kind == HK_EXTRA) {
                if (!g_orig_ex[sp.slot]) g_orig_ex[sp.slot] = (void*)old_val;
                hook_ptr = g_extra_hooks[sp.slot];
            }
            // Channel gates: never install construction-time hooks in widget-only safe mode
            if (sp.kind == HK_TRANSLATE && !(g_channels & 1)) continue;
            if ((sp.kind == HK_FROM_LATIN1 || sp.kind == HK_FROM_UTF8_BV || sp.kind == HK_QS_CSTR) && !(g_channels & 4)) continue;
            if (!hook_ptr || old_val == (ULONG_PTR)hook_ptr) continue;
            DWORD old_prot = 0;
            if (VirtualProtect(slot_ptr, sizeof(ULONG_PTR), PAGE_READWRITE, &old_prot)) {
                InterlockedExchangePointer((PVOID*)slot_ptr, hook_ptr);
                VirtualProtect(slot_ptr, sizeof(ULONG_PTR), old_prot, &old_prot);
                if (sp.kind == HK_TRANSLATE || sp.kind == HK_FROM_LATIN1 || sp.kind == HK_FROM_UTF8_BV || sp.kind == HK_QS_CSTR)
                    InterlockedIncrement(&g_patched_core);
                else
                    InterlockedIncrement(&g_patched_set);
            }
        }
    }
}

static bool read_env_w(const wchar_t* name, wchar_t* out, int cap) {
    DWORD n = GetEnvironmentVariableW(name, out, cap);
    return n > 0 && n < (DWORD)cap;
}

static void* map_dict(const wchar_t* path, FILETIME* out_ft) {
    WIN32_FILE_ATTRIBUTE_DATA fad;
    if (GetFileAttributesExW(path, GetFileExInfoStandard, &fad)) *out_ft = fad.ftLastWriteTime;
    HANDLE hf = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (hf == INVALID_HANDLE_VALUE) return nullptr;
    HANDLE hm = CreateFileMappingW(hf, nullptr, PAGE_READONLY, 0, 0, nullptr);
    if (!hm) { CloseHandle(hf); return nullptr; }
    void* view = MapViewOfFile(hm, FILE_MAP_READ, 0, 0, 0);
    if (!view) { CloseHandle(hm); CloseHandle(hf); return nullptr; }
    const DictHeader* hdr = (const DictHeader*)view;
    if (memcmp(hdr->magic, "EDEMZH01", 8) != 0) { UnmapViewOfFile(view); CloseHandle(hm); CloseHandle(hf); return nullptr; }
    // Leak file & mapping handles intentionally so mapping never invalidated; tiny count
    return view;
}

static unsigned char* read_whole_file_a(const wchar_t* path, size_t* out_size) {
    *out_size = 0;
    HANDLE hf = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (hf == INVALID_HANDLE_VALUE) return nullptr;
    DWORD sz_hi = 0;
    DWORD sz_lo = GetFileSize(hf, &sz_hi);
    if (sz_lo == INVALID_FILE_SIZE || sz_hi != 0 || sz_lo == 0 || sz_lo > 64 * 1024 * 1024) { CloseHandle(hf); return nullptr; }
    unsigned char* buf = (unsigned char*)VirtualAlloc(nullptr, sz_lo, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!buf) { CloseHandle(hf); return nullptr; }
    DWORD rd = 0;
    BOOL ok = ReadFile(hf, buf, sz_lo, &rd, nullptr);
    CloseHandle(hf);
    if (!ok || rd != sz_lo) { VirtualFree(buf, 0, MEM_RELEASE); return nullptr; }
    *out_size = sz_lo;
    return buf;
}

static void join_path_w(wchar_t* out, int cap, const wchar_t* dir, const wchar_t* file) {
    wcsncpy(out, dir, cap - 1);
    out[cap - 1] = 0;
    size_t l = wcslen(out);
    if (l > 0 && out[l-1] != L'\\') { if ((int)l < cap - 1) { out[l] = L'\\'; out[l+1] = 0; } }
    wcsncat(out, file, cap - (int)wcslen(out) - 1);
}

static void setup_qt_translator(void) {
    wchar_t qmdir[MAX_PATH];
    if (!read_env_w(L"EDEM_ZH_QM_DIR", qmdir, MAX_PATH)) return;
    wchar_t qm_path[MAX_PATH];
    join_path_w(qm_path, MAX_PATH, qmdir, L"qtbase_zh_CN.qm");
    size_t qm_sz = 0;
    unsigned char* qm_data = read_whole_file_a(qm_path, &qm_sz);
    if (!qm_data || qm_sz == 0 || qm_sz > 32*1024*1024) return;
    if (!p_tr_ctor || !p_tr_load_mem || !p_install_tr || !p_qs_default_ctor || !p_qs_dtor) return;
    void* tr_mem = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, 1024);
    if (!tr_mem) return;
    p_tr_ctor(tr_mem, nullptr);
    alignas(16) unsigned char empty_qs[64];
    memset(empty_qs, 0, sizeof(empty_qs));
    p_qs_default_ctor(empty_qs);
    bool loaded = p_tr_load_mem(tr_mem, qm_data, (int)qm_sz, empty_qs);
    p_qs_dtor(empty_qs);
    if (loaded) {
        bool inst = p_install_tr(tr_mem);
        InterlockedExchange(&g_qt_tr_installed, inst ? 2 : 1);
    }
}

static DWORD WINAPI LoggerThread(LPVOID) {
    wchar_t status_path[MAX_PATH], obs_path[MAX_PATH], samp_path[MAX_PATH];
    join_path_w(status_path, MAX_PATH, g_log_dir, L"status.txt");
    join_path_w(obs_path, MAX_PATH, g_log_dir, L"observations.bin");
    join_path_w(samp_path, MAX_PATH, g_log_dir, L"samples.bin");

    for (int tick = 0; tick < 14400; ++tick) {
        Sleep(3000);
        HANDLE hf = CreateFileW(status_path, GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (hf != INVALID_HANDLE_VALUE) {
            char buf[2048];
            int n = wsprintfA(buf,
                "hooks_installed=%ld\r\n"
                "dict_ok=%ld\r\n"
                "qt_tr_installed=%ld\r\n"
                "qt_ptrs_ok=%ld\r\n"
                "patched_core=%ld\r\n"
                "patched_set=%ld\r\n"
                "tr_calls=%ld\r\n"
                "tr_hits=%ld\r\n"
                "set_calls=%ld\r\n"
                "set_hits=%ld\r\n"
                "fl_calls=%ld\r\n"
                "fl_wl_hits=%ld\r\n"
                "fu_calls=%ld\r\n"
                "qs_calls=%ld\r\n"
                "qs_wl_hits=%ld\r\n"
                "obs_seq=%ld\r\n",
                g_hooks_installed, g_dict_ok, g_qt_tr_installed, g_qt_ptrs_ok, g_patched_core, g_patched_set,
                g_tr_calls, g_tr_hits, g_set_calls, g_set_hits, g_fl_calls, g_fl_wl_hits, g_fu_calls, g_qs_calls, g_qs_wl_hits, g_obs_seq);
            DWORD wr = 0;
            WriteFile(hf, buf, n, &wr, nullptr);
            CloseHandle(hf);
        }
        hf = CreateFileW(samp_path, GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (hf != INVALID_HANDLE_VALUE) {
            LONG sc = g_sample_count;
            if (sc > SAMPLE_CAP) sc = SAMPLE_CAP;
            DWORD wr = 0;
            WriteFile(hf, &sc, 4, &wr, nullptr);
            if (sc > 0) WriteFile(hf, g_samples, (DWORD)(sc * sizeof(SampleRecord)), &wr, nullptr);
            CloseHandle(hf);
        }
        hf = CreateFileW(obs_path, GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (hf != INVALID_HANDLE_VALUE) {
            DWORD wr = 0;
            EnterCriticalSection(&g_obs_cs);
            LONG seq = g_obs_seq;
            uint32_t count = seq > OBS_CAP ? OBS_CAP : (uint32_t)(seq < 0 ? 0 : seq);
            WriteFile(hf, &count, 4, &wr, nullptr);
            if (count > 0) {
                if (seq <= OBS_CAP) {
                    WriteFile(hf, g_obs_ring, count * sizeof(ObsRecord), &wr, nullptr);
                } else {
                    uint32_t start_idx = (uint32_t)seq % OBS_CAP;
                    uint32_t first_chunk = OBS_CAP - start_idx;
                    WriteFile(hf, &g_obs_ring[start_idx], first_chunk * sizeof(ObsRecord), &wr, nullptr);
                    if (count > first_chunk) WriteFile(hf, &g_obs_ring[0], (count - first_chunk) * sizeof(ObsRecord), &wr, nullptr);
                }
            }
            LeaveCriticalSection(&g_obs_cs);
            CloseHandle(hf);
        }
        for (int i = 0; i < RATE_CAP; ++i) {
            InterlockedExchange(&g_rate[i].count, 0);
            InterlockedExchange(&g_rate[i].key, 0);
        }
        if (g_dict_path[0]) {
            WIN32_FILE_ATTRIBUTE_DATA fad;
            if (GetFileAttributesExW(g_dict_path, GetFileExInfoStandard, &fad)) {
                if (CompareFileTime(&fad.ftLastWriteTime, &g_dict_last_write) != 0) {
                    FILETIME nft = {0,0};
                    void* nview = map_dict(g_dict_path, &nft);
                    if (nview) {
                        InterlockedExchangePointer((volatile PVOID*)&g_dict_base, nview);
                        g_dict_last_write = nft;
                    }
                }
            }
        }
        if (g_wl_path[0]) {
            WIN32_FILE_ATTRIBUTE_DATA fad;
            if (GetFileAttributesExW(g_wl_path, GetFileExInfoStandard, &fad)) {
                if (CompareFileTime(&fad.ftLastWriteTime, &g_wl_last_write) != 0) {
                    g_wl_last_write = fad.ftLastWriteTime;
                    load_whitelist_bits();
                }
            }
        }
    }
    return 0;
}

static void scan_and_hook_all_qt_modules(void);
static DWORD WINAPI ModuleScannerThread(LPVOID);

static DWORD WINAPI InitWorker(LPVOID) {
    g_obs_ring = (ObsRecord*)VirtualAlloc(nullptr, (SIZE_T)OBS_CAP * sizeof(ObsRecord), MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);

    read_env_w(L"EDEM_ZH_LOG_DIR", g_log_dir, MAX_PATH);
    /* if log dir empty, skip logger thread rather than writing to system temp */
    wchar_t obsflag[16];
    if (read_env_w(L"EDEM_ZH_OBS_FL", obsflag, 16)) g_obs_fl_enabled = _wtoi(obsflag);
    if (read_env_w(L"EDEM_ZH_OBS_QS", obsflag, 16)) g_obs_qs_enabled = _wtoi(obsflag);

    read_env_w(L"EDEM_ZH_WL", g_wl_path, MAX_PATH);
    if (g_wl_path[0]) {
        load_whitelist_bits();
        WIN32_FILE_ATTRIBUTE_DATA fad;
        if (GetFileAttributesExW(g_wl_path, GetFileExInfoStandard, &fad)) g_wl_last_write = fad.ftLastWriteTime;
    }

    if (!read_env_w(L"EDEM_ZH_DICT", g_dict_path, MAX_PATH)) g_dict_path[0] = 0;
    if (g_dict_path[0]) {
        FILETIME ft = {0,0};
        void* view = map_dict(g_dict_path, &ft);
        if (view) {
            InterlockedExchangePointer((volatile PVOID*)&g_dict_base, view);
            g_dict_last_write = ft;
            InterlockedExchange(&g_dict_ok, 1);
        }
    }

    // Start logger immediately (only when our own log directory is configured)
    if (g_log_dir[0]) CreateThread(nullptr, 0, LoggerThread, nullptr, 0, nullptr);

    // Wait for Qt DLLs & DeckConvert (all static imports of edem.exe, loaded by OS before entry point)
    HMODULE hCore = nullptr, hWidgets = nullptr, hGui = nullptr;
    for (int i = 0; i < 3000; ++i) {
        hCore = GetModuleHandleW(L"Qt6Core.dll");
        hWidgets = GetModuleHandleW(L"Qt6Widgets.dll");
        hGui = GetModuleHandleW(L"Qt6Gui.dll");
        if (hCore && hWidgets && hGui) break;
        Sleep(5);
    }

    if (hCore) {
        p_qs_fromutf8_str = (FromUtf8StrFn)GetProcAddress(hCore, "?fromUtf8@QString@@SA?AV1@PEBD_J@Z");
        p_qs_utf16 = (QsUtf16Fn)GetProcAddress(hCore, "?utf16@QString@@QEBAPEBGXZ");
        p_qs_size = (QsSizeFn)GetProcAddress(hCore, "?size@QString@@QEBA_JXZ");
        p_qs_dtor = (QsDtorFn)GetProcAddress(hCore, "??1QString@@QEAA@XZ");
        p_qs_default_ctor = (QsDefaultCtorFn)GetProcAddress(hCore, "??0QString@@QEAA@XZ");
        p_tr_ctor = (QTranslatorCtorFn)GetProcAddress(hCore, "??0QTranslator@@QEAA@PEAVQObject@@@Z");
        p_tr_load_mem = (QTranslatorLoadMemFn)GetProcAddress(hCore, "?load@QTranslator@@QEAA_NPEBEHAEBVQString@@@Z");
        p_install_tr = (InstallTranslatorFn)GetProcAddress(hCore, "?installTranslator@QCoreApplication@@SA_NPEAVQTranslator@@@Z");
        if (p_qs_fromutf8_str && p_qs_utf16 && p_qs_size && p_qs_dtor && p_tr_ctor && p_tr_load_mem && p_install_tr) {
            InterlockedExchange(&g_qt_ptrs_ok, 1);
        }
    }

    if (hWidgets) {
        p_qtable_colcount = (IntSelfFn)GetProcAddress(hWidgets, "?columnCount@QTableWidget@@QEBAHXZ");
        p_qtree_colcount = (IntSelfFn)GetProcAddress(hWidgets, "?columnCount@QTreeWidget@@QEBAHXZ");
        p_qtable_hitem = (ItemByColFn)GetProcAddress(hWidgets, "?horizontalHeaderItem@QTableWidget@@QEBAPEAVQTableWidgetItem@@H@Z");
        p_qtree_headeritem = (HeaderItemFn)GetProcAddress(hWidgets, "?headerItem@QTreeWidget@@QEBAPEAVQTreeWidgetItem@@XZ");
        p_twi_text = (QsRetSelfFn)GetProcAddress(hWidgets, "?text@QTableWidgetItem@@QEBA?AVQString@@XZ");
        p_twit_text_col = (QsRetSelfIntFn)GetProcAddress(hWidgets, "?text@QTreeWidgetItem@@QEBA?AVQString@@H@Z");
        p_twi_settext_real = (Set1Fn)GetProcAddress(hWidgets, "?setText@QTableWidgetItem@@QEAAXAEBVQString@@@Z");
        p_twit_settext_col_real = (void (MSABI*)(void*, int, const void*))GetProcAddress(hWidgets, "?setText@QTreeWidgetItem@@QEAAXHAEBVQString@@@Z");
        p_dbb_button = (BtnByStdFn)GetProcAddress(hWidgets, "?button@QDialogButtonBox@@QEBAPEAVQPushButton@@W4StandardButton@1@@Z");
        p_mb_button = (BtnByStdFn)GetProcAddress(hWidgets, "?button@QMessageBox@@QEBAPEAVQAbstractButton@@W4StandardButton@1@@Z");
        p_abtn_text = (QsRetSelfFn)GetProcAddress(hWidgets, "?text@QAbstractButton@@QEBA?AVQString@@XZ");
        p_abtn_settext_real = (Set1Fn)GetProcAddress(hWidgets, "?setText@QAbstractButton@@QEAAXAEBVQString@@@Z");
        p_li_text = (QsRetSelfFn)GetProcAddress(hWidgets, "?text@QListWidgetItem@@QEBA?AVQString@@XZ");
        p_li_settext_real = (Set1Fn)GetProcAddress(hWidgets, "?setText@QListWidgetItem@@QEAAXAEBVQString@@@Z");
    }

    HMODULE hMain = GetModuleHandleW(nullptr);
    if (hMain) {
        g_mod_base[0] = (uintptr_t)hMain;
        auto* nt = (IMAGE_NT_HEADERS64*)((uint8_t*)hMain + ((IMAGE_DOS_HEADER*)hMain)->e_lfanew);
        g_mod_size[0] = nt->OptionalHeader.SizeOfImage;
    }
    HMODULE hDeck = GetModuleHandleW(L"DeckConvert.dll");
    if (hDeck) {
        g_mod_base[1] = (uintptr_t)hDeck;
        auto* nt = (IMAGE_NT_HEADERS64*)((uint8_t*)hDeck + ((IMAGE_DOS_HEADER*)hDeck)->e_lfanew);
        g_mod_size[1] = nt->OptionalHeader.SizeOfImage;
    }

    init_extra_hooks();
    install_iat_hooks_for_module(hMain);
    install_iat_hooks_for_module(hDeck);
    InterlockedExchange(&g_hooks_installed, 1);

    setup_qt_translator();
    scan_and_hook_all_qt_modules();
    CreateThread(nullptr, 0, ModuleScannerThread, nullptr, 0, nullptr);
    return 0;
}


static HMODULE g_self_hmod = nullptr;

static void scan_and_hook_all_qt_modules(void) {
    HMODULE mods[1024];
    DWORD cbNeeded = 0;
    if (!EnumProcessModulesEx(GetCurrentProcess(), mods, sizeof(mods), &cbNeeded, LIST_MODULES_ALL)) return;
    DWORD count = cbNeeded / sizeof(HMODULE);
    if (count > 1024) count = 1024;
    for (DWORD i = 0; i < count; ++i) {
        HMODULE m = mods[i];
        if (!m || (g_self_hmod && m == g_self_hmod)) continue;
        wchar_t path[MAX_PATH];
        if (!GetModuleFileNameW(m, path, MAX_PATH)) continue;
        // Never touch Windows OS system libraries
        if (_wcsnicmp(path, L"C:\\Windows\\", 10) == 0 || _wcsnicmp(path, L"C:\\Program Files\\WindowsApps", 29) == 0) continue;
        uint8_t* base = (uint8_t*)m;
        IMAGE_DOS_HEADER* dos = (IMAGE_DOS_HEADER*)base;
        if (dos->e_magic != IMAGE_DOS_SIGNATURE) continue;
        IMAGE_NT_HEADERS64* nt = (IMAGE_NT_HEADERS64*)(base + dos->e_lfanew);
        if (nt->Signature != IMAGE_NT_SIGNATURE) continue;
        IMAGE_DATA_DIRECTORY imp_dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
        if (imp_dir.VirtualAddress == 0 || imp_dir.Size == 0) continue;
        IMAGE_IMPORT_DESCRIPTOR* desc = (IMAGE_IMPORT_DESCRIPTOR*)(base + imp_dir.VirtualAddress);
        bool uses_qt = false;
        for (; desc->Name != 0; ++desc) {
            const char* dn = (const char*)(base + desc->Name);
            if (_stricmp(dn, "Qt6Core.dll") == 0 || _stricmp(dn, "Qt6Widgets.dll") == 0 || _stricmp(dn, "Qt6Gui.dll") == 0) { uses_qt = true; break; }
        }
        if (uses_qt) {
            install_iat_hooks_for_module(m);
        }
    }
}

static DWORD WINAPI ModuleScannerThread(LPVOID) {
    for (int iter = 0; iter < 720; ++iter) {
        Sleep(5000);
        scan_and_hook_all_qt_modules();
    }
    return 0;
}

BOOL WINAPI DllMain(HINSTANCE hinst, DWORD reason, LPVOID reserved) {
    if (reason == DLL_PROCESS_ATTACH) {
        g_self_hmod = hinst;
        DisableThreadLibraryCalls(hinst);
        wchar_t chbuf[16] = {0};
        if (GetEnvironmentVariableW(L"EDEM_ZH_CHANNELS", chbuf, 16) > 0) { int v = _wtoi(chbuf); if (v >= 0) g_channels = v; }
        InitializeCriticalSection(&g_obs_cs);
        HANDLE ht = CreateThread(nullptr, 0, InitWorker, nullptr, 0, nullptr);
        if (ht) CloseHandle(ht);
    } else if (reason == DLL_PROCESS_DETACH) {
        DeleteCriticalSection(&g_obs_cs);
    }
    return TRUE;
}
