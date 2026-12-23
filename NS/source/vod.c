// MuMu TV - 点播源实现 (苹果CMS / maccms 标准 type:1 JSON 协议)
#include "vod.h"
#include "net.h"
#include "log.h"
#include "util.h"
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <ctype.h>

#define VOD_DIR "sdmc:/switch/MuMuTV"
#define F_VODSRC VOD_DIR "/vodsources.txt"

/* ================= 极简有界 JSON 提取 ================= */
// 在 [json, end) 内查找 "key" 的值起点(冒号后第一个非空白); 找不到返回 NULL
static const char* jval(const char* json, const char* end, const char* key)
{
    if (!json || !end || !key) return NULL;
    char pat[64];
    snprintf(pat, sizeof(pat), "\"%s\"", key);
    size_t plen = strlen(pat);
    const char* p = json;
    while (p < end) {
        const char* hit = NULL;
        for (const char* q = p; q + plen <= end; q++) {
            if (*q == '"' && memcmp(q, pat, plen) == 0) { hit = q; break; }
        }
        if (!hit) return NULL;
        const char* v = hit + plen;
        while (v < end && (*v == ' ' || *v == '\t' || *v == '\n' || *v == '\r')) v++;
        if (v < end && *v == ':') {
            v++;
            while (v < end && (*v == ' ' || *v == '\t' || *v == '\n' || *v == '\r')) v++;
            return v;
        }
        p = hit + plen;
    }
    return NULL;
}

// 提取字符串值; 成功返回 1
static int jstr(const char* json, const char* end, const char* key, char* out, size_t cap)
{
    if (cap == 0) return 0;
    out[0] = 0;
    const char* v = jval(json, end, key);
    if (!v || v >= end || *v != '"') return 0;
    v++;
    size_t i = 0;
    while (v < end && *v != '"') {
        if (*v == '\\' && v + 1 < end) {
            v++;
            char c = *v;
            switch (c) {
                case 'n': c = '\n'; break;
                case 't': c = '\t'; break;
                case 'r': c = '\r'; break;
                case 'b': c = '\b'; break;
                case 'f': c = '\f'; break;
                case '"': case '\\': case '/': break;
                case 'u': {
                    // \uXXXX: 非 ASCII 时丢弃(maccms 多为 UTF-8 原文, 少见转义)
                    if (v + 4 < end) {
                        unsigned cp = 0;
                        for (int k = 1; k <= 4; k++) {
                            char h = v[k];
                            cp <<= 4;
                            if (h >= '0' && h <= '9') cp |= (unsigned)(h - '0');
                            else if (h >= 'a' && h <= 'f') cp |= (unsigned)(h - 'a' + 10);
                            else if (h >= 'A' && h <= 'F') cp |= (unsigned)(h - 'A' + 10);
                            else { cp = 0xFFFD; break; }
                        }
                        v += 4;
                        if (cp < 0x80) { if (i + 1 < cap) out[i++] = (char)cp; }
                        else if (cp < 0x800) {
                            if (i + 2 < cap) { out[i++] = (char)(0xC0 | (cp >> 6)); out[i++] = (char)(0x80 | (cp & 0x3F)); }
                        } else {
                            if (i + 3 < cap) { out[i++] = (char)(0xE0 | (cp >> 12)); out[i++] = (char)(0x80 | ((cp >> 6) & 0x3F)); out[i++] = (char)(0x80 | (cp & 0x3F)); }
                        }
                    }
                    break;
                }
                default: break;
            }
            v++;
            if (i + 1 < cap) out[i++] = c;
            continue;
        }
        if (i + 1 < cap) out[i++] = *v;
        v++;
    }
    out[i] = 0;
    return 1;
}

// 提取数字值(不存在返回 dflt)
static long jnum(const char* json, const char* end, const char* key, long dflt)
{
    const char* v = jval(json, end, key);
    if (!v || v >= end) return dflt;
    int neg = 0;
    if (*v == '-') { neg = 1; v++; }
    if (v < end && *v == '"') v++;      // 有些源把数字写成字符串
    if (!(v < end && isdigit((unsigned char)*v))) return dflt;
    long n = 0;
    while (v < end && isdigit((unsigned char)*v)) { n = n * 10 + (*v - '0'); v++; }
    return neg ? -n : n;
}

