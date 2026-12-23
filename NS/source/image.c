// MuMu TV - 图片实现
#include "image.h"
#include "net.h"
#include "util.h"
#include "log.h"
#include <switch.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <setjmp.h>
#include <jpeglib.h>
#include <png.h>

static double img_now_ms(void)
{
    return (double)armGetSystemTick() * 1000.0 / (double)armGetSystemTickFreq();
}

void img_free(Image* img)
{
    if (img && img->rgba) { free(img->rgba); img->rgba = NULL; img->w = img->h = 0; }
}

/* ---------- JPEG ---------- */
struct JErr { struct jpeg_error_mgr pub; jmp_buf jb; };
static void jerr_exit(j_common_ptr c) { longjmp(((struct JErr*)c->err)->jb, 1); }

static int decode_jpeg(const unsigned char* d, size_t n, Image* out)
{
    struct jpeg_decompress_struct ci;
    struct JErr err;
    ci.err = jpeg_std_error(&err.pub);
    err.pub.error_exit = jerr_exit;
    if (setjmp(err.jb)) { jpeg_destroy_decompress(&ci); return -1; }

    jpeg_create_decompress(&ci);
    jpeg_mem_src(&ci, d, (unsigned long)n);
    if (jpeg_read_header(&ci, TRUE) != JPEG_HEADER_OK) { jpeg_destroy_decompress(&ci); return -1; }
    ci.out_color_space = JCS_EXT_RGBA;
    jpeg_start_decompress(&ci);
    int w = ci.output_width, h = ci.output_height;
    if (w <= 0 || h <= 0 || w > 2048 || h > 2048) { jpeg_destroy_decompress(&ci); return -1; }
    unsigned char* buf = (unsigned char*)malloc((size_t)w * h * 4);
    if (!buf) { jpeg_destroy_decompress(&ci); return -1; }
    while (ci.output_scanline < h) {
        unsigned char* row = buf + (size_t)ci.output_scanline * w * 4;
        jpeg_read_scanlines(&ci, &row, 1);
    }
    jpeg_finish_decompress(&ci);
    jpeg_destroy_decompress(&ci);
    out->rgba = buf; out->w = w; out->h = h;
    return 0;
}

/* ---------- PNG (libpng 简化 API) ---------- */
static int decode_png(const unsigned char* d, size_t n, Image* out)
{
    png_image im;
    memset(&im, 0, sizeof(im));
    im.version = PNG_IMAGE_VERSION;
    if (!png_image_begin_read_from_memory(&im, d, n)) return -1;
    if (im.width == 0 || im.height == 0 || im.width > 2048 || im.height > 2048) { png_image_free(&im); return -1; }
    im.format = PNG_FORMAT_RGBA;
    size_t sz = PNG_IMAGE_SIZE(im);
    unsigned char* buf = (unsigned char*)malloc(sz);
    if (!buf) { png_image_free(&im); return -1; }
    if (!png_image_finish_read(&im, NULL, buf, 0, NULL)) { free(buf); return -1; }
    out->rgba = buf; out->w = (int)im.width; out->h = (int)im.height;
    return 0;
}

int img_decode_mem(const unsigned char* data, size_t len, Image* out)
{
    if (!data || len < 8) return -1;
    memset(out, 0, sizeof(*out));
    if (data[0]==0xFF && data[1]==0xD8) return decode_jpeg(data, len, out);
    if (data[0]==0x89 && data[1]=='P' && data[2]=='N' && data[3]=='G') return decode_png(data, len, out);
    return -1;
}

/* ---------- 内存缓存 ---------- */
#include <pthread.h>
#include <unistd.h>
#include <dirent.h>
#include <sys/stat.h>

