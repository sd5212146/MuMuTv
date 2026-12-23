// MuMu TV - main (ASCII source; Chinese via \u escapes)
#include <switch.h>
#include <string.h>
#include <stdio.h>
#include <unistd.h>
#include <errno.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include "gfx.h"
#include "audio.h"
#include "playlist.h"
#include "player.h"
#include "config.h"
#include "net.h"
#include "kbd.h"
#include "log.h"
#include "image.h"
#include "util.h"
#include "vod.h"
#include "https_proxy.h"
#include "cmd.h"
#include "lanweb.h"
#include <switch/applets/swkbd.h>
#include <math.h>

typedef enum { SC_SPLASH, SC_BROWSE, SC_LOADING, SC_PLAYING, SC_KBD, SC_CONFIRM, SC_VOD_EP, SC_LANHELP, SC_SRCMGR, SC_ABOUT } Screen;
typedef enum { TAB_VOD, TAB_SRC, TAB_FAV, TAB_HIST, TAB_SET, TAB_COUNT } Tab;
typedef enum { F_TAB, F_SUB, F_GRID } Focus;      // 三层焦点: 顶栏tab / 分类行 / 内容
#define MUMU_VERSION "0.2.11a"
#define S_SRC   "\u7247\u6e90"
#define S_FAV   "\u6536\u85cf"
#define S_HIST  "\u5386\u53f2"
#define S_SET   "\u8bbe\u7f6e"
#define S_VOD   "\u70b9\u64ad"
static const char* TABS[TAB_COUNT] = { S_VOD, S_SRC, S_FAV, S_HIST, S_SET };
// ---- 主题配色: 参考 MuMuVideo-Open/h700 ui/theme.py 的深色主题, 整套调色板切换 (v0.1.80) ----
// 规则: 背景不用纯黑; panel 比 bg 亮一档; fg 不用纯白; accent 做描边/填充/进度, highlight 做文字强调
typedef struct {
    const char* id;
    const char* name;
    u32 bg, panel, panel_d, fg, text_sub;
    u32 accent, highlight, heart, bar_bg, button;
    // 以下由 theme_apply() 派生
    u32 bg_top, bg_bot, fg2, mute, dim, faint, line, line2;
    u32 panel_hi, accent_d, accent_l, on_accent;
    int is_dark;
} Theme;
#define THEME_N 8
static const Theme THEMES[THEME_N] = {
    // name: 粉白(默认, 来自 h700 pink_white) / 晴日白 / 深林绿 / 墨黑 / 石墨蓝 / 夜紫 / 琥珀棕 / 中性灰
    { "pink_white", "\u7c89\u767d",     0xEFF1F5, 0xFFFFFF, 0xF5F6F9, 0x18191C, 0x5F6673, 0xF4819F, 0xB84A6B, 0xF0688E, 0xE2E6EC, 0xF7F8FA },
    { "daylight",   "\u6674\u65e5\u767d", 0xF1F3F6, 0xFFFFFF, 0xE7EAEF, 0x14171C, 0x4B5462, 0xC0311F, 0x155BB5, 0xD42140, 0xD6DAE1, 0xE4E8EE },
    { "forest",     "\u6df1\u6797\u7eff", 0x0E1512, 0x17211C, 0x121B17, 0xDCEAE1, 0x7E9689, 0x3FB984, 0x7ED9A8, 0xFF7A7A, 0x213028, 0x1E2C25 },
    { "ink",        "\u58a8\u9ed1",     0x0E1116, 0x181E27, 0x131922, 0xE9EDF3, 0x8B95A6, 0xE8574A, 0xF5A623, 0xFF5A5A, 0x262E3B, 0x232B37 },
    { "graphite",   "\u77f3\u58a8\u84dd", 0x101821, 0x1A2532, 0x15202B, 0xDDE7F2, 0x7E90A6, 0x4A9FE8, 0x5BC8E8, 0xFF6B8A, 0x243244, 0x223040 },
    { "plum",       "\u591c\u7d2b",     0x141019, 0x1F1829, 0x1A1422, 0xE8E0F0, 0x9487A6, 0x9B6FE8, 0xE07AC8, 0xFF6B9D, 0x2C2338, 0x291F36 },
    { "amber",      "\u7425\u73c0\u68d5", 0x16110C, 0x221A12, 0x1C150E, 0xF0E4D2, 0xA08B6E, 0xE8A33D, 0xF5C86B, 0xFF6B5A, 0x302519, 0x2B2116 },
    { "slate",      "\u4e2d\u6027\u7070", 0x191B1E, 0x24272B, 0x1E2124, 0xE2E4E7, 0x8A8F97, 0x8E9BAE, 0xC9D2DE, 0xE06C75, 0x2E3238, 0x2B2F35 },
};
static Theme g_th;
static u32 rgb_mix(u32 c1, u32 c2, int pc1)
{
    if (pc1 < 0) pc1 = 0;
    if (pc1 > 100) pc1 = 100;
    u32 r = (((c1 >> 16) & 0xFF) * (u32)pc1 + ((c2 >> 16) & 0xFF) * (u32)(100 - pc1)) / 100;
    u32 g = (((c1 >> 8) & 0xFF) * (u32)pc1 + ((c2 >> 8) & 0xFF) * (u32)(100 - pc1)) / 100;
    u32 b = ((c1 & 0xFF) * (u32)pc1 + (c2 & 0xFF) * (u32)(100 - pc1)) / 100;
    return (r << 16) | (g << 8) | b;
}
static void theme_apply(int idx)
{
    idx %= THEME_N; if (idx < 0) idx += THEME_N;
    g_th = THEMES[idx];
    int bgl = (int)((((g_th.bg >> 16) & 0xFF) * 299 + ((g_th.bg >> 8) & 0xFF) * 587 + (g_th.bg & 0xFF) * 114)) / 1000;
    g_th.is_dark = (bgl < 128);
    // 渐变背景: 顶部略亮/底部略沉
    g_th.bg_top = rgb_mix(g_th.bg, 0xFFFFFF, 95);
    g_th.bg_bot = rgb_mix(g_th.bg, 0x000000, 92);
    g_th.fg2    = rgb_mix(g_th.fg, g_th.bg, 88);            // 次级正文
    g_th.mute   = g_th.text_sub;
    g_th.dim    = rgb_mix(g_th.text_sub, g_th.bg, 80);
    g_th.faint  = rgb_mix(g_th.text_sub, g_th.bg, 55);
    g_th.line   = rgb_mix(g_th.fg, g_th.bg, 9);
    g_th.line2  = rgb_mix(g_th.fg, g_th.bg, 18);
    g_th.panel_hi = rgb_mix(g_th.accent, g_th.panel, 16);   // 聚焦行/选中卡: panel 微染 accent
    g_th.accent_d = g_th.is_dark ? rgb_mix(g_th.accent, 0x000000, 78) : rgb_mix(g_th.accent, 0xFFFFFF, 55);
    g_th.accent_l = rgb_mix(g_th.accent, 0xFFFFFF, 82);     // 亮一档 accent
    int luma = (int)((((g_th.accent >> 16) & 0xFF) * 299 + ((g_th.accent >> 8) & 0xFF) * 587 + (g_th.accent & 0xFF) * 114)) / 1000;
    g_th.on_accent = (luma > 150) ? 0x101010 : 0xF7F5F1;    // 画在 accent 填充上的字/图标
}
// ---- 主题色板宏(运行时取自 g_th, 切主题整套生效) ----
#define C_BG_TOP   (g_th.bg_top)
#define C_BG_BOT   (g_th.bg_bot)
#define C_INK_850  (g_th.panel)
#define C_INK_800  (g_th.panel_d)
#define C_PANEL    (g_th.panel)
#define C_PANEL_D  (g_th.panel_d)
#define C_PANEL_HI (g_th.panel_hi)
#define C_PAPER    (g_th.fg)
#define C_PAPER2   (g_th.fg2)
#define C_MUTE     (g_th.mute)
#define C_DIM      (g_th.dim)
#define C_FAINT    (g_th.faint)
#define C_LINE     (g_th.line)
#define C_LINE2    (g_th.line2)
#define C_BAMBOO   (g_th.accent)
#define C_BAMBOO_D (g_th.accent_d)
#define C_BAMBOO_BG (g_th.panel_d)
#define C_AMBER    (g_th.highlight)
#define C_RED      (g_th.heart)
#define C_BAR_BG   (g_th.bar_bg)
#define C_BUTTON   (g_th.button)
#define C_ON_ACCENT (g_th.on_accent)
#define C_HI       (g_th.highlight)
// 播放器全屏 OSD 固定亮色(永远叠在黑色遮罩/视频上, 不随浅色主题变暗)
#define OSD_TXT   0xFCFAF6
#define OSD_SUB   0xC9C5BD
#define OSD_DIM   0x9E9A92
#define OSD_TRACK 0x3A3733
#define OSD_KNOB  0xFCFAF6
// TVBox 风布局: 顶部分类导航 + 第二行功能入口 + 6x2 竖版海报网格
#define NAV_H    60
#define CHIP_Y   62
#define CHIP_H   46
#define CHIP_BG  0x10151C
#define GRID_X   52
#define GRID_Y   118
#define COLS     6
#define ROWS     2
#define CELL_W   196
#define CELL_H   280
#define IMG_W    176
#define IMG_H    226
#define PAGE     (COLS*ROWS)
// 片源 tab: 点播源卡片列表(2 列 x 6 行, 12 个/页)
#define SRC_COLS 2
#define SRC_ROWS 6
#define SRC_PER  (SRC_COLS*SRC_ROWS)
#define SRC_X    48
#define SRC_Y    122
#define SRC_CW   580
#define SRC_CH   68
#define SRC_GX   24
#define SRC_GY   14
#define SET_N    11         // 设置行: 0音量 1硬解 2自动下一集 3主题色 | 4片源管理 5手机添加片源 6刷新片源 | 7清收藏 8清历史 | 9版本 10设备地址
#define PM_N     12         // 播放控制菜单项数

static PadState  g_pad;
static Screen    g_screen = SC_BROWSE;
static Tab       g_tab = TAB_SRC;
static Playlist  g_pl;
static RecordList g_fav, g_hist;
static Settings  g_set;
static SubList   g_subs;
static Keyboard  g_kbd;
static int  g_sel = 0;
static int  g_prevsel = -1;
static Focus g_focus = F_GRID;
static int  g_set_level = 0;   // 设置层级: 0=分组首页 1=分组内设置行
static int  g_set_grp = 0;     // 当前分组索引
static Tab   g_set_back = TAB_VOD;   // 进入设置前的 tab(B 保存后回到这里)
static float g_vol = 1.0f;
static char   g_toast[96];
static double g_toast_t0 = 0;
static int    g_srcmgr_sel = 0;      // 片源管理屏选中下标
static int   g_paused = 0;
static const char* g_curname = "";
static Player g_player;
// ---- 选集页小窗播放(PiP)与全屏控件状态 (v0.1.79) ----
#define PIP_X   64
#define PIP_Y   40
#define PIP_W   480
#define PIP_H   270
static int    g_player_active = 0;   // g_player 当前已打开
static int    g_pip = 0;             // 1 = 小窗播放(选集页左上)
static int    g_play_ep = -1;        // g_player 正在播的集下标(EP 上下文)
static int    g_play_ep_next = -1;   // vod_play_ep 即将打开的集下标
static int    g_req_pip = 0;         // 置1后下一次 begin_load 成功进小窗
static int    g_load_to_pip = 0;
static int    g_osd = 1;             // 全屏播放控件显示(Y 切换/自动隐藏)
static double g_osd_t0 = 0;
static char   g_osd_msg[48];
static double g_osd_msg_t0 = 0;
static double g_tap_l_t = 0, g_tap_r_t = 0;   // 双击 L/R 切集计时
static double g_dbl_zl_t = 0, g_dbl_zr_t = 0, g_dbl_lb_t = 0, g_dbl_rb_t = 0;   // 双击 ZL/ZR 切分类、LB/RB 切源计时
static int    g_fs_focus = -2;                // 全屏暂停控件焦点: -2未进入 -1进度条 0..6按钮
static int    g_seek_dir = 0;
static double g_seek_t0 = 0, g_seek_last = 0;
static void begin_load(const char* url, const char* headers);
static void switch_tab(Tab t);
static void persist_settings(void);
static void sync_lanweb(void);
static void lan_poll_ops(void);
static void open_lan_help(void);
static void draw_lanhelp(void);
static void draw_vodsrc(void);
static void draw_srcmgr(void);
static void draw_osd_msg(void);
static void vod_delete_source(int idx);
static void vod_ensure_loaded(void);
static void vod_switch_source(int idx);
static void vod_select_cat(int idx);
static void vod_request_cats(const char* api);
static int  vod_cats_pending(void);
static void vod_poll_cats(void);
static void toast(const char* msg);
static char load_url[PL_URLEN], load_hdr[PL_URLEN];
static char g_fetchbuf[3 << 20];
// 加载器工作线程状态(SC_LOADING): player_open 在工作线程跑, 主循环负责动画+按键
static volatile int g_open_started = 0;
static volatile int g_open_done = 0;
static volatile int g_open_rc = -1;
static int          g_open_has_th = 0;
static pthread_t    g_open_th;
static Screen       g_back_screen = SC_BROWSE;   // 播放失败/退出后返回的屏幕
static Screen       g_confirm_back = SC_BROWSE;   // 退出确认取消后回到的屏幕(从 VOD 或 BROWSE 进入)

// ---- VOD 点播状态 ----
static VodSource g_vsrc[VOD_MAXSRC];
static int  g_vsrcn = 0;          // 源总数(内置+自加)
static int  g_vsrc_builtin_n = 0;  // 内置源数量(g_vsrc 前缀)
static int  g_vsrci = 0;          // 当前源下标
static int  g_vsrc_def_done = 0;  // 是否已设默认源(无尽资源)
static VodCat g_vcat[VOD_MAXCAT];
static int  g_vcatn = 0;
static int  g_vcati = 0;          // 当前分类(0=首个)
static VodItem g_vitem[VOD_MAXITEM];
static int  g_vitemn = 0;
static int  g_vpage = 1, g_vpagecnt = 1;
static int  g_vsel = 0;           // 网格选中
static int  g_vesel = 0;          // 选集列表选中
static VodEp g_vep[VOD_MAXEP];
static int  g_vepn = 0;
static char g_vname[VOD_NAMELEN] = "";   // 当前影片名
static VodDetail g_vdetail;              // 当前影片详情(选集页显示简介/主演等)
static char g_vfrom[VOD_FROM];           // 详情 vod_play_from(多线路名)
static char g_vplay[VOD_PLAY];           // 详情 vod_play_url(多线路集)
static int  g_vline = 0;                 // 当前线路(可用线序号)
static int  g_vline_n = 1;               // 可用线路数
static char g_vd_meta[512];              // "2026 · 中国大陆 · 剧情片 · 主演 ..."
static char g_vd_l1[1024], g_vd_l2[1024], g_vd_l3[1024]; // 简介前三行(预先切好, 绘制时直接画)
static char g_vkw[64] = "";            // 搜索关键词(非空 = SC_VOD 处于搜索结果模式)
static int  g_pmenu = 0;               // 播放控制菜单开关(Y)
static int  g_pmenu_sel = 0;
// splash state
static double g_splash_t0 = 0.0;
static char   g_splash_status[128] = "";
static Image  g_logo = {NULL, 0, 0};   // loaded from sdmc:/switch/MuMuTV/icon.jpg
static volatile int g_splash_alive = 0;
static pthread_t    g_splash_th;
static inline double now_sec(void) { return (double)armGetSystemTick() / (double)armGetSystemTickFreq(); }

static u32 accent(void) { return g_th.accent; }
static u32 accent_hi(void) { return g_th.highlight; }             // 文字强调用(高对比)
static u32 accent_dim(void) { return g_th.accent_d; }               // 外发光/转圈暗部
static int draw_tab_text(int x, int ybase, const char* label, int pt, int on, int hot);   // 定义在 draw_nav 前

// ---------- splash / loading helpers ----------
static void load_logo(void)
{
    size_t len = 0;
    char* data = read_file("sdmc:/switch/MuMuTV/icon.jpg", &len);
    if (data && len > 0) {
        img_decode_mem((unsigned char*)data, len, &g_logo);
        free(data);
    }
}

// 启动页: 竖向渐变 + 2px 黑边 + 圆角 Logo(200, 18% 圆角) + 白色应用名 + 副标题 + 底部版本/加载状态
// 配色取自 NS/icon.jpg 采样主色(蓝色系, hue~210): 顶部亮蓝 #1180D0, 底部深蓝 #052A4E
static void draw_splash(void)
{
    int cx = GFX_WIDTH / 2;
    gfxBegin();
    gfxGradient(0, 0, GFX_WIDTH, GFX_HEIGHT, 0x1180D0, 0x052A4E);
    // 四周 2px 黑边(别让亮色顶满屏幕四边, h700 同款)
    gfxRect(0, 0, GFX_WIDTH, 2, 0x000000);
    gfxRect(0, GFX_HEIGHT - 2, GFX_WIDTH, 2, 0x000000);
    gfxRect(0, 2, 2, GFX_HEIGHT - 4, 0x000000);
    gfxRect(GFX_WIDTH - 2, 2, 2, GFX_HEIGHT - 4, 0x000000);

    // Logo: 200x200, 18% 圆角透明, 中心略偏上(h/2 - 30)
    int lsz = 200, lyc = GFX_HEIGHT / 2 - 30;
    if (g_logo.rgba) {
        gfxImageRound(cx - lsz / 2, lyc - lsz / 2, lsz, lsz, g_logo.rgba, g_logo.w, g_logo.h, 0, lsz * 18 / 100);
    } else {
        gfxRoundRect(cx - 90, lyc - 90, 180, 180, 32, 0xFCFAF6);
        const char* mm = "M";
        int mw = gfx_text_w_size(mm, 84);
        gfxTextSize(cx - mw / 2, lyc + 30, mm, 0x0A5A96, 84);
    }

    // 应用名 40pt 白字
    const char* title = "MuMu TV";
    int tw = gfx_text_w_size(title, 40);
    gfxTextSize(cx - tw / 2, GFX_HEIGHT / 2 + 126, title, 0xFFFFFF, 40);

    // 副标题 16pt #E3F2FD
    const char* sub = "MuMu \u89c6\u9891 \u00b7 Switch \u7248";
    int sw2 = gfx_text_w_size(sub, 16);
    gfxTextSize(cx - sw2 / 2, GFX_HEIGHT / 2 + 164, sub, 0xE3F2FD, 16);

    // 底部状态(初始化步骤, 对应 h700 的扫描提示位置 h-44)
    if (g_splash_status[0]) {
        int stw = gfx_text_w_size(g_splash_status, 15);
        gfxTextSize(cx - stw / 2, GFX_HEIGHT - 44, g_splash_status, 0xE3F2FD, 15);
    }

    // 版本号 13pt #BBDEFB 底部居中(h - 20)
    char ver[32]; snprintf(ver, sizeof(ver), "v%s", MUMU_VERSION);
    int vw = gfx_text_w_size(ver, 13);
    gfxTextSize(cx - vw / 2, GFX_HEIGHT - 20, ver, 0xBBDEFB, 13);

    gfxPresent();
}

// background thread keeps drawing splash frames
static void* splash_thread(void* arg) {
    (void)arg;
    while (g_splash_alive) {
        draw_splash();
        usleep(60000);  // ~16fps
    }
    return NULL;
}
static void splash_start(void) {
    g_splash_alive = 1;
    pthread_create(&g_splash_th, NULL, splash_thread, NULL);
}
static void splash_stop(void) {
    g_splash_alive = 0;
    pthread_join(g_splash_th, NULL);
}

static void splash_status(const char* msg)
{
    snprintf(g_splash_status, sizeof(g_splash_status), "%s", msg);
    // no need to draw here -- the background thread is already animating
}

// ---- 通用动态遮罩: 后台线程持续刷帧, 主线程可安全阻塞在网络调用 ----
static volatile int g_busy_alive = 0;
static pthread_t    g_busy_th;
static char         g_busy_msg[128] = "";
static double       g_busy_t0 = 0;
static volatile int g_busy_cancellable = 0;
// 网速采样(draw_busy 逐帧采: 累计下载字节差 / 时间差)
static double g_spd_t = 0;
static unsigned long long g_spd_b = 0;
static double g_spd_bps = 0;
static int g_spd_init = 0;

static void draw_busy(const char* msg)
{
    double elapsed = now_sec() - g_busy_t0;
    int cx = GFX_WIDTH / 2;
    gfxBegin();
    gfxGradient(0, 0, GFX_WIDTH, GFX_HEIGHT, C_BG_TOP, C_BG_BOT);

    if (msg && msg[0]) {
        char fit[VOD_NAMELEN];
        gfx_text_fit(msg, GFX_WIDTH - 200, fit, sizeof(fit));
        int nw = gfx_text_w(fit);
        gfxTextSize(cx - nw/2, 330, fit, C_PAPER, 26);
    }
    // 旋转光圈
    {
        int sy = 400;
        for (int i = 0; i < 10; i++) {
            double angle = (double)i * 0.6283 - elapsed * 5.0;
            int dx = cx + (int)(26.0 * __builtin_cos(angle));
            int dy = sy + (int)(26.0 * __builtin_sin(angle));
            int phase = (i + (int)(elapsed * 12)) % 10;
            u32 c = (phase < 3) ? C_LINE2 : (phase < 6) ? accent_dim() : accent();
            gfxRoundRect(dx - 4, dy - 4, 8, 8, 4, c);
        }
    }
    const char* tip = g_busy_cancellable
        ? "\u6b63\u5728\u52a0\u8f7d... \u6309 B \u53d6\u6d88"   // 正在加载... 按 B 取消
        : "\u8bf7\u7a0d\u5019...";                              // 请稍候...
    int tw2 = gfx_text_w_size(tip, 16);
    gfxTextSize(cx - tw2/2, 460, tip, C_DIM, 16);
    {   // 缓存/预取进度(分片 x/y · 缓存 n · 已下 xxKB)
        char ps[128];
        if (proxy_status(ps, sizeof(ps))) {
            int pw = gfx_text_w_size(ps, 15);
            gfxTextSize(cx - pw / 2, 492, ps, C_DIM, 15);
        }
    }
    {   // 实时网速(累计下载字节差 / 时间差, 轻度平滑)
        double t = now_sec();
        unsigned long long b = proxy_dl_bytes();
        if (!g_spd_init) { g_spd_init = 1; g_spd_t = t; g_spd_b = b; g_spd_bps = 0; }
        double dt = t - g_spd_t;
        if (dt >= 0.4) {
            double inst = (double)(b - g_spd_b) / dt;
            g_spd_bps = g_spd_bps * 0.4 + inst * 0.6;
            g_spd_t = t; g_spd_b = b;
        }
        char sb[64];
        if (g_spd_bps >= 1048576.0) snprintf(sb, sizeof(sb), "\u7f51\u901f %.2f MB/s", g_spd_bps / 1048576.0);
        else snprintf(sb, sizeof(sb), "\u7f51\u901f %.0f KB/s", g_spd_bps / 1024.0);
        int sw = gfx_text_w_size(sb, 15);
        gfxTextSize(cx - sw / 2, 524, sb, accent_hi(), 15);
    }
    gfxPresent();
}

static void* busy_thread(void* arg)
{
    (void)arg;
    while (g_busy_alive) { draw_busy(g_busy_msg); usleep(60000); }
    return NULL;
}
static void busy_start(const char* msg)
{
    snprintf(g_busy_msg, sizeof(g_busy_msg), "%s", msg ? msg : "");
    g_busy_t0 = now_sec();
    g_spd_init = 0;
    g_busy_alive = 1;
    draw_busy(g_busy_msg);
    pthread_create(&g_busy_th, NULL, busy_thread, NULL);
}
static void busy_stop(void)
{
    g_busy_alive = 0;
    pthread_join(g_busy_th, NULL);
}

