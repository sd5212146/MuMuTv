// MuMu TV - 频道/片源列表: 解析 m3u 播放列表, 扫描目录内媒体文件
#ifndef MUMU_PLAYLIST_H
#define MUMU_PLAYLIST_H

#define PL_MAX      512
#define PL_NAMELEN  128
#define PL_URLEN    768

typedef struct {
    char name[PL_NAMELEN];
    char url[PL_URLEN];
    char headers[PL_URLEN]; // 可选附加 HTTP 头(Referer/UA)
    char group[PL_NAMELEN]; // 分类(group-title/#EXTGRP)
    char logo[PL_URLEN];    // 海报/台标 URL(tvg-logo)
} Channel;

typedef struct {
    Channel items[PL_MAX];
    int     count;
} Playlist;

// 解析标准 m3u(#EXTM3U / #EXTINF:-1 ,title \n url)
int  playlist_load_m3u(Playlist* p, const char* path);
// 扫描目录内 *.mp4/*.mkv/*.ts/*.avi 追加为频道
void playlist_scan_dir(Playlist* p, const char* dir);
// 从默认位置载入(sdmc:/switch/MuMuTV/ 下的 m3u + movies 目录)
void playlist_load_default(Playlist* p);
void playlist_clear(Playlist* p);

// 从内存文本自动识别并追加: m3u / TVBox JSON(lives+sites) / 纯文本行
void playlist_load_text(Playlist* p, const char* buf);
// 仅解析 TVBox JSON 里的 "lives":[{name,urls:[..]}]
void playlist_add_json_lives(Playlist* p, const char* json);

// 解析 TVBox 风格 JSON 配置( sites: [{name,url,type}], url 为 m3u/json 地址或内联 Base64)
int  playlist_load_tvbox(Playlist* p, const char* jsonpath);
// 获取不重复分类列表(包含"全部"); 返回分类个数
int  playlist_groups(Playlist* p, char out[][PL_NAMELEN], int maxg);

#endif