#define CACHE_N 32
typedef struct { char key[768]; Image img; int valid; unsigned stamp; } CacheEnt;
static CacheEnt g_cache[CACHE_N];
static unsigned g_tick = 0;
static unsigned char g_dlbuf[2 << 20]; // 仅同步 img_get_cached 用的2MB下载缓存(worker 各自 malloc)
static pthread_mutex_t g_mtx = PTHREAD_MUTEX_INITIALIZER;

// 主线程整帧绘制期间持锁, 避免工作线程回收正在画的槽位
void img_frame_begin(void) { pthread_mutex_lock(&g_mtx); }
void img_frame_end(void)   { pthread_mutex_unlock(&g_mtx); }

// 以下 cache_* 函数假定调用方已持锁
static int cache_find(const char* url)
{
    for (int i = 0; i < CACHE_N; i++)
        if (g_cache[i].valid && strcmp(g_cache[i].key, url) == 0) { g_cache[i].stamp = ++g_tick; return i; }
    return -1;
}

static int cache_pick_slot(void)
{
    for (int i = 0; i < CACHE_N; i++) if (!g_cache[i].valid) return i;
    int slot = 0; unsigned oldest = 0xFFFFFFFFu;
    for (int i = 0; i < CACHE_N; i++)
        if (g_cache[i].stamp < oldest) { oldest = g_cache[i].stamp; slot = i; }
    return slot;
}

static void cache_store(const char* url, Image* img, int ok)
{
    int slot = cache_pick_slot();
    CacheEnt* e = &g_cache[slot];
    if (e->valid) img_free(&e->img);
    snprintf(e->key, sizeof(e->key), "%s", url);
    if (ok == 0) { e->img = *img; e->valid = 1; }
    else { e->valid = 1; e->img.rgba = NULL; e->img.w = e->img.h = 0; } // 记住"失败", 不反复重下
    e->stamp = ++g_tick;
}

void img_cache_clear(void)
{
    pthread_mutex_lock(&g_mtx);
    for (int i = 0; i < CACHE_N; i++) { if (g_cache[i].valid) { img_free(&g_cache[i].img); g_cache[i].valid = 0; g_cache[i].key[0]=0; } }
    pthread_mutex_unlock(&g_mtx);
    img_prefetch_clear();
}

const Image* img_peek(const char* url)
{
    if (!url || !url[0]) return NULL;
    int i = cache_find(url);
    return (i >= 0 && g_cache[i].img.rgba) ? &g_cache[i].img : NULL;
}

// ---------------- SD 磁盘缓存(封面落盘缓存) ----------------
// 下载成功的图片字节按 URL 哈希存 imgcache/*.img; 下次命中直接读卡解码, 跳过网络
#define DISK_DIR    "sdmc:/switch/MuMuTV/imgcache"
#define DISK_MAXB   (32L * 1024 * 1024)
#define DISK_KEEPB  (24L * 1024 * 1024)
#define DISK_PRUNE_EVERY 24
static pthread_mutex_t g_disk_mtx = PTHREAD_MUTEX_INITIALIZER;
static int g_disk_writes = 0;

static void disk_path(const char* url, char* out, size_t cap)
{
    unsigned long long h = 1469598103934665603ULL;      // FNV-1a 64
    for (const unsigned char* p = (const unsigned char*)url; *p; p++) {
        h ^= (unsigned long long)*p;
        h *= 1099511628211ULL;
    }
    snprintf(out, cap, DISK_DIR "/%016llx.img", h);
}

