/*
 * Copyright 2026 Turing Software LLC
 * SPDX-License-Identifier: MIT
 */

#ifndef NPT_WDDM_NODE_H
#define NPT_WDDM_NODE_H

#include "virtio/virtio-gpu/wddm_hw.h"

#include <stdint.h>

/* The kernel driver's engines (wddm_hw.h): the contexts with hardware
 * queues are on the graphics engine, the virtual contexts, which have no
 * DMA buffer, on the paging engine. */
#define NPT_WDDM_HW_NODE      VIRTIO_WDDM_ENGINE_GRAPHICS
#define NPT_WDDM_VIRTUAL_NODE VIRTIO_WDDM_ENGINE_PAGING

/* A fence the host holds until the GPU is done is a command which stays in
 * flight on its node, and the scheduler runs each node's queue by itself:
 * whatever else is queued on that node waits behind it.  So a context which
 * submits such fences (a D3D11 device's frames, a D3D12 queue's gates) takes
 * a node from this range, and no two processes start at the same one while
 * there are enough.  On one node for all, a process which renders slowly
 * holds back the presents of every other one. */
#define NPT_WDDM_HELD_NODE_FIRST VIRTIO_WDDM_ENGINE_OTHER_START
#define NPT_WDDM_HELD_NODE_COUNT \
   (VIRTIO_WDDM_ENGINE_OTHER_END - VIRTIO_WDDM_ENGINE_OTHER_START)

/* The node for the next such context of this process. */
uint32_t
npt_wddm_held_node(void);

#endif /* NPT_WDDM_NODE_H */