// 定位数组: 返回首个 '[' 之后, *stop 指向匹配的 ']'
static const char* jarr(const char* json, const char* end, const char* key, const char** stop)
{
    const char* v = jval(json, end, key);
    if (!v || v >= end || *v != '[') return NULL;
    // 从 v 开始做括号配对(跳过字符串内部)
    int depth = 0;
    int instr = 0;
    const char* p = v;
    while (p < end) {
        char c = *p;
        if (instr) {
            if (c == '\\') { p++; continue; }
            if (c == '"') instr = 0;
        } else if (c == '"') instr = 1;
        else if (c == '[' || c == '{') depth++;
        else if (c == ']' || c == '}') { depth--; if (depth == 0) { if (stop) *stop = p; return v + 1; } }
        p++;
    }
    if (stop) *stop = end;
    return v + 1;
}

// 在 [p, end) 内取下一个对象区块; 成功时 *obj_start/*obj_end 为大括号范围, *p 前移到对象之后
static int next_obj(const char** p, const char* end, const char** obj_start, const char** obj_end)
{
    const char* s = *p;
    while (s < end && *s != '{') s++;
    if (s >= end) { *p = end; return 0; }
    int depth = 0, instr = 0;
    const char* q = s;
    while (q < end) {
        char c = *q;
        if (instr) {
            if (c == '\\') { q++; continue; }
            if (c == '"') instr = 0;
        } else if (c == '"') instr = 1;
        else if (c == '{') depth++;
        else if (c == '}') { depth--; if (depth == 0) { *obj_start = s; *obj_end = q + 1; *p = q + 1; return 1; } }
        q++;
    }
    *p = end;
    return 0;
}

/* ================= 内置源 ================= */
// 内置源清单按 PC 实测可达性重排:
// 可达且支持明文的排前, 不可达的(量子/爱坤)置底。
static const struct { const char* key, *name, *api; } BUILTIN[] = {
    { "hongniu",  "\u7ea2\u725b\u8d44\u6e90", "https://www.hongniuzy2.com/api.php/provide/vod/" },
    { "wujin",    "\u65e0\u5c3d\u8d44\u6e90", "https://api.wujinapi.com/api.php/provide/vod/" },
    { "modu",     "\u9b54\u90fd\u8d44\u6e90", "https://www.mdzyapi.com/api.php/provide/vod/" },
    { "360zy",    "360\u8d44\u6e90",          "https://360zy.com/api.php/provide/vod/" },
    { "guangsu",  "\u5149\u901f\u8d44\u6e90", "https://api.guangsuapi.com/api.php/provide/vod/" },
    { "ffzy",     "\u975e\u51e1\u8d44\u6e90", "https://api.ffzyapi.com/api.php/provide/vod/" },
    { "ukzy",     "U\u9177\u8d44\u6e90",       "https://api.ukuapi88.com/api.php/provide/vod/" },
    { "lzi",      "\u91cf\u5b50\u8d44\u6e90", "https://cj.lzcaiji.com/api.php/provide/vod/" },
    { "ikun",     "\u7231\u5764\u8d44\u6e90", "https://ikunzyapi.com/api.php/provide/vod/" },
};

int vod_builtin(VodSource* out, int max)
{
    int n = (int)(sizeof(BUILTIN) / sizeof(BUILTIN[0]));
    if (n > max) n = max;
    for (int i = 0; i < n; i++) {
        snprintf(out[i].key, sizeof(out[i].key), "%s", BUILTIN[i].key);
        snprintf(out[i].name, sizeof(out[i].name), "%s", BUILTIN[i].name);
        snprintf(out[i].api, sizeof(out[i].api), "%s", BUILTIN[i].api);
    }
    return n;
}

/* ================= 用户自加源 ================= */
int vod_load_user(VodSource* out, int max)
{
    size_t len = 0;
    char* buf = (char*)read_file(F_VODSRC, &len);
    if (!buf) return 0;
    int count = 0;
    char* s = buf;
    while (*s && count < max) {
        char* nl = strchr(s, '\n');
        if (nl) *nl = 0;
        char* tab = strchr(s, '\t');
        if (tab) {
            *tab = 0;
            char* nm = s, *api = tab + 1;
            while (*api == ' ' || *api == '\r') api++;
            if (*nm && strncmp(api, "http", 4) == 0) {
                snprintf(out[count].name, sizeof(out[count].name), "%s", nm);
                snprintf(out[count].api, sizeof(out[count].api), "%s", api);
                snprintf(out[count].key, sizeof(out[count].key), "u%d", count);
                count++;
            }
        }
        if (!nl) break;
        s = nl + 1;
    }
    free(buf);
    return count;
}

