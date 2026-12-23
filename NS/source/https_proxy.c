// MuMu TV - 本地 HTTPS 播放代理实现
#include "https_proxy.h"
#include "log.h"
#include <switch.h>
#include <curl/curl.h>
#include <mbedtls/aes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <pthread.h>
#include <sys/socket.h>
#include <sys/select.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <arpa/inet.h>
#include <errno.h>

static int       g_port = 0;
static int       g_lfd = -1;
static int       g_run = 0;
static pthread_t g_thr;
// 代理主机地址 (libnx 的 127.0.0.1 环回在 worker 线程上不可靠, 优先用 LAN IP)
static char      g_host[64] = "127.0.0.1";

static void detect_host_ip(void)
{
    // 使用 UDP 连接一个不可能到的地址来确认默认路由 -> getsockname 拿到本机 LAN IP
    // 不发包, 仅获取路由选定的本机 IP
    int s = socket(AF_INET, SOCK_DGRAM, 0);
    if (s < 0) return;
    struct sockaddr_in r; memset(&r, 0, sizeof(r));
    r.sin_family = AF_INET;
    r.sin_port = htons(53);
    inet_pton(AF_INET, "8.8.8.8", &r.sin_addr);
    if (connect(s, (struct sockaddr*)&r, sizeof(r)) == 0) {
        struct sockaddr_in l; socklen_t ll = sizeof(l);
        if (getsockname(s, (struct sockaddr*)&l, &ll) == 0 && l.sin_addr.s_addr != 0) {
            inet_ntop(AF_INET, &l.sin_addr, g_host, sizeof(g_host));
        }
    }
    close(s);
}

// ---- 本地播放列表缓存 (proxy_prepare_playlist 预拉取后存这里, ffmpeg 直接取) ----
static char*  g_cache_pl = NULL;
static size_t g_cache_pl_len = 0;
static pthread_mutex_t g_cache_mtx = PTHREAD_MUTEX_INITIALIZER;

// ---- AES-128 分片解密状态 ----
// devkitPro switch-ffmpeg 编译时未含 crypto 协议, HLS 的 AES-128 加密分片
// 无法由 ffmpeg 自身解密(会报 Invalid data)。这里在代理层拉 key 并解密分片。
static int           g_dec_on = 0;
static unsigned char g_dec_key[16];
static unsigned char g_dec_iv[16];

// ---- 分片并行预取器 ----
// 实测源站单连接只有 ~150KB/s(播放需 ~350KB/s), 但 2 路并行合计可达 ~330KB/s。
// proxy_prepare_playlist 时记录分片顺序表; 预取线程跟随"当前播放段"往后并行下载+解密
// 2 个分片缓存在内存; handle_conn 命中直接秒回, 否则回落到原同步下载路径。
#define PF_MAX_SEGS 1500
#define PF_SLOTS    3
#define PF_AHEAD    6
#define PF_URL_LEN  384
static char  g_seg_url[PF_MAX_SEGS][PF_URL_LEN];
static int   g_seg_n = 0;
static int   g_seg_cur = 0;
static char  g_pf_referer[PF_URL_LEN] = "";
// 槽 = 流式共享槽的 C 版: 下载中即可被流式读取(渐进 len + readers),
// 完成后留作 warm 缓存(按距离淘汰); done 前往外只给到 len-16(末块可能含 PKCS#7 padding)
typedef struct {
    int    idx;                       // 段序号; <0 = 空槽
    char*  data;
    size_t len, cap;
    int    done;                      // 1 = 下载已结束
    int    ok;                        // done 时是否成功
    int    started;                   // 1 = 预取线程已认领开始下载
    int    readers;                   // 正在流式读的消费者数(有读者不淘汰)
    int    enc;                       // 1 = AES-128-CBC 流式解密
    mbedtls_aes_context aes;
    unsigned char iv[16];
    unsigned char carry[16];          // 不足 16B 的密文残余
    int    carry_n;
} PfSlot;
static PfSlot g_pf[PF_SLOTS] = { {.idx = -1}, {.idx = -1}, {.idx = -1} };
static pthread_mutex_t g_pf_mtx = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t  g_pf_cv  = PTHREAD_COND_INITIALIZER;
static pthread_t g_pf_th;
static volatile int g_pf_run = 0;
static int g_pf_started = 0;
// 累计下载字节(供加载屏算实时网速: body_cb + pf_body_cb 都计)
static volatile unsigned long long g_dl_total = 0;
unsigned long long proxy_dl_bytes(void) { return g_dl_total; }
static int  pf_try_serve(int cfd, const char* real);      // 实现见文件末尾
static void pf_load_segs(const char* buf, size_t len, const char* base);
static void pf_free_slot_locked(int s);
static void* pf_thread(void* arg);

// ---- curl 句柄池: 连接 keep-alive 复用 ----
// 之前每个代理连接都 easy_init/cleanup -> 每个分片都重新 DNS+TCP+TLS 握手, 播放极慢
#define PX_HANDLES 4
static CURL* g_pool[PX_HANDLES];
static int   g_pool_busy[PX_HANDLES];
static pthread_mutex_t g_pool_mtx = PTHREAD_MUTEX_INITIALIZER;

static int pool_acquire(void)
{
    pthread_mutex_lock(&g_pool_mtx);
    for (int i = 0; i < PX_HANDLES; i++)
        if (!g_pool_busy[i]) { g_pool_busy[i] = 1; pthread_mutex_unlock(&g_pool_mtx); return i; }
    pthread_mutex_unlock(&g_pool_mtx);
    return -1;
}
static void pool_release(int i)
{
    if (i < 0) return;
    pthread_mutex_lock(&g_pool_mtx); g_pool_busy[i] = 0; pthread_mutex_unlock(&g_pool_mtx);
}

