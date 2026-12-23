// MuMu TV - 调试日志: 同时输出到 stdout(nxlink 可捕获) 和 sdmc:/switch/MuMuTV/log.txt
#ifndef MUMU_LOG_H
#define MUMU_LOG_H
#include <stdio.h>
void log_init(void);
void mlog(const char* fmt, ...);
// 启动 TCP 日志服务(需在 net_init 之后调用); 成功返回0
int  log_net_start(int port);
void log_net_stop(void);
FILE* log_get_fp(void);   // 获取常驻文件句柄(供 LOGFILE 命令读尾部)
void log_reopen(void);    // 恢复到 append 位置
#endif