// 通用底部提示条: 细分隔线 + 小号灰字 + 右下角 "MuMu TV vX" 落款
static void draw_hintbar(const char* hint)
{
    gfxRect(0, GFX_HEIGHT - 40, GFX_WIDTH, 1, C_LINE);
    char ver[48];
    snprintf(ver, sizeof(ver), "MuMu TV  v%s", MUMU_VERSION);
    int vw = gfx_text_w_size(ver, 13);
    gfxTextSize(GFX_WIDTH - 24 - vw, GFX_HEIGHT - 12, ver, C_FAINT, 13);
    int maxpx = GFX_WIDTH - 48 - vw - 24;
    char hf[256];
    gfx_text_fit(hint, (int)(maxpx * 22.0 / 15.0), hf, sizeof(hf));
    gfxTextSize(24, GFX_HEIGHT - 12, hf, C_DIM, 15);
}

static int view_count(void)
{
    if (g_tab == TAB_SRC) return g_vsrcn;     // 片源 tab = 点播源列表
    return (g_tab == TAB_FAV) ? g_fav.count : (g_tab == TAB_HIST) ? g_hist.count : 0;
}
static const char* view_name(int i)
{
    RecordList* r = (g_tab == TAB_FAV) ? &g_fav : &g_hist;
    return r->items[i].name;
}
static const char* view_logo(int i)
{
    (void)i;
    return "";
}
static int view_channel(Channel* out)
{
    RecordList* r = (g_tab == TAB_FAV) ? &g_fav : &g_hist;
    if (g_sel < 0 || g_sel >= r->count) return 0;
    memset(out, 0, sizeof(*out));
    snprintf(out->name, sizeof(out->name), "%s", r->items[g_sel].name);
    snprintf(out->url, sizeof(out->url), "%s", r->items[g_sel].url);
    snprintf(out->group, sizeof(out->group), "%s", r->items[g_sel].group);
    return 1;
}
static void on_tab_change(void)
{
    g_sel = 0; g_prevsel = -1;
}
static void refresh_sources(void)
{
    playlist_clear(&g_pl);
    playlist_load_default(&g_pl);
    mlog("local loaded: %d channels", g_pl.count);
    for (int i = 0; i < g_subs.count; i++) {
        long n = net_fetch(g_subs.url[i], g_fetchbuf, sizeof(g_fetchbuf));
        mlog("sub[%d] fetch %ld bytes : %s", i, n, g_subs.url[i]);
        if (n > 0) { int before = g_pl.count; playlist_load_text(&g_pl, g_fetchbuf); mlog("  -> +%d channels", g_pl.count - before); }
    }
}
// 手机管理页(lanweb)状态快照同步
static void sync_lanweb(void)
{
    static const char* names[LANWEB_MAX_VOD];
    static const char* apis[LANWEB_MAX_VOD];
    static const char* subs[LANWEB_MAX_SUB];
    int n = g_vsrcn;
    if (n > LANWEB_MAX_VOD) n = LANWEB_MAX_VOD;
    for (int i = 0; i < n; i++) { names[i] = g_vsrc[i].name; apis[i] = g_vsrc[i].api; }
    int sn = g_subs.count;
    if (sn > LANWEB_MAX_SUB) sn = LANWEB_MAX_SUB;
    for (int i = 0; i < sn; i++) subs[i] = g_subs.url[i];
    lanweb_sync(g_vsrc_builtin_n, names, apis, n, subs, sn);
}
// 取出手机网页提交的增删操作并应用(主循环每帧轮询)
static void lan_poll_ops(void)
{
    int type;
    char name[LANWEB_NAME_LEN], url[LANWEB_URL_LEN];
    int changed = 0, del_vod = 0;
    while (lanweb_poll_op(&type, name, sizeof(name), url, sizeof(url))) {
        mlog("lanweb op=%d name='%s' url=%s", type, name, url);
        if (type == 0) {                         // 添加点播源
            if (vod_add_user(g_vsrc, &g_vsrcn, VOD_MAXSRC, name, url)) {
                vod_save_user(g_vsrc + g_vsrc_builtin_n, g_vsrcn - g_vsrc_builtin_n);
                mlog("vod source added via lanweb: %s (total %d)", g_vsrc[g_vsrcn - 1].name, g_vsrcn);
                changed = 1;
            }
        } else if (type == 1) {                  // 删除自定义点播源
            for (int i = g_vsrc_builtin_n; i < g_vsrcn; i++) {
                if (strcmp(g_vsrc[i].api, url) == 0) {
                    for (int j = i; j + 1 < g_vsrcn; j++) g_vsrc[j] = g_vsrc[j + 1];
                    g_vsrcn--;
                    vod_save_user(g_vsrc + g_vsrc_builtin_n, g_vsrcn - g_vsrc_builtin_n);
                    if (g_vsrci >= g_vsrcn) g_vsrci = g_vsrcn ? g_vsrcn - 1 : 0;
                    g_vcati = 0; g_vpage = 1; g_vsel = 0; g_vcatn = 0; g_vitemn = 0;
                    mlog("vod source deleted via lanweb: %s (total %d)", url, g_vsrcn);
                    changed = 1; del_vod = 1;
                    break;
                }
            }
        } else if (type == 2) {                  // 添加订阅
            if (subs_add(&g_subs, url)) {
                subs_save(&g_subs);
                refresh_sources();
                mlog("sub added via lanweb: %s", url);
                changed = 1;
            }
        } else if (type == 3) {                  // 删除订阅
            for (int i = 0; i < g_subs.count; i++) {
                if (strcmp(g_subs.url[i], url) == 0) {
                    for (int j = i; j + 1 < g_subs.count; j++) memcpy(g_subs.url[j], g_subs.url[j + 1], SUB_URLEN);
                    g_subs.count--;
                    subs_save(&g_subs);
                    refresh_sources();
                    mlog("sub deleted via lanweb: %s", url);
                    changed = 1;
                    break;
                }
            }
        }
    }
    if (changed) sync_lanweb();
    // 删源时若正在看点播网格: 立刻重拉分类/片单(避免停在空白)
    if (del_vod && g_screen == SC_BROWSE && g_tab == TAB_VOD && g_vsrcn > 0) {
        g_focus = F_GRID;
        vod_ensure_loaded();
    }
}
static int input_text_sys(const char* guide, const char* initial, char* out, size_t cap)
{
    SwkbdConfig c;
    Result rc = swkbdCreate(&c, 0);
    if (R_FAILED(rc)) return -1;
    swkbdConfigMakePresetDefault(&c);
    swkbdConfigSetType(&c, SwkbdType_QWERTY);
    swkbdConfigSetGuideText(&c, guide);
    swkbdConfigSetLeftOptionalSymbolKey(&c, ".");
    swkbdConfigSetRightOptionalSymbolKey(&c, "/");
    if (initial) swkbdConfigSetInitialText(&c, initial);
    out[0] = 0;
    rc = swkbdShow(&c, out, cap);
    swkbdClose(&c);
    if (R_FAILED(rc)) return 0;
    return out[0] ? 1 : 0;
}
// 无协议前缀时补 http://
static void norm_url_inplace(char* url, size_t cap)
{
    if (cap < 9) return;
    if (strncmp(url, "http://", 7) != 0 && strncmp(url, "https://", 8) != 0) {
        size_t l = strlen(url);
        if (l > cap - 8) l = cap - 8;
        url[l] = 0;
        memmove(url + 7, url, l + 1);
        memcpy(url, "http://", 7);
    }
}
static void prompt_subscription(void)
{
    char url[SUB_URLEN] = {0};
    int r = input_text_sys("URL http://", "", url, sizeof(url));
    if (r == 1 && url[0]) {
        norm_url_inplace(url, sizeof(url));
        if (subs_add(&g_subs, url)) { subs_save(&g_subs); refresh_sources(); mlog("sub added: %s", url); }
        sync_lanweb();
    }
}

// 添加自定义点播源(苹果CMS API): 名字默认取 host, 存 vodsources.txt
static void prompt_vod_source(void)
{
    char url[512] = {0};
    int r = input_text_sys("API \u5730\u5740 http://", "", url, sizeof(url));   // API 地址 http://
    if (r != 1 || !url[0]) return;
    norm_url_inplace(url, sizeof(url));
    char name[64] = "custom";
    const char* sep = strstr(url, "://");
    const char* hs = sep ? sep + 3 : url;
    size_t k = 0;
    while (hs[k] && hs[k] != '/' && k < sizeof(name) - 1) { name[k] = hs[k]; k++; }
    name[k] = 0;
    if (vod_add_user(g_vsrc, &g_vsrcn, VOD_MAXSRC, name, url)) {
        vod_save_user(g_vsrc + g_vsrc_builtin_n, g_vsrcn - g_vsrc_builtin_n);
        mlog("vod source added: %s (total %d)", name, g_vsrcn);
    } else {
        mlog("vod source add failed (dup or invalid): %s", url);
    }
    sync_lanweb();
}

/* ================= VOD 点播 ================= */
#define VOD_GRID_Y 100
#define ECOLS 6
#define EROWS 4

static void vod_load_sources(void)
{
    g_vsrcn = vod_builtin(g_vsrc, VOD_MAXSRC - 1);
    g_vsrc_builtin_n = g_vsrcn;
    g_vsrcn += vod_load_user(g_vsrc + g_vsrcn, VOD_MAXSRC - g_vsrcn);
    if (!g_vsrc_def_done) {                 // 首次加载: 默认片源用无尽资源(v0.1.81 用户要求)
        g_vsrc_def_done = 1;
        for (int i = 0; i < g_vsrcn; i++) {
            if (!strcmp(g_vsrc[i].key, "wujin")) { g_vsrci = i; break; }
        }
    }
    if (g_vsrci >= g_vsrcn) g_vsrci = 0;
    mlog("vod sources: %d (builtin %d) cur=%d", g_vsrcn, g_vsrc_builtin_n, g_vsrci);
}

static void vod_prefetch_pics(void)
{
    img_prefetch_clear();               // 新一页/新源: 丢掉旧的待下载队列, 优先当前页
    for (int i = 0; i < g_vitemn; i++)
        if (g_vitem[i].pic[0]) img_prefetch(g_vitem[i].pic);
}

/* ============ 片单页缓存 + 后台加载(翻页秒切/不弹全屏) ============ */
#define VC_N 6
typedef struct {
    int  used;
    int  seq;
    char api[VOD_URLLEN];
    int  tid, page;
    int  count, pagecount;
    VodItem items[VOD_MAXITEM];
} VodPageCache;
static VodPageCache g_vcache[VC_N];
static int g_vcache_seq = 0;
static pthread_mutex_t g_vfm = PTHREAD_MUTEX_INITIALIZER;   // 保护 g_vcache + 任务槽
static pthread_t g_vbg_th;
static volatile int g_vbg_run = 0;
static int  g_vf_has = 0;                                   // 后台任务槽(最新覆盖)
static char g_vf_api[VOD_URLLEN];
static int  g_vf_tid = 0, g_vf_page = 0;
static int  g_vf_busy = 0;
static int  g_vpending = 0;                                 // 片单待应用(主循环轮询)
static char g_vp_api[VOD_URLLEN];
static int  g_vp_tid = 0, g_vp_page = 0;
// 分类异步加载: 切源立即响应, bg 线程拉分类 → 主循环 vod_poll_cats() 应用
static int g_cf_req = 0;                 // 0空闲 1排队 2完成待应用 3运行中
static unsigned g_cf_seq = 0, g_cf_done_seq = 0;
static char g_cf_api[VOD_URLLEN];
static VodCat g_cf_cats[VOD_MAXCAT];
static int g_cf_n = 0;
static pthread_mutex_t g_cfm = PTHREAD_MUTEX_INITIALIZER;

static int vcache_take(const char* api, int tid, int page, VodItem* out, int* count, int* pagecount)
{
    pthread_mutex_lock(&g_vfm);
    for (int i = 0; i < VC_N; i++) {
        VodPageCache* c = &g_vcache[i];
        if (c->used && c->tid == tid && c->page == page && !strcmp(c->api, api)) {
            int n = c->count;
            memcpy(out, c->items, sizeof(VodItem) * (size_t)n);
            *count = n;
            *pagecount = c->pagecount;
            c->seq = ++g_vcache_seq;
            pthread_mutex_unlock(&g_vfm);
            return 1;
        }
    }
    pthread_mutex_unlock(&g_vfm);
    return 0;
}
static void vcache_put(const char* api, int tid, int page, const VodItem* items, int count, int pagecount)
{
    if (count <= 0) return;
    if (count > VOD_MAXITEM) count = VOD_MAXITEM;
    pthread_mutex_lock(&g_vfm);
    int slot = -1;
    for (int i = 0; i < VC_N; i++) {
        VodPageCache* c = &g_vcache[i];
        if (c->used && c->tid == tid && c->page == page && !strcmp(c->api, api)) { slot = i; break; }
        if (!c->used && slot < 0) slot = i;
    }
    if (slot < 0) {                       // 全满: 淘汰最久未用
        int oldest = g_vcache[0].seq;
        slot = 0;
        for (int i = 1; i < VC_N; i++) if (g_vcache[i].seq < oldest) { oldest = g_vcache[i].seq; slot = i; }
    }
    VodPageCache* c = &g_vcache[slot];
    snprintf(c->api, sizeof(c->api), "%s", api);
    c->tid = tid; c->page = page; c->count = count; c->pagecount = pagecount;
    memcpy(c->items, items, sizeof(VodItem) * (size_t)count);
    c->seq = ++g_vcache_seq;
    c->used = 1;
    pthread_mutex_unlock(&g_vfm);
}
static void* vod_bg_thread(void* arg)
{
    (void)arg;
    static VodItem tmp[VOD_MAXITEM];
    while (g_vbg_run) {
        // 1) 分类任务优先(切源/刷新)
        char capi[VOD_URLLEN]; unsigned cseq = 0; int takec = 0;
        pthread_mutex_lock(&g_cfm);
        if (g_cf_req == 1) {
            cseq = g_cf_seq;
            snprintf(capi, sizeof(capi), "%s", g_cf_api);
            g_cf_req = 3;
            takec = 1;
        }
        pthread_mutex_unlock(&g_cfm);
        if (takec) {
            static VodCat ctmp[VOD_MAXCAT];
            int cn = vod_fetch_cats(capi, ctmp, VOD_MAXCAT - 1);
            if (cn < 0) cn = 0;
            if (cn > VOD_MAXCAT - 1) cn = VOD_MAXCAT - 1;
            pthread_mutex_lock(&g_cfm);
            if (cseq == g_cf_seq) {
                memcpy(g_cf_cats, ctmp, sizeof(VodCat) * (size_t)cn);
                g_cf_n = cn;
                g_cf_done_seq = cseq;
                g_cf_req = 2;               // 完成待主循环应用
            } else {
                g_cf_req = 1;               // 运行期间来了新请求: 接着取新的
            }
            pthread_mutex_unlock(&g_cfm);
            continue;
        }
        char api[VOD_URLLEN]; int tid = 0, page = 0, hw = 0;
        pthread_mutex_lock(&g_vfm);
        if (g_vf_has) {
            snprintf(api, sizeof(api), "%s", g_vf_api);
            tid = g_vf_tid; page = g_vf_page;
            g_vf_has = 0; g_vf_busy = 1;
            hw = 1;
        }
        pthread_mutex_unlock(&g_vfm);
        if (!hw) { usleep(30000); continue; }
        int pc = 1;
        int n = vod_fetch_list(api, tid, page, tmp, VOD_MAXITEM, &pc);
        if (n > 0) vcache_put(api, tid, page, tmp, n, pc);
        pthread_mutex_lock(&g_vfm);
        g_vf_busy = 0;
        pthread_mutex_unlock(&g_vfm);
    }
    return NULL;
}
static void vod_bg_ensure(void)
{
    if (g_vbg_run) return;
    g_vbg_run = 1;
    if (pthread_create(&g_vbg_th, NULL, vod_bg_thread, NULL) != 0) g_vbg_run = 0;
    else mlog("vod bg thread started");
}
// 分类异步请求: 立即返回, bg 线程拉取, 主循环 vod_poll_cats() 应用
static void vod_request_cats(const char* api)
{
    if (!api || !api[0]) return;
    vod_bg_ensure();
    pthread_mutex_lock(&g_cfm);
    g_cf_seq++;
    snprintf(g_cf_api, sizeof(g_cf_api), "%s", api);
    if (g_cf_req != 3) g_cf_req = 1;
    pthread_mutex_unlock(&g_cfm);
}
static int vod_cats_pending(void)
{
    pthread_mutex_lock(&g_cfm);
    int p = (g_cf_req != 0);
    pthread_mutex_unlock(&g_cfm);
    return p;
}
static void vod_prefetch_task(const char* api, int tid, int page)
{
    if (page < 1 || tid < 0) return;
    vod_bg_ensure();
    pthread_mutex_lock(&g_vfm);
    g_vf_tid = tid; g_vf_page = page;
    snprintf(g_vf_api, sizeof(g_vf_api), "%s", api);
    g_vf_has = 1;
    pthread_mutex_unlock(&g_vfm);
}
static void vod_apply_items(const VodItem* items, int n, int pc)
{
    if (n < 0) n = 0;
    if (n > VOD_MAXITEM) n = VOD_MAXITEM;
    memcpy(g_vitem, items, sizeof(VodItem) * (size_t)n);
    g_vitemn = n;
    if (pc > 0) g_vpagecnt = pc;
    if (g_vsel >= g_vitemn) g_vsel = g_vitemn ? g_vitemn - 1 : 0;
    vod_prefetch_pics();
}

static void vod_do_items(void)
{
    if (g_vkw[0]) {                       // 搜索: 同步 busy(低频, 保持原行为)
        busy_start("\u641c\u7d22\u4e2d...");
        int n = vod_search(g_vsrc[g_vsrci].api, g_vkw, g_vpage, g_vitem, VOD_MAXITEM, &g_vpagecnt);
        busy_stop();
        g_vitemn = n > 0 ? n : 0;
        if (g_vsel >= g_vitemn) g_vsel = g_vitemn ? g_vitemn - 1 : 0;
        vod_prefetch_pics();
        return;
    }
    const char* api = g_vsrc[g_vsrci].api;
    int tid = g_vcat[g_vcati].id;
    static VodItem itmp[VOD_MAXITEM];
    int cnt = 0, pc = 0;
    if (vcache_take(api, tid, g_vpage, itmp, &cnt, &pc)) {      // 命中缓存: 秒切
        vod_apply_items(itmp, cnt, pc);
        g_vpending = 0;
        vod_prefetch_task(api, tid, g_vpage + 1);              // 提前缓存下一页
        mlog("vod page %d cache HIT (%d)", g_vpage, cnt);
        return;
    }
    // 未命中: 交给后台线程(不冻结界面, draw_vod 画小转圈), 主循环轮询应用
    g_vp_tid = tid; g_vp_page = g_vpage;
    snprintf(g_vp_api, sizeof(g_vp_api), "%s", api);
    g_vpending = 1;
    vod_prefetch_task(api, tid, g_vpage);
    mlog("vod page %d miss -> bg fetch tid=%d", g_vpage, tid);
}

// 应用后台拉到的分类结果, 并接着拉片单(主循环每帧轮询)
static void vod_poll_cats(void)
{
    static VodCat tmpc[VOD_MAXCAT];
    int n = -1;
    pthread_mutex_lock(&g_cfm);
    if (g_cf_req == 2 && g_cf_done_seq == g_cf_seq) {
        n = g_cf_n;
        if (n > VOD_MAXCAT - 1) n = VOD_MAXCAT - 1;
        memcpy(tmpc, g_cf_cats, sizeof(VodCat) * (size_t)n);
        g_cf_req = 0;
    }
    pthread_mutex_unlock(&g_cfm);
    if (n < 0) return;
    g_vcatn = 1;
    g_vcat[0].id = 0;
    snprintf(g_vcat[0].name, sizeof(g_vcat[0].name), "\u5168\u90e8");   // 全部
    for (int i = 0; i < n && g_vcatn < VOD_MAXCAT; i++) g_vcat[g_vcatn++] = tmpc[i];
    if (g_vcati >= g_vcatn) g_vcati = 0;
    mlog("vod cats applied n=%d", g_vcatn);
    vod_do_items();
}

// 选择分类: 立即高亮切换, 旧片单先清空(命中缓存秒出 / 否则小加载动画)
static void vod_select_cat(int idx)
{
    if (idx < 0 || idx >= g_vcatn) return;
    g_vcati = idx; g_vpage = 1; g_vsel = 0;
    g_vitemn = 0; g_vpending = 0;
    vod_do_items();
}

// 切换当前点播源: 立即切源(清空内容+请求分类), 不阻塞主循环; LB/RB 与片源列表共用
static void vod_switch_source(int idx)
{
    if (idx < 0 || idx >= g_vsrcn) return;
    g_vsrci = idx;
    g_vkw[0] = 0;                        // 退出搜索态, 回到分类片单
    g_vcati = 0; g_vpage = 1; g_vsel = 0;
    g_vcatn = 0; g_vitemn = 0; g_vpending = 0;
    vod_request_cats(g_vsrc[idx].api);
}

// 删除一个自定义点播源(内置源不可删); 清掉缓存, 下次进点播重新加载
static void vod_delete_source(int idx)
{
    if (idx < g_vsrc_builtin_n || idx >= g_vsrcn) return;
    mlog("vod source deleted: %s (total %d)", g_vsrc[idx].api, g_vsrcn - 1);
    for (int j = idx; j + 1 < g_vsrcn; j++) g_vsrc[j] = g_vsrc[j + 1];
    g_vsrcn--;
    if (idx < g_vsrci) g_vsrci--;
    if (g_vsrci >= g_vsrcn) g_vsrci = g_vsrcn ? g_vsrcn - 1 : 0;
    vod_save_user(g_vsrc + g_vsrc_builtin_n, g_vsrcn - g_vsrc_builtin_n);
    g_vkw[0] = 0; g_vcati = 0; g_vpage = 1; g_vsel = 0;
    g_vcatn = 0; g_vitemn = 0; g_vpending = 0;
    sync_lanweb();
}

// 统一主页中点播 tab 的懒加载: 首次进入才拉分类/片单, 之后保留状态
static void vod_ensure_loaded(void)
{
    if (g_vsrcn == 0) vod_load_sources();
    if (g_vsrcn == 0) return;
    vod_bg_ensure();
    img_prefetch_pause(0);
    if (g_vcatn == 0 && !vod_cats_pending()) vod_request_cats(g_vsrc[g_vsrci].api);
    else if (g_vcatn > 0 && g_vitemn == 0 && !g_vpending) vod_do_items();
}

// 设置改动立即写盘(含音量)
static void persist_settings(void)
{
    g_set.volume = g_vol;
    settings_save(&g_set);
}

// 底部中转提示(2 秒后消失; 由 draw_browse 绘制)
static void toast(const char* msg)
{
    snprintf(g_toast, sizeof(g_toast), "%s", msg ? msg : "");
    g_toast_t0 = now_sec();
}
// 双击判定: 0.45s 内再次按下返回1(用于防误触切源/切分类, v0.1.82)
static int is_dbl_tap(double* t, double now)
{
    if (*t > 0 && now - *t < 0.45) { *t = 0; return 1; }
    *t = now;
    return 0;
}
// 全屏播放 OSD 中央短提示(快进/切集反馈)
static void osd_msg(const char* msg)
{
    snprintf(g_osd_msg, sizeof(g_osd_msg), "%s", msg ? msg : "");
    g_osd_msg_t0 = now_sec();
}

