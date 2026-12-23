// MuMu TV - 点播源: 苹果CMS(maccms) 接口协议, 分类/片单/详情/选集解析
#ifndef MUMU_VOD_H
#define MUMU_VOD_H
#include <stddef.h>

#define VOD_NAMELEN 128
#define VOD_IDLEN    32
#define VOD_URLLEN 1024
#define VOD_PICLEN 1024
#define VOD_FROM  2048
#define VOD_PLAY 32768
#define VOD_MAXCAT  32
#define VOD_MAXITEM 80
#define VOD_MAXEP  300
#define VOD_MAXSRC  24

typedef struct {
    char key[VOD_IDLEN];
    char name[VOD_NAMELEN];
    char api[VOD_URLLEN];
} VodSource;

typedef struct {
    int  id;
    char name[VOD_NAMELEN];
} VodCat;

// 片单条目(不含播放地址, 省内存; 播放地址按需单独取详情)
typedef struct {
    char id[VOD_IDLEN];
    char name[VOD_NAMELEN];
    char pic[VOD_PICLEN];
    char type[VOD_NAMELEN];
    char year[24];
    char area[64];
    char remarks[64];
} VodItem;

typedef struct {
    char title[VOD_NAMELEN];
    char url[VOD_URLLEN];
} VodEp;

// ---- 源清单 ----
// 内置已验证的苹果CMS 源
int  vod_builtin(VodSource* out, int max);
// 读取/保存用户自加源(sdmc:/switch/MuMuTV/vodsources.txt, 制表符分隔 name\tapi)
int  vod_load_user(VodSource* out, int max);
int  vod_save_user(const VodSource* list, int count);
// 追加一个源(按 api 去重); 成功返回 1
int  vod_add_user(VodSource* list, int* count, int cap, const char* name, const char* api);

// ---- 接口请求(内部走 net_fetch, https 由 libcurl 直连) ----
// 分类列表: ?ac=list -> class[]
int  vod_fetch_cats(const char* api, VodCat* out, int max);
// 片单: ?ac=videolist&t=tid&pg=pg -> list[]  (tid<=0 表示不限分类)
int  vod_fetch_list(const char* api, int tid, int pg, VodItem* out, int max, int* pagecount);
// 详情信息(ac=detail 的 vod_* 字段; content 为原文可能带 html 标签)
typedef struct {
    char name[VOD_NAMELEN];
    char pic[VOD_PICLEN];
    char type[VOD_NAMELEN];
    char year[24];
    char area[64];
    char remarks[64];
    char actor[256];
    char director[128];
    char content[2048];
} VodDetail;

// 详情: ?ac=detail&ids=id -> info(可NULL) + vod_play_from / vod_play_url
int  vod_fetch_detail(const char* api, const char* id, VodDetail* info, char* from, int cfb, char* url, int cul);
// 搜索: ?ac=detail&wd=kw&pg=pg -> list[]
int  vod_search(const char* api, const char* kw, int pg, VodItem* out, int max, int* pagecount);

// ---- 播放地址解析 ----
// 把 vod_play_from / vod_play_url 解析成扁平集数列表(跳过预告/花絮等垃圾集与网盘线)
int  vod_parse_lines(const char* from, const char* url, VodEp* out, int max);

// ---- 多线路: from/url 按 $$$ 拆线(过滤网盘线) ----
int  vod_line_count(const char* from, const char* url);   // 可用线路数
void vod_line_name(const char* from, const char* url, int idx, char* out, size_t cap);
int  vod_parse_line(const char* from, const char* url, int line_idx, VodEp* out, int max);   // 只解析第 line_idx 条可用线路

#endif