// ---------------- 小工具 ----------------
static int hexv(int c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static int url_decode(const char* s, char* out, size_t cap)
{
    size_t o = 0;
    for (; *s; s++) {
        char c = *s;
        if (c == '+') c = ' ';
        else if (c == '%' && s[1] && s[2]) {
            int hi = hexv(s[1]), lo = hexv(s[2]);
            if (hi >= 0 && lo >= 0) { c = (char)((hi << 4) | lo); s += 2; }
        }
        if (o + 1 >= cap) break;
        out[o++] = c;
    }
    out[o] = 0;
    return (int)o;
}

static int url_encode(const char* s, char* out, size_t cap)
{
    static const char* H = "0123456789ABCDEF";
    size_t o = 0;
    for (const unsigned char* p = (const unsigned char*)s; *p; p++) {
        unsigned char c = *p;
        int safe = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                   (c >= '0' && c <= '9') || c == '-' || c == '.' || c == '_' || c == '~';
        if (safe) { if (o + 1 >= cap) break; out[o++] = (char)c; }
        else { if (o + 3 >= cap) break; out[o++] = '%'; out[o++] = H[c >> 4]; out[o++] = H[c & 15]; }
    }
    out[o] = 0;
    return (int)o;
}

static int ci_ends_m3u(const char* url)
{
    // 含 .m3u8 / .m3u 即当播放列表处理(忽略大小写)
    char low[1024]; size_t i = 0;
    for (; url[i] && i < sizeof(low) - 1; i++) {
        char c = url[i];
        low[i] = (c >= 'A' && c <= 'Z') ? (char)(c + 32) : c;
    }
    low[i] = 0;
    return strstr(low, ".m3u8") || strstr(low, ".m3u");
}

// 把 ref 相对 base 解析成绝对 URL
static void url_resolve(const char* base, const char* ref, char* out, size_t cap)
{
    if (!ref || !*ref) { snprintf(out, cap, "%s", base); return; }
    if (!strncasecmp(ref, "http://", 7) || !strncasecmp(ref, "https://", 8)) {
        snprintf(out, cap, "%s", ref); return;
    }
    // 拆 base 的 scheme://authority
    char scheme[16] = "http"; char auth[512] = "";
    const char* sep = strstr(base, "://");
    if (sep) {
        size_t sl = (size_t)(sep - base); if (sl >= sizeof(scheme)) sl = sizeof(scheme) - 1;
        memcpy(scheme, base, sl); scheme[sl] = 0;
        const char* a = sep + 3; const char* slash = strchr(a, '/');
        size_t al = slash ? (size_t)(slash - a) : strlen(a);
        if (al >= sizeof(auth)) al = sizeof(auth) - 1;
        memcpy(auth, a, al); auth[al] = 0;
    }
    if (ref[0] == '/' && ref[1] == '/') {                 // //host/path
        snprintf(out, cap, "%s:%s", scheme, ref); return;
    }
    if (ref[0] == '/') {                                    // /path
        snprintf(out, cap, "%s://%s%s", scheme, auth, ref); return;
    }
    // 相对路径: 取 base 目录部分
    char dir[1024]; const char* lastslash = strrchr(base, '/');
    if (lastslash) { size_t dl = (size_t)(lastslash - base + 1); if (dl >= sizeof(dir)) dl = sizeof(dir) - 1; memcpy(dir, base, dl); dir[dl] = 0; }
    else snprintf(dir, sizeof(dir), "%s://%s/", scheme, auth);
    snprintf(out, cap, "%s%s", dir, ref);
}

// 生成代理地址: http://HOST:PORT/<urlencode(abs)>
static void make_proxy_url(const char* abs, char* out, size_t cap)
{
    char enc[3072];
    url_encode(abs, enc, sizeof(enc));
    snprintf(out, cap, "http://%s:%d/%s", g_host, g_port, enc);
}

int proxy_rewrite(const char* url, char* out, size_t outcap)
{
    if (!url || strncasecmp(url, "https://", 8) != 0 || g_port <= 0) return 0;
    make_proxy_url(url, out, outcap);
    return 1;
}

static int send_all(int fd, const char* buf, size_t len)
{
    while (len) {
        ssize_t n = send(fd, buf, len, 0);
        if (n > 0) { buf += n; len -= (size_t)n; continue; }
        if (n < 0 && (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK)) continue;
        return -1;   // 对端关闭/出错
    }
    return 0;
}

// ---------------- curl 回调 ----------------
typedef struct {
    int   fd;
    int   playlist;
    int   decrypt;
    int   hdr_sent;
    long  code;
    long  clen;
    char  ctype[128];
    char  crange[128];
    char* pbuf; size_t plen, pcap;   // playlist / decrypt 缓冲
} Ctx;

static size_t hdr_cb(void* ptr, size_t sz, size_t n, void* up)
{
    Ctx* c = (Ctx*)up;
    size_t len = sz * n;
    char* line = (char*)ptr;
    if (len >= 5 && !strncmp(line, "HTTP/", 5)) {
        int code = 0; sscanf(line, "HTTP/%*d.%*d %d", &code); if (code) c->code = code;
    } else if (len > 13 && !strncasecmp(line, "Content-Type:", 13)) {
        const char* v = line + 13; while (*v == ' ') v++;
        size_t k = 0; while (*v && *v != '\r' && *v != '\n' && k < sizeof(c->ctype) - 1) c->ctype[k++] = *v++;
        c->ctype[k] = 0;
    } else if (len > 15 && !strncasecmp(line, "Content-Length:", 15)) {
        c->clen = strtol(line + 15, NULL, 10);
    } else if (len > 14 && !strncasecmp(line, "Content-Range:", 14)) {
        const char* v = line + 14; while (*v == ' ') v++;
        size_t k = 0; while (*v && *v != '\r' && *v != '\n' && k < sizeof(c->crange) - 1) c->crange[k++] = *v++;
        c->crange[k] = 0;
    }
    return len;
}

static void send_stream_headers(Ctx* c)
{
    char h[512];
    long code = c->code ? c->code : 200;
    int n = snprintf(h, sizeof(h), "HTTP/1.1 %ld %s\r\n", code, code == 206 ? "Partial Content" : "OK");
    if (c->ctype[0]) n += snprintf(h + n, sizeof(h) - n, "Content-Type: %s\r\n", c->ctype);
    if (c->crange[0]) n += snprintf(h + n, sizeof(h) - n, "Content-Range: %s\r\n", c->crange);
    else if (c->clen > 0) n += snprintf(h + n, sizeof(h) - n, "Content-Length: %ld\r\n", c->clen);
    n += snprintf(h + n, sizeof(h) - n, "Connection: close\r\n\r\n");
    send_all(c->fd, h, (size_t)n);
    c->hdr_sent = 1;
}

static size_t body_cb(void* ptr, size_t sz, size_t n, void* up)
{
    Ctx* c = (Ctx*)up;
    size_t len = sz * n;
    g_dl_total += len;
    if (c->playlist || c->decrypt) {
        if (c->plen + len + 1 > c->pcap) {
            size_t nc = c->pcap ? c->pcap * 2 : 8192;
            while (nc < c->plen + len + 1) nc *= 2;
            char* nb = (char*)realloc(c->pbuf, nc);
            if (!nb) return 0;
            c->pbuf = nb; c->pcap = nc;
        }
        memcpy(c->pbuf + c->plen, ptr, len);
        c->plen += len; c->pbuf[c->plen] = 0;
        return len;
    }
    if (!c->hdr_sent) send_stream_headers(c);
    if (send_all(c->fd, (const char*)ptr, len) < 0) return 0;   // 客户端断开 -> 中止 curl
    return len;
}

// ---------------- m3u8 改写 ----------------
// 把行内 URI="..." 的值改写成代理地址
static void rewrite_attr_uri(char* line, const char* base, char* out, size_t outcap)
{
    size_t o = 0;
    char* p = line;
    char tmp[4096];
    while (*p) {
        if (!strncasecmp(p, "URI=\"", 5)) {
            out[o] = 0;
            char* q = p + 5; char* e = strchr(q, '"');
            if (e) {
                size_t vl = (size_t)(e - q); if (vl >= sizeof(tmp)) vl = sizeof(tmp) - 1;
                memcpy(tmp, q, vl); tmp[vl] = 0;
                char abs[2048]; url_resolve(base, tmp, abs, sizeof(abs));
                char pu[3072]; make_proxy_url(abs, pu, sizeof(pu));
                o += (size_t)snprintf(out + o, outcap - o, "URI=\"%s\"", pu);
                p = e;   // 指向闭合引号, 循环里再自增
            }
        } else {
            if (o + 1 >= outcap) break;
            out[o++] = *p;
        }
        p++;
    }
    out[o] = 0;
}

static char* rewrite_playlist(const char* buf, size_t len, const char* base, size_t* outlen)
{
    // 逐行处理, 输出新缓冲
    size_t cap = len * 4 + 1024;
    char* res = (char*)malloc(cap);
    if (!res) { *outlen = 0; return NULL; }
    res[0] = 0;
    size_t ro = 0;
    const char* line = buf;
    while (line < buf + len) {
        const char* nl = memchr(line, '\n', (size_t)(buf + len - line));
        size_t ll = nl ? (size_t)(nl - line) : (size_t)(buf + len - line);
        // 去掉尾部 \r
        char raw[4096];
        if (ll >= sizeof(raw)) ll = sizeof(raw) - 1;
        memcpy(raw, line, ll); raw[ll] = 0;
        char* cr = strchr(raw, '\r'); if (cr) *cr = 0;

        char outl[4096];
        if (raw[0] == 0) {
            outl[0] = 0;
        } else if (raw[0] == '#') {
            if (strstr(raw, "URI=\"")) rewrite_attr_uri(raw, base, outl, sizeof(outl));
            else snprintf(outl, sizeof(outl), "%s", raw);
        } else {
            char abs[2048]; url_resolve(base, raw, abs, sizeof(abs));
            make_proxy_url(abs, outl, sizeof(outl));
        }
        ro += (size_t)snprintf(res + ro, cap - ro, "%s\n", outl);
        if (ro + 1 >= cap) break;
        if (!nl) break;
        line = nl + 1;
    }
    *outlen = ro;
    return res;
}

// ---------------- 连接处理 ----------------
static size_t aes128_cbc_decrypt(unsigned char* buf, size_t len);   // 定义在文件后部

static void handle_conn(int cfd)
{
    // 设置接收超时 10s
    struct timeval rtv = {10, 0};
    setsockopt(cfd, SOL_SOCKET, SO_RCVTIMEO, &rtv, sizeof(rtv));
    char req[8192]; int rl = 0;
    // 大块读取(避免 libnx 逐字节 recv 的 IPC 开销: 每次 ~150ms)
    while (rl < (int)sizeof(req) - 1) {
        ssize_t n = recv(cfd, req + rl, sizeof(req) - 1 - rl, 0);
        if (n <= 0) break;
        rl += (int)n;
        // 检查是否收到完整 HTTP 头 (\r\n\r\n)
        req[rl] = 0;
        if (rl >= 4 && strstr(req, "\r\n\r\n")) break;
    }
    req[rl] = 0;
    if (rl < 4) { close(cfd); return; }

    {   // 最早期日志: 任何连进来的请求行都先记(定位分片请求到底有没有到代理)
        char first[200] = {0}; size_t cp = (size_t)rl < 180 ? (size_t)rl : 180;
        memcpy(first, req, cp); first[cp] = 0;
        mlog("proxy conn: %s", first);
    }

    // 解析请求行 -> path
    char* sp1 = strchr(req, ' '); if (!sp1) { close(cfd); return; } sp1++;
    char* sp2 = strchr(sp1, ' '); if (sp2) *sp2 = 0;
    const char* path = (sp1[0] == '/') ? sp1 + 1 : sp1;

    // 特殊路径: LOCAL/playlist 直接返回内存缓存的 m3u8 (预拉取已改写)
    if (!strncmp(path, "LOCAL/playlist", 14)) {
        pthread_mutex_lock(&g_cache_mtx);
        size_t clen = g_cache_pl_len;
        char* cbuf = (clen > 0 && g_cache_pl) ? (char*)malloc(clen + 1) : NULL;
        if (cbuf) memcpy(cbuf, g_cache_pl, clen + 1);
        pthread_mutex_unlock(&g_cache_mtx);
        if (!cbuf) {
            const char* e = "HTTP/1.1 503 No Cache\r\nConnection: close\r\n\r\n";
            send_all(cfd, e, strlen(e));
            close(cfd);
            return;
        }
        char h[256];
        int hn = snprintf(h, sizeof(h),
            "HTTP/1.1 200 OK\r\nContent-Type: application/vnd.apple.mpegurl\r\nContent-Length: %zu\r\nConnection: close\r\n\r\n", clen);
        send_all(cfd, h, (size_t)hn);
        send_all(cfd, cbuf, clen);
        free(cbuf);
        close(cfd);
        mlog("proxy LOCAL/playlist served: %zuB", clen);
        return;
    }

    char real[4096]; url_decode(path, real, sizeof(real));
    if (!real[0]) { mlog("proxy: empty url after decode"); close(cfd); return; }

    // Range 头(原样透传给 curl)
    char range[96] = "";
    char referer[512] = "";
    {
        char* rh = NULL;
        for (char* q = req; (q = strchr(q, '\n')); q++) {
            q++;
            if (!strncasecmp(q, "Range:", 6)) { rh = q + 6; break; }
        }
        if (rh) {
            while (*rh == ' ') rh++;
            size_t k = 0; while (*rh && *rh != '\r' && *rh != '\n' && k < sizeof(range) - 1) range[k++] = *rh++;
            range[k] = 0;
        }
        // 提取客户端传来的 Referer(ffmpeg 通过 headers 选项传)
        for (char* q = req; (q = strchr(q, '\n')); q++) {
            q++;
            if (!strncasecmp(q, "Referer:", 8)) {
                char* rv = q + 8;
                while (*rv == ' ') rv++;
                size_t k = 0; while (*rv && *rv != '\r' && *rv != '\n' && k < sizeof(referer) - 1) referer[k++] = *rv++;
                referer[k] = 0;
                break;
            }
        }
    }
    // 若客户端未提供 Referer, 从目标 URL 本身推导 origin 作为默认 Referer
    // (referer = source.api origin)
    if (!referer[0]) {
        const char* sep = strstr(real, "://");
        if (sep) {
            const char* host_start = sep + 3;
            const char* slash = strchr(host_start, '/');
            size_t hl = slash ? (size_t)(slash - real) : strlen(real);
            if (hl >= sizeof(referer)) hl = sizeof(referer) - 2;
            memcpy(referer, real, hl);
            referer[hl] = '/';
            referer[hl + 1] = 0;
        }
    }

    Ctx c; memset(&c, 0, sizeof(c));
    c.fd = cfd;
    c.playlist = ci_ends_m3u(real);
    c.decrypt = (g_dec_on && !c.playlist) ? 1 : 0;

    // ---- 预取缓存: 分片请求命中则秒回 ----
    if (!c.playlist && pf_try_serve(cfd, real)) return;

    // 从池里拿一个持久句柄(reset 保留连接缓存, 下一个请求可复用同一 TCP+TLS 连接)
    int pi = pool_acquire();
    CURL* curl = NULL;
    if (pi >= 0) {
        if (!g_pool[pi]) g_pool[pi] = curl_easy_init();
        curl = g_pool[pi];
        if (curl) curl_easy_reset(curl);
    }
    if (!curl) { curl = curl_easy_init(); pi = -1; }
    if (!curl) { const char* e = "HTTP/1.1 502 Bad Gateway\r\nConnection: close\r\n\r\n"; send_all(cfd, e, strlen(e)); close(cfd); return; }

    mlog("proxy GET pl=%d dec=%d range=%s ref=%s url=%s", c.playlist, c.decrypt, range[0] ? range : "-", referer[0] ? referer : "-", real);

    curl_easy_setopt(curl, CURLOPT_URL, real);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, body_cb);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &c);
    curl_easy_setopt(curl, CURLOPT_HEADERFUNCTION, hdr_cb);
    curl_easy_setopt(curl, CURLOPT_HEADERDATA, &c);
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(curl, CURLOPT_MAXREDIRS, 5L);
    curl_easy_setopt(curl, CURLOPT_USERAGENT,
        "Mozilla/5.0 (iPhone; CPU iPhone OS 17_5 like Mac OS X) AppleWebKit/605.1.15 (KHTML, like Gecko) Version/17.5 Mobile/15E148 Safari/604.1");
    if (referer[0])
        curl_easy_setopt(curl, CURLOPT_REFERER, referer);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 10L);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 50L);
    curl_easy_setopt(curl, CURLOPT_BUFFERSIZE, 256 * 1024L);
    // 低于 4KB/s 持续 15s 判定为卡死
    curl_easy_setopt(curl, CURLOPT_LOW_SPEED_LIMIT, 4096L);
    curl_easy_setopt(curl, CURLOPT_LOW_SPEED_TIME, 15L);
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 0L);
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYHOST, 0L);
    curl_easy_setopt(curl, CURLOPT_DNS_CACHE_TIMEOUT, 300L);
    curl_easy_setopt(curl, CURLOPT_TCP_KEEPALIVE, 1L);
    if (range[0] && !c.decrypt) {   // 解密模式需要整段密文, 不用 RANGE
        const char* bv = strstr(range, "bytes=");
        if (bv) curl_easy_setopt(curl, CURLOPT_RANGE, bv + 6);
    }

    CURLcode rc = curl_easy_perform(curl);
    double dl = 0, tt = 0, dns_t = 0, conn_t = 0, tls_t = 0;
    long nconn = -1;
    curl_easy_getinfo(curl, CURLINFO_SIZE_DOWNLOAD, &dl);
    curl_easy_getinfo(curl, CURLINFO_TOTAL_TIME, &tt);
    curl_easy_getinfo(curl, CURLINFO_NUM_CONNECTS, &nconn);
    curl_easy_getinfo(curl, CURLINFO_NAMELOOKUP_TIME, &dns_t);
    curl_easy_getinfo(curl, CURLINFO_CONNECT_TIME, &conn_t);
    curl_easy_getinfo(curl, CURLINFO_APPCONNECT_TIME, &tls_t);
    if (pi >= 0) pool_release(pi); else curl_easy_cleanup(curl);
    mlog("proxy done rc=%d code=%ld dl=%ldB t=%ldms bytes=%zu newconn=%ld dns=%ldms conn=%ldms tls=%ldms",
         (int)rc, c.code, (long)dl, (long)(tt * 1000.0), c.plen, nconn,
         (long)(dns_t * 1000.0), (long)(conn_t * 1000.0), (long)(tls_t * 1000.0));

    if (c.playlist) {
        size_t rl2 = 0;
        char* rewritten = (c.pbuf && rc == CURLE_OK) ? rewrite_playlist(c.pbuf, c.plen, real, &rl2) : NULL;
        char h[256];
        if (rewritten) {
            mlog("proxy playlist head: %.220s", rewritten);
            int hn = snprintf(h, sizeof(h), "HTTP/1.1 200 OK\r\nContent-Type: application/vnd.apple.mpegurl\r\nContent-Length: %zu\r\nConnection: close\r\n\r\n", rl2);
            send_all(cfd, h, (size_t)hn);
            send_all(cfd, rewritten, rl2);
            free(rewritten);
        } else {
            const char* e = "HTTP/1.1 502 Bad Gateway\r\nConnection: close\r\n\r\n";
            send_all(cfd, e, strlen(e));
        }
        if (c.pbuf) free(c.pbuf);
    } else if (c.decrypt) {
        // AES-128 加密分片: 对完整密文解密后回给 ffmpeg
        size_t dlen = 0;
        if (rc == CURLE_OK && c.pbuf && c.plen >= 16)
            dlen = aes128_cbc_decrypt((unsigned char*)c.pbuf, c.plen);
        if (dlen > 0) {
            char h[256];
            int hn = snprintf(h, sizeof(h),
                "HTTP/1.1 200 OK\r\nContent-Type: %s\r\nContent-Length: %zu\r\nConnection: close\r\n\r\n",
                c.ctype[0] ? c.ctype : "video/mp2t", dlen);
            send_all(cfd, h, (size_t)hn);
            send_all(cfd, c.pbuf, dlen);
            mlog("proxy: decrypted seg %zu -> %zu B", c.plen, dlen);
        } else {
            const char* e = "HTTP/1.1 502 Bad Gateway\r\nConnection: close\r\n\r\n";
            send_all(cfd, e, strlen(e));
        }
        if (c.pbuf) free(c.pbuf);
    } else {
        if (!c.hdr_sent) {   // 没收到 body(出错) -> 补发状态头
            long code = c.code ? c.code : 502;
            char h[128]; int hn = snprintf(h, sizeof(h), "HTTP/1.1 %ld Err\r\nContent-Length: 0\r\nConnection: close\r\n\r\n", code);
            send_all(cfd, h, (size_t)hn);
        }
    }
    close(cfd);
}

