// MuMu TV - 片源列表实现
#include "playlist.h"
#include "util.h"
#include "log.h"
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <ctype.h>
#include <dirent.h>

void playlist_clear(Playlist* p) { p->count = 0; }

static void add(Playlist* p, const char* name, const char* url, const char* group, const char* logo)
{
    if (p->count >= PL_MAX) return;
    Channel* c = &p->items[p->count];
    snprintf(c->name, sizeof(c->name), "%s", name && *name ? name : url);
    snprintf(c->url, sizeof(c->url), "%s", url);
    c->headers[0] = 0;
    snprintf(c->group, sizeof(c->group), "%s", group && *group ? group : "未分类");
    snprintf(c->logo, sizeof(c->logo), "%s", logo ? logo : "");
    p->count++;
}

// 提取 key="value" 的 value(用于 group-title / tvg-logo)
static void get_attr(const char* line, const char* key, char* out, size_t n)
{
    out[0] = 0;
    char pat[64];
    snprintf(pat, sizeof(pat), "%s=\"", key);
    const char* g = strstr(line, pat);
    if (!g) return;
    g += strlen(pat);
    size_t i = 0;
    while (*g && *g != '"' && i + 1 < n) out[i++] = *g++;
    out[i] = 0;
}

// 从一行里提取 group-title="..."
static void get_group_title(const char* line, char* out, size_t n)
{
    get_attr(line, "group-title", out, n);
}

// 提取 #EXTINF:xxx ,title 里逗号后的 title; 或 tvg-name="..."
static void parse_extinf(char* out, size_t n, const char* line)
{
    out[0] = 0;
    // 取第一个不在双引号内的逗号(= duration 与 title 的分隔), 而非最后一个,
    // 否则标题自带逗号(如 "Test HLS (Mux, https暂不支持)")会被从末尾截错。
    const char* comma = NULL;
    int inq = 0;
    for (const char* q = line; *q; q++) {
        if (*q == '"') inq = !inq;
        else if (*q == ',' && !inq) { comma = q; break; }
    }
    if (comma) {
        const char* t = comma + 1;
        while (*t == ' ') t++;
        snprintf(out, n, "%s", t);
        // 去掉行尾换行
        size_t l = strlen(out);
        while (l && (out[l-1]=='\n' || out[l-1]=='\r')) out[--l] = 0;
    }
}

int playlist_load_m3u(Playlist* p, const char* path)
{
    FILE* fp = fopen(path, "rb");
    if (!fp) return -1;

    char line[1024];
    char pending_name[PL_NAMELEN] = {0};
    char pending_group[PL_NAMELEN] = {0};
    char pending_logo[PL_URLEN] = {0};
    int  have_pending = 0;

    while (fgets(line, sizeof(line), fp)) {
        // 去首尾空白
        char* s = line;
        while (*s==' '||*s=='\t') s++;
        size_t l = strlen(s);
        while (l && (s[l-1]=='\n'||s[l-1]=='\r'||s[l-1]==' ')) s[--l]=0;
        if (!*s) continue;

        if (strncmp(s, "#EXTINF", 7)==0) {
            parse_extinf(pending_name, sizeof(pending_name), s);
            get_group_title(s, pending_group, sizeof(pending_group));
            get_attr(s, "tvg-logo", pending_logo, sizeof(pending_logo));
            have_pending = 1;
            continue;
        }
        if (strncmp(s, "#EXTGRP", 7)==0) {
            char* eq = strchr(s, ':');
            if (eq) snprintf(pending_group, sizeof(pending_group), "%s", str_trim(eq+1));
            continue;
        }
        if (s[0]=='#') continue; // 其它注释/指令

        // 这是一条 URL
        add(p, have_pending ? pending_name : NULL, s, pending_group, pending_logo);
        have_pending = 0;
        pending_name[0] = 0; pending_logo[0] = 0;
    }
    fclose(fp);
    return 0;
}

static int has_ext(const char* name, const char* ext)
{
    const char* dot = strrchr(name, '.');
    return dot && strcasecmp(dot, ext)==0;
}

