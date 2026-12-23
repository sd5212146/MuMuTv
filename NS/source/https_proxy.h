// MuMu TV - 本地 HTTPS 播放代理
// 预编译 ffmpeg 无 https 协议, 也不能运行时注册自定义协议。这里在 127.0.0.1 起一个
// 极简 HTTP 服务, 用 libcurl 把请求转发到真实 https 地址再回灌给 ffmpeg; 直播 m3u8
// 的分片/密钥/MAP 地址会被改写成走本代理, 从而让 ffmpeg 的 hls demuxer 也能播 https。
#ifndef MUMU_HTTPS_PROXY_H
#define MUMU_HTTPS_PROXY_H
#include <stddef.h>

// 启动代理监听(127.0.0.1:port)。成功返回 0。需 net_init 之后调用。
int  proxy_start(int port);
void proxy_stop(void);
// 当前代理监听地址(局域网 IP:端口), 供设置页显示; 未启动时 port 为 0
const char* proxy_host(void);
int  proxy_port(void);
// 预取/缓存状态摘要(供加载界面显示进度, 如 "分片 3/1086 · 缓存 2 · 已下 1234KB"); 返回 1 有待显示内容
int  proxy_status(char* out, int cap);
// 累计下载字节数(单调递增), 供加载屏计算实时网速
unsigned long long proxy_dl_bytes(void);

// 若 url 以 https:// 开头, 生成对应的代理地址写入 out, 返回 1; 否则返回 0(不改写)。
int  proxy_rewrite(const char* url, char* out, size_t outcap);

// 预拉取 m3u8 并改写分片/密钥地址走代理, 缓存到内存。
// 成功返回 0 并将代理内部 URL写入 local (如 "http://127.0.0.1:28501/LOCAL/playlist")，
// ffmpeg 直接拉取本地代理已缓存好的 m3u8 即时返回。失败返回 -1，非 https 或非 m3u8 返回 -2。
int  proxy_prepare_playlist(const char* url, const char* referer, char* local, size_t cap);

#endif
