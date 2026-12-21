#include <pspsdk.h>
#include <pspuser.h>
#include "allocation/pspmalloc.h"

void *psp_malloc(size_t size) {
  if (size == 0) {
    return NULL;
  }

  SceUID uid = sceKernelAllocPartitionMemory(
      PSP_MEMORY_PARTITION_USER, "ud_malloc", PSP_SMEM_High, size + 8, NULL);
  if (uid >= 0) {
    unsigned int *p = (unsigned int *)sceKernelGetBlockHeadAddr(uid);
    if (!p) {
      sceKernelFreePartitionMemory(uid);
      return NULL;
    }
    *p = (unsigned int)uid;
    *(p + 1) = (unsigned int)size;
    return (void *)(p + 2);
  }

  return NULL;
}

void psp_free(void *ptr) {
  if (ptr) {
    SceUID uid = (SceUID)(*(((unsigned int *)ptr) - 2));
    sceKernelFreePartitionMemory(uid);
  }
}
