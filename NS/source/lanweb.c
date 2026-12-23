// MuMu TV - 局域网手机管理页实现
// Switch 上起一个极简 HTTP 服务(默认 28502): 手机/电脑浏览器打开 http://<LAN IP>:28502
// 即可添加/删除点播源(苹果CMS API)与订阅地址(m3u)。网页提交写入内存队列, 主循环
// lanweb_poll_op() 取出后应用并写 SD 卡; 页面每次打开时按 lanweb_sync() 的快照渲染。
// 注意: libnx socket 系统调用 ~150ms IPC 开销, 一律大块 recv/send(见 Remember 坑 35)。
#include "lanweb.h"
#include "log.h"
#include <switch.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#include <string.h>
#include <unistd.h>
#include <pthread.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <errno.h>

#define LW_MAXOPS 8
typedef struct {
    int  type;                        // 0=加点播源 1=删点播源 2=加订阅 3=删订阅
    char name[LANWEB_NAME_LEN];
    char url[LANWEB_URL_LEN];
} LwOp;

static int          g_lfd = -1;
static int          g_port = 0;
static volatile int g_run = 0;
static pthread_t    g_thr;

static pthread_mutex_t g_mtx = PTHREAD_MUTEX_INITIALIZER;
static int  g_vod_n = 0, g_vod_builtin = 0;
static char g_vod_name[LANWEB_MAX_VOD][LANWEB_NAME_LEN];
static char g_vod_api[LANWEB_MAX_VOD][LANWEB_URL_LEN];
static int  g_sub_n = 0;
static char g_sub_url[LANWEB_MAX_SUB][LANWEB_URL_LEN];
static LwOp g_ops[LW_MAXOPS];
static int  g_op_head = 0, g_op_tail = 0;   // 环形队列

// ---------------- 对外 API ----------------
void lanweb_sync(int vod_builtin_n,
                 const char* const* vod_names, const char* const* vod_apis, int vod_n,
                 const char* const* sub_urls, int sub_n)
{
    if (vod_n < 0) vod_n = 0;
    if (vod_n > LANWEB_MAX_VOD) vod_n = LANWEB_MAX_VOD;
    if (sub_n < 0) sub_n = 0;
    if (sub_n > LANWEB_MAX_SUB) sub_n = LANWEB_MAX_SUB;
    pthread_mutex_lock(&g_mtx);
    g_vod_n = vod_n;
    if (vod_builtin_n < 0) vod_builtin_n = 0;
    if (vod_builtin_n > vod_n) vod_builtin_n = vod_n;
    g_vod_builtin = vod_builtin_n;
    for (int i = 0; i < vod_n; i++) {
        snprintf(g_vod_name[i], LANWEB_NAME_LEN, "%s", vod_names[i] ? vod_names[i] : "");
        snprintf(g_vod_api[i], LANWEB_URL_LEN, "%s", vod_apis[i] ? vod_apis[i] : "");
    }
    g_sub_n = sub_n;
    for (int i = 0; i < sub_n; i++)
        snprintf(g_sub_url[i], LANWEB_URL_LEN, "%s", sub_urls[i] ? sub_urls[i] : "");
    pthread_mutex_unlock(&g_mtx);
}

int lanweb_poll_op(int* type, char* name, size_t namecap, char* url, size_t urlcap)
{
    int got = 0;
    pthread_mutex_lock(&g_mtx);
    if (g_op_head != g_op_tail) {
        LwOp* o = &g_ops[g_op_head];
        if (type) *type = o->type;
        if (name && namecap) snprintf(name, namecap, "%s", o->name);
        if (url && urlcap) snprintf(url, urlcap, "%s", o->url);
        g_op_head = (g_op_head + 1) % LW_MAXOPS;
        got = 1;
    }
    pthread_mutex_unlock(&g_mtx);
    return got;
}

