/* Payloader BY_ChrisNWO — offline payload manager for jailbroken PS5.
 *
 * Author: BY_ChrisNWO (idea, UI, feature set).
 *
 * Built with ps5-payload-sdk as a regular payload. Works fully offline:
 * payloads are handed to the ELF loader over the console-internal loopback
 * 127.0.0.1, which exists even with networking off. Made for OnionHEN:
 * its built-in loader listens on 9020, the external elfldr on 9021.
 *
 * Tabs: Library, USB/import, Autoload (profiles), Processes, System, Log,
 * Settings.
 *
 * 3.0: autoload profiles, condition-based chain waits (process / port),
 * skip already running payloads, per-payload loader port, name.json
 * metadata with covers and categories, launch statistics, USB backup and
 * restore, system panel, CRC duplicate finder, colour themes.
 *
 * The source is split into parts that are compiled as one unit:
 *   pl_core.inc  data, config, metadata, scanning, loader I/O, file ops
 *   pl_ui.inc    drawing and all screens
 *   pl_app.inc   chain runner, input, installer glue, main
 *
 * Define PREVIEW to build a PC version that renders screenshots (PPM).
 */

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <strings.h>
#include <time.h>
#include <unistd.h>

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>

#include <dlfcn.h>
#include <ifaddrs.h>
#include <poll.h>
#include <pthread.h>
#include <sys/time.h>

#ifndef PREVIEW
#include <sys/mount.h>
#include <sys/sysctl.h>
#include <sys/user.h>
#else
#include <sys/statvfs.h>
#endif

#include "font.h"
#include "pl_net.h"

#ifndef PAYLOADER_VERSION
#define PAYLOADER_VERSION "3.0"
#endif
/* build number: a resident Payloader of another build is replaced (see main) */
#ifndef PAYLOADER_BUILD
#define PAYLOADER_BUILD 18
#endif
#define PAYLOADER_AUTHOR "BY_ChrisNWO"
#define PAYLOADER_TITLE "Payloader " PAYLOADER_AUTHOR
/* Home-screen app. The icon is a deeplink to Payloader's own web UI (the way
 * PLK's pldmgr does it): fSELF apps do not start on kstuff-lite ("Decrypt
 * error in SELF block"). PAYL00001 was the old fSELF app and is removed. */
#define APP_TITLE_ID "PAYL00002"
#define OLD_TITLE_ID "PAYL00001"
#define WEB_PORT 8085

/* Payloader stays resident: the web UI (HTTP thread) and the on-screen UI
 * share all state under one lock. Never taken recursively. */
static pthread_mutex_t g_lock;
#define LOCK() pthread_mutex_lock(&g_lock)
#define UNLOCK() pthread_mutex_unlock(&g_lock)
static _Atomic int g_ui_active;  /* on-screen UI session running */
static pthread_t g_ui_thread;
static _Atomic int g_want_ui;    /* open the on-screen UI when possible */
static _Atomic int g_unload;     /* leave completely */
static _Atomic int g_web_lan;    /* web UI reachable from the network */
static _Atomic int g_web_ok;     /* HTTP server is listening */
static _Atomic int g_http_rebind; /* re-listen after web_lan changed */

/* ===================================================================== */
/* Platform layer                                                        */
/* ===================================================================== */
#ifndef PREVIEW
int sceUserServiceInitialize(void *);
int sceUserServiceGetInitialUser(int *);
int sceUserServiceGetForegroundUser(int *);
/* Video out and pad are resolved at start-up too (platform_resolve in
 * pl_app.inc), so a problem there shows up as a notification instead of a
 * silent exit of the payload. */
#define PLATFORM_FUNCS(X)                                                      \
  X("libSceVideoOut.sprx", int, sceVideoOutOpen, (int, int, int, const void *)) \
  X("libSceVideoOut.sprx", int, sceVideoOutClose, (int))                      \
  X("libSceVideoOut.sprx", int, sceVideoOutSetBufferAttribute,               \
    (void *, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t))     \
  X("libSceVideoOut.sprx", int, sceVideoOutRegisterBuffers,                  \
    (int, int, void *const *, int, const void *))                            \
  X("libSceVideoOut.sprx", int, sceVideoOutSetFlipRate, (int, int))           \
  X("libSceVideoOut.sprx", int, sceVideoOutSubmitFlip, (int, int, int, int64_t)) \
  X("libSceVideoOut.sprx", int, sceVideoOutWaitVblank, (int))                 \
  X("libScePad.sprx", int, scePadInit, (void))                                \
  X("libScePad.sprx", int, scePadOpen, (int, int, int, const void *))         \
  X("libScePad.sprx", int, scePadClose, (int))                                \
  X("libScePad.sprx", int, scePadReadState, (int, void *))                  \
  X("libkernel.sprx", int, sceKernelAllocateDirectMemory,                    \
    (int64_t, int64_t, size_t, size_t, int, int64_t *))                      \
  X("libkernel.sprx", int, sceKernelMapDirectMemory,                         \
    (void **, size_t, int, int, int64_t, size_t))