static void disk_prune_locked(void)
{
    DIR* d = opendir(DISK_DIR);
    if (!d) return;
    struct Ent { char name[64]; long size; long mtime; } ent[256];
    int n = 0; long total = 0;
    struct dirent* de;
    while ((de = readdir(d)) != NULL && n < 256) {
        size_t l = strlen(de->d_name);
        if (l < 5 || strcmp(de->d_name + l - 4, ".img") != 0) continue;
        char full[280];
        snprintf(full, sizeof(full), "%s/%s", DISK_DIR, de->d_name);
        struct stat st;
        if (stat(full, &st) != 0) continue;
        snprintf(ent[n].name, sizeof(ent[n].name), "%s", de->d_name);
        ent[n].size = (long)st.st_size;
        ent[n].mtime = (long)st.st_mtime;
        total += ent[n].size;
        n++;
    }
    closedir(d);
    if (total <= DISK_MAXB) return;
    // 按 mtime 从旧到新删, 降到 DISK_KEEPB 以下
    for (int i = 0; i < n && total > DISK_KEEPB; i++) {
        int mi = i;
        for (int j = i + 1; j < n; j++) if (ent[j].mtime < ent[mi].mtime) mi = j;
        if (mi != i) { struct Ent t = ent[i]; ent[i] = ent[mi]; ent[mi] = t; }
        char full[280];
        snprintf(full, sizeof(full), "%s/%s", DISK_DIR, ent[i].name);
        if (unlink(full) == 0) total -= ent[i].size;
    }
}

static void disk_store(const char* url, const unsigned char* data, size_t len)
{
    char path[256];
    disk_path(url, path, sizeof(path));
    pthread_mutex_lock(&g_disk_mtx);
    FILE* fp = fopen(path, "wb");
    if (fp) {
        fwrite(data, 1, len, fp);
        fclose(fp);
        if (++g_disk_writes % DISK_PRUNE_EVERY == 0) disk_prune_locked();
    }
    pthread_mutex_unlock(&g_disk_mtx);
}

// 取字节 + 解码(不碰内存缓存, 可在锁外跑); dlbuf 由调用方提供(多个 worker 各一份)
static int load_decode(const char* url, unsigned char* dlbuf, size_t dlcap, Image* out)
{
    if (strncmp(url, "http", 4) == 0) {
        char path[256];
        disk_path(url, path, sizeof(path));
        size_t flen = 0;
        char* fd = read_file(path, &flen);              // 磁盘缓存命中: 免网络
        if (fd) {
            int ok = (flen > 0) ? img_decode_mem((const unsigned char*)fd, flen, out) : -1;
            free(fd);
            if (ok == 0) return 0;
            unlink(path);                               // 坏缓存删掉重下
        }
        long n = net_fetch(url, (char*)dlbuf, dlcap);
        if (n <= 0) return -1;
        int ok = img_decode_mem(dlbuf, (size_t)n, out);
        if (ok == 0) disk_store(url, dlbuf, (size_t)n);
        return ok;
    }
    size_t len = 0;
    char* f = read_file(url, &len);
    if (!f) return -1;
    int ok = img_decode_mem((const unsigned char*)f, len, out);
    free(f);
    return ok;
}

const Image* img_get_cached(const char* url)
{
    if (!url || !url[0]) return NULL;
    pthread_mutex_lock(&g_mtx);
    int i = cache_find(url);
    if (i >= 0) { const Image* r = g_cache[i].img.rgba ? &g_cache[i].img : NULL; pthread_mutex_unlock(&g_mtx); return r; }
    pthread_mutex_unlock(&g_mtx);

    Image img;
    int ok = load_decode(url, g_dlbuf, sizeof(g_dlbuf), &img);

    pthread_mutex_lock(&g_mtx);
    if (cache_find(url) >= 0) {           // 后台线程抢先写入了
        if (ok == 0) img_free(&img);
        int j = cache_find(url);
        const Image* r = (j >= 0 && g_cache[j].img.rgba) ? &g_cache[j].img : NULL;
        pthread_mutex_unlock(&g_mtx);
        return r;
    }
    cache_store(url, &img, ok);
    const Image* r = (ok == 0) ? &g_cache[cache_find(url)].img : NULL;
    pthread_mutex_unlock(&g_mtx);
    return r;
}

