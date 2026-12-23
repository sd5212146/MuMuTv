// MuMu TV - 网络抓取(libcurl): 下载订阅/配置/m3u 文本
#ifndef MUMU_NET_H
#define MUMU_NET_H
#include <stddef.h>

// 进程启动时调用一次
void net_init(void);
void net_exit(void);

// 抓取 url 内容到 out(以 NUL 结尾), 最多 outcap-1 字节; 返回长度, 失败 -1
long net_fetch(const char* url, char* out, size_t outcap);

#endif