#define PF_DECL(lib, ret, name, args) static ret(*pf_##name) args;
PLATFORM_FUNCS(PF_DECL)
#define sceVideoOutOpen pf_sceVideoOutOpen
#define sceVideoOutClose pf_sceVideoOutClose
#define sceVideoOutSetBufferAttribute pf_sceVideoOutSetBufferAttribute
#define sceVideoOutRegisterBuffers pf_sceVideoOutRegisterBuffers
#define sceVideoOutSetFlipRate pf_sceVideoOutSetFlipRate
#define sceVideoOutSubmitFlip pf_sceVideoOutSubmitFlip
#define sceVideoOutWaitVblank pf_sceVideoOutWaitVblank
#define scePadInit pf_scePadInit
#define scePadOpen pf_scePadOpen
#define scePadClose pf_scePadClose
#define scePadReadState pf_scePadReadState
#define sceKernelAllocateDirectMemory pf_sceKernelAllocateDirectMemory
#define sceKernelMapDirectMemory pf_sceKernelMapDirectMemory
/* Everything optional (temperatures, model, firmware string, app
 * install) is looked up at run time with the SDK's dlopen/dlsym, like PLK's
 * pldmgr resolves sceAppInstUtilAppInstallTitleDir: a function missing on
 * some firmware then disables one feature instead of stopping the whole
 * payload at start-up ("Unable to resolve '...'" in klog, exit -1). */
int sceKernelSendNotificationRequest(int dev, void *req, size_t size, int blocking);
typedef struct {
  uint64_t size;
  char str[0x1c];
  uint32_t ver;
} sw_version_t;
uint32_t kernel_get_fw_version(void);
#endif
void *dyn_sym(const char *lib, const char *sym);

/* cover decoder (img.c, stb_image) */
int img_thumb(const char *path, int maxw, int maxh, uint32_t **px, int *w,
              int *h);

#define SCR_W 1920
#define SCR_H 1080
#define FB_ALIGNED 0x7e9000
#define DMEM_SIZE 0xfe0000

#ifdef PREVIEW
#define ROOT "./preview_fs"
#else
#define ROOT ""
#endif

#define BASE_DIR ROOT "/data/payloader"
#define LIB_DIR BASE_DIR "/payloads"
#define CFG_PATH BASE_DIR "/config.txt"
#define STATS_PATH BASE_DIR "/stats.txt"
#define CRC_CACHE_PATH BASE_DIR "/crc.cache"
#define LOG_PATH BASE_DIR "/payloader.log"
#define BACKUP_DIR "payloader_backup"

/* OnionHEN: own payload loader on 9020, external elfldr on 9021 (fallback).
 * Port 0 in settings = auto: try 9020 first, then 9021. */
#define PORT_ONION 9020
#define PORT_ELFLDR 9021
#define ONION_DIR ROOT "/data/OnionHEN"

/* Pad buttons */
#define BTN_L3 0x00000002
#define BTN_R3 0x00000004
#define BTN_OPTIONS 0x00000008
#define BTN_UP 0x00000010
#define BTN_RIGHT 0x00000020
#define BTN_DOWN 0x00000040
#define BTN_LEFT 0x00000080
#define BTN_L2 0x00000100
#define BTN_R2 0x00000200
#define BTN_L1 0x00000400
#define BTN_R1 0x00000800
#define BTN_TRIANGLE 0x00001000
#define BTN_CIRCLE 0x00002000
#define BTN_CROSS 0x00004000
#define BTN_SQUARE 0x00008000
#define BTN_TOUCH 0x00100000

