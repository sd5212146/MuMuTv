// MuMu TV - 调试命令通道(开发版专用): 复用日志 TCP 端口 28500 收文本命令
// 由 Makefile 的 DEBUG_CMD 控制: 1=开发版开启, 0=发布版关闭(相关代码不参与编译, 零开销)
// 协议: 一行一条命令, \n 结尾。支持:
//   KEY A|B|X|Y|L|R|ZL|ZR|UP|DOWN|LEFT|RIGHT|PLUS|MINUS  注入一次按键(走主循环, 等价真人)
//   DUMP        输出当前界面/加载/播放器状态到日志
//   PLAY <url>  直接以该地址开始加载播放
#ifndef MUMU_CMD_H
#define MUMU_CMD_H

#ifndef MUMU_DEBUG_CMD
#define MUMU_DEBUG_CMD 0        // 未由 Makefile 定义时默认关闭(防误开)
#endif

#define CMD_LINE_MAX 192

#if MUMU_DEBUG_CMD
void cmd_feed(const char* data, int len);   // 日志线程收到字节时调用(线程安全)
int  cmd_poll(char* out, int cap);          // 主循环每帧调用: 取一条命令, 返回 1=有/0=无
#endif

#endif