int vod_save_user(const VodSource* list, int count)
{
    FILE* f = fopen(F_VODSRC, "wb");
    if (!f) return -1;
    for (int i = 0; i < count; i++)
        fprintf(f, "%s\t%s\n", list[i].name, list[i].api);
    fclose(f);
    return 0;
}

int vod_add_user(VodSource* list, int* count, int cap, const char* name, const char* api)
{
    if (!api || !api[0] || *count >= cap) return 0;
    for (int i = 0; i < *count; i++)
        if (strcmp(list[i].api, api) == 0) return 0;
    int idx = *count;
    if (name && name[0]) snprintf(list[idx].name, sizeof(list[idx].name), "%s", name);
    else {
        // 未命名则取域名
        const char* p = strstr(api, "://");
        p = p ? p + 3 : api;
        size_t k = 0;
        while (p[k] && p[k] != '/' && k + 1 < sizeof(list[idx].name)) { list[idx].name[k] = p[k]; k++; }
        list[idx].name[k] = 0;
    }
    snprintf(list[idx].api, sizeof(list[idx].api), "%s", api);
    snprintf(list[idx].key, sizeof(list[idx].key), "u%d", idx);
    (*count)++;
    return 1;
}

/* ================= 请求构造 ================= */
// 去掉尾部多余的 ac/list/ac/detail 段, 保证拼参数不冲突
static void base_api(const char* api, char* out, size_t cap)
{
    snprintf(out, cap, "%s", api);
    size_t n = strlen(out);
    while (n > 0 && out[n-1] == '/') out[--n] = 0;
    // 若尾部带 /ac/xxx 则截掉
    char* q = strstr(out, "/ac/");
    if (q) *q = 0;
    // 去掉可能存在的查询串
    q = strchr(out, '?');
    if (q) *q = 0;
}

static long api_get(const char* api, const char* query, char* buf, size_t cap)
{
    char url[2048];
    char root[1024];
    base_api(api, root, sizeof(root));
    snprintf(url, sizeof(url), "%s?%s", root, query);
    long n = net_fetch(url, buf, cap);   // https 失败时 net_fetch 内部已退回 http
    mlog("vod GET %s -> %ld", url, n);
    return n;
}

/* ================= 解析 class[] / list[] ================= */
static int parse_class(const char* json, size_t len, VodCat* out, int max)
{
    const char* end = json + len;
    const char* stop = NULL;
    const char* p = jarr(json, end, "class", &stop);
    if (!p) return 0;
    int n = 0;
    while (p < stop && n < max) {
        const char* ob = NULL; const char* oe = NULL;
        if (!next_obj(&p, stop, &ob, &oe)) break;
        long tid = jnum(ob, oe, "type_id", -1);
        if (tid < 0) tid = jnum(ob, oe, "type_id", -1);
        char nm[VOD_NAMELEN] = {0};
        jstr(ob, oe, "type_name", nm, sizeof(nm));
        if (nm[0]) {
            out[n].id = (int)tid;
            snprintf(out[n].name, sizeof(out[n].name), "%s", nm);
            n++;
        }
    }
    return n;
}

static int parse_list(const char* json, size_t len, VodItem* out, int max)
{
    const char* end = json + len;
    const char* stop = NULL;
    const char* p = jarr(json, end, "list", &stop);
    if (!p) return 0;
    int n = 0;
    while (p < stop && n < max) {
        const char* ob = NULL; const char* oe = NULL;
        if (!next_obj(&p, stop, &ob, &oe)) break;
        char id[VOD_IDLEN] = {0};
        if (!jstr(ob, oe, "vod_id", id, sizeof(id))) {
            long v = jnum(ob, oe, "vod_id", 0);
            if (v > 0) snprintf(id, sizeof(id), "%ld", v);
        }
        char nm[VOD_NAMELEN] = {0};
        jstr(ob, oe, "vod_name", nm, sizeof(nm));
        if (!id[0] || !nm[0]) continue;
        VodItem* it = &out[n];
        memset(it, 0, sizeof(*it));
        snprintf(it->id, sizeof(it->id), "%s", id);
        snprintf(it->name, sizeof(it->name), "%s", nm);
        jstr(ob, oe, "vod_pic", it->pic, sizeof(it->pic));
        jstr(ob, oe, "type_name", it->type, sizeof(it->type));
        jstr(ob, oe, "vod_year", it->year, sizeof(it->year));
        jstr(ob, oe, "vod_area", it->area, sizeof(it->area));
        jstr(ob, oe, "vod_remarks", it->remarks, sizeof(it->remarks));
        n++;
    }
    return n;
}