void playlist_scan_dir(Playlist* p, const char* dir)
{
    DIR* d = opendir(dir);
    if (!d) return;
    struct dirent* de;
    static const char* exts[] = {".mp4",".mkv",".ts",".m2ts",".avi",".mov",".flv",".mp3",".webm"};
    while ((de = readdir(d)) != NULL) {
        if (de->d_name[0]=='.') continue;
        int ok = 0;
        for (unsigned i=0;i<sizeof(exts)/sizeof(exts[0]);i++)
            if (has_ext(de->d_name, exts[i])) { ok=1; break; }
        if (!ok) continue;

        // 诊断: 打印 readdir 拿到的原始字节, 判断中文是文件系统就没给还是编码问题
        {
            const unsigned char* nb = (const unsigned char*)de->d_name;
            char hx[129]; int o = 0;
            for (int k = 0; k < 40 && nb[k]; k++) o += snprintf(hx + o, sizeof(hx) - o, "%02X ", nb[k]);
            hx[o] = 0;
            mlog("scan name=[%s] bytes=%d hex=%s", de->d_name, (int)strlen(de->d_name), hx);
        }

        char full[PL_URLEN];
        snprintf(full, sizeof(full), "%s/%s", dir, de->d_name);
        add(p, de->d_name, full, "本地", NULL);
    }
    closedir(d);
}

void playlist_load_default(Playlist* p)
{
    playlist_clear(p);
    // 1) sdmc:/switch/MuMuTV/ 下所有 .m3u
    DIR* d = opendir("sdmc:/switch/MuMuTV");
    if (d) {
        struct dirent* de;
        while ((de = readdir(d)) != NULL)
            if (has_ext(de->d_name, ".m3u") || has_ext(de->d_name, ".m3u8")) {
                char full[PL_URLEN];
                snprintf(full, sizeof(full), "sdmc:/switch/MuMuTV/%s", de->d_name);
                playlist_load_m3u(p, full);
            }
        closedir(d);
    }
    // 2) sdmc:/switch/MuMuTV/movies 里的本地视频
    playlist_scan_dir(p, "sdmc:/switch/MuMuTV/movies");
    // 3) sdmc:/switch/MuMuTV/config.json 类 TVBox 配置
    playlist_load_tvbox(p, "sdmc:/switch/MuMuTV/config.json");
}

// 逐个提取 "sites": [ {..}, {..} ] 中的 name/url
int playlist_load_tvbox(Playlist* p, const char* jsonpath)
{
    size_t len = 0;
    char* js = read_file(jsonpath, &len);
    if (!js) return -1;

    const char* sites = strstr(js, "\"sites\"");
    if (!sites) { free(js); return -1; }
    const char* lb = strchr(sites, '[');
    if (!lb) { free(js); return -1; }

    const char* cur = lb;
    while (cur && *cur && p->count < PL_MAX) {
        const char* obj = strchr(cur, '{');
        if (!obj) break;
        const char* end = strchr(obj, '}');
        if (!end) break;
        // 拷贝该对象片段
        size_t olen = (size_t)(end - obj + 1);
        char* o = (char*)malloc(olen + 1);
        if (!o) break;
        memcpy(o, obj, olen); o[olen] = 0;

        char nm[PL_NAMELEN] = {0}, url[PL_URLEN] = {0};
        json_get_string(o, "name", nm, sizeof(nm));
        json_get_string(o, "url", url, sizeof(url));

        // 如果 url 是 http 的 m3u, 尝试当作子列表拉取(交给 ffmpeg 在播放时处理;
        // 这里仅作为一个条目录入)。Base64 内联配置先解码看是否 m3u。
        if (url[0]) {
            char disp[PL_NAMELEN];
            snprintf(disp, sizeof(disp), "%s", nm[0] ? nm : url);
            add(p, disp, url, nm[0] ? "线路" : "配置", NULL);
        }
        free(o);
        cur = end + 1;
    }
    free(js);
    return 0;
}

