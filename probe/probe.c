// Diagnostic: proves whether *main plugins start and can write files. No PAF imports.
#include <psp2/kernel/modulemgr.h>
#include <psp2/io/fcntl.h>
static void put(const char *path) {
  SceUID fd = sceIoOpen(path, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0666);
  if (fd >= 0) { sceIoWrite(fd, "probe started\n", 14); sceIoClose(fd); }
}
int _start(SceSize args, void *argp) __attribute__((weak, alias("module_start")));
int module_start(SceSize args, void *argp) { put("ux0:data/mkd-probe.txt"); put("ur0:temp/mkd-probe.txt"); return SCE_KERNEL_START_SUCCESS; }
int module_stop(SceSize args, void *argp) { return SCE_KERNEL_STOP_SUCCESS; }