/* ===================================================================== */
/* Themes (A8R8G8B8). Black & gold stays the default.                    */
/* ===================================================================== */
typedef struct {
  const char *name;
  uint32_t bg, bg2, panel, panel2, acc, acc_hi, acc_dk, sel, text, dim, faint;
} theme_t;

static const theme_t g_themes[] = {
    {"Чёрное золото", 0xff070707, 0xff0e0d0b, 0xff14120e, 0xff1d1a13,
     0xffd4af37, 0xfff6dc8a, 0xff7a6220, 0xff2b2414, 0xfff3ecd8, 0xff8e8670,
     0xff4a4535},
    {"Чёрное серебро", 0xff060708, 0xff0c0d0f, 0xff121416, 0xff1a1d21,
     0xffc3c8cf, 0xfff2f4f7, 0xff5c626a, 0xff24282d, 0xffeceef2, 0xff878c94,
     0xff42464c},
    {"Тёмная бронза", 0xff070504, 0xff0e0a08, 0xff16100c, 0xff201711,
     0xffcd7f32, 0xfff2b27a, 0xff6e4019, 0xff2c1b10, 0xfff3e4d4, 0xff927b67,
     0xff4c3b2e},
};
#define NTHEMES (int)(sizeof(g_themes) / sizeof(g_themes[0]))
static const theme_t *T = &g_themes[0];

#define C_BG (T->bg)
#define C_BG2 (T->bg2)
#define C_PANEL (T->panel)
#define C_PANEL2 (T->panel2)
#define C_GOLD (T->acc)
#define C_GOLD_HI (T->acc_hi)
#define C_GOLD_DK (T->acc_dk)
#define C_SEL (T->sel)
#define C_TEXT (T->text)
#define C_DIM (T->dim)
#define C_FAINT (T->faint)
#define C_OK 0xff7ed37f
#define C_ERR 0xffe2614f
#define C_WARN 0xfff0b24a

/* ===================================================================== */
/* Data                                                                  */
/* ===================================================================== */
#define MAX_ITEMS 512
#define MAX_LIST 64
#define MAX_PROCS 512
#define MAX_PROFILES 8
#define MAX_CHAIN 32
#define MAX_PREFS 256
#define MAX_STATS 512
#define MAX_CATS 24
#define LOG_LINES 200
#define PATH_LEN 512

typedef struct {
  char name[128];
  char path[PATH_LEN];
  const char *src; /* folder label */
  long size;
  long mtime;
  int internal; /* stored in LIB_DIR */
  uint32_t crc;
  int has_crc;
  int dup;    /* library: index of an identical item, -1 if none */
  int in_lib; /* USB: identical file already in the library (index) or -1 */
  /* metadata from name.json */
  int has_meta;
  char title[64];
  char version[24];
  char author[48];
  char category[48];
  char desc[400];
  char cover[PATH_LEN];
  int port;         /* loader port from json, 0 = not set */
  char wait_proc[32];
  int wait_port;
  int wait_timeout;
  /* set when the payload came from the catalog (name.json) */
  char cat_id[64];
  char cat_src[512];
  char cat_sha[65];
  char cat_date[16];
  int running; /* cached: 1 if this payload's process/port is up (refreshed on a timer) */
} item_t;

enum { W_NONE, W_PROC, W_PORT };

typedef struct {
  char path[PATH_LEN];
  int delay_ms;  /* fixed pause before this payload */
  int wait_kind; /* after launch: wait until a process / port appears */
  int wait_port;
  int timeout_s;
  int skip; /* skip when the condition is already met (already running) */
  char proc[32];
} chain_t;

typedef struct {
  char name[48];
  chain_t it[MAX_CHAIN];
  int n;
} profile_t;

typedef struct {
  char path[PATH_LEN];
  int port;     /* 0 = auto */
  char cat[48]; /* "" = auto */
} pref_t;

typedef struct {
  char path[PATH_LEN];
  int count;
  long last; /* unix time */
} stat_t;

typedef struct {
  int pid;
  char name[32];
} proc_t;

/* payload catalog sources (see pl_catalog.inc) */
#define MAX_SRC 12
#define DEFAULT_SRC "https://itsplk.github.io/ps5-payloads-mirror/payloads_v2.json"
typedef struct {
  char url[512];
  int enabled;
  /* runtime */
  char name[64];
  char icons_url[512];
  char err[200];
  long fetched;
  long tried; /* last attempt (also failed ones): no retry storm offline */
  int count;
} src_t;
static src_t g_src[MAX_SRC];
static int g_nsrc;