/* ---------- 后台预取: 多路并行(4 worker 并发下载) ---------- */
#define PF_WORKERS 4
#define PF_DLBUF   (2 << 20)
#define PFQ 64
static char g_pfq[PFQ][768];
static int  g_pfh = 0, g_pfn = 0;
static pthread_t g_pfth[PF_WORKERS];
static int  g_pf_nth = 0;
static int  g_pf_started = 0;
static volatile int g_pf_run = 0;
static volatile int g_pf_pause = 0;

static void* pf_thread(void* arg)
{
    (void)arg;
    unsigned char* dlbuf = (unsigned char*)malloc(PF_DLBUF);
    if (!dlbuf) return NULL;
    while (g_pf_run) {
        char url[768]; int have = 0;
        if (g_pf_pause) { usleep(120000); continue; }
        pthread_mutex_lock(&g_mtx);
        if (g_pfn > 0) {
            snprintf(url, sizeof(url), "%s", g_pfq[g_pfh]);
            g_pfh = (g_pfh + 1) % PFQ;
            g_pfn--;
            have = 1;
        }
        int dup = have ? (cache_find(url) >= 0) : 0;
        pthread_mutex_unlock(&g_mtx);
        if (!have) { usleep(40000); continue; }
        if (dup) continue;

        Image img;
        double t0 = img_now_ms();
        int ok = load_decode(url, dlbuf, PF_DLBUF, &img);
        double dt = img_now_ms() - t0;
        mlog("img pf %s %ldms %s", ok == 0 ? "OK" : "FAIL", (long)dt, url);
        pthread_mutex_lock(&g_mtx);
        if (cache_find(url) < 0) cache_store(url, &img, ok);
        else if (ok == 0) img_free(&img);
        pthread_mutex_unlock(&g_mtx);
        usleep(6000);    // 稍微让路给主线程绘制
    }
    free(dlbuf);
    return NULL;
}

void img_prefetch_start(void)
{
    if (g_pf_started) return;
    mkdir(DISK_DIR, 0777);                             // 磁盘缓存目录(尽力创建)
    g_pf_started = 1;
    g_pf_run = 1;
    int made = 0;
    pthread_attr_t at;
    pthread_attr_init(&at);
    pthread_attr_setstacksize(&at, 256 * 1024);
    for (int i = 0; i < PF_WORKERS; i++) {
        if (pthread_create(&g_pfth[i], &at, pf_thread, NULL) == 0) made++;
        else break;
    }
    pthread_attr_destroy(&at);
    if (made == 0) { g_pf_run = 0; g_pf_started = 0; } else g_pf_nth = made;
    mlog("img prefetch workers=%d", made);
}

void img_prefetch_stop(void)
{
    if (!g_pf_started) return;
    g_pf_run = 0;
    for (int i = 0; i < g_pf_nth; i++) pthread_join(g_pfth[i], NULL);
    g_pf_nth = 0;
    g_pf_started = 0;
}

void img_prefetch_pause(int on) { g_pf_pause = on ? 1 : 0; }

void img_prefetch_clear(void)
{
    pthread_mutex_lock(&g_mtx);
    g_pfh = g_pfn = 0;
    pthread_mutex_unlock(&g_mtx);
}

void img_prefetch(const char* url)
{
    if (!url || !url[0]) return;
    pthread_mutex_lock(&g_mtx);
    for (int i = 0; i < CACHE_N; i++)
        if (g_cache[i].valid && strcmp(g_cache[i].key, url) == 0) { pthread_mutex_unlock(&g_mtx); return; }
    for (int i = 0; i < g_pfn; i++)
        if (strcmp(g_pfq[(g_pfh + i) % PFQ], url) == 0) { pthread_mutex_unlock(&g_mtx); return; }
    if (g_pfn >= PFQ) { pthread_mutex_unlock(&g_mtx); return; }
    snprintf(g_pfq[(g_pfh + g_pfn) % PFQ], 768, "%s", url);
    g_pfn++;
    pthread_mutex_unlock(&g_mtx);
}

