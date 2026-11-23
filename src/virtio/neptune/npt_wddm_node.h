/*
 * Copyright 2026 Turing Software LLC
 * SPDX-License-Identifier: MIT
 */

#ifndef NPT_WDDM_NODE_H
#define NPT_WDDM_NODE_H

#include "virtio/virtio-gpu/wddm_hw.h"

/* The kernel driver's engines (wddm_hw.h): the contexts with hardware
 * queues are on the graphics engine, the virtual contexts, which have no
 * DMA buffer, on the paging engine. */
#define NPT_WDDM_HW_NODE      VIRTIO_WDDM_ENGINE_GRAPHICS
#define NPT_WDDM_VIRTUAL_NODE VIRTIO_WDDM_ENGINE_PAGING

#endif /* NPT_WDDM_NODE_H */