static void* conn_thread(void* arg)
{
    int cfd = (int)(intptr_t)arg;
    handle_conn(cfd);
    return NULL;
}

static void* accept_thread(void* arg)
{
    (void)arg;
    mlog("proxy accept_thread started");
    while (g_run) {
        struct sockaddr_in cli; socklen_t cl = sizeof(cli);
        int c = accept(g_lfd, (struct sockaddr*)&cli, &cl);
        if (c < 0) { if (!g_run) break; usleep(50000); continue; }
        char ip[32] = "?"; inet_ntop(AF_INET, &cli.sin_addr, ip, sizeof(ip));
        mlog("proxy accepted conn fd=%d from %s:%d", c, ip, ntohs(cli.sin_port));
        pthread_attr_t at; pthread_attr_init(&at);
        pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED);
        pthread_attr_setstacksize(&at, 256 * 1024);
        pthread_t t;
        if (pthread_create(&t, &at, conn_thread, (void*)(intptr_t)c) != 0) { close(c); mlog("proxy: pthread_create FAIL"); }
        pthread_attr_destroy(&at);
    }
    mlog("proxy accept_thread exiting");
    return NULL;
}

const char* proxy_host(void) { return g_host; }
int proxy_port(void) { return g_port; }

int proxy_status(char* out, int cap)
{
    if (!out || cap <= 0) return 0;
    out[0] = 0;
    pthread_mutex_lock(&g_pf_mtx);
    int n = g_seg_n, cur = g_seg_cur;
    int ready = 0, down = 0;
    size_t bytes = 0;
    for (int s = 0; s < PF_SLOTS; s++) {
        if (g_pf[s].idx >= 0) {
            bytes += g_pf[s].len;
            if (g_pf[s].done) ready++; else down++;
        }
    }
    pthread_mutex_unlock(&g_pf_mtx);
    if (n <= 0) return 0;
    int shown = cur + 1;
    if (shown < 1) shown = 1;
    if (shown > n) shown = n;
    snprintf(out, (size_t)cap, "\u5206\u7247 %d/%d  \u00b7  \u7f13\u5b58 %d  \u00b7  \u5df2\u4e0b %uKB",
             shown, n, ready + down, (unsigned)(bytes / 1024));
    return 1;
}

