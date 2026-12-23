// MuMu TV - 本地记录: 设置 / 收藏 / 历史 (持久化到 sdmc:/switch/MuMuTV/)
#ifndef MUMU_CONFIG_H
#define MUMU_CONFIG_H
#include "playlist.h"

typedef struct {
    float volume;   // 0..1
    int   accent;   // 主题色索引
    int   auto_next; // 播完自动下一集(1=开)
} Settings;

void settings_load(Settings* s);
void settings_save(const Settings* s);

#define CF_MAX 160
typedef struct {
    char url[PL_URLEN];
    char name[PL_NAMELEN];
    char group[PL_NAMELEN];
} Entry;

typedef struct {
    Entry items[CF_MAX];
    int   count;
} RecordList;

// 收藏
void fav_load(RecordList* r);
void fav_save(const RecordList* r);
int  fav_toggle(RecordList* r, const Channel* c);   // 返回切换后是否在收藏中
int  fav_contains(const RecordList* r, const char* url);

// 历史(最近播放, 新的在前, 去重)
void hist_load(RecordList* r);
void hist_save(const RecordList* r);
void hist_push(RecordList* r, const Channel* c);

// 订阅地址列表 (sdmc:/mumu/sub.txt, 一行一个 URL)
#define SUB_MAX 32
#define SUB_URLEN 768
typedef struct { char url[SUB_MAX][SUB_URLEN]; int count; } SubList;
void subs_load(SubList* s);
void subs_save(const SubList* s);
int  subs_add(SubList* s, const char* url);   // 去重; 返回1=新增

#endif