static int tab_has_sub(void)
{
    return (g_tab == TAB_VOD);          // 仅点播 tab 有分类行
}

// 统一切换主页 tab: 进入设置记住来源页, 离开设置先写盘; 点播 tab 按需加载
static void switch_tab(Tab t)
{
    if (t < 0 || t >= TAB_COUNT) return;
    if (t == g_tab) return;
    if (t == TAB_SET) { g_set_back = g_tab; g_set_level = 0; }
    if (g_tab == TAB_SET) persist_settings();
    g_tab = t;
    g_sel = 0; g_prevsel = -1;
    g_focus = F_GRID;
    if (t == TAB_VOD) {
        vod_ensure_loaded();
    } else if (t == TAB_SRC) {
        g_sel = g_vsrci;                // 进入片源列表时高亮当前源
        if (g_sel >= g_vsrcn) g_sel = 0;
    }
    mlog("tab -> %d", (int)t);
}

// 去 html 标签/折叠空白(vod_content 原文常带 <p> 等)
static void strip_html(const char* src, char* out, size_t cap)
{
    size_t o = 0;
    int in_tag = 0;
    const char* p = src;
    while (*p && o + 1 < cap) {
        if (*p == '<') { in_tag = 1; p++; continue; }
        if (*p == '>') { in_tag = 0; p++; continue; }
        if (in_tag) { p++; continue; }
        if (!strncmp(p, "&nbsp;", 6)) {
            if (o && out[o - 1] != ' ') out[o++] = ' ';
            p += 6; continue;
        }
        if (*p == '\n' || *p == '\r' || *p == '\t' || *p == ' ') {
            if (o && out[o - 1] != ' ') out[o++] = ' ';
            p++; continue;
        }
        out[o++] = *p++;
    }
    while (o > 0 && out[o - 1] == ' ') o--;
    out[o] = 0;
}

static void app_sep(char* dst, size_t cap, const char* s)
{
    if (!s || !s[0]) return;
    size_t dl = strlen(dst);
    if (dl + 1 >= cap) return;
    if (dl > 0) strncat(dst, "  \u00b7  ", cap - dl - 1);
    dl = strlen(dst);
    strncat(dst, s, cap - dl - 1);
}

// 预先拼好选集页要显示的 meta 行 + 简介三行(一次性测量, 绘制时直接画; v0.1.79 右侧窄栏 552px)
static void build_vod_info_strings(void)
{
    g_vd_meta[0] = g_vd_l1[0] = g_vd_l2[0] = g_vd_l3[0] = 0;
    const VodDetail* d = &g_vdetail;
    char tmp[320];
    app_sep(g_vd_meta, sizeof(g_vd_meta), d->year);
    app_sep(g_vd_meta, sizeof(g_vd_meta), d->area);
    app_sep(g_vd_meta, sizeof(g_vd_meta), d->type);
    if (d->actor[0]) {
        snprintf(tmp, sizeof(tmp), "\u4e3b\u6f14 %s", d->actor);   // 主演 ...
        app_sep(g_vd_meta, sizeof(g_vd_meta), tmp);
    }
    static char clean[2100];
    strip_html(d->content, clean, sizeof(clean));
    if (!clean[0]) return;
    int maxpx = GFX_WIDTH - 64 - 792;            // 右侧介绍栏宽(海报右 792..1216 = 424)
    int pt = 15;
    char* lines[3] = { g_vd_l1, g_vd_l2, g_vd_l3 };
    int ell = gfx_text_w_size("\u2026", pt);
    const uint8_t* p = (const uint8_t*)clean;
    for (int li = 0; li < 3; li++) {
        size_t o = 0; int w = 0;
        int last = (li == 2);
        while (*p) {
            uint32_t cp; ssize_t n = decode_utf8(&cp, p);
            if (n <= 0) break;
            if (n > 7) n = 7;
            char ch[8]; memcpy(ch, p, (size_t)n); ch[n] = 0;
            int cw = gfx_text_w_size(ch, pt);
            if (w + cw + (last ? ell : 0) > maxpx) {
                if (last && o + 4 < sizeof(g_vd_l1)) { memcpy(lines[li] + o, "\u2026", 4); o += 3; }
                break;
            }
            if (o + (size_t)n >= sizeof(g_vd_l1) - 4) break;
            memcpy(lines[li] + o, p, (size_t)n); o += (size_t)n; p += n; w += cw;
        }
        lines[li][o] = 0;
        if (!*p) break;                          // 文本已取完
    }
}

static void vod_pick_item(void)
{
    if (g_vsel < 0 || g_vsel >= g_vitemn) return;
    VodItem* it = &g_vitem[g_vsel];
    snprintf(g_vname, sizeof(g_vname), "%s", it->name);
    // 大缓冲区放全局静态, 避免爆栈(vod_play_url 可达几十 KB)
    busy_start("\u6b63\u5728\u53d6\u64ad\u653e\u5730\u5740...");      // 正在取播放地址...
    int rc = vod_fetch_detail(g_vsrc[g_vsrci].api, it->id, &g_vdetail, g_vfrom, sizeof(g_vfrom), g_vplay, sizeof(g_vplay));
    g_vline = 0;                                                    // 默认第 1 条线路
    g_vline_n = rc > 0 ? vod_line_count(g_vfrom, g_vplay) : 0;
    if (g_vline_n < 1) g_vline_n = 1;
    g_vepn = rc > 0 ? vod_parse_line(g_vfrom, g_vplay, g_vline, g_vep, VOD_MAXEP) : 0;
    busy_stop();
    mlog("vod episodes=%d", g_vepn);
    if (g_vepn <= 0) return;
    if (g_vdetail.pic[0]) img_prefetch(g_vdetail.pic);   // 选集页海报
    build_vod_info_strings();
    g_vesel = 0;
    g_screen = SC_VOD_EP;
}

static void vod_play_ep(void)
{
    if (g_vesel < 0 || g_vesel >= g_vepn) return;
    if (g_player_active) {                // 小窗/旧播放先关闭, 再开新集
        player_close(&g_player);
        audio_flush();
        g_player_active = 0;
        g_pip = 0;
        g_paused = 0;
        g_play_ep = -1;
        player_set_pip(0, GFX_WIDTH, GFX_HEIGHT);
    }
    static char namebuf[PL_NAMELEN * 2];
    snprintf(namebuf, sizeof(namebuf), "%s %s", g_vname, g_vep[g_vesel].title);
    g_curname = namebuf;

    // 构造源站 origin 作为 Referer
    static char ref[256];
    const char* api = g_vsrc[g_vsrci].api;
    const char* sep = strstr(api, "://");
    ref[0] = 0;
    if (sep) {
        const char* slash = strchr(sep + 3, '/');
        size_t olen = slash ? (size_t)(slash - api) : strlen(api);
        if (olen >= sizeof(ref) - 2) olen = sizeof(ref) - 2;
        snprintf(ref, sizeof(ref), "%.*s/", (int)olen, api);
    }

    // 构造 ffmpeg headers 传递 Referer，同时让 begin_load 尝试预拉取缓存
    static char hdr[512];
    if (ref[0]) snprintf(hdr, sizeof(hdr), "Referer: %s\r\n", ref);
    else hdr[0] = 0;
    {   // 记录点播历史(历史 tab 里可继续看)
        static Channel hc;
        memset(&hc, 0, sizeof(hc));
        snprintf(hc.name, sizeof(hc.name), "%s", namebuf);
        snprintf(hc.url, sizeof(hc.url), "%s", g_vep[g_vesel].url);
        snprintf(hc.group, sizeof(hc.group), "\u70b9\u64ad");   // 点播
        hist_push(&g_hist, &hc);
        hist_save(&g_hist);
    }
    g_play_ep_next = g_vesel;
    begin_load(g_vep[g_vesel].url, hdr);
}

static void draw_vcard(int idx, int x, int y)
{
    int sel = (idx == g_vsel && g_focus == F_GRID);
    u32 ac = accent();
    int ix = x + (CELL_W - IMG_W) / 2, iy = y + 4;
    if (sel) {
        gfxRoundRect(ix - 5, iy - 5, IMG_W + 10, IMG_H + 10, 12, C_PANEL_HI);
        gfxStrokeRoundRect(ix - 5, iy - 5, IMG_W + 10, IMG_H + 10, 12, 2, ac);
        gfxStrokeRoundRect(ix - 9, iy - 9, IMG_W + 18, IMG_H + 18, 15, 1, accent_dim());   // 外发光感
    }
    const Image* im = g_vitem[idx].pic[0] ? img_peek(g_vitem[idx].pic) : NULL;
    if (im) {
        gfxImageRound(ix, iy, IMG_W, IMG_H, im->rgba, im->w, im->h, 1, 12);
    } else {
        gfxRoundRect(ix, iy, IMG_W, IMG_H, 12, C_PANEL_D);
        gfxStrokeRoundRect(ix, iy, IMG_W, IMG_H, 12, 1, C_LINE2);
        char c0[8] = {0};
        uint32_t cp; ssize_t n = decode_utf8(&cp, (const uint8_t*)g_vitem[idx].name);
        if (n > 0) memcpy(c0, g_vitem[idx].name, (size_t)(n < 4 ? n : 4));
        int tw = gfx_text_w_size(c0, 34);
        gfxTextSize(ix + (IMG_W - tw) / 2, iy + IMG_H / 2 + 12, c0, C_MUTE, 34);
    }
    const char* rm = g_vitem[idx].remarks;
    if (rm[0]) {                                  // 右上角备注徽章
        char b[40]; gfx_text_fit(rm, 92, b, sizeof(b));
        int bw = gfx_text_w_size(b, 15) + 14;
        gfxRoundRect(ix + IMG_W - bw - 6, iy + 6, bw, 22, 7, C_PANEL_D);
        gfxTextSize(ix + IMG_W - bw + 1, iy + 22, b, C_AMBER, 15);
    }
    char t[64]; gfx_text_fit(g_vitem[idx].name, IMG_W + 8, t, sizeof(t));
    gfxTextSize(ix, iy + IMG_H + 32, t, sel ? C_PAPER : C_PAPER2, 18);
}

// 点播 tab 内容(海报网格; 源名/片单信息与分类行已并入统一顶栏 draw_nav)
static void draw_vod_tab(void)
{
    if (g_vitemn == 0) {
        if (g_vpending || vod_cats_pending()) {
            // 小加载弹窗(居中圆角卡片+转圈): 页面/顶栏仍可见, 不黑屏
            int pw = 320, ph = 132, px = (GFX_WIDTH - pw) / 2, py = 300;
            gfxRoundRect(px, py, pw, ph, 18, C_PANEL);
            gfxStrokeRoundRect(px, py, pw, ph, 18, 1, C_LINE2);
            double t = now_sec();
            for (int i = 0; i < 8; i++) {
                double ang = (double)i * 0.7854 + t * 6.0;
                int dx = px + pw / 2 + (int)(13.0 * __builtin_cos(ang));
                int dy = py + 46 + (int)(13.0 * __builtin_sin(ang));
                int ph2 = (i + (int)(t * 10.0)) & 7;
                u32 c = ph2 < 3 ? C_LINE2 : (ph2 < 5 ? accent_dim() : accent());
                gfxRoundRect(dx - 3, dy - 3, 6, 6, 3, c);
            }
            const char* msg = "\u6b63\u5728\u52a0\u8f7d...";
            int w = gfx_text_w_size(msg, 18);
            gfxTextSize(GFX_WIDTH / 2 - w / 2, py + 98, msg, C_PAPER2, 18);
        } else {
            const char* msg = "\u65e0\u7247\u6e90: \u68c0\u67e5\u7f51\u7edc\u6216\u6362\u4e2a\u6e90";
            int w = gfx_text_w_size(msg, 20);
            gfxTextSize(GFX_WIDTH / 2 - w / 2, 320, msg, C_DIM, 20);
        }
    } else {
        int base = (g_vsel / PAGE) * PAGE;
        for (int k = 0; k < PAGE; k++) {
            int idx = base + k;
            if (idx >= g_vitemn) break;
            draw_vcard(idx, GRID_X + (k % COLS) * CELL_W, VOD_GRID_Y + (k / COLS) * CELL_H);
        }
    }
}

static void draw_vod_ep(void)
{
    gfxBegin();
    img_frame_begin();
    gfxGradient(0, 0, GFX_WIDTH, GFX_HEIGHT, C_BG_TOP, C_BG_BOT);

    // ---- 左上: 小播放窗(PiP) ----
    {
        int wx = PIP_X, wy = PIP_Y, ww = PIP_W, wh = PIP_H;
        int playing = (g_player_active && g_pip);
        const unsigned char* prgba = NULL; int pw = 0, ph = 0;
        int have_frame = (playing && player_pip_frame(&prgba, &pw, &ph));
        if (have_frame) {
            gfxImageRound(wx, wy, ww, wh, prgba, pw, ph, 1, 12);
            const char* st = g_paused ? "\u5c0f\u7a97\u64ad\u653e\u4e2d \u00b7 \u5df2\u6682\u505c"     // 小窗播放中 · 已暂停
                                      : "\u5c0f\u7a97\u64ad\u653e\u4e2d";                        // 小窗播放中
            int sw = gfx_text_w_size(st, 14);
            gfxRoundRect(wx + 10, wy + 10, sw + 20, 26, 8, C_PANEL_D);
            gfxTextSize(wx + 20, wy + 28, st, g_paused ? C_HI : accent_hi(), 14);
            const char* h2 = "A \u5168\u5c4f";                                                         // A 全屏
            int hw2 = gfx_text_w_size(h2, 13);
            gfxRoundRect(wx + ww - hw2 - 26, wy + wh - 34, hw2 + 16, 24, 8, C_PANEL_D);
            gfxTextSize(wx + ww - hw2 - 18, wy + wh - 17, h2, C_PAPER2, 13);
        } else {
            gfxRoundRect(wx, wy, ww, wh, 12, C_PANEL_D);
            const Image* im = g_vdetail.pic[0] ? img_peek(g_vdetail.pic) : NULL;
            if (im) {
                gfxImageRound(wx, wy, ww, wh, im->rgba, im->w, im->h, 1, 12);
                gfxRectA(wx, wy, ww, wh, 0x000000, 130);
            }
            int ccx = wx + ww / 2, ccy = wy + wh / 2 - 10;
            gfxRoundRect(ccx - 28, ccy - 28, 56, 56, 28, C_PANEL_D);
            gfxStrokeRoundRect(ccx - 28, ccy - 28, 56, 56, 28, 2, accent());
            for (int i = 0; i < 12; i++) {
                int half = (i < 6) ? i : 11 - i;
                gfxRect(ccx - 5, ccy - 10 + i, 4 + half, 1, accent());
            }
            const char* hint = "\u6309 A \u64ad\u653e\u6240\u9009\u96c6";                             // 按 A 播放所选集
            int hw = gfx_text_w_size(hint, 15);
            int hbw = hw + 24, hbx = wx + (ww - hbw) / 2;
            gfxRoundRect(hbx, wy + wh - 42, hbw, 28, 10, C_PANEL_D);
            gfxTextSize(hbx + 12, wy + wh - 22, hint, C_PAPER2, 15);
        }
        gfxStrokeRoundRect(wx - 3, wy - 3, ww + 6, wh + 6, 15, 2, playing ? accent() : C_LINE2);
    }

    // ---- 右侧: 海报 + 介绍 (海报与左上小窗同顶同底: y 40..310, 高 270) ----
    {
        int px = 568, py = 40, pw = 200, ph = 270;
        const Image* im = g_vdetail.pic[0] ? img_peek(g_vdetail.pic) : NULL;
        if (im) {
            gfxImageRound(px, py, pw, ph, im->rgba, im->w, im->h, 1, 12);
        } else {
            gfxRoundRect(px, py, pw, ph, 12, C_INK_850);
            char c0[8] = {0};
            uint32_t cp; ssize_t n = decode_utf8(&cp, (const uint8_t*)g_vname);
            if (n > 0) memcpy(c0, g_vname, (size_t)(n < 4 ? n : 4));
            int tw = gfx_text_w_size(c0, 40);
            gfxTextSize(px + (pw - tw) / 2, py + ph / 2 + 14, c0, C_DIM, 40);
        }
        int tx = 792;
        int rx = GFX_WIDTH - 64;
        int text_w = rx - tx;
        int rmw = 0;
        if (g_vdetail.remarks[0]) {
            rmw = gfx_text_w_size(g_vdetail.remarks, 16);
            gfxTextSize(rx - rmw, py + 36, g_vdetail.remarks, C_AMBER, 16);   // 集数备注(全集完结等)
        }
        int title_w = rmw > 0 ? text_w - rmw - 16 : text_w;
        char nm[96]; gfx_text_fit(g_vname, (int)(title_w * 22.0 / 28.0), nm, sizeof(nm));
        gfxTextSize(tx, py + 36, nm, C_PAPER, 28);
        if (g_vd_meta[0]) {                      // 年份 · 地区 · 类型 · 主演
            char mf[520];
            gfx_text_fit(g_vd_meta, (int)(text_w * 22.0 / 15.0), mf, sizeof(mf));
            gfxTextSize(tx, py + 68, mf, C_MUTE, 15);
        }
        {
            int sx = tx;
            gfxTextSize(sx, py + 106, "\u9009\u96c6", accent_hi(), 17);          // 选集
            sx += gfx_text_w_size("\u9009\u96c6", 17);
            char cap[64];
            snprintf(cap, sizeof(cap), "  \u00b7  \u5171 %d \u96c6", g_vepn);   // " · 共 N 集"
            gfxTextSize(sx, py + 106, cap, C_MUTE, 16);
            sx += gfx_text_w_size(cap, 16);
            if (g_vline_n > 1) {                 // 多线路
                char ln[VOD_NAMELEN];
                vod_line_name(g_vfrom, g_vplay, g_vline, ln, sizeof(ln));
                char lb[VOD_NAMELEN + 32];
                snprintf(lb, sizeof(lb), "  \u00b7  \u7ebf\u8def %d/%d %s", g_vline + 1, g_vline_n, ln);
                int avail = rx - sx;
                if (avail > 60) {
                    char lf[VOD_NAMELEN + 32];
                    gfx_text_fit(lb, (int)(avail * 22.0 / 15.0), lf, sizeof(lf));
                    gfxTextSize(sx, py + 106, lf, accent_hi(), 15);
                }
            }
        }
        if (g_vd_l1[0]) gfxTextSize(tx, py + 142, g_vd_l1, C_MUTE, 15);   // 简介三行
        if (g_vd_l2[0]) gfxTextSize(tx, py + 168, g_vd_l2, C_MUTE, 15);
        if (g_vd_l3[0]) gfxTextSize(tx, py + 194, g_vd_l3, C_MUTE, 15);
    }

    // ---- 上方信息区(小窗/海报/介绍) 与下方选集网格的分隔线 ----
    gfxRoundRect(64, 326, GFX_WIDTH - 128, 2, 1, C_LINE2);
    gfxRoundRect(64, 326, 48, 2, 1, accent());

    // ---- 下方选集网格 (左右与 64px 内容边距对齐) ----
    int per = ECOLS * EROWS;
    int page = g_vesel / per;
    int base = page * per;
    int bw = 177, bh = 54, gapx = 18, gapy = 12;
    int gx = (GFX_WIDTH - (ECOLS * bw + (ECOLS - 1) * gapx)) / 2;
    int gy = 336;
    for (int k = 0; k < per; k++) {
        int idx = base + k;
        if (idx >= g_vepn) break;
        int x = gx + (k % ECOLS) * (bw + gapx);
        int y = gy + (k / ECOLS) * (bh + gapy);
        int sel = (idx == g_vesel);
        if (sel) {
            gfxRoundRect(x, y, bw, bh, 14, accent());
            gfxStrokeRoundRect(x - 3, y - 3, bw + 6, bh + 6, 17, 2, accent_dim());
        } else {
            gfxRoundRect(x, y, bw, bh, 14, C_INK_850);
            gfxStrokeRoundRect(x, y, bw, bh, 14, 1, C_LINE2);
        }
        if (g_player_active && idx == g_play_ep) {   // 小窗正在播的集: 右上角小圆点
            gfxRoundRect(x + bw - 16, y + 8, 8, 8, 4, sel ? C_ON_ACCENT : accent());
        }
        char lb[VOD_NAMELEN]; gfx_text_fit(g_vep[idx].title, bw - 24, lb, sizeof(lb));
        int lw = gfx_text_w(lb);
        gfxText(x + (bw - lw) / 2, gfx_text_baseline(y, bh), lb, sel ? C_ON_ACCENT : C_PAPER2);
    }

    // 翻页: 页码文字 + 窗口圆点条(选中 = accent 长条)
    int pages = (g_vepn + per - 1) / per;
    int cx = GFX_WIDTH / 2;
    if (pages > 1) {
        char pg[48];
        snprintf(pg, sizeof(pg), "\u7b2c %d / %d \u9875", page + 1, pages);   // 第 X / Y 页
        int pw = gfx_text_w_size(pg, 16);
        gfxTextSize(cx - pw / 2, 610, pg, C_DIM, 16);
        int win = pages < 7 ? pages : 7;
        int first = page - win / 2;
        if (first < 0) first = 0;
        if (first + win > pages) first = pages - win;
        int dotw = 6, dgap = 8;
        int total = 0;
        for (int i = first; i < first + win; i++) total += (i == page ? 24 : dotw) + dgap;
        total -= dgap;
        int dx = cx - total / 2;
        int dy = 628;
        for (int i = first; i < first + win; i++) {
            int w = (i == page) ? 24 : dotw;
            gfxRoundRect(dx, dy, w, dotw, 3, i == page ? accent() : C_BAR_BG);
            dx += w + dgap;
        }
    }

    draw_hintbar("\u65b9\u5411:\u9009\u96c6  A:\u64ad\u653e/\u5168\u5c4f  X:\u5c0f\u7a97\u6682\u505c  ZL/ZR:\u7ebf\u8def  B:\u8fd4\u56de");   // 方向:选集 A:播放/全屏 X:小窗暂停 ZL/ZR:线路 B:返回
    img_frame_end();
    gfxPresent();
}

// 文本 tab: on = accent 文字 + 短下划线; hot = 未选中文字变亮
static int draw_tab_text(int x, int ybase, const char* label, int pt, int on, int hot)
{
    int w = gfx_text_w_size(label, pt);
    u32 col = on ? accent_hi() : (hot ? C_PAPER2 : C_DIM);
    gfxTextSize(x, ybase, label, col, pt);
    if (on) {
        int uw = w / 2;
        if (uw > 26) uw = 26;
        if (uw < 14) uw = 14;
        gfxRoundRect(x + (w - uw) / 2, ybase + 9, uw, 3, 1, accent());
    }
    return w;
}