int proxy_start(int port)
{
    g_lfd = socket(AF_INET, SOCK_STREAM, 0);
    if (g_lfd < 0) return -1;
    int yes = 1; setsockopt(g_lfd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));

    struct sockaddr_in a; memset(&a, 0, sizeof(a));
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_ANY);   // 绑定所有接口(环回 + LAN), 避免 libnx 环回卡住
    a.sin_port = htons(port);
    if (bind(g_lfd, (struct sockaddr*)&a, sizeof(a)) < 0) { close(g_lfd); g_lfd = -1; return -2; }
    if (listen(g_lfd, 16) < 0) { close(g_lfd); g_lfd = -1; return -3; }

    g_port = port;
    detect_host_ip();     // 优先使用 LAN IP 作为代理主机(避免环回卡死)
    g_run = 1;
    if (pthread_create(&g_thr, NULL, accept_thread, NULL) != 0) {
        g_run = 0; close(g_lfd); g_lfd = -1; g_port = 0; return -4;
    }
    // 启动分片预取线程
    if (!g_pf_started) {
        g_pf_run = 1;
        if (pthread_create(&g_pf_th, NULL, pf_thread, NULL) == 0) { g_pf_started = 1; mlog("proxy prefetch thread started"); }
        else g_pf_run = 0;
    }
    mlog("https proxy on %s:%d", g_host, port);
    return 0;
}

