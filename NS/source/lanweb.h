// MuMu TV - LAN phone management page (add/remove VOD sources & subscriptions)
// Runs a tiny HTTP server on the Switch (default port 28502) so a phone/PC on the
// same LAN can edit sources in a browser instead of typing URL with the pad.
#ifndef MUMU_LANWEB_H
#define MUMU_LANWEB_H
#include <stddef.h>

#define LANWEB_MAX_VOD   24
#define LANWEB_MAX_SUB   32
#define LANWEB_NAME_LEN 128
#define LANWEB_URL_LEN  768

// Start/stop HTTP server. Returns 0 on success. Call after net_init.
int  lanweb_start(int port);
void lanweb_stop(void);
int  lanweb_running(void);
int  lanweb_port(void);

// Publish current source lists (called from main thread; page renders from this).
// vod_* covers builtin + user sources; vod_builtin_n is the builtin prefix count.
void lanweb_sync(int vod_builtin_n,
                 const char* const* vod_names, const char* const* vod_apis, int vod_n,
                 const char* const* sub_urls, int sub_n);

// Dequeue one submitted web action (polled by main thread).
// type: 0=add vod source, 1=delete vod source, 2=add subscription, 3=delete subscription
// name: display name (add vod only), url: API / playlist URL (delete: the exact stored URL)
// Returns 1 when an action was taken.
int  lanweb_poll_op(int* type, char* name, size_t namecap, char* url, size_t urlcap);

#endif