// 矢量图标基元前向声明(定义在下方控件层区段; 供 draw_nav/draw_settings 使用)
static void osd_poly(const double (*pts)[2], int n, u32 col);
static void osd_tri3(double x0, double y0, double x1, double y1, double x2, double y2, u32 col);
static void osd_arc(int cx, int cy, double rx, double ry, double a0, double a1, u32 col, int thick);
static void osd_heart(int cx, int cy, int r, u32 col, int filled);
static void draw_nav(void)
{
    int M = 48;
    // 品牌: 竹绿圆角块(内嵌矢量播放三角) + 名
    gfxRoundRect(M, 20, 20, 20, 6, accent());
    osd_tri3(M + 8, 25, M + 8, 35, M + 15, 30, C_ON_ACCENT);
    gfxTextSize(M + 30, 40, "MuMu TV", C_PAPER, 24);

    // 功能 tab 行: 点播/片源/收藏/历史/设置 (起点按品牌实际宽度算, 防重叠)
    {
        int x = M + 30 + gfx_text_w_size("MuMu TV", 24) + 44;
        for (int i = 0; i < TAB_COUNT; i++) {
            int on = ((int)g_tab == i);
            int hot = (g_focus == F_TAB);
            int w = draw_tab_text(x, 40, TABS[i], 20, on, hot);
            x += w + 36;
        }
    }

    // 右上角: (点播 tab) 源名 / 片单信息 / 加载小转圈 (版本号只保留右下角落款)
    int rx = GFX_WIDTH - M;
    if (g_tab == TAB_VOD && g_vsrcn > 0) {
        char info[160], inf[160];
        if (g_vkw[0])
            snprintf(info, sizeof(info), "\u641c\u7d22 %s  \u00b7  %d \u6761  \u9875 %d/%d", g_vkw, g_vitemn, g_vpage, g_vpagecnt > 0 ? g_vpagecnt : 1);
        else
            snprintf(info, sizeof(info), "\u7247\u5355 %d  \u9875 %d/%d", g_vitemn, g_vpage, g_vpagecnt > 0 ? g_vpagecnt : 1);
        gfx_text_fit(info, (int)(240 * 22.0 / 15.0), inf, sizeof(inf));
        int iw = gfx_text_w_size(inf, 15);
        int ix = rx - iw;
        gfxTextSize(ix, 37, inf, C_MUTE, 15);
        char sn[96];
        gfx_text_fit(g_vsrc[g_vsrci].name, (int)(140 * 22.0 / 18.0), sn, sizeof(sn));
        int sw = gfx_text_w_size(sn, 18);
        int sx = ix - 26 - sw;
        gfxTextSize(sx, 38, sn, accent_hi(), 18);
        if (g_vpending || vod_cats_pending()) {   // 后台加载中: 顶栏小转圈(不遮全屏)
            int spx = sx - 28, spy = 29;
            double t = now_sec();
            for (int i = 0; i < 8; i++) {
                double ang = (double)i * 0.7854 + t * 6.0;
                int dx = spx + (int)(8.0 * __builtin_cos(ang));
                int dy = spy + (int)(8.0 * __builtin_sin(ang));
                int ph = (i + (int)(t * 10.0)) & 7;
                u32 c = ph < 3 ? C_LINE2 : (ph < 5 ? accent_dim() : accent());
                gfxRoundRect(dx - 2, dy - 2, 5, 5, 2, c);
            }
        }
    }

    // 第二行: 分类 tab (点播) 或 当前页标题+计数; 设置页同框架标题(统一样式)
    if (g_tab == TAB_VOD) {
        int start = 0;
        if (g_vcatn > 10) { start = g_vcati - 4; if (start < 0) start = 0; if (start > g_vcatn - 10) start = g_vcatn - 10; }
        int x = M;
        if (start > 0) { gfxTextSize(x, 78, "\u00ab", C_DIM, 18); x += 24; }
        for (int i = start; i < g_vcatn; i++) {
            const char* label = g_vcat[i].name;
            int w = gfx_text_w_size(label, 19);
            if (x + w > GFX_WIDTH - M - 20) break;
            draw_tab_text(x, 78, label, 19, i == g_vcati, g_focus == F_SUB && i != g_vcati);
            x += w + 26;
        }
        if (start + 10 < g_vcatn) gfxTextSize(x, 78, "\u00bb", C_DIM, 18);
    } else if (g_tab == TAB_SRC || g_tab == TAB_FAV || g_tab == TAB_HIST) {
        const char* t = TABS[(int)g_tab];
        gfxTextSize(M, 92, t, accent_hi(), 20);
        char cnt[32]; snprintf(cnt, sizeof(cnt), "%d", view_count());
        int tw = gfx_text_w_size(t, 20);
        gfxTextSize(M + tw + 14, 91, cnt, C_DIM, 16);
    } else if (g_tab == TAB_SET) {
        gfxTextSize(M, 92, S_SET, accent_hi(), 20);       // 与其它页统一的第二行页面标题
    }
}

static void draw_card(int idx, int x, int y)
{
    int sel = (idx == g_sel && g_focus == F_GRID);
    u32 ac = accent();
    int ix = x + (CELL_W - IMG_W) / 2, iy = y + 4;

    if (sel) {
        gfxRoundRect(ix - 5, iy - 5, IMG_W + 10, IMG_H + 10, 12, C_PANEL_HI);
        gfxStrokeRoundRect(ix - 5, iy - 5, IMG_W + 10, IMG_H + 10, 12, 2, ac);   // 选中框
        gfxStrokeRoundRect(ix - 9, iy - 9, IMG_W + 18, IMG_H + 18, 15, 1, accent_dim());   // 外发光感
    }

    const char* logo = view_logo(idx);
    const Image* im = logo[0] ? img_peek(logo) : NULL;
    if (im) {
        gfxImageRound(ix, iy, IMG_W, IMG_H, im->rgba, im->w, im->h, 1, 12);
    } else {
        // 无封面: 主题化占位卡(浅色/深色主题都协调)
        const char* nm = view_name(idx);
        gfxRoundRect(ix, iy, IMG_W, IMG_H, 12, C_PANEL_D);
        gfxStrokeRoundRect(ix, iy, IMG_W, IMG_H, 12, 1, C_LINE2);
        char c0[8] = {0};
        uint32_t cp; ssize_t n = decode_utf8(&cp, (const uint8_t*)nm);
        if (n > 0) memcpy(c0, nm, (size_t)(n < 4 ? n : 4));
        int cx2 = ix + IMG_W / 2, cy2 = iy + IMG_H / 2 - 10;
        gfxRoundRect(cx2 - 44, cy2 - 44, 88, 88, 44, C_PANEL);
        int tw = gfx_text_w_size(c0, 42);
        gfxTextSize(cx2 - tw / 2, cy2 + 15, c0, C_MUTE, 42);
    }

    char t[64]; gfx_text_fit(view_name(idx), IMG_W + 8, t, sizeof(t));
    gfxTextSize(ix, iy + IMG_H + 32, t, sel ? C_PAPER : C_PAPER2, 18);
}
static void fmt_time(char* out, size_t n, double sec)
{
    if (sec < 0) sec = 0;
    int s = (int)sec;
    snprintf(out, n, "%02d:%02d", s / 60, s % 60);
}
static void draw_grid(void)
{
    int cnt = view_count();
    if (cnt == 0) {
        // 居中空状态盒
        int bw = 760, bh = 170, bx = (GFX_WIDTH - bw) / 2, by = 250;
        gfxRoundRect(bx, by, bw, bh, 18, C_PANEL);
        gfxStrokeRoundRect(bx, by, bw, bh, 18, 1, C_LINE2);
        const char *t1, *t2;
        if (g_tab == TAB_FAV) {
            t1 = "\u8fd8\u6ca1\u6709\u6536\u85cf";                                              // 还没有收藏
            t2 = "\u6536\u85cf\u7684\u5185\u5bb9\u4f1a\u51fa\u73b0\u5728\u8fd9\u91cc";              // 收藏的内容会出现在这里
        } else {
            t1 = "\u8fd8\u6ca1\u6709\u5386\u53f2\u8bb0\u5f55";                                      // 还没有历史记录
            t2 = "\u770b\u8fc7\u7684\u5185\u5bb9\u4f1a\u51fa\u73b0\u5728\u8fd9\u91cc";                // 看过的内容会出现在这里
        }
        int w1 = gfx_text_w_size(t1, 26);
        gfxTextSize(GFX_WIDTH / 2 - w1 / 2, by + 62, t1, C_PAPER, 26);
        char tf[256];
        gfx_text_fit(t2, (int)((bw - 80) * 22.0 / 17.0), tf, sizeof(tf));
        int w2 = gfx_text_w_size(tf, 17);
        gfxTextSize(GFX_WIDTH / 2 - w2 / 2, by + 108, tf, C_DIM, 17);
        return;
    }
    int page = g_sel / PAGE;
    int start = page * PAGE;
    for (int k = 0; k < PAGE; k++) {
        int idx = start + k;
        if (idx >= cnt) break;
        draw_card(idx, GRID_X + (k % COLS) * CELL_W, GRID_Y + (k / COLS) * CELL_H);
    }
    int pages = (cnt + PAGE - 1) / PAGE;
    (void)pages;      // 页码改由 draw_browse 并入底部提示文字(右下角让给版本落款)
}
// 片源: 点播源卡片(名称 + API 域名 + 当前/内置/自定义 标签); sel 由调用方给定
static void draw_vodsrc_card(int idx, int x, int y, int sel)
{
    int cur = (idx == g_vsrci);
    gfxRoundRect(x, y, SRC_CW, SRC_CH, 14, sel ? C_PANEL_HI : C_PANEL);
    if (sel) gfxStrokeRoundRect(x, y, SRC_CW, SRC_CH, 14, 2, accent());
    if (cur) gfxRoundRect(x + 14, y + (SRC_CH - 26) / 2, 6, 26, 3, accent());   // 当前源标记
    int tx = x + (cur ? 32 : 22);
    char nm[64];
    gfx_text_fit(g_vsrc[idx].name, (int)((SRC_CW - 150) * 22.0 / 19.0), nm, sizeof(nm));
    gfxTextSize(tx, y + 30, nm, sel ? C_PAPER : C_PAPER2, 19);
    const char* tag = cur ? "\u5f53\u524d" : (idx < g_vsrc_builtin_n ? "\u5185\u7f6e" : "\u81ea\u5b9a\u4e49");   // 当前/内置/自定义
    u32 tcol = cur ? accent_hi() : (idx < g_vsrc_builtin_n ? C_MUTE : C_AMBER);
    int tw = gfx_text_w_size(tag, 15);
    gfxTextSize(x + SRC_CW - 20 - tw, y + 29, tag, tcol, 15);
    const char* api = g_vsrc[idx].api;
    const char* hs = strstr(api, "://"); hs = hs ? hs + 3 : api;
    char ap[96];
    gfx_text_fit(hs, (int)((SRC_CW - 48) * 22.0 / 14.0), ap, sizeof(ap));
    gfxTextSize(tx, y + 53, ap, C_MUTE, 14);
}
static void draw_vodsrc(void)
{
    if (g_vsrcn == 0) {
        const char* msg = "\u6682\u65e0\u70b9\u64ad\u6e90, \u5728\u8bbe\u7f6e\u91cc\u7528\u624b\u673a\u6dfb\u52a0";   // 暂无点播源, 在设置里用手机添加
        int w = gfx_text_w_size(msg, 20);
        gfxTextSize(GFX_WIDTH / 2 - w / 2, 320, msg, C_DIM, 20);
        return;
    }
    int base = (g_sel / SRC_PER) * SRC_PER;
    for (int k = 0; k < SRC_PER; k++) {
        int idx = base + k;
        if (idx >= g_vsrcn) break;
        draw_vodsrc_card(idx,
            SRC_X + (k % SRC_COLS) * (SRC_CW + SRC_GX),
            SRC_Y + (k / SRC_COLS) * (SRC_CH + SRC_GY),
            idx == g_sel && g_focus == F_GRID);
    }
}
// 片源管理屏(SC_SRCMGR): 列出全部点播源, A 设为当前 / X 添加 / Y 删除自定义 / B 返回
static void draw_srcmgr(void)
{
    gfxBegin();
    img_frame_begin();
    gfxGradient(0, 0, GFX_WIDTH, GFX_HEIGHT, C_BG_TOP, C_BG_BOT);
    gfxTextSize(48, 66, "\u7247\u6e90\u7ba1\u7406", C_PAPER, 30);   // 片源管理
    {
        char sub[96];
        snprintf(sub, sizeof(sub), "\u5171 %d \u4e2a \u00b7 \u5185\u7f6e %d \u00b7 \u81ea\u5b9a\u4e49 %d",
                 g_vsrcn, g_vsrc_builtin_n, g_vsrcn - g_vsrc_builtin_n);
        int sw2 = gfx_text_w_size(sub, 16);
        gfxTextSize(GFX_WIDTH - 48 - sw2, 64, sub, C_MUTE, 16);
    }
    gfxRect(48, 86, GFX_WIDTH - 96, 1, C_LINE);
    if (g_vsrcn == 0) {
        const char* msg = "\u6682\u65e0\u70b9\u64ad\u6e90, \u6309 X \u6dfb\u52a0";   // 暂无点播源, 按 X 添加
        int w = gfx_text_w_size(msg, 20);
        gfxTextSize(GFX_WIDTH / 2 - w / 2, 320, msg, C_DIM, 20);
    } else {
        int base = (g_srcmgr_sel / SRC_PER) * SRC_PER;
        for (int k = 0; k < SRC_PER; k++) {
            int idx = base + k;
            if (idx >= g_vsrcn) break;
            draw_vodsrc_card(idx,
                SRC_X + (k % SRC_COLS) * (SRC_CW + SRC_GX),
                110 + (k / SRC_COLS) * (SRC_CH + SRC_GY),
                idx == g_srcmgr_sel);
        }
    }
    int pages = (g_vsrcn + SRC_PER - 1) / SRC_PER;
    if (pages > 1) {
        char pg[48]; snprintf(pg, sizeof(pg), "\u7b2c %d / %d \u9875", g_srcmgr_sel / SRC_PER + 1, pages);
        int pw = gfx_text_w_size(pg, 16);
        gfxTextSize(GFX_WIDTH / 2 - pw / 2, 656, pg, C_DIM, 16);
    }
    draw_osd_msg();
    draw_hintbar("\u65b9\u5411:\u9009\u62e9  A:\u8bbe\u4e3a\u5f53\u524d  X:\u6dfb\u52a0  Y:\u5220\u9664  LB/RB:\u7ffb\u9875  B:\u8fd4\u56de");
    img_frame_end();
    gfxPresent();
}
// 设置行右侧开关: rx 右边缘, y 行顶, rh 行高
static void draw_switch(int rx, int y, int rh, int on)
{
    int w = 46, h = 24;
    int x = rx - w, yy = y + (rh - h) / 2;
    gfxRoundRect(x, yy, w, h, h / 2, on ? accent() : C_BAR_BG);
    int ks = h - 6;
    int kx = on ? (x + w - 3 - ks) : (x + 3);
    gfxRoundRect(kx, yy + 3, ks, ks, ks / 2, C_PAPER);
}
// 前向声明: 矢量图标基元(定义在下方控件层区段)
static void osd_poly(const double (*pts)[2], int n, u32 col);
static void osd_tri3(double x0, double y0, double x1, double y1, double x2, double y2, u32 col);
static void osd_arc(int cx, int cy, double rx, double ry, double a0, double a1, u32 col, int thick);
static void osd_heart(int cx, int cy, int r, u32 col, int filled);
// 圆环(采样连线的粗线近似), 用于设置图标外框
static void osd_ring(int cx, int cy, int rad, u32 col, int thick)
{
    int n = 28;
    double px = 0, py = 0;
    for (int i = 0; i <= n; i++) {
        double a = 2 * M_PI * i / n;
        double x = cx + rad * cos(a), y = cy + rad * sin(a);
        if (i) gfxLine((int)(px + 0.5), (int)(py + 0.5), (int)(x + 0.5), (int)(y + 0.5), col, thick);
        px = x; py = y;
    }
}
// 设置页行图标(kind = 行序 0..10): 音量/硬解/自动下一集/主题/片源管理/手机添加/刷新/收藏/历史/版本/地址
static void set_icon(int cx, int cy, int kind, u32 col)
{
    double r = 9;
    int lw = 2;
    switch (kind) {
    case 0: {  // 音量: 梯形喇叭 + 两段声波
        double sp[6][2] = {
            { cx - r * 0.85, cy - r * 0.28 }, { cx - r * 0.42, cy - r * 0.28 },
            { cx - r * 0.02, cy - r * 0.72 }, { cx - r * 0.02, cy + r * 0.72 },
            { cx - r * 0.42, cy + r * 0.28 }, { cx - r * 0.85, cy + r * 0.28 },
        };
        osd_poly(sp, 6, col);
        osd_arc((int)(cx + r * 0.18), cy, r * 0.30, r * 0.46, -55, 55, col, lw);
        osd_arc((int)(cx + r * 0.34), cy, r * 0.46, r * 0.74, -55, 55, col, lw);
        break;
    }
    case 1: {  // 硬解: 芯片(方框 + 四边引脚)
        gfxStrokeRoundRect((int)(cx - r * 0.55), (int)(cy - r * 0.55), (int)(r * 1.1), (int)(r * 1.1), 3, lw, col);
        for (int k = -1; k <= 1; k++) {
            int off = (int)(k * r * 0.42);
            gfxLine((int)(cx - r * 0.55), cy + off, (int)(cx - r * 0.85), cy + off, col, lw);
            gfxLine((int)(cx + r * 0.55), cy + off, (int)(cx + r * 0.85), cy + off, col, lw);
            gfxLine(cx + off, (int)(cy - r * 0.55), cx + off, (int)(cy - r * 0.85), col, lw);
            gfxLine(cx + off, (int)(cy + r * 0.55), cx + off, (int)(cy + r * 0.85), col, lw);
        }
        break;
    }
    case 2:   // 自动下一集: ▶| (右指三角 + 竖条)
        osd_tri3(cx - r * 0.7, cy - r * 0.6, cx - r * 0.7, cy + r * 0.6, cx + r * 0.25, cy, col);
        gfxRect((int)(cx + r * 0.45), (int)(cy - r * 0.6), lw, (int)(r * 1.2), col);
        break;
    case 3: {  // 主题色: 调色盘(圆环 + 3 个色点)
        osd_ring(cx, cy, (int)(r * 0.82), col, lw);
        gfxRoundRect((int)(cx - r * 0.30) - 1, (int)(cy - r * 0.25) - 1, 3, 3, 1, col);
        gfxRoundRect((int)(cx + r * 0.28) - 1, (int)(cy - r * 0.10) - 1, 3, 3, 1, col);
        gfxRoundRect((int)(cx - r * 0.02) - 1, (int)(cy + r * 0.40) - 1, 3, 3, 1, col);
        break;
    }
    case 4:   // 片源管理: 文件夹
        gfxRoundRect((int)(cx - r * 0.85), (int)(cy - r * 0.40), (int)(r * 1.7), (int)(r * 1.05), 2, col);
        gfxRoundRect((int)(cx - r * 0.85), (int)(cy - r * 0.72), (int)(r * 0.85), (int)(r * 0.45), 2, col);
        break;
    case 5:   // 手机添加片源: 手机
        gfxStrokeRoundRect((int)(cx - r * 0.45), (int)(cy - r * 0.85), (int)(r * 0.9), (int)(r * 1.7), 3, lw, col);
        gfxLine((int)(cx - r * 0.15), (int)(cy + r * 0.58), (int)(cx + r * 0.15), (int)(cy + r * 0.58), col, lw);
        break;
    case 6: {  // 刷新: 环形箭头
        osd_arc(cx, cy, r * 0.72, r * 0.72, 40, 320, col, lw);
        double ae = 40 * M_PI / 180.0;
        int ax = (int)(cx + r * 0.72 * cos(ae)), ay = (int)(cy + r * 0.72 * sin(ae));
        osd_tri3(ax - 4, ay - 2, ax + 4, ay - 2, ax, ay + 5, col);
        break;
    }
    case 7:   // 清空收藏: 心形
        osd_heart(cx, cy, (int)(r * 0.82), col, 0);
        break;
    case 8: {  // 清空历史: 时钟
        osd_ring(cx, cy, (int)(r * 0.82), col, lw);
        gfxLine(cx, cy, cx, (int)(cy - r * 0.5), col, lw);
        gfxLine(cx, cy, (int)(cx + r * 0.42), (int)(cy + r * 0.10), col, lw);
        break;
    }
    case 9: {  // 版本: 信息(i)
        osd_ring(cx, cy, (int)(r * 0.82), col, lw);
        gfxRoundRect(cx - 1, (int)(cy - r * 0.55), 2, 2, 1, col);
        gfxRoundRect(cx - 1, (int)(cy - r * 0.18), 2, (int)(r * 0.62), 1, col);
        break;
    }
    case 11:  // 分组首页: 播放三角
        osd_tri3(cx - r * 0.55, cy - r * 0.75, cx - r * 0.55, cy + r * 0.75, cx + r * 0.8, cy, col);
        break;
    case 12: { // 分组首页: 列表(三行 + 行首圆点)
        for (int k = 0; k < 3; k++) {
            int yy = (int)(cy - r * 0.55 + k * r * 0.55);
            gfxRoundRect((int)(cx - r * 0.82) - 1, yy - 1, 3, 3, 1, col);
            gfxLine((int)(cx - r * 0.45), yy, (int)(cx + r * 0.82), yy, col, lw);
        }
        break;
    }
    case 13:  // 右箭头 chevron
        gfxLine((int)(cx - r * 0.28), (int)(cy - r * 0.55), (int)(cx + r * 0.32), cy, col, lw);
        gfxLine((int)(cx + r * 0.32), cy, (int)(cx - r * 0.28), (int)(cy + r * 0.55), col, lw);
        break;
    case 14:  // 退出: 电源符号(顶部开口圆环 + 竖线)
        osd_arc(cx, cy + 1, r * 0.82, r * 0.82, -60, 240, col, lw);
        gfxLine(cx, (int)(cy - r * 0.95), cx, (int)(cy - r * 0.10), col, lw);
        break;
    default: { // 设备地址: 地球
        osd_ring(cx, cy, (int)(r * 0.82), col, lw);
        gfxLine((int)(cx - r * 0.82), cy, (int)(cx + r * 0.82), cy, col, 1);
        osd_arc(cx, cy, r * 0.42, r * 0.82, -90, 90, col, 1);
        osd_arc(cx, cy, r * 0.42, r * 0.82, 90, 270, col, 1);
        break;
    }
    }
}
// ---- 设置分组模型(仿 h700 两级菜单) ----
static const char* const SET_NAMES[SET_N] = {
    "\u97f3\u91cf", "\u89c6\u9891\u786c\u89e3", "\u81ea\u52a8\u4e0b\u4e00\u96c6", "\u4e3b\u9898\u8272",
    "\u7247\u6e90\u7ba1\u7406", "\u624b\u673a\u6dfb\u52a0\u7247\u6e90", "\u5237\u65b0\u7247\u6e90",
    "\u6e05\u7a7a\u6536\u85cf", "\u6e05\u7a7a\u5386\u53f2", "\u7248\u672c", "\u8bbe\u5907\u5730\u5740",
};
static const int SET_GRP_N = 6;
static const char* const SET_GRP_NAME[6] = {
    "\u64ad\u653e\u8bbe\u7f6e",   // 播放设置
    "\u5916\u89c2",               // 外观
    "\u7247\u6e90\u7ba1\u7406",   // 片源管理
    "\u6570\u636e",               // 数据
    "\u5173\u4e8e",               // 关于
    "\u9000\u51fa",               // 退出
};
static const int SET_GRP_ICON[6] = { 11, 3, 4, 12, 9, 14 };
// 每组包含的设置行(绝对索引), -1 结束; 关于/退出 组无行
static const int SET_GRP_ROWS[6][4] = {
    { 1, 2, -1, -1 },          // 播放设置: 硬解/自动下一集(音量已去, 与系统音量不同步)
    { 3, -1, -1, -1 },         // 外观(特殊渲染: 主题列表)
    { 4, 5, 6, 10 },
    { 7, 8, -1, -1 },
    { -1, -1, -1, -1 },
    { -1, -1, -1, -1 },
};
static int set_grp_rowcnt(int g) { int n = 0; while (n < 4 && SET_GRP_ROWS[g][n] >= 0) n++; return n; }
// 某行右侧值文本(用于行卡与分组摘要)
static void set_value_text(int row, char* out, size_t n)
{
    out[0] = 0;
    switch (row) {
    case 0: snprintf(out, n, "%d%%", (int)(g_vol * 100 + 0.5f)); break;
    case 1: snprintf(out, n, "%s", player_get_hwdec() ? "\u5f00" : "\u5173"); break;   // 开/关
    case 2: snprintf(out, n, "%s", g_set.auto_next ? "\u5f00" : "\u5173"); break;
    case 3: snprintf(out, n, "%s", THEMES[g_set.accent % THEME_N].name); break;
    case 4: snprintf(out, n, "%d \u4e2a", g_vsrcn); break;                            // N 个
    case 5: snprintf(out, n, "%s:%d", proxy_host(), 28502); break;
    case 6: snprintf(out, n, "%s", "\u6309 A \u6267\u884c"); break;                    // 按A执行
    case 7: snprintf(out, n, "%d", g_fav.count); break;
    case 8: snprintf(out, n, "%d", g_hist.count); break;
    case 10: snprintf(out, n, "%s:%d", proxy_host(), proxy_port()); break;
    default: break;
    }
}
static void draw_settings(void)
{
    int cardw = GFX_WIDTH - 2 * GRID_X;
    if (g_set_level == 0) {
        // 分组首页: 大卡片 + 图标徽章 + 名称 + 摘要 + 箭头
        int ch = 76, gap = 16, y = 120;
        for (int g = 0; g < SET_GRP_N; g++) {
            int sel = (g == g_sel && g_focus == F_GRID);
            gfxRoundRect(GRID_X, y, cardw, ch, 16, sel ? C_PANEL_HI : C_PANEL);
            if (sel) gfxStrokeRoundRect(GRID_X, y, cardw, ch, 16, 2, accent());
            int icy = y + ch / 2;
            gfxRoundRect(GRID_X + 22, icy - 23, 46, 46, 23, sel ? accent() : C_PANEL_HI);
            set_icon(GRID_X + 45, icy, SET_GRP_ICON[g], sel ? C_ON_ACCENT : accent_hi());
            int tx = GRID_X + 86;
            if (set_grp_rowcnt(g) == 0) {                    // 关于/退出: 单行居中
                gfxTextSize(tx, icy + 8, SET_GRP_NAME[g], sel ? C_PAPER : C_PAPER2, 23);
            } else {
                gfxTextSize(tx, y + 34, SET_GRP_NAME[g], sel ? C_PAPER : C_PAPER2, 23);
                int rc = set_grp_rowcnt(g), m = rc < 3 ? rc : 3;
                char sum[200]; sum[0] = 0;
                for (int k = 0; k < m; k++) {
                    int row = SET_GRP_ROWS[g][k];
                    char val[48]; set_value_text(row, val, sizeof(val));
                    if (k) strncat(sum, "  \u00b7  ", sizeof(sum) - strlen(sum) - 1);
                    strncat(sum, SET_NAMES[row], sizeof(sum) - strlen(sum) - 1);
                    if (val[0] && row != 1 && row != 2) {
                        strncat(sum, " ", sizeof(sum) - strlen(sum) - 1);
                        strncat(sum, val, sizeof(sum) - strlen(sum) - 1);
                    } else if (val[0]) {
                        strncat(sum, " ", sizeof(sum) - strlen(sum) - 1);
                        strncat(sum, val, sizeof(sum) - strlen(sum) - 1);
                    }
                }
                gfxTextSize(tx, y + 60, sum, C_MUTE, 14);
            }
            set_icon(GRID_X + cardw - 26, icy, 13, sel ? accent_hi() : C_DIM);
            y += ch + gap;
        }
        return;
    }
    // level 1: 分组内页面
    int gi = g_set_grp, rc = set_grp_rowcnt(gi);
    int y = 168;
    gfxTextSize(GRID_X, y - 24, "\u2039", C_MUTE, 26);          // ‹ 返回箭头
    { int bw = gfx_text_w_size("\u2039", 26); gfxTextSize(GRID_X + bw + 12, y - 26, SET_GRP_NAME[gi], accent_hi(), 22); }
    if (gi == 1) {
        // 外观: 主题列表(仿 h700 选项列表: 色点 + 名称 + 使用中标记)
        int ich = 54, igap = 8;
        int cur = g_set.accent % THEME_N;
        for (int t = 0; t < THEME_N; t++) {
            int sel = (t == g_sel && g_focus == F_GRID);
            gfxRoundRect(GRID_X, y, cardw, ich, 14, sel ? C_PANEL_HI : C_PANEL);
            if (sel) gfxStrokeRoundRect(GRID_X, y, cardw, ich, 14, 2, accent());
            int icy = y + ich / 2;
            gfxRoundRect(GRID_X + 22, icy - 12, 24, 24, 12, THEMES[t].accent);   // 主题色点
            gfxTextSize(GRID_X + 58, icy + 7, THEMES[t].name, sel ? C_PAPER : C_PAPER2, 20);
            if (t == cur) {
                const char* u = "\u4f7f\u7528\u4e2d";   // 使用中
                gfxTextSize(GFX_WIDTH - GRID_X - 26 - gfx_text_w_size(u, 16), icy + 6, u, accent_hi(), 16);
            }
            y += ich + igap;
        }
        return;
    }
    int ch = 68, gap = 14;
    for (int k = 0; k < rc; k++) {
        int row = SET_GRP_ROWS[gi][k];
        int sel = (k == g_sel && g_focus == F_GRID);
        int rx = GFX_WIDTH - GRID_X - 24;
        gfxRoundRect(GRID_X, y, cardw, ch, 14, sel ? C_PANEL_HI : C_PANEL);
        if (sel) gfxStrokeRoundRect(GRID_X, y, cardw, ch, 14, 2, accent());
        int icy = y + ch / 2, icx = GRID_X + 36;
        gfxRoundRect(icx - 18, icy - 18, 36, 36, 18, sel ? accent() : C_PANEL_HI);
        set_icon(icx, icy, row, sel ? C_ON_ACCENT : accent_hi());
        gfxTextSize(GRID_X + 66, icy + 7, SET_NAMES[row], sel ? C_PAPER : C_PAPER2, 21);
        if (row == 1) draw_switch(rx, y, ch, player_get_hwdec());
        else if (row == 2) draw_switch(rx, y, ch, g_set.auto_next);
        else {
            char val[64]; set_value_text(row, val, sizeof(val));
            int vw = gfx_text_w_size(val, 18);
            u32 vc = C_MUTE;
            if (row == 7) vc = g_fav.count > 0 ? C_RED : C_MUTE;
            else if (row == 8) vc = g_hist.count > 0 ? C_RED : C_MUTE;
            else if (sel) vc = accent_hi();
            gfxTextSize(rx - vw, icy + 7, val, vc, 18);
        }
        y += ch + gap;
    }
}