void proxy_stop(void)
{
    if (!g_run) return;
    g_run = 0;
    if (g_lfd >= 0) { shutdown(g_lfd, SHUT_RDWR); close(g_lfd); g_lfd = -1; }
    pthread_join(g_thr, NULL);
    g_port = 0;
    // 释放本地播放列表缓存
    pthread_mutex_lock(&g_cache_mtx);
    if (g_cache_pl) { free(g_cache_pl); g_cache_pl = NULL; g_cache_pl_len = 0; }
    pthread_mutex_unlock(&g_cache_mtx);
    // 停预取线程并清缓存槽
    if (g_pf_started) {
        pthread_mutex_lock(&g_pf_mtx);
        g_pf_run = 0;
        pthread_cond_broadcast(&g_pf_cv);
        pthread_mutex_unlock(&g_pf_mtx);
        pthread_join(g_pf_th, NULL);
        g_pf_started = 0;
        pthread_mutex_lock(&g_pf_mtx);
        for (int s = 0; s < PF_SLOTS; s++) pf_free_slot_locked(s);
        g_seg_n = 0;
        pthread_mutex_unlock(&g_pf_mtx);
    }
}

/* ================= 预拉取 m3u8 写本地 ================= */
// 用 curl 拉取 m3u8 内容, 改写分片/密钥地址走代理, 写入本地文件供 ffmpeg 直接读取。
// 这样 ffmpeg 不需要通过代理打开初始 playlist, 避免了超时问题。
typedef struct { char* buf; size_t len, cap; } FetchBuf;
static size_t fb_write(void* ptr, size_t sz, size_t n, void* ud)
{
    FetchBuf* fb = (FetchBuf*)ud;
    size_t add = sz * n;
    if (fb->len + add + 1 > fb->cap) {
        size_t nc = fb->cap ? fb->cap * 2 : 16384;
        while (nc < fb->len + add + 1) nc *= 2;
        char* nb = (char*)realloc(fb->buf, nc);
        if (!nb) return 0;
        fb->buf = nb; fb->cap = nc;
    }
    memcpy(fb->buf + fb->len, ptr, add);
    fb->len += add; fb->buf[fb->len] = 0;
    return add;
}

/* ================= AES-128 处理 (代理侧解密) ================= */
// 用 curl 拉取 16 字节 AES 密钥
static int fetch_key16(const char* url, const char* referer, unsigned char out[16])
{
    CURL* curl = curl_easy_init();
    if (!curl) return -1;
    FetchBuf fb = {NULL, 0, 0};
    curl_easy_setopt(curl, CURLOPT_URL, url);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, fb_write);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &fb);
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(curl, CURLOPT_MAXREDIRS, 5L);
    curl_easy_setopt(curl, CURLOPT_USERAGENT,
        "Mozilla/5.0 (iPhone; CPU iPhone OS 17_5 like Mac OS X) AppleWebKit/605.1.15 (KHTML, like Gecko) Version/17.5 Mobile/15E148 Safari/604.1");
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 10L);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 20L);
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 0L);
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYHOST, 0L);
    if (referer && referer[0]) curl_easy_setopt(curl, CURLOPT_REFERER, referer);
    CURLcode rc = curl_easy_perform(curl);
    curl_easy_cleanup(curl);
    int ok = (rc == CURLE_OK && fb.buf && fb.len >= 16);
    if (ok) memcpy(out, fb.buf, 16);
    mlog("proxy_prepare: key fetch rc=%d len=%zu url=%s", (int)rc, fb.len, url);
    free(fb.buf);
    return ok ? 0 : -1;
}

// 原地 AES-128-CBC 解密 + PKCS#7 去填充, 返回明文长度(0=失败)
static size_t aes128_cbc_decrypt(unsigned char* buf, size_t len)
{
    size_t blocks = len & ~(size_t)15;
    if (blocks < 16) return 0;
    mbedtls_aes_context aes;
    mbedtls_aes_init(&aes);
    if (mbedtls_aes_setkey_dec(&aes, g_dec_key, 128) != 0) { mbedtls_aes_free(&aes); return 0; }
    unsigned char iv[16];
    memcpy(iv, g_dec_iv, 16);
    int rc = mbedtls_aes_crypt_cbc(&aes, MBEDTLS_AES_DECRYPT, blocks, iv, buf, buf);
    mbedtls_aes_free(&aes);
    if (rc != 0) return 0;
    size_t dlen = blocks;
    unsigned char pad = buf[blocks - 1];
    if (pad >= 1 && pad <= 16 && (size_t)pad <= blocks) dlen = blocks - pad;
    return dlen;
}

/* ================= 本地播放列表缓存写入接口 ================= */
void proxy_cache_set(const char* data, size_t len)
{
    pthread_mutex_lock(&g_cache_mtx);
    if (g_cache_pl) free(g_cache_pl);
    g_cache_pl = (char*)malloc(len + 1);
    if (g_cache_pl) { memcpy(g_cache_pl, data, len); g_cache_pl[len] = 0; g_cache_pl_len = len; }
    else g_cache_pl_len = 0;
    pthread_mutex_unlock(&g_cache_mtx);
}

