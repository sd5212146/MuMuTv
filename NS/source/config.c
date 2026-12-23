// MuMu TV - 本地记录实现
#include "config.h"
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

#define DIR_MUMU   "sdmc:/switch/MuMuTV"
#define F_SETTINGS DIR_MUMU "/settings.txt"
#define F_FAV      DIR_MUMU "/fav.txt"
#define F_HIST     DIR_MUMU "/history.txt"
#define F_SUB      DIR_MUMU "/sub.txt"

static int split_tab(char* line, char** a, char** b, char** c)
{
    char* t1 = strchr(line, '\t');
    if (!t1) return 0;
    *t1 = 0;
    char* t2 = strchr(t1+1, '\t');
    if (t2) *t2 = 0;
    *a = line; *b = t1+1; *c = t2 ? t2+1 : (t1+1 + strlen(t1+1));
    return 1;
}

static void load_records(const char* path, RecordList* r)
{
    r->count = 0;
    FILE* fp = fopen(path, "rb");
    if (!fp) return;
    char line[1600];
    while (fgets(line, sizeof(line), fp) && r->count < CF_MAX) {
        size_t l = strlen(line);
        while (l && (line[l-1]=='\n'||line[l-1]=='\r')) line[--l]=0;
        if (!l) continue;
        char *nm, *gr, *ur;
        if (!split_tab(line, &nm, &gr, &ur)) continue;
        Entry* e = &r->items[r->count++];
        snprintf(e->name, sizeof(e->name), "%s", nm);
        snprintf(e->group, sizeof(e->group), "%s", gr);
        snprintf(e->url, sizeof(e->url), "%s", ur);
    }
    fclose(fp);
}

static void save_records(const char* path, const RecordList* r)
{
    FILE* fp = fopen(path, "wb");
    if (!fp) return;
    for (int i = 0; i < r->count; i++)
        fprintf(fp, "%s\t%s\t%s\n", r->items[i].name, r->items[i].group, r->items[i].url);
    fclose(fp);
}

void settings_load(Settings* s)
{
    s->volume = 1.0f;
    s->accent = 0;
    s->auto_next = 1;
    FILE* fp = fopen(F_SETTINGS, "rb");
    if (!fp) return;
    char line[256];
    while (fgets(line, sizeof(line), fp)) {
        char* eq = strchr(line, '=');
        if (!eq) continue;
        *eq = 0;
        float v = atof(eq+1);
        if (!strcmp(line, "volume")) s->volume = v;
        else if (!strcmp(line, "accent")) s->accent = (int)v;
        else if (!strcmp(line, "auto_next")) s->auto_next = (int)v;
    }
    fclose(fp);
    if (s->volume < 0) s->volume = 0;
    if (s->volume > 1) s->volume = 1;
}

void settings_save(const Settings* s)
{
    FILE* fp = fopen(F_SETTINGS, "wb");
    if (!fp) return;
    fprintf(fp, "volume=%.2f\n", (double)s->volume);
    fprintf(fp, "accent=%d\n", s->accent);
    fprintf(fp, "auto_next=%d\n", s->auto_next ? 1 : 0);
    fclose(fp);
}

void fav_load(RecordList* r)  { load_records(F_FAV, r); }
void fav_save(const RecordList* r) { save_records(F_FAV, r); }

int fav_contains(const RecordList* r, const char* url)
{
    for (int i = 0; i < r->count; i++)
        if (strcmp(r->items[i].url, url)==0) return 1;
    return 0;
}

int fav_toggle(RecordList* r, const Channel* c)
{
    for (int i = 0; i < r->count; i++) {
        if (strcmp(r->items[i].url, c->url)==0) {
            // 移除
            for (int j = i; j+1 < r->count; j++) r->items[j] = r->items[j+1];
            r->count--;
            return 0;
        }
    }
    if (r->count < CF_MAX) {
        Entry* e = &r->items[r->count++];
        snprintf(e->name, sizeof(e->name), "%s", c->name);
        snprintf(e->group, sizeof(e->group), "%s", c->group);
        snprintf(e->url, sizeof(e->url), "%s", c->url);
    }
    return 1;
}

void hist_load(RecordList* r) { load_records(F_HIST, r); }
void hist_save(const RecordList* r) { save_records(F_HIST, r); }

void hist_push(RecordList* r, const Channel* c)
{
    // 去重
    for (int i = 0; i < r->count; i++) {
        if (strcmp(r->items[i].url, c->url)==0) {
            for (int j = i; j > 0; j--) r->items[j] = r->items[j-1];
            snprintf(r->items[0].name, sizeof(r->items[0].name), "%s", c->name);
            snprintf(r->items[0].group, sizeof(r->items[0].group), "%s", c->group);
            snprintf(r->items[0].url, sizeof(r->items[0].url), "%s", c->url);
            return;
        }
    }
    if (r->count >= CF_MAX) r->count = CF_MAX - 1; // 挤掉最旧
    for (int j = r->count; j > 0; j--) r->items[j] = r->items[j-1];
    r->count++;
    snprintf(r->items[0].name, sizeof(r->items[0].name), "%s", c->name);
    snprintf(r->items[0].group, sizeof(r->items[0].group), "%s", c->group);
    snprintf(r->items[0].url, sizeof(r->items[0].url), "%s", c->url);
}

void subs_load(SubList* s)
{
    s->count = 0;
    FILE* fp = fopen(F_SUB, "rb");
    if (!fp) return;
    char line[SUB_URLEN];
    while (fgets(line, sizeof(line), fp) && s->count < SUB_MAX) {
        size_t l = strlen(line);
        while (l && (line[l-1]=='\n'||line[l-1]=='\r'||line[l-1]==' ')) line[--l]=0;
        if (!l || line[0]=='#') continue;
        snprintf(s->url[s->count++], SUB_URLEN, "%s", line);
    }
    fclose(fp);
}

void subs_save(const SubList* s)
{
    FILE* fp = fopen(F_SUB, "wb");
    if (!fp) return;
    for (int i = 0; i < s->count; i++) fprintf(fp, "%s\n", s->url[i]);
    fclose(fp);
}

int subs_add(SubList* s, const char* url)
{
    if (!url || !*url) return 0;
    for (int i = 0; i < s->count; i++)
        if (strcmp(s->url[i], url)==0) return 0;
    if (s->count >= SUB_MAX) return 0;
    snprintf(s->url[s->count++], SUB_URLEN, "%s", url);
    return 1;
}
