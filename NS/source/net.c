// MuMu TV - 网络抓取实现
#include "net.h"
#include "log.h"
#include <switch.h>
#include <curl/curl.h>
#include <libavformat/avformat.h>
#include <string.h>
#include <stdlib.h>

// 采集站多会拦截非浏览器 UA(返回 403/重置), 统一伪装为 iPhone Safari
#define FETCH_UA "Mozilla/5.0 (iPhone; CPU iPhone OS 17_5 like Mac OS X) AppleWebKit/605.1.15 (KHTML, like Gecko) Version/17.5 Mobile/15E148 Safari/604.1"

typedef struct { char* buf; size_t cap; size_t len; } Sink;

static size_t write_cb(void* ptr, size_t size, size_t nmemb, void* userp)
{
    Sink* s = (Sink*)userp;
    size_t add = size * nmemb;
    if (s->len + add >= s->cap) add = (s->cap > s->len + 1) ? (s->cap - s->len - 1) : 0;
    if (add) { memcpy(s->buf + s->len, ptr, add); s->len += add; }
    return size * nmemb; // 返回已"处理"字节, 忽略截断
}

void net_init(void)
{
    // Switch nro 必须先初始化 BSD 套接字, 否则 ffmpeg/curl 全部连不上
    // 提高 BSD 会话数: 默认只有 3 个, 每个阻塞中的 socket 调用(accept/recv/poll)占一个,
    // 多线程(日志 accept / 代理 accept / 播放 recv / curl)会抢完 3 个导致全局僵死
    SocketInitConfig scfg = *socketGetDefaultInitConfig();
    scfg.num_bsd_sessions = 16;
    socketInitialize(&scfg);
    nxlinkStdio();          // 把 stdout/stderr 重定向到 nxlink, PC 端可看实时日志
    // 注册 http/https/hls 等网络协议(不调用会得到 "Protocol not found")
    avformat_network_init();
    curl_global_init(CURL_GLOBAL_ALL);
}

void net_exit(void)
{
    curl_global_cleanup();
    socketExit();
}

// 每线程持久 CURL 句柄: curl_easy_reset 会保留连接缓存/DNS 缓存(keep-alive 复用)
// 之前每次请求都 easy_init/cleanup -> 每个请求都要 DNS+TCP+TLS 握手, Switch 上开销很大
static __thread CURL* t_curl = NULL;

static long fetch_once(const char* url, char* out, size_t outcap)
{
    if (!t_curl) {
        t_curl = curl_easy_init();
        if (!t_curl) return -1;
    } else {
        curl_easy_reset(t_curl);   // 保留 live connections / DNS cache / TLS session cache
    }
    CURL* curl = t_curl;

    Sink sink = { out, outcap, 0 };
    out[0] = 0;

    curl_easy_setopt(curl, CURLOPT_URL, url);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, write_cb);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &sink);
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(curl, CURLOPT_MAXREDIRS, 5L);
    curl_easy_setopt(curl, CURLOPT_USERAGENT, FETCH_UA);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 18L);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 10L);
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(curl, CURLOPT_DNS_CACHE_TIMEOUT, 300L);
    curl_easy_setopt(curl, CURLOPT_TCP_KEEPALIVE, 1L);
    // Switch 无系统 CA, 宽松处理以保证可用
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 0L);
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYHOST, 0L);
    curl_easy_setopt(curl, CURLOPT_ACCEPT_ENCODING, ""); // gzip/deflate (若链接了 zlib)

    CURLcode res = curl_easy_perform(curl);
    long code = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &code);
    double tt = 0; curl_easy_getinfo(curl, CURLINFO_TOTAL_TIME, &tt);
    long nconn = -1; curl_easy_getinfo(curl, CURLINFO_NUM_CONNECTS, &nconn);

    if (res != CURLE_OK) {
        mlog("net_fetch FAIL curl=%d(%s) http=%ld t=%ldms newconn=%ld url=%s", res, curl_easy_strerror(res), code, (long)(tt * 1000.0), nconn, url);
        return -1;
    }
    if (code >= 400) {
        mlog("net_fetch FAIL http=%ld t=%ldms newconn=%ld url=%s", code, (long)(tt * 1000.0), nconn, url);
        return -1;
    }

    // newconn=0 表示复用了已有连接(免握手); 便于验证 keep-alive 是否生效
    mlog("net_fetch OK %ldB http=%ld t=%ldms newconn=%ld url=%s", (long)sink.len, code, (long)(tt * 1000.0), nconn, url);
    out[sink.len] = 0;
    return (long)sink.len;
}

long net_fetch(const char* url, char* out, size_t outcap)
{
    if (!url || !out || outcap < 2) return -1;
    long n = fetch_once(url, out, outcap);
    // mbedtls 对部分 CDN 的 TLS 握手会失败(curl 35), 图片/接口通用退回明文 HTTP 重试
    if (n < 0 && strncmp(url, "https://", 8) == 0) {
        char alt[1200];
        snprintf(alt, sizeof(alt), "http://%s", url + 8);
        n = fetch_once(alt, out, outcap);
        if (n >= 0) mlog("net_fetch http-fallback OK: %s", alt);
    }
    return n;
}