/* proxy_prepare_playlist: 拉取 m3u8 并缓存到内存, 提供本地代理 URL 给 ffmpeg */
int proxy_prepare_playlist(const char* url, const char* referer, char* local, size_t cap)
{
    if (!url || strncasecmp(url, "https://", 8) != 0) return -2;
    if (!ci_ends_m3u(url)) return -2;
    if (g_port <= 0) return -2;

    CURL* curl = curl_easy_init();
    if (!curl) return -1;
    FetchBuf fb = {NULL, 0, 0};
    curl_easy_setopt(curl, CURLOPT_URL, url);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, fb_write);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &fb);
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(curl, CURLOPT_MAXREDIRS, 5L);
    curl_easy_setopt(curl, CURLOPT_USERAGENT,
        "Mozilla/5.0 (iPhone; CPU iPhone OS 17_5 like Mac OS X) AppleWebKit/605.1.15 (KHTML, like Gecko) Version/17.5 Mobile/15E148 Safari/604.1");
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 15L);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 30L);
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 0L);
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYHOST, 0L);
    curl_easy_setopt(curl, CURLOPT_DNS_CACHE_TIMEOUT, 300L);
    if (referer && referer[0])
        curl_easy_setopt(curl, CURLOPT_REFERER, referer);

    CURLcode rc = curl_easy_perform(curl);
    long http_code = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &http_code);
    curl_easy_cleanup(curl);

    if (rc != CURLE_OK || http_code < 200 || http_code >= 300 || !fb.buf || fb.len == 0) {
        mlog("proxy_prepare: fetch FAIL rc=%d http=%ld len=%zu url=%s", (int)rc, http_code, fb.len, url);
        free(fb.buf);
        return -1;
    }
    mlog("proxy_prepare: fetched %zuB http=%ld url=%s", fb.len, http_code, url);

    // ---- AES-128: 解析 EXT-X-KEY, 拉 key + IV, 并剥掉 KEY 行(代理侧解密) ----
    g_dec_on = 0;
    {
        const char* scan = fb.buf;
        while (scan && (scan = strstr(scan, "#EXT-X-KEY:"))) {
            const char* eol = strchr(scan, '\n');
            size_t linelen = eol ? (size_t)(eol - scan) : strlen(scan);
            char kline[1024];
            size_t cl = linelen < sizeof(kline) - 1 ? linelen : sizeof(kline) - 1;
            memcpy(kline, scan, cl); kline[cl] = 0;
            const char* m = strstr(kline, "METHOD=");
            if (m && !strncmp(m + 7, "AES-128", 7)) {
                const char* u = strstr(kline, "URI=\"");
                if (u) {
                    u += 5;
                    const char* ue = strchr(u, '"');
                    if (ue) {
                        char uri[1024];
                        size_t ul = (size_t)(ue - u); if (ul >= sizeof(uri)) ul = sizeof(uri) - 1;
                        memcpy(uri, u, ul); uri[ul] = 0;
                        char kabs[2048];
                        url_resolve(url, uri, kabs, sizeof(kabs));
                        unsigned char kb[16];
                        if (fetch_key16(kabs, referer, kb) == 0) {
                            memcpy(g_dec_key, kb, 16);
                            memset(g_dec_iv, 0, 16);
                            const char* ivp = strstr(kline, "IV=0x");
                            if (ivp) {
                                ivp += 5;
                                for (int hi = 0; hi < 32 && ivp[hi]; hi++) {
                                    int hv = hexv(ivp[hi]); if (hv < 0) break;
                                    g_dec_iv[hi / 2] = (unsigned char)((g_dec_iv[hi / 2] << 4) | hv);
                                }
                            }
                            g_dec_on = 1;
                            mlog("proxy_prepare: AES-128 enabled iv=%02x%02x..%02x%02x",
                                 g_dec_iv[0], g_dec_iv[1], g_dec_iv[14], g_dec_iv[15]);
                        } else {
                            mlog("proxy_prepare: AES key fetch FAIL, leave playlist untouched");
                        }
                    }
                }
            }
            scan += 10;
        }
    }
    // 剥掉所有 #EXT-X-KEY 行(分片将由代理解密, ffmpeg 当明文处理)
    if (g_dec_on) {
        char* src = fb.buf;
        char* dst = fb.buf;
        char* end = fb.buf + fb.len;
        while (src < end) {
            char* eol = memchr(src, '\n', (size_t)(end - src));
            size_t ll = eol ? (size_t)(eol - src + 1) : (size_t)(end - src);
            if (strncmp(src, "#EXT-X-KEY:", 11) != 0) {
                memmove(dst, src, ll);
                dst += ll;
            }
            src += ll;
        }
        *dst = 0;
        fb.len = (size_t)(dst - fb.buf);
        mlog("proxy_prepare: stripped KEY lines, playlist now %zuB", fb.len);
    }

    // 记录分片顺序表, 供并行预取使用
    pf_load_segs(fb.buf, fb.len, url);

    size_t rl = 0;
    char* rewritten = rewrite_playlist(fb.buf, fb.len, url, &rl);
    free(fb.buf);
    if (!rewritten || rl == 0) { mlog("proxy_prepare: rewrite failed"); return -1; }

    proxy_cache_set(rewritten, rl);
    mlog("proxy_prepare: head=[%.200s]", rewritten);
    free(rewritten);

    snprintf(local, cap, "http://%s:%d/LOCAL/playlist.m3u8", g_host, g_port);
    mlog("proxy_prepare: cached %zuB -> %s", rl, local);
    return 0;
}

/* ================= 分片并行预取器实现 ================= */

static void pf_free_slot_locked(int s)
{
    PfSlot* sl = &g_pf[s];
    if (sl->data) { free(sl->data); sl->data = NULL; }
    sl->len = sl->cap = 0;
    sl->done = 0; sl->ok = 0; sl->started = 0; sl->readers = 0; sl->idx = -1;
    sl->enc = 0; sl->carry_n = 0;
}

// 初始化一个槽并指派段号(持锁); started=0 等预取线程认领
static void pf_init_slot_locked(int slot, int idx)
{
    PfSlot* sl = &g_pf[slot];
    sl->idx = idx; sl->data = NULL; sl->len = 0; sl->cap = 0;
    sl->done = 0; sl->ok = 0; sl->started = 0; sl->readers = 0; sl->carry_n = 0;
    sl->enc = g_dec_on ? 1 : 0;
    if (g_dec_on) {
        mbedtls_aes_init(&sl->aes);
        mbedtls_aes_setkey_dec(&sl->aes, g_dec_key, 128);
        memcpy(sl->iv, g_dec_iv, 16);
    }
}

// 淘汰一个已完成且无读者的槽(已播过的旧槽优先, 其次最远); 返回槽号或 -1
static int pf_evict_locked(void)
{
    int victim = -1;
    for (int s = 0; s < PF_SLOTS; s++) {
        if (!g_pf[s].done || g_pf[s].readers > 0) continue;
        if (g_pf[s].idx <= g_seg_cur && (victim < 0 || g_pf[s].idx < g_pf[victim].idx)) victim = s;
    }
    if (victim < 0) {
        int best = -1;
        for (int s = 0; s < PF_SLOTS; s++) {
            if (!g_pf[s].done || g_pf[s].readers > 0) continue;
            int d = g_pf[s].idx - g_seg_cur;
            if (d > best) { best = d; victim = s; }
        }
    }
    if (victim >= 0) pf_free_slot_locked(victim);
    return victim;
}

static void pf_clear_slots_locked(void)
{
    for (int s = 0; s < PF_SLOTS; s++) pf_free_slot_locked(s);
}

static int pf_find_seg_locked(const char* url)
{
    for (int i = 0; i < g_seg_n; i++)
        if (!strcmp(g_seg_url[i], url)) return i;
    return -1;
}