static struct {
  int theme;
  int autoload_enabled;
  int autoload_delay; /* seconds countdown */
  int seq_delay_ms;   /* default delay for new chain items */
  int wait_timeout;   /* default condition timeout, s */
  int on_fail_stop;   /* stop the chain when a condition times out */
  int skip_running;   /* global switch for "skip already running" */
  int port_elf, port_bin; /* 0 = auto (OnionHEN 9020, then elfldr 9021) */
  int exit_after_launch;
  int scan_usb_root;
  int confirm_kill;
  int cat_check_start; /* look for catalog updates after start-up */
  int clean_start;     /* clean all safe junk on every start (off by default) */
  int active; /* active autoload profile */
} cfg;

static void cfg_defaults(void) {
  memset(&cfg, 0, sizeof(cfg));
  cfg.autoload_enabled = 1;
  cfg.autoload_delay = 5;
  cfg.seq_delay_ms = 1500;
  cfg.wait_timeout = 15;
  cfg.skip_running = 1;
  /* elfldr on 9021, the way pldmgr sends payloads (proven on this console);
   * 0 = auto (OnionHEN loader 9020 first) can be chosen in the settings */
  cfg.port_elf = PORT_ELFLDR;
  cfg.port_bin = PORT_ELFLDR;
  g_web_lan = 1; /* like pldmgr: web UI reachable from PC/phone */
  cfg.scan_usb_root = 1;
  cfg.cat_check_start = 1;
  cfg.confirm_kill = 1;
}

static char g_fav[MAX_LIST][PATH_LEN];
static int g_nfav;
static char g_recent[MAX_LIST][PATH_LEN];
static int g_nrecent;

static profile_t g_prof[MAX_PROFILES];
static int g_nprof;

static pref_t g_pref[MAX_PREFS];
static int g_npref;
static stat_t g_stat[MAX_STATS];
static int g_nstat;

static item_t g_lib[MAX_ITEMS];
static int g_nlib;
static item_t g_usb[MAX_ITEMS];
static int g_nusb;
static int g_view[MAX_ITEMS]; /* filtered + sorted indices into g_lib */
static int g_nview;
static proc_t g_proc[MAX_PROCS];
static int g_nproc;
static int g_ndups; /* library items that have an identical twin */

static char g_cats[MAX_CATS][32];
static int g_ncats;

static char g_log[LOG_LINES][160];
static uint32_t g_logc[LOG_LINES];
static int g_nlog;

static char g_status[200];
static uint32_t g_status_color;
static int g_status_ttl;

static int g_vo = -1;
static void *g_buf[2];
static int g_cur;
static int g_user = 0xff;
static uint8_t g_io[0x10000];
static int g_frame;
static uint64_t g_t_start;

/* Library folders: first one is the internal store. */
static const char *g_lib_dirs[] = {
    LIB_DIR,
    ROOT "/data/payloader",
    ROOT "/data/payloads",
    ONION_DIR "/payloads",
    /* PLK's PS5 Payload Manager store: local/ = what you uploaded, repo/ =
     * downloaded from the repository. Read them so your PLK payloads show up
     * here automatically and can be launched or copied into Payloader. */
    ROOT "/data/pldmgr/payloads/local",
    ROOT "/data/pldmgr/payloads/repo",
};
#define NLIBDIRS (int)(sizeof(g_lib_dirs) / sizeof(g_lib_dirs[0]))

static const char *g_std_cats[] = {"Джейлбрейк", "Сервисы", "Читы",   "Дамп",
                                   "Утилиты",    "Игры",    "Отладка", "Прочее"};
#define NSTDCATS (int)(sizeof(g_std_cats) / sizeof(g_std_cats[0]))

static const char *g_profile_names[] = {"Джейлбрейк", "FTP + читы", "Дамп",
                                        "Игры",       "Отладка",    "Сервисы",
                                        "Резерв",     "Тест"};
#define NPROFNAMES (int)(sizeof(g_profile_names) / sizeof(g_profile_names[0]))

static profile_t *P(void) { return &g_prof[cfg.active]; }

#include "pl_core.inc"
#include "pl_clean.inc"
#include "pl_catalog.inc"
#include "pl_disk.inc"
#include "pl_ui.inc"
#include "pl_app.inc"
#include "pl_http.inc"