// 关于页(独立屏): 居中卡片 = logo + 名称 + 标语 + 版本徽章 + 信息行
static void draw_about(void)
{
    gfxBegin();
    gfxGradient(0, 0, GFX_WIDTH, GFX_HEIGHT, C_BG_TOP, C_BG_BOT);
    int cx = GFX_WIDTH / 2;
    int bw = 580, bh = 556, x0 = cx - bw / 2, y0 = 82;
    gfxRoundRect(x0, y0, bw, bh, 20, C_PANEL);
    gfxStrokeRoundRect(x0, y0, bw, bh, 20, 2, C_LINE2);
    gfxRoundRect(x0, y0, bw, 10, 5, accent());                 // 顶部色带
    if (g_logo.rgba) gfxImageRound(cx - 42, y0 + 30, 84, 84, g_logo.rgba, g_logo.w, g_logo.h, 0, 18);
    else gfxRoundRect(cx - 42, y0 + 30, 84, 84, 18, accent());
    const char* ttl = "MuMu TV";
    gfxTextSize(cx - gfx_text_w_size(ttl, 30) / 2, y0 + 170, ttl, C_PAPER, 30);
    const char* tag = "\u4e3a\u638c\u673a\u800c\u751f\u7684\u7f51\u7edc TV \u64ad\u653e\u5668";   // 为掌机而生的网络 TV 播放器
    gfxTextSize(cx - gfx_text_w_size(tag, 15) / 2, y0 + 206, tag, C_MUTE, 15);
    char ver[32]; snprintf(ver, sizeof(ver), "v%s", MUMU_VERSION);
    int vw = gfx_text_w_size(ver, 16) + 32;
    gfxRoundRect(cx - vw / 2, y0 + 222, vw, 32, 16, accent_dim());
    gfxTextSize(cx - gfx_text_w_size(ver, 16) / 2, y0 + 244, ver, accent_hi(), 16);
    gfxRect(x0 + 34, y0 + 276, bw - 68, 1, C_LINE);
    const char* keys[6] = {
        "\u4f5c\u8005", "\u8bbe\u5907", "\u5c4f\u5e55", "\u7248\u672c", "\u70b9\u64ad\u6e90", "\u6536\u85cf / \u5386\u53f2"
    };   // 作者 设备 屏幕 版本 点播源 收藏/历史
    char vals[6][64];
    snprintf(vals[0], 64, "\u6c90\u6728SD (Hua Miller)");       // 沐木SD (Hua Miller)
    snprintf(vals[1], 64, "Nintendo Switch");
    snprintf(vals[2], 64, "%d\u00d7%d", GFX_WIDTH, GFX_HEIGHT);
    snprintf(vals[3], 64, "v%s", MUMU_VERSION);
    snprintf(vals[4], 64, "%d", g_vsrcn);
    snprintf(vals[5], 64, "%d / %d", g_fav.count, g_hist.count);
    int yy = y0 + 316;
    for (int i = 0; i < 6; i++) {
        gfxTextSize(x0 + 44, yy, keys[i], C_MUTE, 17);
        int vwl = gfx_text_w_size(vals[i], 17);
        gfxTextSize(x0 + bw - 44 - vwl, yy, vals[i], C_PAPER2, 17);
        yy += 36;
    }
    const char* hint = "B \u8fd4\u56de";                        // B 返回
    gfxTextSize(cx - gfx_text_w_size(hint, 14) / 2, y0 + bh - 20, hint, C_DIM, 14);
    gfxPresent();
}
// 手机/电脑添加片源引导屏: 大号管理地址 + 操作步骤 + 当前计数 + 键盘备用
static void draw_lanhelp(void)
{
    int cx = GFX_WIDTH / 2;
    gfxBegin();
    gfxGradient(0, 0, GFX_WIDTH, GFX_HEIGHT, C_BG_TOP, C_BG_BOT);
    {
        const char* ttl = "\u624b\u673a / \u7535\u8111\u6dfb\u52a0\u7247\u6e90";
        int w = gfx_text_w_size(ttl, 32);
        gfxTextSize(cx - w / 2, 96, ttl, C_PAPER, 32);
    }
    {
        int bw = 820, bh = 96, bx = cx - bw / 2, by = 130;
        gfxRoundRect(bx, by, bw, bh, 22, C_PANEL);
        gfxStrokeRoundRect(bx, by, bw, bh, 22, 2, accent());
        if (lanweb_running()) {
            char url[96];
            snprintf(url, sizeof(url), "http://%s:%d", proxy_host(), lanweb_port());
            int uw = gfx_text_w_size(url, 40);
            gfxTextSize(cx - uw / 2, by + 62, url, accent_hi(), 40);
        } else {
            const char* e = "\u670d\u52a1\u672a\u542f\u52a8, \u8bf7\u6309 A \u91cd\u8bd5";
            int ew = gfx_text_w_size(e, 24);
            gfxTextSize(cx - ew / 2, by + 58, e, C_RED, 24);
        }
    }
    {
        static const char* steps[4] = {
            "1. \u624b\u673a\u6216\u7535\u8111\u8fde\u63a5\u540c\u4e00\u4e2a Wi-Fi",
            "2. \u7528\u6d4f\u89c8\u5668\u6253\u5f00\u4e0a\u9762\u7684\u5730\u5740",
            "3. \u5728\u7f51\u9875\u91cc\u6dfb\u52a0\u6216\u5220\u9664 \u70b9\u64ad\u6e90 / \u8ba2\u9605\u5730\u5740",
            "4. \u4fdd\u5b58\u540e\u7acb\u5373\u751f\u6548, \u6309 B \u8fd4\u56de\u8bbe\u7f6e",
        };
        int y = 280;
        for (int i = 0; i < 4; i++) {
            int w = gfx_text_w_size(steps[i], 20);
            gfxTextSize(cx - w / 2, y, steps[i], C_PAPER2, 20);
            y += 42;
        }
    }
    {
        char cnt[160];
        snprintf(cnt, sizeof(cnt), "\u70b9\u64ad\u6e90 %d (\u5185\u7f6e %d + \u81ea\u5b9a\u4e49 %d)   \u00b7   \u8ba2\u9605\u5730\u5740 %d",
                 g_vsrcn, g_vsrc_builtin_n, g_vsrcn - g_vsrc_builtin_n, g_subs.count);
        int w = gfx_text_w_size(cnt, 20);
        gfxTextSize(cx - w / 2, 482, cnt, accent_hi(), 20);
    }
    {
        const char* tip = "\u6ca1\u6709\u624b\u673a? \u6309 X \u952e\u76d8\u6dfb\u52a0\u70b9\u64ad\u6e90, \u6309 Y \u952e\u76d8\u6dfb\u52a0\u8ba2\u9605";
        int w = gfx_text_w_size(tip, 16);
        gfxTextSize(cx - w / 2, 526, tip, C_MUTE, 16);
    }
    if (strcmp(proxy_host(), "127.0.0.1") == 0) {     // 未连 Wi-Fi 时地址不可达, 给个提醒
        const char* wmsg = "\u672a\u68c0\u6d4b\u5230\u5c40\u57df\u7f51\u5730\u5740, \u8bf7\u786e\u8ba4 Switch \u5df2\u8fde\u63a5 Wi-Fi";
        int ww = gfx_text_w_size(wmsg, 16);
        gfxTextSize(cx - ww / 2, 246, wmsg, C_RED, 16);
    }
    draw_hintbar("B:\u8fd4\u56de\u8bbe\u7f6e  A:\u91cd\u65b0\u68c0\u6d4b\u5730\u5740  X:\u952e\u76d8\u52a0\u70b9\u64ad\u6e90  Y:\u952e\u76d8\u52a0\u8ba2\u9605");
    gfxPresent();
}
static void draw_browse(void)
{
    gfxBegin();
    img_frame_begin();
    gfxGradient(0, 0, GFX_WIDTH, GFX_HEIGHT, C_BG_TOP, C_BG_BOT);
    draw_nav();
    if (g_tab == TAB_SET) draw_settings();
    else if (g_tab == TAB_VOD) draw_vod_tab();
    else if (g_tab == TAB_SRC) draw_vodsrc();
    else draw_grid();
    const char* hint;
    if (g_focus == F_TAB) {
        hint = (g_tab == TAB_VOD)
            ? "\u5de6\u53f3:\u5207\u6362\u9875\u9762  \u4e0b:\u8fdb\u5165  B:\u9000\u51fa"
            : "\u5de6\u53f3:\u5207\u6362\u9875\u9762  \u4e0b:\u8fdb\u5165  B:\u8fd4\u56de\u4e3b\u9875";
    } else if (g_tab == TAB_VOD) {
        hint = (g_focus == F_SUB)
            ? "\u5de6\u53f3:\u5206\u7c7b  \u4e0b:\u7247\u5355  \u4e0a:\u9876\u680f  B:\u9000\u51fa"
            : (g_vkw[0]
               ? "\u65b9\u5411:\u9009\u7247  A:\u9009\u96c6  B:\u6e05\u9664\u641c\u7d22"
               : "\u65b9\u5411:\u9009\u7247  A:\u9009\u96c6  X:\u641c\u7d22  \u53cc\u51fbLB/RB:\u5207\u6e90  \u53cc\u51fbZL/ZR:\u5206\u7c7b  \u2193:\u7ffb\u9875  B:\u9000\u51fa  +:\u8bbe\u7f6e");
    } else if (g_tab == TAB_SET) {
        hint = (g_set_level == 0)
            ? "\u4e0a\u4e0b:\u9009\u5206\u7ec4  A:\u8fdb\u5165  B:\u9000\u51fa\u8bbe\u7f6e"
            : "\u4e0a\u4e0b:\u9009\u9879  \u5de6\u53f3:\u8c03\u6574  A:\u5207\u6362/\u6267\u884c  B:\u8fd4\u56de";
    } else if (g_tab == TAB_SRC) {
        hint = "\u65b9\u5411:\u9009\u62e9  A:\u5207\u6362\u5e76\u8fdb\u5165\u70b9\u64ad  Y:\u5237\u65b0\u5217\u8868  LB/RB:\u7ffb\u9875  B:\u4e0a\u4e00\u5c42  +:\u8bbe\u7f6e";
    } else {
        hint = "\u65b9\u5411:\u9009\u62e9  A:\u64ad\u653e  X:\u6536\u85cf  Y:\u5237\u65b0  LB/RB:\u7ffb\u9875  B:\u4e0a\u4e00\u5c42  +:\u8bbe\u7f6e";
    }
    char hb[512];
    if (g_tab != TAB_SET && g_tab != TAB_VOD && g_focus == F_GRID) {       // 页码并入底部提示(右下角让给版本落款)
        int per = (g_tab == TAB_SRC) ? SRC_PER : PAGE;
        int cnt = view_count();
        int pages = (cnt + per - 1) / per;
        if (pages > 1) {
            snprintf(hb, sizeof(hb), "%s   \u9875 %d/%d", hint, g_sel / per + 1, pages);
            hint = hb;
        }
    }
    if (g_toast[0]) {                          // 中转提示(2.2s 后消失)
        double dt = now_sec() - g_toast_t0;
        if (dt > 2.2) g_toast[0] = 0;
        else {
            int tw = gfx_text_w_size(g_toast, 18);
            int bw = tw + 44, bx = (GFX_WIDTH - bw) / 2, by = 616;
            gfxRoundRect(bx, by, bw, 42, 21, C_PANEL_HI);
            gfxStrokeRoundRect(bx, by, bw, 42, 21, 1, accent());
            gfxTextSize(bx + 22, by + 29, g_toast, C_PAPER, 18);
        }
    }
    draw_hintbar(hint);
    img_frame_end();
    gfxPresent();
}
static void start_play_from_view(void)
{
    Channel c;
    if (!view_channel(&c)) return;
    static char namebuf[PL_NAMELEN];
    snprintf(namebuf, sizeof(namebuf), "%s", c.name);
    g_curname = namebuf;
    hist_push(&g_hist, &c);
    hist_save(&g_hist);
    g_play_ep_next = -1;
    begin_load(c.url, c.headers);
}
static void begin_load(const char* url, const char* headers)
{
    // 对 https m3u8 先拉取改写为本地文件, ffmpeg 不需等待代理冷启动
    static char local_pl[128];
    if (proxy_prepare_playlist(url, "", local_pl, sizeof(local_pl)) == 0) {
        url = local_pl;
        headers = "";
        mlog("begin_load: using local playlist");
    }
    snprintf(load_url, sizeof(load_url), "%s", url);
    snprintf(load_hdr, sizeof(load_hdr), "%s", headers ? headers : "");
    g_paused = 0;
    g_pmenu = 0; g_pmenu_sel = 0;
    g_fs_focus = -2;
    player_set_audio_sel(0); player_set_start_sec(0);   // 新加载默认音轨0/从头播
    g_load_to_pip = g_req_pip; g_req_pip = 0;   // 本次加载成功后是否进选集页小窗
    g_splash_t0 = now_sec();
    g_back_screen = g_screen;      // 记录来源屏幕(播放失败/退出后返回这里)
    mlog("begin_load url=%s back=%d", url, (int)g_back_screen);
    g_open_started = 0;
    g_open_done = 0;
    g_open_rc = -1;
    g_open_has_th = 0;
    g_screen = SC_LOADING;
}

// 加载器工作线程: player_open 阻塞在主线程, 取消由 cancel_watch 线程负责
// (v0.1.55 的 bug 是 busy_thread 跨线程操作 g_pad, 这里用独立 PadState 避免)
static volatile int g_cancel_watch_run = 0;
static pthread_t g_cancel_watch_th;

static void* cancel_watch_thread(void* arg)
{
    (void)arg;
    PadState pw;
    padInitializeDefault(&pw);   // 独立 PadState, 不跟主线程的 g_pad 冲突
    while (g_cancel_watch_run) {
        padUpdate(&pw);
        u64 dn = padGetButtonsDown(&pw);
        if (dn & (HidNpadButton_B | HidNpadButton_Plus)) {
            mlog("cancel_watch: B pressed -> player_cancel");
            player_cancel();
            break;
        }
        usleep(30000);
    }
    return NULL;
}

// 加载器工作线程: 现在不再用, 保留接口
static void* open_worker(void* arg)
{
    (void)arg;
    mlog("open_worker: enter url=%s", load_url);
    g_open_rc = player_open(&g_player, load_url, load_hdr);
    mlog("open_worker: exit rc=%d", g_open_rc);
    g_open_done = 1;
    return NULL;
}

#if MUMU_DEBUG_CMD
// ---- 调试命令(开发版, 见 cmd.h): 通过日志端口 TCP 28500 发文本命令 ----
static const char* screen_name(Screen s)
{
    switch (s) {
    case SC_SPLASH:  return "SPLASH";
    case SC_BROWSE:  return "BROWSE";
    case SC_LOADING: return "LOADING";
    case SC_PLAYING: return "PLAYING";
    case SC_KBD:     return "KBD";
    case SC_CONFIRM: return "CONFIRM";
    case SC_VOD_EP:  return "VOD_EP";
    case SC_LANHELP: return "LANHELP";
    case SC_SRCMGR:  return "SRCMGR";
    case SC_ABOUT:   return "ABOUT";
    }
    return "?";
}
static void dbg_dump(void)
{
    mlog("DUMP screen=%s back=%s tab=%d focus=%d sel=%d",
         screen_name(g_screen), screen_name(g_back_screen), (int)g_tab, (int)g_focus,
         g_sel);
    mlog("DUMP load started=%d done=%d rc=%d has_th=%d url=%s",
         g_open_started, g_open_done, g_open_rc, g_open_has_th, load_url);
    mlog("DUMP player state=%d paused=%d pos=%.1f dur=%.1f live=%d hwdec=%d active_hw=%d",
         g_player.state, g_paused, g_player.position_sec, g_player.duration_sec,
         g_player.is_live, player_get_hwdec(), player_hwdec_active(&g_player));
    mlog("DUMP vod src=%d/%d cat=%d/%d page=%d/%d items=%d sel=%d ep=%d/%d name=%s",
         g_vsrci, g_vsrcn, g_vcati, g_vcatn, g_vpage, g_vpagecnt, g_vitemn, g_vsel,
         g_vesel, g_vepn, g_vname);
    mlog("DUMP lanweb run=%d port=%d host=%s", lanweb_running(), lanweb_port(), proxy_host());
    mlog("DUMP vol=%.1f curname=%s", g_vol, g_curname ? g_curname : "");
}
static u64 dbg_cmd_keys(void)
{
    char cmd[CMD_LINE_MAX];
    if (!cmd_poll(cmd, sizeof(cmd))) return 0;
    if (!strncmp(cmd, "KEY ", 4)) {
        const char* n = cmd + 4;
        if (!strcmp(n, "A"))     return HidNpadButton_A;
        if (!strcmp(n, "B"))     return HidNpadButton_B;
        if (!strcmp(n, "X"))     return HidNpadButton_X;
        if (!strcmp(n, "Y"))     return HidNpadButton_Y;
        if (!strcmp(n, "L"))     return HidNpadButton_L;
        if (!strcmp(n, "R"))     return HidNpadButton_R;
        if (!strcmp(n, "ZL"))    return HidNpadButton_ZL;
        if (!strcmp(n, "ZR"))    return HidNpadButton_ZR;
        if (!strcmp(n, "UP"))    return HidNpadButton_Up;
        if (!strcmp(n, "DOWN"))  return HidNpadButton_Down;
        if (!strcmp(n, "LEFT"))  return HidNpadButton_Left;
        if (!strcmp(n, "RIGHT")) return HidNpadButton_Right;
        if (!strcmp(n, "PLUS"))  return HidNpadButton_Plus;
        if (!strcmp(n, "MINUS")) return HidNpadButton_Minus;
        mlog("dbgcmd: unknown key '%s'", n);
        return 0;
    }
    if (!strcmp(cmd, "DUMP")) { dbg_dump(); return 0; }
    if (!strncmp(cmd, "LOGFILE", 7) || !strncmp(cmd, "LOG", 3)) {
        // 读取内存环形缓冲尾部(避免和 log.txt 的 g_fp 冲突)
        int maxlines = 60;
        const char* arg = strchr(cmd, ' ');
        if (arg) { arg++; while (*arg == ' ') arg++; if (*arg >= '0' && *arg <= '9') maxlines = atoi(arg); }
        if (maxlines > 200) maxlines = 200;
        // 从 log.c 拿环形缓冲内容: 用 mlog 输出最近 N 行
        // 简化: 直接读 log.txt 前先关闭再重开 g_fp
        extern FILE* log_get_fp(void);
        extern void log_reopen(void);
        FILE* lf = log_get_fp();
        if (lf) { fflush(lf); fseek(lf, 0, SEEK_SET); }
        else { lf = fopen("sdmc:/switch/MuMuTV/log.txt", "r"); }
        if (!lf) { mlog("LOGFILE: no log.txt"); return 0; }
        static char lines[200][200];
        int cnt = 0;
        char rd[256];
        while (fgets(rd, sizeof(rd), lf)) {
            int nl = (int)strlen(rd);
            while (nl > 0 && (rd[nl-1] == '\n' || rd[nl-1] == '\r')) rd[--nl] = 0;
            snprintf(lines[cnt % 200], 200, "%s", rd);
            cnt++;
        }
        if (!log_get_fp()) fclose(lf);
        else log_reopen();  // 恢复 append 位置
        int start = cnt > maxlines ? cnt - maxlines : 0;
        mlog("LOGFILE: %d lines (showing last %d)", cnt, cnt - start);
        for (int i = start; i < cnt; i++)
            mlog("LOG| %s", lines[i % 200]);
        return 0;
    }
    if (!strncmp(cmd, "PLAY ", 5)) {
        mlog("dbgcmd: PLAY %s", cmd + 5);
        g_curname = "dbg";
        begin_load(cmd + 5, "");
        return 0;
    }
    mlog("dbgcmd: unknown cmd '%s'", cmd);
    return 0;
}
#endif