// 从准备好的 m3u8 文本提取分片顺序表(忽略 # 行/子播放表)
static void pf_load_segs(const char* buf, size_t len, const char* base)
{
    pthread_mutex_lock(&g_pf_mtx);
    pf_clear_slots_locked();
    g_seg_n = 0; g_seg_cur = -1;   // -1: 首片预热 -> 从 seg0、seg1 并行下
    g_pf_referer[0] = 0;
    const char* sep = strstr(base, "://");
    if (sep) {
        const char* hs = sep + 3;
        const char* slash = strchr(hs, '/');
        size_t hl = slash ? (size_t)(slash - base) : strlen(base);
        if (hl >= sizeof(g_pf_referer) - 2) hl = sizeof(g_pf_referer) - 2;
        memcpy(g_pf_referer, base, hl);
        g_pf_referer[hl] = '/'; g_pf_referer[hl + 1] = 0;
    }
    const char* p = buf;
    const char* end = buf + len;
    while (p < end && g_seg_n < PF_MAX_SEGS) {
        const char* eol = memchr(p, '\n', (size_t)(end - p));
        size_t ll = eol ? (size_t)(eol - p) : (size_t)(end - p);
        while (ll > 0 && (p[ll - 1] == '\r' || p[ll - 1] == ' ' || p[ll - 1] == '\t')) ll--;
        if (ll > 0 && p[0] != '#') {
            char line[PF_URL_LEN];
            if (ll >= sizeof(line)) ll = sizeof(line) - 1;
            memcpy(line, p, ll); line[ll] = 0;
            if (!ci_ends_m3u(line)) {                 // 子播放列表不算分片
                char abs[PF_URL_LEN];
                url_resolve(base, line, abs, sizeof(abs));
                if (abs[0] == 'h' && abs[1] == 't') {
                    snprintf(g_seg_url[g_seg_n], PF_URL_LEN, "%s", abs);
                    g_seg_n++;
                }
            }
        }
        p = eol ? eol + 1 : end;
    }
    pthread_cond_broadcast(&g_pf_cv);   // 叫醒预取线程, 立即按新表预占首片
    pthread_mutex_unlock(&g_pf_mtx);
    mlog("prefetch: %d segs indexed", g_seg_n);
}

// 分片请求: 命中槽(下载中或已完成) -> 流式回包(边下边发)
// 返回 1 = 已处理并关闭 cfd; 0 = 未命中 -> 走原同步路径
static int pf_try_serve(int cfd, const char* real)
{
    int sidx = -1;
    pthread_mutex_lock(&g_pf_mtx);
    if (g_seg_n > 0) sidx = pf_find_seg_locked(real);
    if (sidx < 0) { pthread_mutex_unlock(&g_pf_mtx); return 0; }

    // 更新播放进度 + 叫醒预取线程挪窗口
    g_seg_cur = sidx;
    pthread_cond_broadcast(&g_pf_cv);

    int s;
    for (s = 0; s < PF_SLOTS; s++) if (g_pf[s].idx == sidx) break;
    if (s >= PF_SLOTS) {
        // 预取尚未安排到这一段(首片/换段抢先请求): 主动占槽, 叫预取线程认领(边下边读)
        int slot = -1;
        for (int i = 0; i < PF_SLOTS; i++) if (g_pf[i].idx < 0) { slot = i; break; }
        if (slot < 0) slot = pf_evict_locked();
        if (slot >= 0) {
            pf_init_slot_locked(slot, sidx);
            pthread_cond_broadcast(&g_pf_cv);
            s = slot;
        } else {
            pthread_mutex_unlock(&g_pf_mtx);
            return 0;                              // 无槽可占, 回落原同步路径
        }
    }
    if (g_pf[s].done && !g_pf[s].ok) {
        // 上一次预取失败了 -> 清掉该槽, 回落原同步下载路径重试
        pf_free_slot_locked(s);
        pthread_cond_broadcast(&g_pf_cv);
        pthread_mutex_unlock(&g_pf_mtx);
        return 0;
    }

    g_pf[s].readers++;
    pthread_mutex_unlock(&g_pf_mtx);

    char h[160];
    int hn = snprintf(h, sizeof(h), "HTTP/1.1 200 OK\r\nContent-Type: video/mp2t\r\nConnection: close\r\n\r\n");
    int alive = send_all(cfd, h, (size_t)hn) == 0;

    size_t sent = 0;
    unsigned char* xbuf = NULL;
    struct timespec dl; clock_gettime(CLOCK_REALTIME, &dl);
    dl.tv_sec += 60;                 // 总等待上限(ffmpeg rw_timeout 60s)

    while (alive) {
        pthread_mutex_lock(&g_pf_mtx);
        if (g_pf[s].idx != sidx) { pthread_mutex_unlock(&g_pf_mtx); alive = 0; break; }
        // done 前只放出到 len-16: 最后一块可能含 PKCS#7 padding
        size_t avail = (g_pf[s].len > 16) ? g_pf[s].len - 16 : 0;
        if (g_pf[s].done) avail = g_pf[s].len;
        if (sent < avail) {
            size_t n = avail - sent;
            if (n > 65536) n = 65536;
            if (!xbuf) xbuf = (unsigned char*)malloc(65536);
            if (!xbuf) { pthread_mutex_unlock(&g_pf_mtx); alive = 0; break; }
            memcpy(xbuf, g_pf[s].data + sent, n);
            pthread_mutex_unlock(&g_pf_mtx);
            if (send_all(cfd, (const char*)xbuf, n) < 0) { alive = 0; break; }
            sent += n;
            continue;
        }
        if (g_pf[s].done) {                 // 发完(或失败)
            int dok = g_pf[s].ok;
            pthread_mutex_unlock(&g_pf_mtx);
            if (!dok) alive = 0;            // 下载失败: 截断连接, ffmpeg 重试时走同步路径
            break;
        }
        if (pthread_cond_timedwait(&g_pf_cv, &g_pf_mtx, &dl) != 0) {
            pthread_mutex_unlock(&g_pf_mtx);
            alive = 0;
            break;                          // 等待超时
        }
        pthread_mutex_unlock(&g_pf_mtx);
    }

    pthread_mutex_lock(&g_pf_mtx);
    if (g_pf[s].idx == sidx && g_pf[s].readers > 0) g_pf[s].readers--;
    int dok = g_pf[s].ok, dn = g_pf[s].done;
    pthread_cond_broadcast(&g_pf_cv);
    pthread_mutex_unlock(&g_pf_mtx);
    if (xbuf) free(xbuf);
    close(cfd);
    mlog("proxy: prefetch STREAM seg#%d sent=%zu done=%d ok=%d", sidx, sent, dn, dok);
    return 1;
}

typedef struct { int slot; int idx; } PfJob;

static int pf_append_locked(PfSlot* sl, const unsigned char* p, size_t n)
{
    if (sl->len + n > sl->cap) {
        size_t nc = sl->cap ? sl->cap * 2 : 65536;
        while (nc < sl->len + n) nc *= 2;
        char* nb = (char*)realloc(sl->data, nc);
        if (!nb) return 0;
        sl->data = nb; sl->cap = nc;
    }
    memcpy(sl->data + sl->len, p, n);
    sl->len += n;
    return 1;
}