/* ================= 对外接口 ================= */
int vod_fetch_cats(const char* api, VodCat* out, int max)
{
    char* buf = (char*)malloc(512 * 1024);
    if (!buf) return -1;
    long n = api_get(api, "ac=list", buf, 512 * 1024);
    if (n <= 0) { free(buf); return -1; }
    int c = parse_class(buf, (size_t)n, out, max);
    free(buf);
    mlog("vod cats=%d", c);
    return c;
}

int vod_fetch_list(const char* api, int tid, int pg, VodItem* out, int max, int* pagecount)
{
    char* buf = (char*)malloc(2u * 1024 * 1024);
    if (!buf) return -1;
    char q[128];
    if (tid > 0) snprintf(q, sizeof(q), "ac=videolist&t=%d&pg=%d&limit=40", tid, pg > 0 ? pg : 1);
    else         snprintf(q, sizeof(q), "ac=videolist&pg=%d&limit=40", pg > 0 ? pg : 1);
    long n = api_get(api, q, buf, 2u * 1024 * 1024);
    if (n <= 0) { free(buf); return -1; }
    if (pagecount) *pagecount = (int)jnum(buf, buf + n, "pagecount", 1);
    int c = parse_list(buf, (size_t)n, out, max);
    free(buf);
    mlog("vod list tid=%d pg=%d -> %d items, pagecount=%d", tid, pg, c, pagecount ? *pagecount : 0);
    return c;
}

int vod_fetch_detail(const char* api, const char* id, VodDetail* info, char* from, int cfb, char* url, int cul)
{
    if (from && cfb) from[0] = 0;
    if (url && cul) url[0] = 0;
    if (info) memset(info, 0, sizeof(*info));
    char* buf = (char*)malloc(4u * 1024 * 1024);
    if (!buf) return -1;
    char q[256];
    snprintf(q, sizeof(q), "ac=detail&ids=%s", id);
    long n = api_get(api, q, buf, 4u * 1024 * 1024);
    if (n <= 0) { free(buf); return -1; }
    const char* end = buf + n;
    const char* stop = NULL;
    const char* p = jarr(buf, end, "list", &stop);
    int ok = 0;
    if (p) {
        const char* ob = NULL; const char* oe = NULL;
        if (next_obj(&p, stop, &ob, &oe)) {
            if (jstr(ob, oe, "vod_play_from", from, (size_t)cfb) &&
                jstr(ob, oe, "vod_play_url", url, (size_t)cul)) ok = 1;
            if (info) {
                jstr(ob, oe, "vod_name", info->name, sizeof(info->name));
                jstr(ob, oe, "vod_pic", info->pic, sizeof(info->pic));
                jstr(ob, oe, "type_name", info->type, sizeof(info->type));
                jstr(ob, oe, "vod_year", info->year, sizeof(info->year));
                jstr(ob, oe, "vod_area", info->area, sizeof(info->area));
                jstr(ob, oe, "vod_remarks", info->remarks, sizeof(info->remarks));
                jstr(ob, oe, "vod_actor", info->actor, sizeof(info->actor));
                jstr(ob, oe, "vod_director", info->director, sizeof(info->director));
                jstr(ob, oe, "vod_content", info->content, sizeof(info->content));
            }
        }
    }
    free(buf);
    mlog("vod detail id=%s play_from=%s ok=%d", id, from ? from : "", ok);
    return ok ? 1 : -1;
}

