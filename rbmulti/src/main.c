// Punto de entrada del plugin.
#include "common.h"

PSP_MODULE_INFO("rbmulti", 0, 1, 0);

int module_start(SceSize args, void *argp) {
    plugin_dir_init(args, argp);
    logf("UnpluggedDeluxe (rbmulti v%d): arrancado (%s)", PLUGIN_VERSION, g_plugin_dir);
    net_reserve_mem();
    recv_boot();
    if (hooks_install() == 0) net_start();
    return 0;
}

int module_stop(SceSize args, void *argp) {
    return 0;
}

// Marcadores de las tablas de exportación/importación (los pone crt0 normalmente; aquí se enlaza con -nostartfiles).
__asm__(
    "    .global __lib_ent_top\n    .global __lib_ent_bottom\n    .global __lib_stub_top\n    .global __lib_stub_bottom\n"
    "    .section .lib.ent.top, \"a\", @progbits\n    .align 2\n    .word 0\n__lib_ent_top:\n"
    "    .section .lib.ent.btm, \"a\", @progbits\n    .align 2\n__lib_ent_bottom:\n    .word 0\n"
    "    .section .lib.stub.top, \"a\", @progbits\n    .align 2\n    .word 0\n__lib_stub_top:\n"
    "    .section .lib.stub.btm, \"a\", @progbits\n    .align 2\n__lib_stub_bottom:\n    .word 0\n"
    "    .text\n");
