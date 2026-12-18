/* Payloader BY_ChrisNWO install module (compiled into Payloader_BY_ChrisNWO.elf
 * with WITH_INSTALLER).
 *
 * The home-screen icon works like the one of PLK's pldmgr: /user/app/<ID>/
 * holds only sce_sys/param.json + icon0.png, and param.json has a
 * "deeplinkUri" pointing to Payloader's own web UI (http://127.0.0.1:8085/).
 * No eboot.bin is needed, so it also works on kstuff-lite, where fSELF apps
 * fail with "Decrypt error in SELF block" (seen in klog with 3.0 build 2).
 *
 * The old fSELF app PAYL00001 is uninstalled and its files removed.
 * Registration: sceAppInstUtilAppInstallTitleDir if the firmware has it,
 * otherwise sceAppInstUtilAppInstallAll(0) — the same order as pldmgr.
 */

#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/uio.h>

#define TITLE_ID "PAYL00002"
#define OLD_ID "PAYL00001"

extern const unsigned char icon0_png[];
extern const unsigned long icon0_png_size;
extern const unsigned char param_json[];
extern const unsigned long param_json_size;

void *dyn_sym(const char *lib, const char *sym);
void notify(const char *fmt, ...);
void log_install(int ok, const char *fmt, ...);
void pl_klog(const char *fmt, ...);

static int write_file(const char *path, const void *data, unsigned long size) {
  char tmp[256];
  const unsigned char *p = data;
  int fd;
  snprintf(tmp, sizeof(tmp), "%s.tmp", path);
  if ((fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0777)) < 0) {
    pl_klog("[PAYL-INST] open %s: %s\n", tmp, strerror(errno));
    return -1;
  }
  while (size) {
    ssize_t w = write(fd, p, size);
    if (w <= 0) {
      close(fd);
      unlink(tmp);
      return -1;
    }
    p += w;
    size -= (unsigned long)w;
  }
  fsync(fd);
  close(fd);
  unlink(path);
  if (rename(tmp, path)) {
    unlink(tmp);
    return -1;
  }
  return 0;
}

#define IOVEC_ENTRY(x) {(void *)(x), (x) ? strlen(x) + 1 : 0}
#define IOVEC_SIZE(x) (sizeof(x) / sizeof(struct iovec))

static int remount_system_ex(void) {
  /* same mount options as websrv's hbldr (John Törnblom, GPLv3) */
  struct iovec iov[] = {
      IOVEC_ENTRY("from"),      IOVEC_ENTRY("/dev/ssd0.system_ex"),
      IOVEC_ENTRY("fspath"),    IOVEC_ENTRY("/system_ex"),
      IOVEC_ENTRY("fstype"),    IOVEC_ENTRY("exfatfs"),
      IOVEC_ENTRY("large"),     IOVEC_ENTRY("yes"),
      IOVEC_ENTRY("timezone"),  IOVEC_ENTRY("static"),
      IOVEC_ENTRY("async"),     IOVEC_ENTRY(NULL),
      IOVEC_ENTRY("ignoreacl"), IOVEC_ENTRY(NULL),
  };
  return nmount(iov, IOVEC_SIZE(iov), MNT_UPDATE);
}

/* the fSELF app of 3.0 build 2 crashed on kstuff-lite: remove it */
static void remove_old_app(void) {
  struct stat st;
  int (*uninst)(const char *) =
      (int (*)(const char *))dyn_sym("libSceAppInstUtil.sprx", "sceAppInstUtilAppUnInstall");
  if (stat("/user/app/" OLD_ID, &st) && stat("/system_ex/app/" OLD_ID, &st)) return;
  if (uninst) pl_klog("[PAYL-INST] uninstall " OLD_ID ": 0x%x\n", uninst(OLD_ID));
  unlink("/user/app/" OLD_ID "/sce_sys/param.json");
  unlink("/user/app/" OLD_ID "/sce_sys/icon0.png");
  unlink("/user/app/" OLD_ID "/eboot.bin");
  rmdir("/user/app/" OLD_ID "/sce_sys");
  rmdir("/user/app/" OLD_ID);
  if (!stat("/system_ex/app/" OLD_ID, &st)) {
    if (remount_system_ex())
      pl_klog("[PAYL-INST] remount /system_ex rw: %s (continuing)\n", strerror(errno));
    unlink("/system_ex/app/" OLD_ID "/eboot.bin");
    unlink("/system_ex/app/" OLD_ID "/sce_sys/param.json");
    rmdir("/system_ex/app/" OLD_ID "/sce_sys");
    rmdir("/system_ex/app/" OLD_ID);
  }
}

int app_install(void) {
  int err;

  mkdir("/data/payloader", 0777);
  mkdir("/data/payloader/payloads", 0777);

  int (*inst_init)(void) =
      (int (*)(void))dyn_sym("libSceAppInstUtil.sprx", "sceAppInstUtilInitialize");
  int (*inst_dir)(const char *, const char *, void *) =
      (int (*)(const char *, const char *, void *))dyn_sym(
          "libSceAppInstUtil.sprx", "sceAppInstUtilAppInstallTitleDir");
  int (*inst_all)(void *) =
      (int (*)(void *))dyn_sym("libSceAppInstUtil.sprx", "sceAppInstUtilAppInstallAll");
  if (!inst_init || (!inst_dir && !inst_all)) {
    log_install(0, "libSceAppInstUtil недоступна — иконку поставить нельзя");
    return -1;
  }
  if ((err = inst_init())) {
    log_install(0, "sceAppInstUtilInitialize: 0x%x", err);
    return -1;
  }

  remove_old_app();

  mkdir("/user/app/" TITLE_ID, 0755);
  mkdir("/user/app/" TITLE_ID "/sce_sys", 0755);
  if (write_file("/user/app/" TITLE_ID "/sce_sys/param.json", param_json, param_json_size) ||
      write_file("/user/app/" TITLE_ID "/sce_sys/icon0.png", icon0_png, icon0_png_size)) {
    log_install(0, "Ошибка записи файлов иконки: %s", strerror(errno));
    return -1;
  }

  if (inst_dir) err = inst_dir(TITLE_ID, "/user/app/", 0);
  else err = inst_all(0);
  pl_klog("[PAYL-INST] register " TITLE_ID " via %s: 0x%x\n",
         inst_dir ? "AppInstallTitleDir" : "AppInstallAll", err);
  if (err) {
    log_install(0, "Регистрация иконки (%s): 0x%x", inst_dir ? "TitleDir" : "InstallAll", err);
    return -1;
  }
  log_install(1, "Иконка Payloader BY_ChrisNWO установлена (раздел «Медиа»)");
  return 0;
}
