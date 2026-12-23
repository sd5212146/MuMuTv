// MuMu TV - 调试日志: 写文件 + 内存环形缓冲 + TCP 服务(供 PC 直连看实时日志; 开发版兼收调试命令)
#include "log.h"
#include "cmd.h"
#include <switch.h>
#include <stdio.h>
#include <stdarg.h>
#include <string.h>
#include <stdlib.h>
#include <time.h>
#include <pthread.h>
#include <unistd.h>
#include <errno.h>
#include <sys/stat.h>
#include <sys/socket.h>
#include <sys/select.h>
#include <netinet/in.h>
#include <arpa/inet.h>

#define LOGBUF_CAP (128 * 1024)
static char     g_rb[LOGBUF_CAP];
static unsigned g_w = 0;                 // 下一个写入位置
static unsigned long long g_total = 0;   // 累计写入字节(用来定位环形缓冲里的最旧数据)
static pthread_mutex_t g_lk = PTHREAD_MUTEX_INITIALIZER;   // 保护 ring buffer
static pthread_mutex_t g_flk = PTHREAD_MUTEX_INITIALIZER;  // 保护 file write
static FILE*    g_fp = NULL;             // 常驻文件句柄(避免每行 fopen/fclose 拖慢 SD 卡)
static int      g_sockfd = -1;
static pthread_t g_thr;
static volatile int g_run = 0;
static volatile int g_clients = 0;

void log_init(void)
{
    pthread_mutex_lock(&g_flk);
    int r1 = mkdir("sdmc:/switch", 0777);
    int r2 = mkdir("sdmc:/switch/MuMuTV", 0777);
    if (!g_fp) {
        g_fp = fopen("sdmc:/switch/MuMuTV/log.txt", "a+");
        if (!g_fp) g_fp = fopen("/switch/MuMuTV/log.txt", "a+");
    }
    int fp_ok = (g_fp != 0);
    if (g_fp) { fprintf(g_fp, "\n===== boot =====\n"); fflush(g_fp); }
    pthread_mutex_unlock(&g_flk);
    mlog("log_init: mkdir(%d,%d) fp=%s errno=%d", r1, r2, fp_ok ? "OK" : "FAIL", fp_ok ? 0 : errno);
}

void mlog(const char* fmt, ...)
{
    char buf[512];
    va_list va;
    va_start(va, fmt);
    vsnprintf(buf, sizeof(buf), fmt, va);
    va_end(va);

    printf("[mumu] %s\n", buf);   // nxlink 可捕获

    char line[560];
    int n = snprintf(line, sizeof(line), "[%ld] %s\n", (long)time(NULL), buf);
    if (n < 0) n = 0;
    if (n >= (int)sizeof(line)) n = (int)sizeof(line) - 1;

    pthread_mutex_lock(&g_lk);
    for (int i = 0; i < n; i++) { g_rb[g_w] = line[i]; g_w++; if (g_w >= LOGBUF_CAP) g_w = 0; }
    g_total += (unsigned long long)n;
    pthread_mutex_unlock(&g_lk);
    // SD 卡写用独立锁, 不阻塞 log_client 读 ring buffer
    pthread_mutex_lock(&g_flk);
    if (!g_fp) g_fp = fopen("sdmc:/switch/MuMuTV/log.txt", "a+");
    if (g_fp) { fputs(line, g_fp); fflush(g_fp); }
    pthread_mutex_unlock(&g_flk);
}

// 发送全部或失败(带 1s 写超时, 慢/死客户端不会卡死线程)
static int send_all(int c, const char* p, size_t n)
{
    while (n > 0) {
        fd_set wf; FD_ZERO(&wf); FD_SET(c, &wf);
        struct timeval tv = {1, 0};
        if (select(c + 1, NULL, &wf, NULL, &tv) <= 0) return -1;
        ssize_t s = send(c, p, n, 0);
        if (s <= 0) return -1;
        p += s; n -= (size_t)s;
    }
    return 0;
}