// curl 写回调: 数据实时解密后追加进槽(与读方共享 g_pf_mtx), 读方被 cond 叫醒
static size_t pf_body_cb(void* ptr, size_t sz, size_t n, void* ud)
{
    PfJob* job = (PfJob*)ud;
    size_t len = sz * n;
    const unsigned char* p = (const unsigned char*)ptr;
    int ok = 1;
    pthread_mutex_lock(&g_pf_mtx);
    PfSlot* sl = &g_pf[job->slot];
    if (sl->idx != job->idx) ok = 0;
    else if (!sl->enc) {
        if (!pf_append_locked(sl, p, len)) ok = 0;
    } else {
        size_t i = 0;
        while (i < len) {
            size_t take = 16 - (size_t)sl->carry_n;
            if (take > len - i) take = len - i;
            memcpy(sl->carry + sl->carry_n, p + i, take);
            sl->carry_n += (int)take;
            i += take;
            if (sl->carry_n == 16) {
                unsigned char out16[16];
                if (mbedtls_aes_crypt_cbc(&sl->aes, MBEDTLS_AES_DECRYPT, 16, sl->iv, sl->carry, out16) != 0 ||
                    !pf_append_locked(sl, out16, 16)) { ok = 0; break; }
                sl->carry_n = 0;
            }
        }
    }
    if (ok) { g_dl_total += len; pthread_cond_broadcast(&g_pf_cv); }
    pthread_mutex_unlock(&g_pf_mtx);
    return ok ? len : 0;
}

// 流式下载一个分片: 数据经 pf_body_cb 实时进入槽(仅预取线程; __thread 句柄保 keep-alive)
static int pf_stream_download(const char* url, PfJob* job)
{
    static __thread CURL* pf_curl = NULL;
    if (!pf_curl) pf_curl = curl_easy_init();
    if (!pf_curl) return 0;

    char ref[PF_URL_LEN];
    pthread_mutex_lock(&g_pf_mtx);
    snprintf(ref, sizeof(ref), "%s", g_pf_referer);
    pthread_mutex_unlock(&g_pf_mtx);

    curl_easy_reset(pf_curl);
    curl_easy_setopt(pf_curl, CURLOPT_URL, url);
    curl_easy_setopt(pf_curl, CURLOPT_WRITEFUNCTION, pf_body_cb);
    curl_easy_setopt(pf_curl, CURLOPT_WRITEDATA, job);
    curl_easy_setopt(pf_curl, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(pf_curl, CURLOPT_MAXREDIRS, 5L);
    curl_easy_setopt(pf_curl, CURLOPT_USERAGENT,
        "Mozilla/5.0 (iPhone; CPU iPhone OS 17_5 like Mac OS X) AppleWebKit/605.1.15 (KHTML, like Gecko) Version/17.5 Mobile/15E148 Safari/604.1");
    if (ref[0]) curl_easy_setopt(pf_curl, CURLOPT_REFERER, ref);
    curl_easy_setopt(pf_curl, CURLOPT_CONNECTTIMEOUT, 10L);
    curl_easy_setopt(pf_curl, CURLOPT_TIMEOUT, 50L);
    curl_easy_setopt(pf_curl, CURLOPT_LOW_SPEED_LIMIT, 2048L);
    curl_easy_setopt(pf_curl, CURLOPT_LOW_SPEED_TIME, 15L);
    curl_easy_setopt(pf_curl, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(pf_curl, CURLOPT_SSL_VERIFYPEER, 0L);
    curl_easy_setopt(pf_curl, CURLOPT_SSL_VERIFYHOST, 0L);
    curl_easy_setopt(pf_curl, CURLOPT_DNS_CACHE_TIMEOUT, 300L);
    curl_easy_setopt(pf_curl, CURLOPT_TCP_KEEPALIVE, 1L);

    CURLcode rc = curl_easy_perform(pf_curl);
    pthread_mutex_lock(&g_pf_mtx);
    PfSlot* sl = &g_pf[job->slot];
    int good = (sl->idx == job->idx) && rc == CURLE_OK && sl->len >= 188 && (!sl->enc || sl->carry_n == 0);
    size_t len = sl->len;
    pthread_mutex_unlock(&g_pf_mtx);
    if (!good) mlog("prefetch: seg#%d FAIL rc=%d len=%zu", job->idx, (int)rc, len);
    return good;
}

// 选下一个预取任务并占槽(持锁调用); 成功返回段序号并填 url/slot, -1 = 无事可做
static int pf_pick_locked(char* url_out, int* slot_out)
{
    if (g_seg_n <= 0) return -1;
    for (int k = 1; k <= PF_AHEAD; k++) {
        int idx = g_seg_cur + k;
        if (idx >= g_seg_n) break;
        int have = 0;
        for (int s = 0; s < PF_SLOTS; s++) if (g_pf[s].idx == idx) { have = 1; break; }
        if (have) continue;

        int slot = -1;
        for (int s = 0; s < PF_SLOTS; s++) if (g_pf[s].idx < 0) { slot = s; break; }
        if (slot < 0) slot = pf_evict_locked();
        if (slot < 0) return -1;               // 全在下载或都被读者占用
        pf_init_slot_locked(slot, idx);
        snprintf(url_out, PF_URL_LEN, "%s", g_seg_url[idx]);
        *slot_out = slot;
        return idx;
    }
    return -1;
}

static void* pf_thread(void* arg)
{
    (void)arg;
    mlog("prefetch: thread enter");
    for (;;) {
        char url[PF_URL_LEN];
        int slot = -1;
        int pick;

        pthread_mutex_lock(&g_pf_mtx);
        if (!g_pf_run) { pthread_mutex_unlock(&g_pf_mtx); break; }
        // 1) 优先认领被请求路径主动占位(started=0)的槽
        int cs = -1;
        for (int s = 0; s < PF_SLOTS; s++)
            if (g_pf[s].idx >= 0 && !g_pf[s].started && !g_pf[s].done) { cs = s; break; }
        if (cs >= 0) {
            g_pf[cs].started = 1;
            slot = cs; pick = g_pf[cs].idx;
            snprintf(url, sizeof(url), "%s", g_seg_url[pick]);
            pthread_cond_broadcast(&g_pf_cv);
            pthread_mutex_unlock(&g_pf_mtx);
        } else {
            pick = pf_pick_locked(url, &slot);
            if (pick < 0) {
                struct timespec ts; clock_gettime(CLOCK_REALTIME, &ts);
                ts.tv_nsec += 100L * 1000000L;
                if (ts.tv_nsec >= 1000000000L) { ts.tv_sec += 1; ts.tv_nsec -= 1000000000L; }
                pthread_cond_timedwait(&g_pf_cv, &g_pf_mtx, &ts);
                pthread_mutex_unlock(&g_pf_mtx);
                continue;
            }
            g_pf[slot].started = 1;
            pthread_cond_broadcast(&g_pf_cv);
            pthread_mutex_unlock(&g_pf_mtx);
        }

        PfJob job = { slot, pick };
        int ok = pf_stream_download(url, &job);

        pthread_mutex_lock(&g_pf_mtx);
        if (g_pf[slot].idx == pick) {
            if (ok) {
                // 末尾去 PKCS#7 padding (整片收完才知道真正尾巴)
                if (g_pf[slot].enc && g_pf[slot].len >= 16) {
                    unsigned char pad = (unsigned char)g_pf[slot].data[g_pf[slot].len - 1];
                    if (pad >= 1 && pad <= 16 && (size_t)pad <= g_pf[slot].len) g_pf[slot].len -= pad;
                }
                g_pf[slot].ok = 1;
            } else {
                g_pf[slot].ok = 0;
            }
            g_pf[slot].done = 1;
            mlog("prefetch: seg#%d %s %zuB", pick, ok ? "ready" : "fail", g_pf[slot].len);
        }
        pthread_cond_broadcast(&g_pf_cv);
        pthread_mutex_unlock(&g_pf_mtx);
    }
    mlog("prefetch: thread exit");
    return NULL;
}