int vod_search(const char* api, const char* kw, int pg, VodItem* out, int max, int* pagecount)
{
    char* buf = (char*)malloc(2u * 1024 * 1024);
    if (!buf) return -1;
    // 关键词需 URL 编码; maccms 也接受原始 UTF-8, 这里做保守转义
    char enc[512];
    size_t o = 0;
    for (const unsigned char* s = (const unsigned char*)kw; *s && o + 4 < sizeof(enc); s++) {
        if (isalnum(*s) || *s == '-' || *s == '_' || *s == '.' || *s == '~') enc[o++] = (char)*s;
        else { o += (size_t)snprintf(enc + o, sizeof(enc) - o, "%%%02X", *s); }
    }
    enc[o] = 0;
    char q[768];
    snprintf(q, sizeof(q), "ac=detail&wd=%s&pg=%d", enc, pg > 0 ? pg : 1);
    long n = api_get(api, q, buf, 2u * 1024 * 1024);
    if (n <= 0) { free(buf); return -1; }
    if (pagecount) *pagecount = (int)jnum(buf, buf + n, "pagecount", 1);
    int c = parse_list(buf, (size_t)n, out, max);
    free(buf);
    mlog("vod search kw=%s -> %d items", kw, c);
    return c;
}

/* ================= 播放地址解析 ================= */
// 垃圾集标题(过滤表)
static int is_junk_title(const char* t)
{
    static const char* BAD[] = {
        "\u9884\u544a",           // 预告
        "\u5148\u5bfc\u7247",     // 先导片
        "\u7247\u5934",           // 片头
        "\u7247\u5c3e",           // 片尾
        "\u82b1\u7d6e",           // 花絮
        "\u7279\u8f91",           // 特辑
        "\u89e3\u8bf4",           // 解说
        "\u5f69\u86cb",           // 彩蛋
        "\u5e55\u540e",           // 幕后
        "\u901f\u770b",           // 速看
        NULL
    };
    for (int i = 0; BAD[i]; i++) if (strstr(t, BAD[i])) return 1;
    return 0;
}

// 线路名是否网盘类(Switch 播不了)
static int is_cloud_line(const char* name)
{
    return strstr(name, "yun") || strstr(name, "Yun") || strstr(name, "\u7f51\u76d8") ||
           strstr(name, "quark") || strstr(name, "Quark") || strstr(name, "baidu");
}

// 地址是否可直接播放
static int is_playable(const char* u)
{
    if (strncmp(u, "http://", 7) != 0 && strncmp(u, "https://", 8) != 0) {
        if (strncmp(u, "//", 2) != 0) return 0;
    }
    // 去掉查询串后看扩展名
    char path[1024];
    size_t i = 0;
    while (u[i] && u[i] != '?' && u[i] != '#' && i + 1 < sizeof(path)) { path[i] = (char)tolower((unsigned char)u[i]); i++; }
    path[i] = 0;
    static const char* EXT[] = { ".m3u8", ".mp4", ".mkv", ".ts", ".flv", ".mov", ".wmv", ".avi", ".webm", NULL };
    for (int k = 0; EXT[k]; k++) { size_t l = strlen(EXT[k]); if (i >= l && strcmp(path + i - l, EXT[k]) == 0) return 1; }
    // 无扩展名但带 m3u8/mp4 关键字的(常见于伪静态)
    if (strstr(path, "m3u8") || strstr(path, ".mp4")) return 1;
    return 0;
}

