#include <psp2/kernel/modulemgr.h>
#include <psp2/kernel/clib.h>
#include <psp2/io/fcntl.h>
#include <taihen.h>
void *paf_plugin_find(const char *name) __asm__("_ZN3paf6Plugin4FindEPKc");
static volatile int never;
static void put(const char *path) {
  SceUID fd = sceIoOpen(path, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0666);
  if (fd >= 0) { sceIoWrite(fd, "started\n", 8); sceIoClose(fd); }
}
int _start(SceSize args, void *argp) __attribute__((weak, alias("module_start")));
int module_start(SceSize args, void *argp) { tai_module_info_t i; i.size = sizeof(i); taiGetModuleInfo("SceShell", &i); put("ux0:data/mkd_probe_tai.txt"); return SCE_KERNEL_START_SUCCESS; }
int module_stop(SceSize args, void *argp) { return SCE_KERNEL_STOP_SUCCESS; }