static void enqueue_op(int type, const char* name, const char* url)
{
    pthread_mutex_lock(&g_mtx);
    int next = (g_op_tail + 1) % LW_MAXOPS;
    if (next != g_op_head) {
        LwOp* o = &g_ops[g_op_tail];
        o->type = type;
        snprintf(o->name, sizeof(o->name), "%s", name ? name : "");
        snprintf(o->url, sizeof(o->url), "%s", url ? url : "");
        g_op_tail = next;
    } else {
        mlog("lanweb: op queue full, dropped type=%d", type);
    }
    pthread_mutex_unlock(&g_mtx);
}

int lanweb_running(void) { return g_run; }
int lanweb_port(void) { return g_port; }

// ---------------- 小工具 ----------------
static int send_all(int fd, const char* buf, size_t len)
{
    while (len) {
        ssize_t n = send(fd, buf, len, 0);
        if (n > 0) { buf += n; len -= (size_t)n; continue; }
        if (n < 0 && (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK)) continue;
        return -1;
    }
    return 0;
}

static int hexv(int c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static void url_decode(const char* s, char* out, size_t cap)
{
    size_t o = 0;
    while (*s && o + 1 < cap) {
        if (*s == '%' && s[1] && s[2]) {
            int h = hexv(s[1]), l = hexv(s[2]);
            if (h >= 0 && l >= 0) { out[o++] = (char)(h * 16 + l); s += 3; continue; }
        }
        if (*s == '+') { out[o++] = ' '; s++; continue; }
        out[o++] = *s++;
    }
    out[o] = 0;
}

static void trim_inplace(char* s)
{
    char* p = s;
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
    if (p != s) memmove(s, p, strlen(p) + 1);
    size_t l = strlen(s);
    while (l > 0 && (s[l-1] == ' ' || s[l-1] == '\t' || s[l-1] == '\r' || s[l-1] == '\n')) s[--l] = 0;
}

// 从 x-www-form-urlencoded body 取 key 的解码值
static int form_get(const char* body, const char* key, char* out, size_t cap)
{
    size_t kl = strlen(key);
    const char* p = body;
    while (*p) {
        const char* amp = strchr(p, '&');
        size_t segl = amp ? (size_t)(amp - p) : strlen(p);
        if (segl > kl && !strncmp(p, key, kl) && p[kl] == '=') {
            static const size_t RAWMAX = LANWEB_URL_LEN * 3 + 16;
            char raw[LANWEB_URL_LEN * 3 + 16];
            size_t vl = segl - kl - 1;
            if (vl >= RAWMAX) vl = RAWMAX - 1;
            memcpy(raw, p + kl + 1, vl);
            raw[vl] = 0;
            url_decode(raw, out, cap);
            trim_inplace(out);
            return 1;
        }
        if (!amp) break;
        p = amp + 1;
    }
    return 0;
}

// 无协议前缀时补 http:// (输入框里常只填域名/路径)
static void norm_url(char* s)
{
    if (strncmp(s, "http://", 7) != 0 && strncmp(s, "https://", 8) != 0) {
        char tmp[LANWEB_URL_LEN];
        snprintf(tmp, sizeof(tmp), "http://%s", s);
        snprintf(s, LANWEB_URL_LEN, "%s", tmp);
    }
}

static void html_esc(const char* src, char* out, size_t cap)
{
    size_t o = 0;
    for (const char* p = src; *p && o + 8 < cap; p++) {
        switch (*p) {
        case '&': memcpy(out + o, "&amp;", 5); o += 5; break;
        case '<': memcpy(out + o, "&lt;", 4);  o += 4; break;
        case '>': memcpy(out + o, "&gt;", 4);  o += 4; break;
        case '"': memcpy(out + o, "&quot;", 6); o += 6; break;
        default:  out[o++] = *p; break;
        }
    }
    out[o] = 0;
}

// ---------------- HTML 页面 ----------------
typedef struct { char* p; size_t len, cap; } SB;
static void sb_printf(SB* b, const char* fmt, ...)
{
    if (!b->p || b->len + 1 >= b->cap) return;
    va_list va; va_start(va, fmt);
    int n = vsnprintf(b->p + b->len, b->cap - b->len, fmt, va);
    va_end(va);
    if (n > 0) {
        b->len += (size_t)n;
        if (b->len >= b->cap) b->len = b->cap - 1;
    }
}

static char* build_page(size_t* out_len)
{
    const size_t CAP = 96 * 1024;
    SB b; b.p = (char*)malloc(CAP); b.len = 0; b.cap = CAP;
    if (!b.p) { *out_len = 0; return NULL; }
    b.p[0] = 0;

    sb_printf(&b,
        "<!doctype html><html lang=\"zh-CN\"><head><meta charset=\"utf-8\">"
        "<meta name=\"viewport\" content=\"width=device-width,initial-scale=1\">"
        "<title>MuMu TV \u7247\u6e90\u7ba1\u7406</title><style>"
        ":root{color-scheme:dark}"
        "body{margin:0;background:#0e0d0b;color:#efeae2;"
        "font-family:-apple-system,BlinkMacSystemFont,'PingFang SC','Microsoft YaHei',sans-serif}"
        ".wrap{max-width:720px;margin:0 auto;padding:18px 16px 48px}"
        "h1{font-size:22px;margin:6px 0 4px;color:#fcfaf6}"
        ".sub{color:#a8a39a;font-size:13px;line-height:1.6;margin-bottom:6px}"
        "h2{font-size:14px;color:#79d4a1;margin:24px 0 10px;font-weight:600}"
        ".card{background:#161512;border:1px solid #2a2723;border-radius:14px;padding:12px}"
        ".row{display:flex;gap:10px;flex-wrap:wrap}"
        "input[type=text]{flex:1 1 240px;min-width:0;background:#1d1c19;border:1px solid #35322f;"
        "color:#fcfaf6;border-radius:10px;padding:12px;font-size:15px;outline:none}"
        "input[type=text]:focus{border-color:#79d4a1}"
        "button{background:#79d4a1;color:#0e0d0b;border:0;border-radius:10px;padding:12px 18px;"
        "font-size:15px;font-weight:700}"
        "button.del{background:#2a1c19;color:#e06c5a;padding:8px 12px;font-size:13px;font-weight:600}"
        ".item{display:flex;align-items:center;gap:10px;padding:10px 2px;border-top:1px solid #22201c}"
        ".item:first-child{border-top:0}"
        ".item .info{flex:1;min-width:0}"
        ".item .nm{font-size:15px;color:#fcfaf6}"
        ".item .u{font-size:12px;color:#8a857d;word-break:break-all;margin-top:2px}"
        ".badge{font-size:11px;color:#a8a39a;background:#23211d;border-radius:6px;padding:2px 6px;margin-left:6px}"
        ".empty{color:#8a857d;font-size:13px;padding:6px 2px}"
        ".note{color:#8a857d;font-size:12px;margin-top:16px;line-height:1.8}"
        "</style></head><body><div class=\"wrap\">"
        "<h1>MuMu TV \u00b7 \u7247\u6e90\u7ba1\u7406</h1>"
        "<div class=\"sub\">\u5728\u624b\u673a/\u7535\u8111\u4e0a\u6dfb\u52a0\u6216\u5220\u9664\u7247\u6e90\uff0c\u70b9\u300c\u6dfb\u52a0/\u5220\u9664\u300d\u540e\u4fdd\u5b58\uff0cSwitch \u4e0a\u7acb\u5373\u751f\u6548\u3002</div>");

    // 添加点播源
    sb_printf(&b,
        "<h2>\u6dfb\u52a0\u70b9\u64ad\u6e90\uff08\u82f9\u679cCMS API \u5730\u5740\uff09</h2>"
        "<div class=\"card\"><form method=\"post\" action=\"/add_vod\">"
        "<div class=\"row\">"
        "<input type=\"text\" name=\"name\" placeholder=\"\u540d\u79f0\uff08\u53ef\u7559\u7a7a\uff0c\u9ed8\u8ba4\u53d6\u57df\u540d\uff09\" maxlength=\"40\">"
        "<input type=\"text\" name=\"url\" placeholder=\"https://example.com/api.php/provide/vod/\" required>"
        "</div>"
        "<div class=\"row\" style=\"margin-top:10px\"><button type=\"submit\">\u6dfb\u52a0\u70b9\u64ad\u6e90</button></div>"
        "</form></div>");

    // 点播源列表
    pthread_mutex_lock(&g_mtx);
    sb_printf(&b, "<h2>\u70b9\u64ad\u6e90\u5217\u8868\uff08\u5171 %d \u4e2a\uff09</h2><div class=\"card\">", g_vod_n);
    if (g_vod_n <= 0) sb_printf(&b, "<div class=\"empty\">\u6682\u65e0\u70b9\u64ad\u6e90</div>");
    for (int i = 0; i < g_vod_n; i++) {
        char en[LANWEB_NAME_LEN * 2];
        char eu[LANWEB_URL_LEN * 8];
        html_esc(g_vod_name[i], en, sizeof(en));
        html_esc(g_vod_api[i], eu, sizeof(eu));
        int builtin = (i < g_vod_builtin);
        sb_printf(&b, "<div class=\"item\"><div class=\"info\"><div class=\"nm\">%s%s</div><div class=\"u\">%s</div></div>",
                  en, builtin ? "<span class=\"badge\">\u5185\u7f6e</span>" : "", eu);
        if (!builtin)
            sb_printf(&b,
                "<form method=\"post\" action=\"/del_vod\" style=\"margin:0\">"
                "<input type=\"hidden\" name=\"url\" value=\"%s\">"
                "<button class=\"del\" type=\"submit\">\u5220\u9664</button></form>", eu);
        sb_printf(&b, "</div>");
    }
    sb_printf(&b, "</div>");

    // 添加订阅
    sb_printf(&b,
        "<h2>\u6dfb\u52a0\u8ba2\u9605\uff08\u76f4\u64ad / \u9891\u9053 m3u \u5730\u5740\uff09</h2>"
        "<div class=\"card\"><form method=\"post\" action=\"/add_sub\">"
        "<div class=\"row\"><input type=\"text\" name=\"url\" placeholder=\"https://example.com/live.m3u\" required></div>"
        "<div class=\"row\" style=\"margin-top:10px\"><button type=\"submit\">\u6dfb\u52a0\u8ba2\u9605</button></div>"
        "</form></div>");

    // 订阅列表
    sb_printf(&b, "<h2>\u8ba2\u9605\u5730\u5740\uff08\u5171 %d \u4e2a\uff09</h2><div class=\"card\">", g_sub_n);
    if (g_sub_n <= 0) sb_printf(&b, "<div class=\"empty\">\u6682\u65e0\u8ba2\u9605\u5730\u5740</div>");
    for (int i = 0; i < g_sub_n; i++) {
        char eu[LANWEB_URL_LEN * 8];
        html_esc(g_sub_url[i], eu, sizeof(eu));
        sb_printf(&b,
            "<div class=\"item\"><div class=\"info\"><div class=\"u\" style=\"font-size:13px;color:#efeae2\">%s</div></div>"
            "<form method=\"post\" action=\"/del_sub\" style=\"margin:0\">"
            "<input type=\"hidden\" name=\"url\" value=\"%s\">"
            "<button class=\"del\" type=\"submit\">\u5220\u9664</button></form></div>", eu, eu);
    }
    sb_printf(&b, "</div>");
    pthread_mutex_unlock(&g_mtx);

    sb_printf(&b,
        "<div class=\"note\">\u8bf4\u660e\uff1a\u70b9\u64ad\u6e90\u586b\u82f9\u679cCMS\u63a5\u53e3\u5730\u5740\uff08http/https \u5f00\u5934\uff0c\u7559\u7a7a\u540d\u79f0\u65f6\u81ea\u52a8\u53d6\u57df\u540d\uff09\uff1b"
        "\u8ba2\u9605\u4e3a m3u/m3u8 \u9891\u9053\u5217\u8868\u5730\u5740\u3002\u5220\u9664\u53ea\u5f71\u54cd\u81ea\u5b9a\u4e49\u9879\uff0c\u5185\u7f6e\u6e90\u4e0d\u53ef\u5220\u9664\uff1b"
        "\u6539\u52a8\u4f1a\u5199\u5165 Switch SD \u5361\u5e76\u7acb\u5373\u751f\u6548\uff0c\u5237\u65b0\u672c\u9875\u5373\u53ef\u770b\u5230\u6700\u65b0\u5217\u8868\u3002</div>"
        "</div></body></html>");

    *out_len = b.len;
    return b.p;
}

// ---------------- HTTP 处理 ----------------
static long get_content_length(const char* req, const char* hend)
{
    const char* p = req;
    while (p < hend) {
        const char* nl = strstr(p, "\r\n");
        if (!nl) break;
        if ((size_t)(nl - p) > 15 && !strncasecmp(p, "Content-Length:", 15))
            return atol(p + 15);
        p = nl + 2;
    }
    return 0;
}

static void send_redirect(int fd)
{
    static const char* r =
        "HTTP/1.1 303 See Other\r\nLocation: /\r\nCache-Control: no-store\r\n"
        "Content-Length: 0\r\nConnection: close\r\n\r\n";
    send_all(fd, r, strlen(r));
}

static void send_text(int fd, int code, const char* body)
{
    char h[192];
    size_t bl = strlen(body);
    int hn = snprintf(h, sizeof(h),
        "HTTP/1.1 %d %s\r\nContent-Type: text/plain; charset=utf-8\r\nContent-Length: %zu\r\nConnection: close\r\n\r\n",
        code, code == 200 ? "OK" : "Not Found", bl);
    send_all(fd, h, (size_t)hn);
    send_all(fd, body, bl);
}

static void handle_client(int cfd)
{
    struct timeval rtv = { 8, 0 };
    setsockopt(cfd, SOL_SOCKET, SO_RCVTIMEO, &rtv, sizeof(rtv));
    char req[12288];
    int rl = 0;
    char* hend = NULL;
    while (rl < (int)sizeof(req) - 1) {
        ssize_t n = recv(cfd, req + rl, sizeof(req) - 1 - (size_t)rl, 0);
        if (n <= 0) break;
        rl += (int)n;
        req[rl] = 0;
        char* hp = strstr(req, "\r\n\r\n");
        if (hp) {
            hend = hp;
            long cl = get_content_length(req, hend);
            if (cl < 0) cl = 0;
            long have = (long)(rl - (int)(hend + 4 - req));
            long cap = (long)sizeof(req) - 1 - (long)(hend + 4 - req);
            if (cl > cap) cl = cap;              // 超长 body 截断(仍安全)
            if (have >= cl) break;
        }
    }
    req[rl] = 0;
    if (!hend) { close(cfd); return; }
    const char* body = hend + 4;

    char method[8] = "", path[64] = "";
    {
        const char* sp1 = strchr(req, ' ');
        const char* sp2 = sp1 ? strchr(sp1 + 1, ' ') : NULL;
        if (sp1 && sp2) {
            size_t ml = (size_t)(sp1 - req); if (ml >= sizeof(method)) ml = sizeof(method) - 1;
            memcpy(method, req, ml); method[ml] = 0;
            size_t pl = (size_t)(sp2 - (sp1 + 1)); if (pl >= sizeof(path)) pl = sizeof(path) - 1;
            memcpy(path, sp1 + 1, pl); path[pl] = 0;
            char* q = strchr(path, '?'); if (q) *q = 0;
        }
    }
    mlog("lanweb: %s %s", method, path);

    if (!strcmp(method, "GET") && (!strcmp(path, "/") || !strcmp(path, "/index.html"))) {
        size_t plen = 0;
        char* page = build_page(&plen);
        if (!page) { send_text(cfd, 404, "out of memory"); close(cfd); return; }
        char h[256];
        int hn = snprintf(h, sizeof(h),
            "HTTP/1.1 200 OK\r\nContent-Type: text/html; charset=utf-8\r\n"
            "Cache-Control: no-store\r\nContent-Length: %zu\r\nConnection: close\r\n\r\n", plen);
        send_all(cfd, h, (size_t)hn);
        send_all(cfd, page, plen);
        free(page);
    } else if (!strcmp(method, "POST") && !strcmp(path, "/add_vod")) {
        char name[LANWEB_NAME_LEN] = "", url[LANWEB_URL_LEN] = "";
        form_get(body, "name", name, sizeof(name));
        if (form_get(body, "url", url, sizeof(url)) && url[0]) {
            norm_url(url);
            if (!name[0]) {
                const char* hs = strstr(url, "://");
                hs = hs ? hs + 3 : url;
                size_t k = 0;
                while (hs[k] && hs[k] != '/' && k + 1 < sizeof(name)) { name[k] = hs[k]; k++; }
                name[k] = 0;
            }
            if (strlen(url) < LANWEB_URL_LEN) enqueue_op(0, name, url);
        }
        send_redirect(cfd);
    } else if (!strcmp(method, "POST") && !strcmp(path, "/del_vod")) {
        char url[LANWEB_URL_LEN] = "";
        if (form_get(body, "url", url, sizeof(url)) && url[0]) enqueue_op(1, "", url);
        send_redirect(cfd);
    } else if (!strcmp(method, "POST") && !strcmp(path, "/add_sub")) {
        char url[LANWEB_URL_LEN] = "";
        if (form_get(body, "url", url, sizeof(url)) && url[0]) {
            norm_url(url);
            if (strlen(url) < LANWEB_URL_LEN) enqueue_op(2, "", url);
        }
        send_redirect(cfd);
    } else if (!strcmp(method, "POST") && !strcmp(path, "/del_sub")) {
        char url[LANWEB_URL_LEN] = "";
        if (form_get(body, "url", url, sizeof(url)) && url[0]) enqueue_op(3, "", url);
        send_redirect(cfd);
    } else {
        send_text(cfd, 404, "not found");
    }
    close(cfd);
}

static void* conn_thread(void* arg)
{
    int cfd = (int)(intptr_t)arg;
    handle_client(cfd);
    return NULL;
}

static void* accept_thread(void* arg)
{
    (void)arg;
    mlog("lanweb accept_thread started port=%d", g_port);
    while (g_run) {
        struct sockaddr_in cli; socklen_t cl = sizeof(cli);
        int c = accept(g_lfd, (struct sockaddr*)&cli, &cl);
        if (c < 0) { if (!g_run) break; usleep(50000); continue; }
        char ip[32] = "?";
        inet_ntop(AF_INET, &cli.sin_addr, ip, sizeof(ip));
        mlog("lanweb conn fd=%d from %s:%d", c, ip, ntohs(cli.sin_port));
        pthread_attr_t at; pthread_attr_init(&at);
        pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED);
        pthread_attr_setstacksize(&at, 256 * 1024);
        pthread_t t;
        if (pthread_create(&t, &at, conn_thread, (void*)(intptr_t)c) != 0) {
            close(c);
            mlog("lanweb: pthread_create FAIL");
        }
        pthread_attr_destroy(&at);
    }
    mlog("lanweb accept_thread exiting");
    return NULL;
}

int lanweb_start(int port)
{
    if (g_run) return 0;
    g_lfd = socket(AF_INET, SOCK_STREAM, 0);
    if (g_lfd < 0) return -1;
    int yes = 1;
    setsockopt(g_lfd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
    struct sockaddr_in a; memset(&a, 0, sizeof(a));
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_ANY);
    a.sin_port = htons((uint16_t)port);
    if (bind(g_lfd, (struct sockaddr*)&a, sizeof(a)) < 0) { close(g_lfd); g_lfd = -1; return -2; }
    if (listen(g_lfd, 8) < 0) { close(g_lfd); g_lfd = -1; return -3; }
    g_port = port;
    g_run = 1;
    if (pthread_create(&g_thr, NULL, accept_thread, NULL) != 0) {
        g_run = 0; close(g_lfd); g_lfd = -1; g_port = 0; return -4;
    }
    mlog("lanweb started on port %d", port);
    return 0;
}

void lanweb_stop(void)
{
    if (!g_run) return;
    g_run = 0;
    if (g_lfd >= 0) { shutdown(g_lfd, SHUT_RDWR); close(g_lfd); g_lfd = -1; }
    pthread_join(g_thr, NULL);
    g_port = 0;
    mlog("lanweb stopped");
}