int playlist_groups(Playlist* p, char out[][PL_NAMELEN], int maxg)
{
    int n = 0;
    // 首项固定"全部"
    snprintf(out[n++], PL_NAMELEN, "全部");
    for (int i = 0; i < p->count && n < maxg; i++) {
        const char* g = p->items[i].group;
        if (!g[0]) continue;
        int dup = 0;
        for (int j = 1; j < n; j++) if (strcmp(out[j], g)==0) { dup=1; break; }
        if (!dup) snprintf(out[n++], PL_NAMELEN, "%s", g);
    }
    return n;
}

// ---- 从内存文本解析 ----

static void parse_m3u_buf(Playlist* p, const char* buf)
{
    char name[PL_NAMELEN]={0}, group[PL_NAMELEN]={0}, logo[PL_URLEN]={0};
    int have=0;
    const char* line = buf;
    while (line && *line) {
        const char* nl = strchr(line, '\n');
        size_t len = nl ? (size_t)(nl - line) : strlen(line);
        char s[1024];
        if (len >= sizeof(s)) len = sizeof(s)-1;
        memcpy(s, line, len); s[len]=0;
        // 去尾部 \r 与首部空白
        char* t = s; while (*t==' '||*t=='\t') t++;
        size_t tl = strlen(t); while (tl && (t[tl-1]=='\r'||t[tl-1]==' ')) t[--tl]=0;

        if (!strncmp(t, "#EXTINF", 7)) { parse_extinf(name, sizeof(name), t); get_group_title(t, group, sizeof(group)); get_attr(t, "tvg-logo", logo, sizeof(logo)); have=1; }
        else if (!strncmp(t, "#EXTGRP", 7)) { char* eq=strchr(t,':'); if(eq) snprintf(group,sizeof(group),"%s",str_trim(eq+1)); }
        else if (t[0] != '#' && t[0]) { add(p, have?name:NULL, t, group, logo); have=0; name[0]=0; logo[0]=0; }

        if (!nl) break;
        line = nl + 1;
    }
}

void playlist_add_json_lives(Playlist* p, const char* json)
{
    const char* lives = strstr(json, "\"lives\"");
    if (!lives) return;
    const char* lb = strchr(lives, '[');
    if (!lb) return;
    const char* cur = lb;
    while (*cur && p->count < PL_MAX) {
        const char* obj = strchr(cur, '{');
        if (!obj) break;
        const char* end = strchr(obj, '}');
        if (!end) break;
        size_t olen = (size_t)(end - obj + 1);
        char* o = (char*)malloc(olen+1);
        if (!o) break;
        memcpy(o, obj, olen); o[olen]=0;

        char nm[PL_NAMELEN]={0};
        json_get_string(o, "name", nm, sizeof(nm));
        // 取 "urls":[ ... ]
        const char* ua = strstr(o, "\"urls\"");
        if (ua) {
            const char* ub = strchr(ua, '[');
            if (ub) {
                const char* ue = strchr(ub, ']');
                const char* q = ub+1;
                while (ue && q < ue) {
                    const char* qs = strchr(q, '"');
                    if (!qs || qs >= ue) break;
                    const char* qe = strchr(qs+1, '"');
                    if (!qe || qe > ue) break;
                    size_t ul = (size_t)(qe - qs - 1);
                    if (ul && ul < PL_URLEN && p->count < PL_MAX) {
                        char u[PL_URLEN]; memcpy(u, qs+1, ul); u[ul]=0;
                        if (strncmp(u,"http",4)==0) add(p, nm[0]?nm:u, u, nm[0]?nm:"直播", NULL);
                    }
                    q = qe + 1;
                }
            }
        }
        free(o);
        cur = end + 1;
    }
}

void playlist_load_text(Playlist* p, const char* buf)
{
    if (!buf || !*buf) return;
    // 跳过前导空白
    while (*buf==' '||*buf=='\n'||*buf=='\r'||*buf=='\t') buf++;
    if (buf[0]=='{' || strstr(buf, "\"lives\"") || strstr(buf, "\"sites\"")) {
        playlist_add_json_lives(p, buf);
        // (点播站 sites 多需 spider, Switch 不能自动出片, 此处仅取 lives 直播)
    } else {
        parse_m3u_buf(p, buf);
    }
}
