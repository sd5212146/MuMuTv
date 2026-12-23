// MuMu TV - 通用工具: 字符串处理 / Base64 / 简化 JSON 提取
#ifndef MUMU_UTIL_H
#define MUMU_UTIL_H
#include <stddef.h>

// 就地 trim(去掉首尾空白), 返回新起点
char* str_trim(char* s);

// Base64 解码; out 需足够大(>=src长度), 返回写入字节数, 失败 -1
int b64_decode(const char* src, size_t srclen, unsigned char* out, size_t outcap);

// 从 JSON 文本里提取 "key":"value" 的 value(非转义简单场景); 找到返回1并写入 out
int json_get_string(const char* json, const char* key, char* out, size_t outcap);

// 读取整个文件到 malloc 缓冲区(以 NUL 结尾); 失败返回 NULL, *len 可为 NULL
char* read_file(const char* path, size_t* len);

#endif