// 当前点播集收藏状态 / 切换(收藏 tab 可看到并播放; 按 URL 去重)
static int ep_fav_on(void)
{
    if (g_play_ep < 0 || g_play_ep >= g_vepn) return 0;
    return fav_contains(&g_fav, g_vep[g_play_ep].url);
}
static void ep_fav_toggle(void)
{
    int ep = (g_play_ep >= 0 && g_play_ep < g_vepn) ? g_play_ep : g_vesel;
    if (g_back_screen != SC_VOD_EP || ep < 0 || ep >= g_vepn) {
        osd_msg("\u5f53\u524d\u65e0\u53ef\u6536\u85cf\u5185\u5bb9");    // 当前无可收藏内容
        return;
    }
    Channel c; memset(&c, 0, sizeof(c));
    snprintf(c.name, sizeof(c.name), "%s %s", g_vname, g_vep[ep].title);
    snprintf(c.url, sizeof(c.url), "%s", g_vep[ep].url);
    snprintf(c.group, sizeof(c.group), "\u70b9\u64ad");   // 点播
    int on = fav_toggle(&g_fav, &c);
    fav_save(&g_fav);
    osd_msg(on ? "\u5df2\u6536\u85cf" : "\u5df2\u53d6\u6d88\u6536\u85cf");   // 已收藏 / 已取消收藏
}
static const char* pm_label(int i)
{
    switch (i) {
    case 0: return g_paused ? "\u7ee7\u7eed\u64ad\u653e" : "\u6682\u505c";     // 继续播放 / 暂停
    case 1: return "\u5feb\u9000 30 \u79d2";                                        // 快退 30 秒
    case 2: return "\u5feb\u8fdb 30 \u79d2";                                        // 快进 30 秒
    case 3: return "\u4e0a\u4e00\u96c6";                                             // 上一集
    case 4: return "\u4e0b\u4e00\u96c6";                                             // 下一集
    case 5: return "\u6536\u85cf";                                                   // 收藏
    case 6: return "\u97f3\u8f68";                                                   // 音轨
    case 7: return "\u5b57\u5e55";                                                   // 字幕
    case 8: return "\u7ebf\u8def";                                                   // 线路
    case 9: return "\u753b\u9762\u6bd4\u4f8b";                                         // 画面比例
    case 10: return "\u786c\u89e3 / \u8f6f\u89e3";                                   // 硬解 / 软解
    default: return (g_back_screen == SC_VOD_EP) ? "\u9009\u96c6" : "\u8fd4\u56de\u5217\u8868";   // 选集 / 返回列表
    }
}
static const char* pm_value(int i)
{
    static char lb[40];
    if (i == 3) return (g_vepn > 0 && g_vesel > 0 && g_back_screen == SC_VOD_EP) ? NULL : "\u65e0";   // 无上一集
    if (i == 4) return (g_vepn > 0 && g_vesel + 1 < g_vepn && g_back_screen == SC_VOD_EP) ? NULL : "\u65e0";   // 无下一集
    if (i == 5) return ep_fav_on() ? "\u5df2\u6536\u85cf" : "\u672a\u6536\u85cf";   // 已收藏 / 未收藏
    if (i == 6) {
        if (g_player.astream_n <= 0) return "\u65e0";
        snprintf(lb, sizeof(lb), "%d/%d", g_player.astream_sel + 1, g_player.astream_n);
        return lb;
    }
    if (i == 7) return g_player.substream_n > 0 ? "\u6682\u672a\u652f\u6301" : "\u65e0";   // 暂未支持 / 无
    if (i == 8) {
        if (g_vline_n <= 1) return "\u65e0";
        snprintf(lb, sizeof(lb), "%d/%d", g_vline + 1, g_vline_n);
        return lb;
    }
    if (i == 9) {
        int a = player_get_aspect();
        return a == 0 ? "\u9002\u5e94" : (a == 1 ? "\u62c9\u4f38" : "\u88c1\u6ee1");   // 适应/拉伸/裁满
    }
    if (i == 10) return player_get_hwdec() ? "\u786c\u89e3" : "\u8f6f\u89e3";
    return NULL;
}

// 播放控制菜单(Y 呼出; 上下选 A 确认 B/Y 关闭)
static void draw_pmenu(void)
{
    int w = 520, ih = 50, pad = 16;
    int h = pad + 26 + PM_N * ih + pad;
    int x = (GFX_WIDTH - w) / 2, y = (GFX_HEIGHT - h) / 2;
    gfxRectA(0, 0, GFX_WIDTH, GFX_HEIGHT, 0x000000, 120);
    gfxRoundRect(x, y, w, h, 18, C_PANEL_D);
    gfxStrokeRoundRect(x, y, w, h, 18, 1, C_LINE2);
    gfxTextSize(x + pad + 8, y + pad + 14, "\u63a7\u5236", accent_hi(), 15);   // 控制
    int ry = y + pad + 26;
    for (int i = 0; i < PM_N; i++) {
        const char* label = pm_label(i);
        const char* value = pm_value(i);
        int sel = (i == g_pmenu_sel);
        gfxRoundRect(x + pad, ry, w - pad * 2, ih - 6, 12, sel ? C_PANEL_HI : C_PANEL);
        if (sel) gfxStrokeRoundRect(x + pad, ry, w - pad * 2, ih - 6, 12, 2, accent());
        gfxTextSize(x + pad + 20, ry + 29, label, sel ? C_PAPER : C_PAPER2, 19);
        if (value) {
            int vw = gfx_text_w_size(value, 17);
            gfxTextSize(x + w - pad - 20 - vw, ry + 29, value, sel ? accent_hi() : C_MUTE, 17);
        }
        ry += ih;
    }
}

// ==================== 全屏播放控件层 (参考 MuMuVideo-Open/h700 _render_fs_controls, v0.1.82) ====================
#define FS_N 7
// --- 矢量图标基元(仿 h700 graphic.ctrl_icon: 比例化多边形 + 超采样抗锯齿) ---
static int osd_pip(const double (*pts)[2], int n, double px, double py)
{
    int inside = 0;
    for (int i = 0, j = n - 1; i < n; j = i++) {
        double xi = pts[i][0], yi = pts[i][1], xj = pts[j][0], yj = pts[j][1];
        if (((yi > py) != (yj > py)) &&
            (px < (xj - xi) * (py - yi) / (yj - yi + 1e-9) + xi))
            inside = !inside;
    }
    return inside;
}
// 多边形填充: 逐像素超采样(边多时降为 2x2 省 CPU), 边缘按覆盖比例半透明
static void osd_poly(const double (*pts)[2], int n, u32 col)
{
    double minx = 1e9, miny = 1e9, maxx = -1e9, maxy = -1e9;
    for (int i = 0; i < n; i++) {
        if (pts[i][0] < minx) minx = pts[i][0];
        if (pts[i][0] > maxx) maxx = pts[i][0];
        if (pts[i][1] < miny) miny = pts[i][1];
        if (pts[i][1] > maxy) maxy = pts[i][1];
    }
    int x0 = (int)floor(minx), x1 = (int)ceil(maxx);
    int y0 = (int)floor(miny), y1 = (int)ceil(maxy);
    u32 rgb = col & 0xFFFFFF;
    int S = (n > 10) ? 2 : 3, tot = S * S;
    for (int y = y0; y <= y1; y++) {
        for (int x = x0; x <= x1; x++) {
            int cnt = 0;
            for (int sy = 0; sy < S; sy++)
                for (int sx = 0; sx < S; sx++)
                    if (osd_pip(pts, n, x + (sx + 0.5) / S, y + (sy + 0.5) / S)) cnt++;
            if (!cnt) continue;
            if (cnt >= tot) gfxRect(x, y, 1, 1, col);
            else gfxRectA(x, y, 1, 1, rgb, (cnt * 255) / tot);
        }
    }
}
static void osd_tri3(double x0, double y0, double x1, double y1, double x2, double y2, u32 col)
{
    double p[3][2] = { { x0, y0 }, { x1, y1 }, { x2, y2 } };
    osd_poly(p, 3, col);
}
static void osd_bar(int x, int y, int w, int h, u32 col)
{
    int r = w < h ? w / 2 : h / 2;
    if (r > 2) r = 2;
    gfxRoundRect(x, y, w, h, r, col);
}
// 椭圆弧(角度制, 0=3点钟, y 轴朝下顺时针), 用于音轨声波
static void osd_arc(int cx, int cy, double rx, double ry, double a0, double a1, u32 col, int thick)
{
    int steps = (int)(fabs(a1 - a0) / 5.0) + 2;
    double px = 0, py = 0;
    for (int i = 0; i <= steps; i++) {
        double a = (a0 + (a1 - a0) * i / steps) * M_PI / 180.0;
        double x = cx + rx * cos(a), y = cy + ry * sin(a);
        if (i) gfxLine((int)(px + 0.5), (int)(py + 0.5), (int)(x + 0.5), (int)(y + 0.5), col, thick);
        px = x; py = y;
    }
}
// 参数化心形(与 h700 _heart_pts 同式): filled=1 实心填充, 否则沿曲线描边
static void osd_heart(int cx, int cy, int r, u32 col, int filled)
{
    int n = 36;
    double raw[36][2];
    double minx = 1e9, miny = 1e9, maxx = -1e9, maxy = -1e9;
    for (int i = 0; i < n; i++) {
        double t = 2 * M_PI * i / n;
        double hx = 16 * pow(sin(t), 3);
        double hy = 13 * cos(t) - 5 * cos(2 * t) - 2 * cos(3 * t) - cos(4 * t);
        raw[i][0] = hx; raw[i][1] = hy;
        if (hx < minx) minx = hx;
        if (hx > maxx) maxx = hx;
        if (hy < miny) miny = hy;
        if (hy > maxy) maxy = hy;
    }
    double ox = (minx + maxx) / 2.0, oy = (miny + maxy) / 2.0;
    double ext = (maxx - minx) > (maxy - miny) ? (maxx - minx) : (maxy - miny);
    double sc = (2.0 * r) / ext;
    double pts[36][2];
    for (int i = 0; i < n; i++) {
        pts[i][0] = cx + (raw[i][0] - ox) * sc;
        pts[i][1] = cy - (raw[i][1] - oy) * sc;
    }
    if (filled) { osd_poly(pts, n, col); return; }
    int lw = (int)round(r * 0.26);
    if (lw < 2) lw = 2;
    for (int i = 0; i < n; i++) {
        int j = (i + 1) % n;
        gfxLine((int)(pts[i][0] + 0.5), (int)(pts[i][1] + 0.5),
                (int)(pts[j][0] + 0.5), (int)(pts[j][1] + 0.5), col, lw);
    }
}
static const char* fs_label(int i)
{
    static const char* names[FS_N] = {
        "\u4e0a\u4e00\u96c6", "\u6682\u505c", "\u4e0b\u4e00\u96c6", "\u5b57\u5e55", "\u97f3\u8f68", "\u6536\u85cf", "\u9009\u96c6"
    };
    if (i < 0 || i >= FS_N) return "";
    if (i == 1) return g_paused ? "\u7ee7\u7eed\u64ad\u653e" : "\u6682\u505c";
    if (i == 5) return ep_fav_on() ? "\u53d6\u6d88\u6536\u85cf" : "\u6536\u85cf";
    return names[i];
}
static void fs_focus_move(u64 k)
{
    int cur = g_fs_focus;
    int base = (cur == -2) ? 1 : cur;
    if (k & HidNpadButton_Up)        cur = (base != -1) ? -1 : 1;
    else if (k & HidNpadButton_Down) cur = (base == -1) ? 1 : base;
    else if (k & HidNpadButton_Left) cur = (base <= 0) ? -1 : base - 1;
    else if (k & HidNpadButton_Right)cur = (base >= FS_N - 1) ? -1 : base + 1;
    if (cur != g_fs_focus) {
        g_fs_focus = cur;
        osd_msg(cur == -1 ? "\u8fdb\u5ea6\u6761" : fs_label(cur));
    }
}
static void draw_fs_icon(int i, int cx, int cy, u32 col, u32 bg)
{
    (void)bg;
    double r = 11;                 // 图标基准半径(与 h700 icon_aa r=11 对齐)
    switch (i) {
    case 0: {  // 上一集 |◀ (Material SkipPrevious)
        int bw = (int)(r * 0.20); if (bw < 2) bw = 2;
        osd_bar((int)(cx - r * 0.92), (int)(cy - r * 0.82), bw, (int)(r * 1.64), col);
        osd_tri3(cx + r * 0.80, cy - r * 0.78, cx + r * 0.80, cy + r * 0.78, cx - r * 0.52, cy, col);
        break;
    }
    case 1:   // 暂停 / 播放
        if (g_paused) {
            osd_tri3(cx - r * 0.6, cy - r, cx - r * 0.6, cy + r, cx + r, cy, col);
        } else {
            int bw = (int)(r * 0.34);
            osd_bar((int)(cx - r * 0.7), (int)(cy - r), bw, (int)(2 * r), col);
            osd_bar((int)(cx + r * 0.7 - bw), (int)(cy - r), bw, (int)(2 * r), col);
        }
        break;
    case 2: {  // 下一集 ▶| (Material SkipNext)
        int bw = (int)(r * 0.20); if (bw < 2) bw = 2;
        osd_bar((int)(cx + r * 0.92 - bw), (int)(cy - r * 0.82), bw, (int)(r * 1.64), col);
        osd_tri3(cx - r * 0.80, cy - r * 0.78, cx - r * 0.80, cy + r * 0.78, cx + r * 0.52, cy, col);
        break;
    }
    case 3: {  // 字幕: 圆角外框 + 底部两条左对齐短横
        int lw = (int)round(r * 0.13); if (lw < 1) lw = 1;
        gfxStrokeRoundRect((int)(cx - r * 0.92), (int)(cy - r * 0.68),
                           (int)(r * 1.84), (int)(r * 1.36), (int)(r * 0.20), lw, col);
        gfxLine((int)(cx - r * 0.62), (int)(cy + r * 0.10), (int)(cx + r * 0.10), (int)(cy + r * 0.10), col, lw);
        gfxLine((int)(cx - r * 0.62), (int)(cy + r * 0.40), (int)(cx + r * 0.62), (int)(cy + r * 0.40), col, lw);
        break;
    }
    case 4: {  // 音轨: 梯形喇叭 + 两段弧线声波
        double sp[6][2] = {
            { cx - r * 0.80, cy - r * 0.30 }, { cx - r * 0.30, cy - r * 0.30 },
            { cx + r * 0.10, cy - r * 0.80 }, { cx + r * 0.10, cy + r * 0.80 },
            { cx - r * 0.30, cy + r * 0.30 }, { cx - r * 0.80, cy + r * 0.30 },
        };
        osd_poly(sp, 6, col);
        int lw = (int)round(r * 0.14); if (lw < 1) lw = 1;
        osd_arc((int)(cx + r * 0.225), cy, r * 0.325, r * 0.55, -60, 60, col, lw);
        osd_arc((int)(cx + r * 0.41), cy, r * 0.51, r * 0.88, -60, 60, col, lw);
        break;
    }
    case 5:   // 收藏
        osd_heart(cx, cy, (int)r, col, ep_fav_on());
        break;
    default: { // 选集 / 回小窗: 四角括号(h700 fullscreen)
        int lw = (int)(r * 0.16); if (lw < 2) lw = 2;
        double q = r * 0.85;
        int sx[4] = { -1, 1, -1, 1 }, sy[4] = { -1, -1, 1, 1 };
        for (int k = 0; k < 4; k++) {
            gfxLine((int)(cx + sx[k] * q), (int)(cy + sy[k] * q),
                    (int)(cx + sx[k] * q), (int)(cy + sy[k] * q * 0.45), col, lw);
            gfxLine((int)(cx + sx[k] * q), (int)(cy + sy[k] * q),
                    (int)(cx + sx[k] * q * 0.45), (int)(cy + sy[k] * q), col, lw);
        }
        break;
    }
    }
}

// 全屏播放 OSD 中央短提示(h700 风: 半透明圆角卡片 + 白字)
static void draw_osd_msg(void)
{
    double dt = now_sec() - g_osd_msg_t0;
    if (!g_osd_msg[0] || dt > 1.4) return;
    int tw = gfx_text_w_size(g_osd_msg, 22);
    int bw = tw + 64;
    if (bw < 200) bw = 200;
    int bx = (GFX_WIDTH - bw) / 2, by = 286;
    gfxRoundRectA(bx, by, bw, 68, 16, 0x0B0D12, 184);
    gfxStrokeRoundRect(bx, by, bw, 68, 16, 2, 0x2E3542);
    gfxTextSize(GFX_WIDTH / 2 - tw / 2, by + 43, g_osd_msg, 0xFFFFFF, 22);
}

static void overlay(void)
{
    // 1) 底部极细进度条: 控件收起时也始终显示
    if (!g_player.is_live && g_player.duration_sec > 0) {
        double f = g_player.position_sec / g_player.duration_sec;
        if (f < 0) f = 0;
        if (f > 1) f = 1;
        gfxRect(0, GFX_HEIGHT - 3, GFX_WIDTH, 3, 0x1A1D24);
        int fw = (int)(GFX_WIDTH * f);
        if (fw > 2) gfxRect(0, GFX_HEIGHT - 3, fw, 3, accent());
    }
    if (!g_osd) {
        draw_osd_msg();
        if (g_pmenu) draw_pmenu();
        return;
    }
    // 2) 顶部细提示条: 独立计时, 无操作 3s 后先淡出(暂停态也淡出, 只保留底部控件面板供操作)
    if (now_sec() - g_osd_t0 < 3.0) {
        gfxRectA(0, 0, GFX_WIDTH, 36, 0x080A0F, 199);
        const char* tip = g_paused
            ? "\u65b9\u5411\u952e\u9009\u62e9 \u00b7 A \u6267\u884c \u00b7 B \u56de\u9009\u96c6"
            : "Y \u6536\u8d77\u63a7\u4ef6 \u00b7 \u2190\u2192 \u5feb\u8fdb\u9000 \u00b7 A \u6682\u505c \u00b7 X \u83dc\u5355";
        int tw = gfx_text_w_size(tip, 14);
        gfxTextSize(GFX_WIDTH / 2 - tw / 2, 23, tip, 0xC9CFDA, 14);
    }
    // 3) 底部控件层(高 140)
    int y0 = GFX_HEIGHT - 140;
    gfxRectA(0, y0, GFX_WIDTH, 140, 0x080A0F, 209);
    // 3.1 标题行: 左剧名 / 右解码方式 · 集数
    gfxTextSize(18, y0 + 24, g_curname ? g_curname : "", 0xF2F4F8, 19);
    {
        char right[128];
        const char* dec = player_get_hwdec() ? "\u786c\u4ef6\u89e3\u7801" : "\u8f6f\u4ef6\u89e3\u7801";
        if (g_back_screen == SC_VOD_EP && g_vepn > 0)
            snprintf(right, sizeof(right), "%s \u00b7 %d/%d", dec, g_vesel + 1, g_vepn);
        else
            snprintf(right, sizeof(right), "%s", dec);
        int rw = gfx_text_w_size(right, 15);
        gfxTextSize(GFX_WIDTH - 18 - rw, y0 + 22, right, 0xA8B0BE, 15);
    }
    // 3.2 进度条 + 左右时间(暂停聚焦进度条时加粗描边)
    int py = y0 + 46;
    int on_prog = (g_paused && g_fs_focus == -1);
    {
        double ratio = 0.0;
        if (!g_player.is_live && g_player.duration_sec > 0) {
            ratio = g_player.position_sec / g_player.duration_sec;
            if (ratio < 0) ratio = 0;
            if (ratio > 1) ratio = 1;
        }
        int bx0 = 92, bx1 = GFX_WIDTH - 92;
        int bh = on_prog ? 8 : 5;
        gfxRoundRect(bx0, py, bx1 - bx0, bh, 3, 0x3A414D);
        int px = bx0 + (int)((double)(bx1 - bx0) * ratio);
        if (px - bx0 >= 4) gfxRoundRect(bx0, py, px - bx0, bh, 3, accent());
        int kr = on_prog ? 8 : 6;
        gfxRoundRect(px - kr, py + bh / 2 - kr, kr * 2, kr * 2, kr, 0xFCFAF6);
        if (on_prog) gfxStrokeRoundRect(bx0 - 6, py - 7, bx1 - bx0 + 12, 22, 6, 2, accent());
        char a[16] = "00:00", b[16] = "--:--";
        if (!g_player.is_live && g_player.duration_sec > 0) {
            fmt_time(a, sizeof(a), g_player.position_sec);
            fmt_time(b, sizeof(b), g_player.duration_sec);
        }
        gfxTextSize(18, py + 8, a, 0xF2F4F8, 15);
        int bw2 = gfx_text_w_size(b, 15);
        gfxTextSize(GFX_WIDTH - 18 - bw2, py + 8, b, 0xA8B0BE, 15);
    }
    // 3.3 圆形图标按钮行(7 个, h700 同序: 上一集/暂停/下一集/字幕/音轨/收藏/选集)
    int cy = y0 + 96;
    {
        float span = (float)(GFX_WIDTH - 60) / (float)FS_N;
        for (int i = 0; i < FS_N; i++) {
            int cx2 = (int)(30 + span * (i + 0.5f));
            int focused = (g_paused && g_fs_focus == i);
            int rr = 24;
            u32 bgc = focused ? accent() : 0x1C212B;
            gfxRoundRect(cx2 - rr, cy - rr, rr * 2, rr * 2, rr, bgc);
            u32 col = focused ? 0xFFFFFF : 0xC9CFDA;
            if (i == 5 && ep_fav_on() && !focused) col = g_th.heart;
            draw_fs_icon(i, cx2, cy, col, bgc);
        }
    }
    draw_osd_msg();
    if (g_pmenu) draw_pmenu();
}