// 每个客户端一个线程: 先补发缓冲里全部内容, 之后增量推送。
// 注意: 探测断开要用 recv 把字节真读走(旧代码用 MSG_PEEK, 收到任何字节会死循环卡住)
static void* log_client(void* arg)
{
    int c = (int)(intptr_t)arg;
    unsigned long long cursor = 0;
    int started = 0;
    while (g_run) {
        for (;;) {
            char tmp[4096];
            size_t n = 0;
            // 用 trylock 避免被 mlog 的 SD 卡写阻塞拖住整个 client 线程
            if (pthread_mutex_trylock(&g_lk) != 0) break;
            unsigned long long total = g_total;
            unsigned long long avail = total < LOGBUF_CAP ? total : LOGBUF_CAP;
            unsigned long long begin = total - avail;   // 最旧保留字节的绝对序号
            if (!started) { cursor = begin; started = 1; }
            if (cursor < begin) cursor = begin;         // 落后被覆盖了, 跳过丢失段
            if (cursor < total) {
                unsigned long long pos = cursor % LOGBUF_CAP;
                unsigned long long remain = total - cursor;
                if (remain > sizeof(tmp)) remain = sizeof(tmp);
                size_t n1 = LOGBUF_CAP - (size_t)pos;
                if (n1 > (size_t)remain) n1 = (size_t)remain;
                memcpy(tmp, g_rb + pos, n1);
                if (remain > n1) memcpy(tmp + n1, g_rb, (size_t)remain - n1);
                n = (size_t)remain;
                cursor += remain;
            }
            pthread_mutex_unlock(&g_lk);
            if (!n) break;
            if (send_all(c, tmp, n) != 0) goto done;
        }
        fd_set rf; FD_ZERO(&rf); FD_SET(c, &rf);
        struct timeval tv = {0, 100000};
        if (select(c + 1, &rf, NULL, NULL, &tv) > 0) {
            char junk[128];
            ssize_t rn = recv(c, junk, sizeof(junk), 0);
            if (rn <= 0) break;   // 客户端断开
#if MUMU_DEBUG_CMD
            cmd_feed(junk, (int)rn);   // 调试命令(开发版): 客户端发来的文本行入队
#endif
        }
    }
done:
    close(c);
    g_clients--;
    return NULL;
}

static void* log_server(void* arg)
{
    (void)arg;
    while (g_run) {
        struct sockaddr_in cli; socklen_t cl = sizeof(cli);
        int c = accept(g_sockfd, (struct sockaddr*)&cli, &cl);
        if (c < 0) { if (!g_run) break; usleep(200000); continue; }
        if (g_clients >= 4) { close(c); continue; }
        g_clients++;
        pthread_attr_t at; pthread_attr_init(&at);
        pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED);
        pthread_attr_setstacksize(&at, 256 * 1024);
        pthread_t t;
        if (pthread_create(&t, &at, log_client, (void*)(intptr_t)c) != 0) { close(c); g_clients--; }
        pthread_attr_destroy(&at);
    }
    return NULL;
}

int log_net_start(int port)
{
    // 依赖 net_init 已调用 socketInitializeDefault(); 这里不再重复初始化
    g_sockfd = socket(AF_INET, SOCK_STREAM, 0);
    if (g_sockfd < 0) return -1;
    int yes = 1;
    setsockopt(g_sockfd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));

    struct sockaddr_in a; memset(&a, 0, sizeof(a));
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_ANY);
    a.sin_port = htons(port);
    if (bind(g_sockfd, (struct sockaddr*)&a, sizeof(a)) < 0) { close(g_sockfd); g_sockfd = -1; return -2; }
    if (listen(g_sockfd, 4) < 0) { close(g_sockfd); g_sockfd = -1; return -3; }

    g_run = 1;
    if (pthread_create(&g_thr, NULL, log_server, NULL) != 0) {
        g_run = 0; close(g_sockfd); g_sockfd = -1; return -4;
    }
    mlog("log TCP server on :%d", port);
    return 0;
}

void log_net_stop(void)
{
    if (!g_run) return;
    g_run = 0;
    if (g_sockfd >= 0) { shutdown(g_sockfd, SHUT_RDWR); close(g_sockfd); g_sockfd = -1; }
    pthread_join(g_thr, NULL);
    pthread_mutex_lock(&g_flk);
    if (g_fp) { fclose(g_fp); g_fp = NULL; }
    pthread_mutex_unlock(&g_flk);
}

FILE* log_get_fp(void) { return g_fp; }
void log_reopen(void)
{
    if (g_fp) fseek(g_fp, 0, SEEK_END);
}
