/*
 * Copyright (C) 2022 Rockchip Electronics Co., Ltd.
 * Authors:
 *  Cerf Yu <cerf.yu@rock-chips.com>
 *
 * Adapted for lowpower_detection project.
 */

#ifndef LOW_POWER_DMA_ALLOC_H
#define LOW_POWER_DMA_ALLOC_H

#include <stddef.h>

#define DMA_HEAP_UNCACHE_PATH        "/dev/dma_heap/system-uncached"
#define DMA_HEAP_PATH                "/dev/dma_heap/system"
#define DMA_HEAP_DMA32_UNCACHED_PATH "/dev/dma_heap/system-uncached-dma32"
#define DMA_HEAP_DMA32_PATH          "/dev/dma_heap/system-dma32"
#define CMA_HEAP_UNCACHED_PATH       "/dev/dma_heap/cma-uncached"
#define RV1106_CMA_HEAP_PATH         "/dev/rk_dma_heap/rk-dma-heap-cma"

#ifdef __cplusplus
extern "C" {
#endif

int dma_sync_device_to_cpu(int fd);
int dma_sync_cpu_to_device(int fd);

int dma_buf_alloc(const char *path, size_t size, int *fd, void **va);
void dma_buf_free(size_t size, int *fd, void *va);

#ifdef __cplusplus
}
#endif

#endif /* LOW_POWER_DMA_ALLOC_H */