// 从全屏回选集页: 播放不暂停, 缩为左上小窗(PiP)
static void enter_pip_from_playing(void)
{
    g_pmenu = 0;
    g_paused = 0;
    g_fs_focus = -2;
    player_set_paused(&g_player, 0);      // 明确保证继续播放
    g_pip = 1;
    g_play_ep = g_vesel;
    player_set_pip(1, PIP_W, PIP_H);
    g_screen = SC_VOD_EP;
}
static void prefetch_visible(void)
{
    // 收藏/历史的频道记录不带封面图; 点播封面由 vod_prefetch_pics 统一预取
}
static void set_adjust(int row, int d)
{
    if (row == 0) {
        g_vol += 0.1f * (float)d;
        if (g_vol > 1) g_vol = 1;
        if (g_vol < 0) g_vol = 0;
        audio_set_volume(g_vol);
        persist_settings();
    } else if (row == 1) {
        player_set_hwdec(!player_get_hwdec());
    } else if (row == 2) {
        g_set.auto_next = !g_set.auto_next;
        persist_settings();
    } else if (row == 3) {
        g_set.accent = (g_set.accent + d + THEME_N) % THEME_N;
        theme_apply(g_set.accent);
        persist_settings();
    }
}
static void open_lan_help(void)
{
    if (!lanweb_running()) {
        int rc = lanweb_start(28502);
        mlog("lanweb_start rc=%d", rc);
    }
    sync_lanweb();
    g_screen = SC_LANHELP;
}
static void open_srcmgr(void)
{
    g_srcmgr_sel = g_vsrci;
    if (g_srcmgr_sel >= g_vsrcn) g_srcmgr_sel = 0;
    g_screen = SC_SRCMGR;
}
static void set_activate(int row)
{
    if (row == 1) player_set_hwdec(!player_get_hwdec());
    else if (row == 2) { g_set.auto_next = !g_set.auto_next; persist_settings(); }
    else if (row == 3) { g_set.accent = (g_set.accent + 1) % THEME_N; theme_apply(g_set.accent); persist_settings(); }
    else if (row == 4) open_srcmgr();
    else if (row == 5) open_lan_help();
    else if (row == 6) {                          // 刷新片源: 原地刷新, 不再跳页
        vod_load_sources();
        sync_lanweb();
        refresh_sources();
        toast("\u5df2\u5237\u65b0\u7247\u6e90");
    }
    else if (row == 7) { g_fav.count = 0; fav_save(&g_fav); }
    else if (row == 8) { g_hist.count = 0; hist_save(&g_hist); }
}
int main(void)
{
    padConfigureInput(1, HidNpadStyleSet_NpadStandard);
    padInitializeDefault(&g_pad);
    if (gfxInit() != 0) {
        consoleInit(NULL);
        printf("gfx init failed\nPress + to exit\n");
        while (appletMainLoop()) {
            padUpdate(&g_pad);
            if (padGetButtonsDown(&g_pad) & HidNpadButton_Plus) break;
            consoleUpdate(NULL);
        }
        consoleExit(NULL);
        return 1;
    }
    // 先读设置并应用主题(启动页光晕/配色也要跟主题)
    settings_load(&g_set);
    g_vol = g_set.volume;
    theme_apply(g_set.accent);
    // ---- show splash immediately ----
    g_splash_t0 = now_sec();
    load_logo();
    draw_splash();           // first frame
    splash_start();          // background thread keeps animating

    splash_status("\u521d\u59cb\u5316\u7f51\u7edc...");  // 初始化网络...
    net_init();
    log_init();
    img_prefetch_start();
    mlog("MuMu TV start v%s", MUMU_VERSION);
    int lrc = log_net_start(28500);
    mlog("log_net_start rc=%d", lrc);

    splash_status("\u542f\u52a8\u4ee3\u7406...");  // 启动代理...
    int prc = proxy_start(28501);
    mlog("proxy_start rc=%d", prc);

    splash_status("\u52a0\u8f7d\u8bbe\u7f6e...");  // 加载设置...
    // (设置已在启动最前读取并应用主题, 这里不再重复读盘)

    splash_status("\u521d\u59cb\u5316\u97f3\u9891...");  // 初始化音频...
    int arc = audio_start();
    mlog("audio_start rc=%d running=%d", arc, audio_running());
    audio_set_volume(g_vol);
    player_set_overlay(overlay);

    splash_status("\u52a0\u8f7d\u7247\u6e90...");  // 加载片源...
    subs_load(&g_subs);
    refresh_sources();
    fav_load(&g_fav);
    hist_load(&g_hist);
    on_tab_change();

    // ensure splash shows at least 1.2s total
    splash_status("");
    {
        double wait_end = g_splash_t0 + 1.2;
        while (now_sec() < wait_end) usleep(50000);
    }
    splash_stop();           // stop animation thread before main loop
    // 统一主页: 点播 tab 作为起点(片源/收藏/历史/设置同属顶栏 tab)
    g_screen = SC_BROWSE;
    g_tab = TAB_VOD;
    g_focus = F_GRID;
    g_sel = 0;
    vod_load_sources();
    sync_lanweb();
    vod_ensure_loaded();

    while (appletMainLoop()) {
        padUpdate(&g_pad);
        u64 k = padGetButtonsDown(&g_pad);
#if MUMU_DEBUG_CMD
        k |= dbg_cmd_keys();   // 调试命令通道(开发版): 注入按键 / DUMP / PLAY
        if (k) mlog("input keys=0x%llx", (unsigned long long)k);
#endif
        lan_poll_ops();        // 手机网页提交的增删片源操作(主循环轮询应用)
        // + 键: 打开设置(记住来源 tab, 设置页 B 保存并返回)
        if ((k & HidNpadButton_Plus) && g_screen == SC_BROWSE) {
            if (g_tab != TAB_SET) switch_tab(TAB_SET);
            g_focus = F_GRID; g_sel = 0; g_set_level = 0;
        }
        img_prefetch_pause(g_screen != SC_BROWSE && g_screen != SC_VOD_EP);   // 播放/加载时不抢带宽

        if (g_screen == SC_CONFIRM) {
            gfxBegin();
            gfxGradient(0, 0, GFX_WIDTH, GFX_HEIGHT, C_BG_TOP, C_BG_BOT);
            int bx = GFX_WIDTH/2 - 260, by = GFX_HEIGHT/2 - 110;
            gfxRoundRect(bx, by, 520, 220, 18, C_INK_850);
            gfxRect(bx, by, 520, 6, accent());
            gfxTextf(GFX_WIDTH/2 - 120, by + 60, C_PAPER, "\u9000\u51fa MuMu TV?");
            gfxTextf(GFX_WIDTH/2 - 150, by + 130, C_PAPER2, "A: \u786e\u5b9a\u9000\u51fa    B: \u53d6\u6d88");
            gfxPresent();
            if (k & HidNpadButton_A) break;   // 退出确认(关闭交给循环外统一处理, 避免重复 close)
            if (k & (HidNpadButton_B | HidNpadButton_Plus)) g_screen = g_confirm_back;
            usleep(60000);
            continue;
        }

        if (g_screen == SC_BROWSE) {
            vod_poll_cats();       // 分类后台结果应用(切源/刷新后)
            // 点播异步页加载轮询: 后台线程取回后应用到界面(不阻塞主循环)
            if (g_vpending) {
                static VodItem itmp[VOD_MAXITEM];
                int vcnt = 0, pc = 0;
                if (vcache_take(g_vp_api, g_vp_tid, g_vp_page, itmp, &vcnt, &pc)) {
                    vod_apply_items(itmp, vcnt, pc);
                    g_vpending = 0;
                    vod_prefetch_task(g_vp_api, g_vp_tid, g_vp_page + 1);
                } else {
                    int need = 0;
                    pthread_mutex_lock(&g_vfm);
                    if (!g_vf_busy && !g_vf_has) need = 1;
                    else if (g_vf_has && (g_vf_page != g_vp_page || g_vf_tid != g_vp_tid || strcmp(g_vf_api, g_vp_api))) need = 1;
                    pthread_mutex_unlock(&g_vfm);
                    if (need) vod_prefetch_task(g_vp_api, g_vp_tid, g_vp_page);
                }
            }
            int cnt = (g_tab == TAB_SET) ? SET_N : (g_tab == TAB_VOD) ? g_vitemn : view_count();
            int tabi = (int)g_tab;
            if (g_focus == F_TAB) {                       // 顶栏: 左右直切页面(不循环)
                if ((k & HidNpadButton_Left)  && tabi > 0)            switch_tab((Tab)(tabi - 1));
                if ((k & HidNpadButton_Right) && tabi + 1 < TAB_COUNT) switch_tab((Tab)(tabi + 1));
                if (k & (HidNpadButton_Down | HidNpadButton_A))
                    g_focus = tab_has_sub() ? F_SUB : F_GRID;
                if (k & HidNpadButton_B) {
                    if (g_tab == TAB_VOD) { g_confirm_back = SC_BROWSE; g_screen = SC_CONFIRM; continue; }
                    switch_tab(TAB_VOD);                  // 其它页 B: 回主页(点播)
                }
            } else if (g_tab == TAB_VOD) {
                if (g_focus == F_SUB) {                   // 分类行
                    if (g_vcatn > 0) {
                        if (k & HidNpadButton_Left)  vod_select_cat((g_vcati + g_vcatn - 1) % g_vcatn);
                        if (k & HidNpadButton_Right) vod_select_cat((g_vcati + 1) % g_vcatn);
                    }
                    if (k & (HidNpadButton_Down | HidNpadButton_A)) g_focus = F_GRID;
                    if (k & HidNpadButton_Up) g_focus = F_TAB;
                    if (k & HidNpadButton_B) { g_confirm_back = SC_BROWSE; g_screen = SC_CONFIRM; continue; }
                } else {                                  // 海报网格
                    if (cnt > 0) {
                        if (k & HidNpadButton_Left)  { if (g_vsel % COLS) g_vsel--; }
                        if (k & HidNpadButton_Right) { if (g_vsel % COLS < COLS - 1 && g_vsel + 1 < cnt) g_vsel++; }
                        if (k & HidNpadButton_Up)    { if (g_vsel >= COLS) g_vsel -= COLS; else g_focus = F_SUB; }
                        if (k & HidNpadButton_Down)  {
                            if (g_vsel + COLS < cnt) g_vsel += COLS;
                            else if (g_vpage < g_vpagecnt) { g_vpage++; g_vsel = 0; g_vitemn = 0; g_vpending = 0; vod_do_items(); }   // 末行 ↓ 翻页(先清空旧页)
                        }
                        if (k & HidNpadButton_A)     vod_pick_item();
                    } else if (k & HidNpadButton_Up) g_focus = F_SUB;
                    if (k & HidNpadButton_Y) {          // Y: 刷新当前源分类/片单(立即响应)
                        g_vcati = 0; g_vpage = 1; g_vsel = 0;
                        g_vcatn = 0; g_vitemn = 0; g_vpending = 0;
                        vod_request_cats(g_vsrc[g_vsrci].api);
                    }
                    if (!g_vkw[0] && (k & HidNpadButton_X)) {      // X: 搜索当前点播源
                        char kw[64] = {0};
                        int r = input_text_sys("\u641c\u7d22\u5267\u540d", "", kw, sizeof(kw));   // 搜索剧名
                        if (r == 1 && kw[0]) {
                            snprintf(g_vkw, sizeof(g_vkw), "%s", kw);
                            g_vpage = 1; g_vsel = 0;
                            g_vitemn = 0; g_vpending = 0;
                            vod_do_items();
                        }
                    }
                    if (k & HidNpadButton_B) {
                        if (g_vkw[0]) { g_vkw[0] = 0; g_vpage = 1; g_vsel = 0; g_vitemn = 0; g_vpending = 0; vod_do_items(); }   // 退出搜索回分类片单
                        else { g_confirm_back = SC_BROWSE; g_screen = SC_CONFIRM; }                // 最外层 B = 退出确认
                        continue;
                    }
                    if (g_vcatn > 1 && !g_vkw[0]) {
                        double tn = now_sec();
                        if (k & HidNpadButton_ZR) {
                            if (is_dbl_tap(&g_dbl_zr_t, tn)) vod_select_cat((g_vcati + 1) % g_vcatn);   // 双击 ZR: 下一个分类
                            else toast("\u53cc\u51fb ZR \u5207\u5230\u4e0b\u4e00\u4e2a\u5206\u7c7b");
                        }
                        if (k & HidNpadButton_ZL) {
                            if (is_dbl_tap(&g_dbl_zl_t, tn)) vod_select_cat((g_vcati + g_vcatn - 1) % g_vcatn);   // 双击 ZL: 上一个分类
                            else toast("\u53cc\u51fb ZL \u5207\u5230\u4e0a\u4e00\u4e2a\u5206\u7c7b");
                        }
                    }
                }
                if (!g_vkw[0] && g_vsrcn > 1 && (k & (HidNpadButton_L | HidNpadButton_R))) {
                    double tn = now_sec();
                    if (k & HidNpadButton_R) {
                        if (is_dbl_tap(&g_dbl_rb_t, tn)) vod_switch_source((g_vsrci + 1) % g_vsrcn);   // 双击 RB: 下一个源
                        else toast("\u53cc\u51fb RB \u5207\u5230\u4e0b\u4e00\u4e2a\u6e90");
                    } else {
                        if (is_dbl_tap(&g_dbl_lb_t, tn)) vod_switch_source((g_vsrci + g_vsrcn - 1) % g_vsrcn);   // 双击 LB: 上一个源
                        else toast("\u53cc\u51fb LB \u5207\u5230\u4e0a\u4e00\u4e2a\u6e90");
                    }
                }
            } else if (g_tab == TAB_SET) {                 // 设置(两级菜单)
                if (g_set_level == 0) {
                    if (k & HidNpadButton_Up)    { if (g_sel > 0) g_sel--; else g_focus = F_TAB; }
                    if (k & HidNpadButton_Down)  { if (g_sel < SET_GRP_N - 1) g_sel++; }
                    if (k & HidNpadButton_A) {
                        if (g_sel == 4) g_screen = SC_ABOUT;                      // 关于页
                        else if (g_sel == 5) { g_confirm_back = SC_BROWSE; g_screen = SC_CONFIRM; }   // 退出: 复用退出确认屏
                        else { g_set_grp = g_sel; g_set_level = 1; g_sel = (g_sel == 1) ? (g_set.accent % THEME_N) : 0; }
                    }
                    if (k & HidNpadButton_B) {                 // 保存并返回进入设置前的页面
                        persist_settings();
                        switch_tab((g_set_back == TAB_SET || g_set_back == TAB_VOD) ? TAB_VOD : g_set_back);
                        continue;
                    }
                } else if (g_set_grp == 1) {                   // 外观: 主题列表(仿 h700)
                    if (k & HidNpadButton_Up)    { if (g_sel > 0) g_sel--; }
                    if (k & HidNpadButton_Down)  { if (g_sel < THEME_N - 1) g_sel++; }
                    if (k & HidNpadButton_A) { g_set.accent = g_sel; theme_apply(g_sel); persist_settings(); }
                    if (k & HidNpadButton_B) { g_set_level = 0; g_sel = g_set_grp; }
                } else {
                    int rc = set_grp_rowcnt(g_set_grp);
                    if (k & HidNpadButton_Up)    { if (g_sel > 0) g_sel--; }
                    if (k & HidNpadButton_Down)  { if (g_sel < rc - 1) g_sel++; }
                    int row = SET_GRP_ROWS[g_set_grp][g_sel];
                    if (k & HidNpadButton_Right) set_adjust(row, 1);
                    if (k & HidNpadButton_Left)  set_adjust(row, -1);
                    if (k & HidNpadButton_A)     set_activate(row);
                    if (k & HidNpadButton_B) { g_set_level = 0; g_sel = g_set_grp; }   // 返回分组首页
                }
            } else if (g_tab == TAB_SRC) {                 // 片源 = 点播源列表(选源切入)
                if (cnt > 0) {
                    if ((k & HidNpadButton_Left)  && (g_sel % SRC_COLS)) g_sel--;
                    if ((k & HidNpadButton_Right) && (g_sel % SRC_COLS < SRC_COLS - 1) && g_sel + 1 < cnt) g_sel++;
                    if ((k & HidNpadButton_Up)    && g_sel >= SRC_COLS) g_sel -= SRC_COLS;
                    if ((k & HidNpadButton_Down)  && g_sel + SRC_COLS < cnt) g_sel += SRC_COLS;
                    if (k & HidNpadButton_A) {
                        int idx = g_sel;
                        if (idx != g_vsrci) vod_switch_source(idx);
                        switch_tab(TAB_VOD);
                        continue;
                    }
                }
                if (k & HidNpadButton_Y) {                 // Y: 重新读取片源列表(含手机网页新增)
                    vod_load_sources();
                    sync_lanweb();
                    if (g_sel >= g_vsrcn) g_sel = g_vsrcn ? g_vsrcn - 1 : 0;
                    toast("\u5df2\u5237\u65b0\u7247\u6e90\u5217\u8868");
                }
                if (k & HidNpadButton_B) g_focus = F_TAB;
            } else {                                       // 收藏/历史网格
                if (k & HidNpadButton_Left)  { if (g_sel % COLS) g_sel--; }
                if (k & HidNpadButton_Right) { if (g_sel % COLS < COLS-1 && g_sel+1 < cnt) g_sel++; }
                if (k & HidNpadButton_Up)    { if (g_sel >= COLS) g_sel -= COLS; else g_focus = F_TAB; }
                if (k & HidNpadButton_Down)  { if (g_sel + COLS < cnt) g_sel += COLS; }
                if (g_tab == TAB_FAV && (k & HidNpadButton_X)) {
                    if (g_sel < g_fav.count) {
                        Channel c; view_channel(&c); fav_toggle(&g_fav,&c); fav_save(&g_fav);
                        if (g_sel >= g_fav.count) g_sel = g_fav.count ? g_fav.count-1 : 0;
                    }
                }
                if (k & HidNpadButton_A) start_play_from_view();
                if (k & HidNpadButton_B) g_focus = F_TAB;
                if (k & HidNpadButton_Y) refresh_sources();
            }

            if (g_tab != TAB_SET && g_tab != TAB_VOD) {   // 肩键翻页(片源列表/收藏/历史)
                int per = (g_tab == TAB_SRC) ? SRC_PER : PAGE;
                if (k & HidNpadButton_R) { if ((g_sel/per + 1) * per < cnt) { g_sel += per; if (g_sel >= cnt) g_sel = cnt-1; } }
                if (k & HidNpadButton_L) { if (g_sel >= per) g_sel -= per; }
            }
            if (g_sel != g_prevsel) { g_prevsel = g_sel; prefetch_visible(); }
            g_set.volume = g_vol;
            draw_browse();
            usleep(30000);
        }
        else if (g_screen == SC_LOADING) {
            // player_open 在主线程跑(避免 libnx 工作线程网络问题), cancel_watch 线程轮询 B 取消
            if (!g_open_started) {
                g_open_started = 1;
                g_open_done = 0;
                g_open_rc = -1;
                player_cancel_reset();
                g_busy_cancellable = 1;
                busy_start(g_curname ? g_curname : "");       // 后台线程持续刷帧(动画/网速)
                // 启动取消监听线程
                g_cancel_watch_run = 1;
                int cw_ok = 0;
                pthread_attr_t cat; pthread_attr_init(&cat);
                pthread_attr_setstacksize(&cat, 128 * 1024);
                if (pthread_create(&g_cancel_watch_th, &cat, cancel_watch_thread, NULL) == 0)
                    cw_ok = 1;
                else g_cancel_watch_run = 0;
                pthread_attr_destroy(&cat);
                mlog("loading: open on main thread, cancel_watch=%d", cw_ok);
                // 主线程直接调 player_open (阻塞)
                g_open_rc = player_open(&g_player, load_url, load_hdr);
                busy_stop();
                // 停止取消监听
                g_cancel_watch_run = 0;
                if (cw_ok) pthread_join(g_cancel_watch_th, NULL);
                g_open_done = 1;
                mlog("loading: player_open done rc=%d", g_open_rc);
            }
            if (g_open_done) {
                g_open_started = 0;
                g_busy_cancellable = 0;
                int rc = g_open_rc;
                mlog("player_open rc=%d url=%s", rc, load_url);
                if (rc == 0) {
                    audio_flush();
                    g_player_active = 1;
                    g_play_ep = g_play_ep_next;
                    if (g_load_to_pip) {                 // 小窗播放(自动下一集等)
                        g_load_to_pip = 0;
                        g_pip = 1;
                        player_set_pip(1, PIP_W, PIP_H);
                        g_screen = SC_VOD_EP;
                    } else {
                        g_load_to_pip = 0;
                        g_pip = 0;
                        player_set_pip(0, GFX_WIDTH, GFX_HEIGHT);
                        g_osd = 1; g_osd_t0 = now_sec();
                        g_screen = SC_PLAYING;
                    }
                } else {
                    player_close(&g_player);
                    g_player_active = 0; g_pip = 0; g_load_to_pip = 0;
                    player_set_pip(0, GFX_WIDTH, GFX_HEIGHT);
                    g_screen = g_back_screen;
                }
                mlog("loading done rc=%d -> screen=%d", rc, (int)g_screen);
            }
            usleep(30000);
        }
        else if (g_screen == SC_PLAYING) {
            double now = now_sec();
            int menu = g_pmenu;
            int had_k = (k != 0);
            if (menu) {                                     // 控制菜单(X 呼出): 方向选, A 执行, B/Y/X 关闭
                if (k & HidNpadButton_Up)   g_pmenu_sel = (g_pmenu_sel + PM_N - 1) % PM_N;
                if (k & HidNpadButton_Down) g_pmenu_sel = (g_pmenu_sel + 1) % PM_N;
                if (k & (HidNpadButton_B | HidNpadButton_Y | HidNpadButton_X)) {
                    g_pmenu = 0; k = 0; g_osd_t0 = now;
                } else if (k & HidNpadButton_A) {
                    int sel = g_pmenu_sel;
                    g_pmenu = 0; menu = 0;
                    g_osd = 1; g_osd_t0 = now;
                    if (sel == 0) { g_paused = !g_paused; player_set_paused(&g_player, g_paused); g_fs_focus = -2; }
                    else if (sel == 1) { if (player_seek(&g_player, -30)) osd_msg("\u5feb\u9000 30s"); }
                    else if (sel == 2) { if (player_seek(&g_player, 30)) osd_msg("\u5feb\u8fdb 30s"); }
                    else if (sel == 3) {           // 上一集(全屏)
                        if (g_vepn > 0 && g_vesel > 0 && g_back_screen == SC_VOD_EP) {
                            player_close(&g_player); audio_flush(); g_paused = 0;
                            g_player_active = 0; g_pip = 0;
                            player_set_pip(0, GFX_WIDTH, GFX_HEIGHT);
                            g_vesel--;
                            g_screen = SC_VOD_EP;
                            vod_play_ep();
                            continue;
                        }
                    }
                    else if (sel == 4) {           // 下一集(全屏)
                        if (g_vepn > 0 && g_vesel + 1 < g_vepn && g_back_screen == SC_VOD_EP) {
                            player_close(&g_player); audio_flush(); g_paused = 0;
                            g_player_active = 0; g_pip = 0;
                            player_set_pip(0, GFX_WIDTH, GFX_HEIGHT);
                            g_vesel++;
                            g_screen = SC_VOD_EP;   // 让 begin_load 记下正确的 back
                            vod_play_ep();
                            continue;
                        }
                    }
                    else if (sel == 5) {           // 收藏当前集
                        ep_fav_toggle();
                    }
                    else if (sel == 6) {           // 音轨: 多条时切到下一条并重开续播
                        if (g_player.astream_n > 1) {
                            int next = (g_player.astream_sel + 1) % g_player.astream_n;
                            double pos = g_player.position_sec;
                            player_set_audio_sel(next);
                            player_set_start_sec(pos > 1.0 ? pos - 0.5 : 0);
                            player_close(&g_player); audio_flush(); g_paused = 0;
                            g_player_active = 0; g_pip = 0;
                            player_set_pip(0, GFX_WIDTH, GFX_HEIGHT);
                            g_screen = SC_LOADING;   // 用原 load_url/load_hdr 重开
                            continue;
                        }
                        osd_msg("\u4ec5 1 \u6761\u97f3\u8f68");   // 仅 1 条音轨
                    }
                    else if (sel == 7) {           // 字幕(暂未渲染, 仅提示检测结果)
                        osd_msg(g_player.substream_n > 0 ? "\u5b57\u5e55\u6682\u672a\u652f\u6301" : "\u5f53\u524d\u7247\u6e90\u65e0\u5b57\u5e55");
                    }
                    else if (sel == 8) {           // 切线路(多线 + 选集上下文): 同一集从新线重播
                        if (g_vline_n > 1 && g_back_screen == SC_VOD_EP) {
                            int nl = (g_vline + 1) % g_vline_n;
                            int nv = vod_parse_line(g_vfrom, g_vplay, nl, g_vep, VOD_MAXEP);
                            if (nv > 0) {
                                g_vline = nl; g_vepn = nv;
                                if (g_vesel >= g_vepn) g_vesel = g_vepn - 1;
                                player_close(&g_player); audio_flush(); g_paused = 0;
                                g_player_active = 0; g_pip = 0;
                                player_set_pip(0, GFX_WIDTH, GFX_HEIGHT);
                                g_screen = SC_VOD_EP;
                                vod_play_ep();
                                continue;
                            }
                        }
                    }
                    else if (sel == 9) {           // 画面比例: 适应 -> 拉伸 -> 裁满
                        player_set_aspect((player_get_aspect() + 1) % 3);
                    }
                    else if (sel == 10) {
                        player_set_hwdec(!player_get_hwdec());
                        player_close(&g_player); audio_flush(); g_paused = 0;
                        g_player_active = 0; g_pip = 0; g_screen = SC_LOADING;
                        continue;
                    } else {                        // 选集/返回列表
                        if (g_back_screen == SC_VOD_EP) { enter_pip_from_playing(); continue; }
                        player_close(&g_player); audio_flush(); g_paused = 0;
                        g_player_active = 0; g_pip = 0; g_screen = g_back_screen;
                        continue;
                    }
                    k = 0;      // 本帧按键已消费, 避免落进下方普通按键处理重复触发
                }
            }
            if (!menu) {
                if (g_paused) {
                    // ---- 暂停: 控件层焦点选择 (h700 风格: 方向选, A 执行, Y 执行/继续, B 回选集) ----
                    if (g_fs_focus == -1 && (k & (HidNpadButton_Left | HidNpadButton_Right))) {
                        // 焦点在进度条: 左右 = ±10s 微调(不移动焦点); 上下仍切焦点层
                        u64 mv = k & (HidNpadButton_Up | HidNpadButton_Down);
                        if (mv) fs_focus_move(mv);
                        double sv = (k & HidNpadButton_Left) ? -10 : 10;
                        if (player_seek(&g_player, sv))
                            osd_msg(sv < 0 ? "\u5feb\u9000 10s" : "\u5feb\u8fdb 10s");
                        else if (g_player.is_live || g_player.duration_sec <= 0)
                            osd_msg("\u5f53\u524d\u6e90\u4e0d\u652f\u6301\u8df3\u8f6c");   // 直播/无时长不可跳
                        k &= ~(HidNpadButton_Left | HidNpadButton_Right | HidNpadButton_Up | HidNpadButton_Down);
                    } else if (k & (HidNpadButton_Up | HidNpadButton_Down | HidNpadButton_Left | HidNpadButton_Right))
                        fs_focus_move(k);
                    int act = 0;
                    if (k & HidNpadButton_A) act = 1;
                    if (k & HidNpadButton_Y) {
                        if (g_fs_focus >= 0) act = 1;
                        else if (g_fs_focus == -1) { k &= ~HidNpadButton_Y; }  // 进度条上按 Y: 保持暂停, 可左右微调
                        else { g_paused = 0; player_set_paused(&g_player, 0); g_fs_focus = -2; g_osd = 1; g_osd_t0 = now; }
                    }
                    if (act) {
                        if (g_fs_focus == -2) {                       // 未进入焦点: A 恢复播放
                            g_paused = 0; player_set_paused(&g_player, 0);
                            g_osd = 1; g_osd_t0 = now;
                        } else if (g_fs_focus == -1) {                // 进度条: A 只报时间点, 不恢复播放
                            char tbuf[40];
                            if (!g_player.is_live && g_player.duration_sec > 0) {
                                char t1[16], t2[16];
                                fmt_time(t1, sizeof(t1), g_player.position_sec);
                                fmt_time(t2, sizeof(t2), g_player.duration_sec);
                                snprintf(tbuf, sizeof(tbuf), "%s / %s", t1, t2);
                            } else {
                                snprintf(tbuf, sizeof(tbuf), "\u76f4\u64ad/\u65e0\u65f6\u957f");
                            }
                            osd_msg(tbuf);
                        } else {
                            int sel = g_fs_focus;
                            g_fs_focus = -2;
                            if (sel == 1) { g_paused = 0; player_set_paused(&g_player, 0); g_osd = 1; g_osd_t0 = now; }
                            else if (sel == 5) { ep_fav_toggle(); }
                            else if (sel == 3) { osd_msg(g_player.substream_n > 0 ? "\u5b57\u5e55\u6682\u672a\u652f\u6301" : "\u5f53\u524d\u7247\u6e90\u65e0\u5b57\u5e55"); }
                            else if (sel == 4) {                 // 音轨切换(重开续播)
                                if (g_player.astream_n > 1) {
                                    int next = (g_player.astream_sel + 1) % g_player.astream_n;
                                    double pos = g_player.position_sec;
                                    player_set_audio_sel(next);
                                    player_set_start_sec(pos > 1.0 ? pos - 0.5 : 0);
                                    player_close(&g_player); audio_flush(); g_paused = 0;
                                    g_player_active = 0; g_pip = 0;
                                    player_set_pip(0, GFX_WIDTH, GFX_HEIGHT);
                                    g_screen = SC_LOADING;
                                    continue;
                                }
                                osd_msg("\u4ec5 1 \u6761\u97f3\u8f68");
                            }
                            else if (sel == 0 || sel == 2) {      // 上一集 / 下一集
                                int ep_ctx = (g_back_screen == SC_VOD_EP && g_vepn > 0);
                                int ni = g_vesel + (sel == 0 ? -1 : 1);
                                if (ep_ctx && ni >= 0 && ni < g_vepn) {
                                    player_close(&g_player); audio_flush(); g_paused = 0;
                                    g_player_active = 0; g_pip = 0;
                                    player_set_pip(0, GFX_WIDTH, GFX_HEIGHT);
                                    g_vesel = ni;
                                    g_screen = SC_VOD_EP;
                                    vod_play_ep();
                                    continue;
                                }
                            }
                            else if (sel == 6) {                  // 选集/回小窗
                                if (g_back_screen == SC_VOD_EP) { enter_pip_from_playing(); continue; }
                                player_close(&g_player); audio_flush(); g_paused = 0;
                                g_player_active = 0; g_pip = 0; g_screen = g_back_screen;
                                continue;
                            }
                        }
                        k = 0;
                    }
                    if (k & HidNpadButton_X) { g_pmenu = 1; g_pmenu_sel = 0; g_osd = 1; g_osd_t0 = now; k = 0; }   // X: 菜单(线路/比例/硬解等)
                    if (k & HidNpadButton_B) {                    // B: 回选集页(不暂停, 缩为小窗)
                        if (g_back_screen == SC_VOD_EP) { enter_pip_from_playing(); continue; }
                        player_close(&g_player); audio_flush(); g_player_active = 0; g_paused = 0;
                        g_screen = g_back_screen; continue;
                    }
                } else {
                    if (g_osd && now - g_osd_t0 > 4.5) g_osd = 0;   // 播放中无操作自动隐藏控件
#if MUMU_DEBUG_CMD
                    { static double dbg_osd_dt = 0; if (now - dbg_osd_dt > 1.0) { dbg_osd_dt = now; mlog("DBG osd=%d dt=%.2f now=%.2f t0=%.2f paused=%d menu=%d", g_osd, now - g_osd_t0, now, g_osd_t0, g_paused, menu); } }
#endif
                    if (k & HidNpadButton_Y) {                    // Y: 显示/隐藏控件
                        g_osd = !g_osd;
                        g_osd_t0 = now;
                        k &= ~HidNpadButton_Y;
                    }
                    if (g_osd && k) g_osd_t0 = now;
                    if (k & HidNpadButton_B) {                    // B: 回选集页(播放不暂停, 缩为小窗)
                        if (g_back_screen == SC_VOD_EP) { enter_pip_from_playing(); continue; }
                        player_close(&g_player); audio_flush(); g_player_active = 0; g_paused = 0;
                        g_screen = g_back_screen; continue;
                    }
                    if (k & HidNpadButton_X) { g_pmenu = 1; g_pmenu_sel = 0; g_osd = 1; g_osd_t0 = now; }   // X: 菜单
                    if (k & HidNpadButton_A) {                    // A: 暂停(进入控件焦点选择)
                        g_paused = 1; g_fs_focus = -2;
                        player_set_paused(&g_player, 1);
                        g_osd = 1; g_osd_t0 = now;
                    }
                    if (k & HidNpadButton_Up)   { g_vol+=0.1f; if(g_vol>1)g_vol=1; audio_set_volume(g_vol); g_osd = 1; }
                    if (k & HidNpadButton_Down) { g_vol-=0.1f; if(g_vol<0)g_vol=0; audio_set_volume(g_vol); g_osd = 1; }
                    if (k & HidNpadButton_ZR)   { if (player_seek(&g_player, 30)) osd_msg("\u5feb\u8fdb 30s"); }
                    if (k & HidNpadButton_ZL)   { if (player_seek(&g_player, -30)) osd_msg("\u5feb\u9000 30s"); }
                    // 方向键 左/右: 单击固定 ±10s; 按住超 0.42s 后每 0.25s 连续 ±30s
                    if (k & HidNpadButton_Left)  {
                        if (player_seek(&g_player, -10)) osd_msg("\u5feb\u9000 10s");
                        g_seek_dir = -1; g_seek_t0 = now; g_seek_last = now;
                    } else if (k & HidNpadButton_Right) {
                        if (player_seek(&g_player, 10)) osd_msg("\u5feb\u8fdb 10s");
                        g_seek_dir = 1; g_seek_t0 = now; g_seek_last = now;
                    }
                    if (g_seek_dir) {
                        u64 held = padGetButtons(&g_pad);
                        u64 want = (g_seek_dir < 0) ? HidNpadButton_Left : HidNpadButton_Right;
                        if (!(held & want)) g_seek_dir = 0;
                        else if (now - g_seek_t0 > 0.42 && now - g_seek_last >= 0.25) {
                            if (player_seek(&g_player, g_seek_dir * 30)) {
                                g_seek_last = now;
                                if (!g_osd) g_osd = 1;
                                g_osd_t0 = now;
                                osd_msg(g_seek_dir < 0 ? "\u8fde\u7eed\u5feb\u9000" : "\u8fde\u7eed\u5feb\u8fdb");   // 连续快退/快进
                            }
                        }
                    }
                    // 双击 L/R: 上一集 / 下一集(仅选集播放上下文)
                    int ep_ctx = (g_back_screen == SC_VOD_EP && g_vepn > 0);
                    if (k & HidNpadButton_L) {
                        if (now - g_tap_l_t < 0.40) {
                            g_tap_l_t = 0;
                            if (ep_ctx && g_vesel > 0) {
                                player_close(&g_player); audio_flush(); g_paused = 0;
                                g_player_active = 0; g_pip = 0;
                                player_set_pip(0, GFX_WIDTH, GFX_HEIGHT);
                                g_vesel--;
                                g_screen = SC_VOD_EP;
                                vod_play_ep();
                                continue;
                            }
                        } else { g_tap_l_t = now; if (ep_ctx) osd_msg("\u53cc\u51fb L: \u4e0a\u4e00\u96c6"); }
                    }
                    if (k & HidNpadButton_R) {
                        if (now - g_tap_r_t < 0.40) {
                            g_tap_r_t = 0;
                            if (ep_ctx && g_vesel + 1 < g_vepn) {
                                player_close(&g_player); audio_flush(); g_paused = 0;
                                g_player_active = 0; g_pip = 0;
                                player_set_pip(0, GFX_WIDTH, GFX_HEIGHT);
                                g_vesel++;
                                g_screen = SC_VOD_EP;
                                vod_play_ep();
                                continue;
                            }
                        } else { g_tap_r_t = now; if (ep_ctx) osd_msg("\u53cc\u51fb R: \u4e0b\u4e00\u96c6"); }
                    }
                    if (k) { if (!g_osd) g_osd = 1; g_osd_t0 = now; }   // 任何按键唤出控件层(h700 同款)
                }
            }
            if (g_paused) {
                if (had_k) player_repaint();    // 暂停时按键/菜单变化: 重绘底帧+OSD
                usleep(30000);
            } else {
                int prc = player_step(&g_player);
                if (prc == 2) {                 // 硬解跑不通 -> 自动改软解重开
                    mlog("hwdec fallback -> reopen as software");
                    player_set_hwdec(0);
                    player_close(&g_player); audio_flush(); g_pmenu = 0; g_paused = 0;
                    g_player_active = 0; g_pip = 0;
                    player_set_pip(0, GFX_WIDTH, GFX_HEIGHT);
                    g_screen = SC_LOADING;
                } else if (prc != 0) {
                    player_close(&g_player); audio_flush(); g_pmenu = 0;
                    g_player_active = 0; g_pip = 0;
                    player_set_pip(0, GFX_WIDTH, GFX_HEIGHT);
                    if (g_set.auto_next && g_vepn > 0 && g_vesel + 1 < g_vepn && g_back_screen == SC_VOD_EP) {
                        g_vesel++;                  // 一集播完自动下一集
                        g_screen = SC_VOD_EP;
                        vod_play_ep();
                    } else {
                        g_screen = g_back_screen;
                    }
                }
            }
        }
        else if (g_screen == SC_LANHELP) {
            if (k & HidNpadButton_B) { g_screen = SC_BROWSE; g_focus = F_GRID; continue; }
            if (k & HidNpadButton_A) {                    // 重新检测地址 / 启动服务
                if (!lanweb_running()) {
                    int rc = lanweb_start(28502);
                    mlog("lanhelp: lanweb_start rc=%d", rc);
                }
                sync_lanweb();
                mlog("lanhelp: addr %s:%d run=%d", proxy_host(), lanweb_port(), lanweb_running());
            }
            if (k & HidNpadButton_X) prompt_vod_source();
            if (k & HidNpadButton_Y) prompt_subscription();
            draw_lanhelp();
            usleep(30000);
        }
        else if (g_screen == SC_VOD_EP) {
            int per = ECOLS * EROWS;
            int pages = (g_vepn + per - 1) / per;
            int page = g_vesel / per;
            if (k & HidNpadButton_Left)  { if (g_vesel % ECOLS) g_vesel--; }
            if (k & HidNpadButton_Right) { if (g_vesel % ECOLS < ECOLS - 1 && g_vesel + 1 < g_vepn) g_vesel++; }
            if (k & HidNpadButton_Up)    { if (g_vesel >= ECOLS) g_vesel -= ECOLS; }
            if (k & HidNpadButton_Down)  { if (g_vesel + ECOLS < g_vepn) g_vesel += ECOLS; }
            if (k & HidNpadButton_R)     { if (page + 1 < pages) { g_vesel += per; if (g_vesel >= g_vepn) g_vesel = g_vepn - 1; } }
            if (k & HidNpadButton_L)     { if (g_vesel >= per) g_vesel -= per; }
            if (g_vline_n > 1) {                         // ZL/ZR: 切换播放线路(小窗播放先停)
                int dir = (k & HidNpadButton_ZR) ? 1 : (k & HidNpadButton_ZL) ? -1 : 0;
                if (dir) {
                    int nl = (g_vline + dir + g_vline_n) % g_vline_n;
                    int nv = vod_parse_line(g_vfrom, g_vplay, nl, g_vep, VOD_MAXEP);
                    if (nv > 0) {
                        g_vline = nl; g_vepn = nv;
                        if (g_vesel >= g_vepn) g_vesel = g_vepn ? g_vepn - 1 : 0;
                        if (g_player_active) {
                            player_close(&g_player); audio_flush(); g_paused = 0;
                            g_player_active = 0; g_pip = 0; g_play_ep = -1;
                            player_set_pip(0, GFX_WIDTH, GFX_HEIGHT);
                        }
                    }
                }
            }
            if (k & HidNpadButton_A) {                   // A: 同集全屏继续(不重开); 否则开所选集成全屏
                if (g_player_active && g_pip && g_play_ep == g_vesel) {
                    g_pip = 0;
                    player_set_pip(0, GFX_WIDTH, GFX_HEIGHT);
                    g_osd = 1; g_osd_t0 = now_sec();
                    g_screen = SC_PLAYING;
                    continue;
                }
                vod_play_ep();
                continue;
            }
            if (k & HidNpadButton_B) {                   // B: 停掉小窗播放并返回点播页
                if (g_player_active) {
                    player_close(&g_player); audio_flush(); g_paused = 0;
                    g_player_active = 0; g_pip = 0; g_play_ep = -1;
                    player_set_pip(0, GFX_WIDTH, GFX_HEIGHT);
                }
                g_screen = SC_BROWSE; g_vepn = 0; continue;
            }
            if (k & HidNpadButton_X) {                   // X: 小窗暂停/继续
                if (g_player_active && g_pip) {
                    g_paused = !g_paused;
                    player_set_paused(&g_player, g_paused);
                }
            }
            // 小窗播放推进(每帧播一拍, 内部按音频钟等待)
            if (g_player_active && g_pip && !g_paused) {
                int prc = player_step(&g_player);
                if (prc == 2) {                          // 硬解失败 -> 软解全屏重开
                    mlog("pip hwdec fallback -> reopen as software");
                    player_set_hwdec(0);
                    player_close(&g_player); audio_flush();
                    g_player_active = 0; g_pip = 0; g_paused = 0;
                    player_set_pip(0, GFX_WIDTH, GFX_HEIGHT);
                    vod_play_ep();
                    continue;
                } else if (prc != 0) {                   // 小窗播完
                    player_close(&g_player); audio_flush();
                    g_player_active = 0; g_pip = 0;
                    player_set_pip(0, GFX_WIDTH, GFX_HEIGHT);
                    if (g_set.auto_next && g_vesel + 1 < g_vepn) {
                        g_vesel++;
                        g_req_pip = 1;                   // 自动下一集: 仍回小窗播
                        vod_play_ep();
                        continue;
                    }
                    g_play_ep = -1;
                }
            }
            draw_vod_ep();
            usleep(15000);
        }
        else if (g_screen == SC_SRCMGR) {                 // 片源管理: A 设为当前 / X 添加 / Y 删除 / B 返回
            int pages = (g_vsrcn + SRC_PER - 1) / SRC_PER;
            int page = g_srcmgr_sel / SRC_PER;
            if (k & HidNpadButton_Left)  { if (g_srcmgr_sel % SRC_COLS) g_srcmgr_sel--; }
            if (k & HidNpadButton_Right) { if (g_srcmgr_sel % SRC_COLS < SRC_COLS - 1 && g_srcmgr_sel + 1 < g_vsrcn) g_srcmgr_sel++; }
            if (k & HidNpadButton_Up)    { if (g_srcmgr_sel >= SRC_COLS) g_srcmgr_sel -= SRC_COLS; }
            if (k & HidNpadButton_Down)  { if (g_srcmgr_sel + SRC_COLS < g_vsrcn) g_srcmgr_sel += SRC_COLS; }
            if (k & HidNpadButton_R)     { if (page + 1 < pages) { g_srcmgr_sel += SRC_PER; if (g_srcmgr_sel >= g_vsrcn) g_srcmgr_sel = g_vsrcn - 1; } }
            if (k & HidNpadButton_L)     { if (g_srcmgr_sel >= SRC_PER) g_srcmgr_sel -= SRC_PER; }
            if (k & HidNpadButton_A) {                    // A: 设为当前点播源
                if (g_srcmgr_sel < g_vsrcn && g_srcmgr_sel != g_vsrci) {
                    vod_switch_source(g_srcmgr_sel);
                    osd_msg("\u5df2\u8bbe\u4e3a\u5f53\u524d\u70b9\u64ad\u6e90");   // 已设为当前点播源
                }
            }
            if (k & HidNpadButton_X) {                    // X: 添加点播源(掌机键盘)
                prompt_vod_source();
                if (g_srcmgr_sel >= g_vsrcn) g_srcmgr_sel = g_vsrcn ? g_vsrcn - 1 : 0;
            }
            if (k & HidNpadButton_Y) {                    // Y: 删除所选自定义源
                if (g_srcmgr_sel < g_vsrc_builtin_n) {
                    osd_msg("\u5185\u7f6e\u6e90\u4e0d\u80fd\u5220\u9664");     // 内置源不能删除
                } else if (g_srcmgr_sel < g_vsrcn) {
                    vod_delete_source(g_srcmgr_sel);
                    if (g_srcmgr_sel >= g_vsrcn) g_srcmgr_sel = g_vsrcn ? g_vsrcn - 1 : 0;
                    osd_msg("\u5df2\u5220\u9664\u8be5\u6e90");                 // 已删除该源
                }
            }
            if (k & HidNpadButton_B) { g_screen = SC_BROWSE; g_focus = F_GRID; continue; }
            draw_srcmgr();
            usleep(30000);
        }
        else if (g_screen == SC_ABOUT) {                  // 关于页: B/A 返回设置首页(停在关于项)
            if (k & (HidNpadButton_B | HidNpadButton_A)) { g_screen = SC_BROWSE; g_tab = TAB_SET; g_focus = F_GRID; g_set_level = 0; g_sel = 4; continue; }
            draw_about();
            usleep(30000);
        }
        else if (g_screen == SC_KBD) {
            u64 kd = padGetButtonsDown(&g_pad);
            int r = kbd_update(&g_kbd, kd);
            if (r == 1) {
                if (subs_add(&g_subs, g_kbd.text)) { subs_save(&g_subs); refresh_sources(); }
                if (g_tab != TAB_SRC) switch_tab(TAB_SRC);
                g_focus = F_GRID; g_sel = 0; g_screen = SC_BROWSE;
            } else if (r == 2) g_screen = SC_BROWSE;
        }
    }

    if (g_screen != SC_BROWSE) player_close(&g_player);
    persist_settings();
    img_prefetch_stop();
    lanweb_stop();
    log_net_stop();
    proxy_stop();
    audio_stop();
    net_exit();
    gfxExit();
    return 0;
}