// 公共实现: want<0 全部可用线合并解析; want>=0 只解析第 want 条可用(非网盘)线路
static int parse_lines_sel(const char* from, const char* url, int want, VodEp* out, int max)
{
    if (!url || !url[0]) return 0;
    // 注意: $$$ 必须按字面量切分(strtok 会把它当单字符集合, 会破坏 集名$URL)
    char* work = strdup(url);
    if (!work) return 0;
    char* names = (from && from[0]) ? strdup(from) : NULL;

    int n = 0;
    int li = 0, avail = 0;
    char* blob = work;
    while (blob) {
        char* nxt = strstr(blob, "$$$");
        if (nxt) *nxt = 0;

        // 取第 li 个线路名
        char lname[VOD_NAMELEN] = {0};
        if (names) {
            char* np = names;
            for (int k = 0; k < li && np; k++) {
                char* e = strstr(np, "$$$");
                np = e ? e + 3 : NULL;
            }
            if (np) {
                char* e = strstr(np, "$$$");
                size_t l = e ? (size_t)(e - np) : strlen(np);
                if (l >= sizeof(lname)) l = sizeof(lname) - 1;
                memcpy(lname, np, l);
                lname[l] = 0;
            }
        }
        if (!lname[0]) snprintf(lname, sizeof(lname), "line%d", li + 1);

        if (!is_cloud_line(lname)) {
            if (want < 0 || want == avail) {
                int cnt = 0;
                // 按 # 切分集数(单字符, 安全)
                char* ep = blob;
                while (ep && n + cnt < max) {
                    char* h = strchr(ep, '#');
                    if (h) *h = 0;
                    char* dollar = strchr(ep, '$');
                    const char* title = "";
                    char* raw = ep;
                    if (dollar) { *dollar = 0; title = ep; raw = dollar + 1; }
                    while (*raw == ' ' || *raw == '\t' || *raw == '\r' || *raw == '\n') raw++;
                    size_t rl = strlen(raw);
                    while (rl > 0 && (raw[rl-1] == ' ' || raw[rl-1] == '\r' || raw[rl-1] == '\n')) raw[--rl] = 0;
                    if (is_playable(raw) && !(title && title[0] && is_junk_title(title))) {
                        snprintf(out[n + cnt].url, sizeof(out[n + cnt].url), "%s", raw);
                        if (title && title[0]) snprintf(out[n + cnt].title, sizeof(out[n + cnt].title), "%s", title);
                        else snprintf(out[n + cnt].title, sizeof(out[n + cnt].title), "%s %d", lname, n + cnt + 1);
                        cnt++;
                    }
                    if (!h) break;
                    ep = h + 1;
                }
                n += cnt;
                if (want >= 0) break;      // 单线解析完就结束
            }
            avail++;
        }

        if (!nxt) break;
        blob = nxt + 3;
        li++;
    }
    free(work);
    if (names) free(names);
    return n;
}

int vod_parse_lines(const char* from, const char* url, VodEp* out, int max)
{
    return parse_lines_sel(from, url, -1, out, max);
}

int vod_parse_line(const char* from, const char* url, int line_idx, VodEp* out, int max)
{
    return parse_lines_sel(from, url, line_idx, out, max);
}

// 可用(非网盘)线路数量
int vod_line_count(const char* from, const char* url)
{
    if (!url || !url[0]) return 0;
    char* work = strdup(url);
    if (!work) return 0;
    char* names = (from && from[0]) ? strdup(from) : NULL;
    int cnt = 0, li = 0;
    char* blob = work;
    while (blob) {
        char* nxt = strstr(blob, "$$$");
        if (nxt) *nxt = 0;
        char lname[VOD_NAMELEN] = {0};
        if (names) {
            char* np = names;
            for (int k = 0; k < li && np; k++) {
                char* e = strstr(np, "$$$");
                np = e ? e + 3 : NULL;
            }
            if (np) {
                char* e = strstr(np, "$$$");
                size_t l = e ? (size_t)(e - np) : strlen(np);
                if (l >= sizeof(lname)) l = sizeof(lname) - 1;
                memcpy(lname, np, l); lname[l] = 0;
            }
        }
        if (!lname[0]) snprintf(lname, sizeof(lname), "line%d", li + 1);
        if (!is_cloud_line(lname)) cnt++;
        if (!nxt) break;
        blob = nxt + 3; li++;
    }
    free(work);
    if (names) free(names);
    return cnt;
}

// 第 idx 条可用线路的名字(与 vod_parse_line 的序号一致)
void vod_line_name(const char* from, const char* url, int idx, char* out, size_t cap)
{
    if (!out || cap == 0) return;
    out[0] = 0;
    (void)url;
    if (!from || !from[0]) return;
    char* names = strdup(from);
    if (!names) return;
    int avail = 0;
    char* np = names;
    while (np) {
        char* e = strstr(np, "$$$");
        size_t l = e ? (size_t)(e - np) : strlen(np);
        char lname[VOD_NAMELEN] = {0};
        size_t c = l < sizeof(lname) - 1 ? l : sizeof(lname) - 1;
        memcpy(lname, np, c); lname[c] = 0;
        if (lname[0] && !is_cloud_line(lname)) {
            if (avail == idx) { snprintf(out, cap, "%s", lname); break; }
            avail++;
        }
        if (!e) break;
        np = e + 3;
    }
    free(names);
}
