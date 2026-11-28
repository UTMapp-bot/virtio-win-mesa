/*
 * Copyright 2026 Turing Software, LLC
 * SPDX-License-Identifier: MIT
 *
 * Derived from the Venus Windows renderer backend
 * (src/virtio/vulkan/vn_renderer_virtgpu_win32.c).
 */

#ifndef WDDM_IOCTL_H
#define WDDM_IOCTL_H

/**
 * Kernel calls of a WDDM user-mode driver for the VirtIO GPU, with two
 * interchangeable backends:
 *
 *  - D3DKMT: the driver owns its adapter and device handles and calls the
 *    D3DKMT* thunks in gdi32.  For code that runs without a D3D runtime
 *    above it (a Vulkan ICD, a standalone d3d11.dll).
 *
 *  - D3DDDICB: the driver runs under a D3D runtime and uses the runtime's
 *    device through its callbacks.  The runtime tracks every object made
 *    this way, which is what makes cross-process sharing and its own
 *    synchronization work, so a UMD loaded by the runtime must use this
 *    backend for everything.
 *
 * Handles differ in width between the two (D3DKMT_HANDLE vs HANDLE), hence
 * union wddm_handle for the objects the runtime hands out as HANDLE.
 *
 * Every function returns an NTSTATUS; HRESULTs of the callbacks are mapped.
 * Nothing here is specific to a context type (Venus, Neptune).
 */

#include <stdbool.h>
#include <stdint.h>

#include <windows.h>
#include <winternl.h>

#include <d3dkmthk.h>

#ifndef STATUS_DEVICE_REMOVED
#define STATUS_DEVICE_REMOVED ((NTSTATUS)0xC00002B6L)
#endif
#ifndef STATUS_NOT_SUPPORTED
#define STATUS_NOT_SUPPORTED ((NTSTATUS)0xC00000BBL)
#endif
#ifndef STATUS_NO_SUCH_DEVICE
#define STATUS_NO_SUCH_DEVICE ((NTSTATUS)0xC000000EL)
#endif

/* d3dumddi.h, which wddm_ioctl.c includes for the callbacks, drags in the
 * D3D9-era and DXGI type headers.  Users that define those types themselves
 * can include this header without them. */
#ifndef _D3DUMDDI_H_
typedef struct _D3DDDI_ADAPTERCALLBACKS D3DDDI_ADAPTERCALLBACKS;
typedef struct _D3DDDI_DEVICECALLBACKS D3DDDI_DEVICECALLBACKS;
#endif

#include "virtio/virtio-gpu/wddm_hw.h"

#ifdef __cplusplus
extern "C" {
#endif

struct _D3DDDICB_ALLOCATE;
struct _D3DDDICB_DEALLOCATE;

/* The runtime's side of a device, as OpenAdapter/CreateDevice receive it. */
struct wddm_ioctl_ddicb {
   LUID AdapterLuid;
   HANDLE hRTAdapter;
   HANDLE hRTDevice;
   const D3DDDI_ADAPTERCALLBACKS *pAdapterCallbacks;
   const D3DDDI_DEVICECALLBACKS *pKTCallbacks;

   /* The D3D12 runtime leaves pfnAllocateCb and pfnDeallocateCb of
    * pKTCallbacks NULL: there they are callbacks of the core layer, with
    * argument types of their own (d3d12umddi.h), and its driver gives these
    * two to stand in for them.  NULL: pKTCallbacks is used. */
   HRESULT (*allocate)(void *data, struct _D3DDDICB_ALLOCATE *alloc);
   HRESULT (*deallocate)(void *data,
                         const struct _D3DDDICB_DEALLOCATE *dealloc);
   void *allocate_data;

   /* A D3D10/11 driver which does not report D3D11DDICAPS_FREETHREADED
    * "can only call the callback functions when a thread has called into
    * the driver" (DXGI1_3_DDI_BASE_FUNCTIONS, threading rules): nothing of
    * these callbacks may run on a thread of the driver's own. */
   bool callbacks_in_ddi_calls_only;
};

/* A context or resource handle: .h under D3DDDICB, .kmt under D3DKMT. */
union wddm_handle {
   D3DKMT_HANDLE kmt;
   HANDLE h;
};

#define WDDM_IOCTL_D3DKMT_FUNCTIONS                                          \
   X(PFND3DKMT_ENUMADAPTERS2, enum_adapters2, "D3DKMTEnumAdapters2")         \
   X(PFND3DKMT_QUERYADAPTERINFO, query_adapter_info,                         \
     "D3DKMTQueryAdapterInfo")                                               \
   X(PFND3DKMT_CLOSEADAPTER, close_adapter, "D3DKMTCloseAdapter")            \
   X(PFND3DKMT_CREATEDEVICE, create_device, "D3DKMTCreateDevice")            \
   X(PFND3DKMT_DESTROYDEVICE, destroy_device, "D3DKMTDestroyDevice")         \
   X(PFND3DKMT_GETDEVICESTATE, get_device_state, "D3DKMTGetDeviceState")     \
   X(PFND3DKMT_ESCAPE, escape, "D3DKMTEscape")                               \
   X(PFND3DKMT_CREATECONTEXTVIRTUAL, create_context_virtual,                 \
     "D3DKMTCreateContextVirtual")                                           \
   X(PFND3DKMT_DESTROYCONTEXT, destroy_context, "D3DKMTDestroyContext")      \
   X(PFND3DKMT_SUBMITCOMMAND, submit_command, "D3DKMTSubmitCommand")         \
   X(PFND3DKMT_CREATEHWQUEUE, create_hw_queue, "D3DKMTCreateHwQueue")        \
   X(PFND3DKMT_DESTROYHWQUEUE, destroy_hw_queue, "D3DKMTDestroyHwQueue")     \
   X(PFND3DKMT_SUBMITCOMMANDTOHWQUEUE, submit_command_to_hw_queue,           \
     "D3DKMTSubmitCommandToHwQueue")                                         \
   X(PFND3DKMT_SUBMITSIGNALSYNCOBJECTSTOHWQUEUE,                             \
     submit_signal_sync_objects_to_hw_queue,                                 \
     "D3DKMTSubmitSignalSyncObjectsToHwQueue")                               \
   X(PFND3DKMT_SUBMITWAITFORSYNCOBJECTSTOHWQUEUE,                            \
     submit_wait_for_sync_objects_to_hw_queue,                               \
     "D3DKMTSubmitWaitForSyncObjectsToHwQueue")                              \
   X(PFND3DKMT_CREATEPAGINGQUEUE, create_paging_queue,                       \
     "D3DKMTCreatePagingQueue")                                              \
   X(PFND3DKMT_MAKERESIDENT, make_resident, "D3DKMTMakeResident")            \
   X(PFND3DKMT_CREATEALLOCATION, create_allocation,                          \
     "D3DKMTCreateAllocation")                                               \
   X(PFND3DKMT_DESTROYALLOCATION, destroy_allocation,                        \
     "D3DKMTDestroyAllocation")                                              \
   X(PFND3DKMT_LOCK, lock, "D3DKMTLock")                                     \
   X(PFND3DKMT_UNLOCK, unlock, "D3DKMTUnlock")                               \
   X(PFND3DKMT_CREATESYNCHRONIZATIONOBJECT2, create_synchronization_object2, \
     "D3DKMTCreateSynchronizationObject2")                                   \
   X(PFND3DKMT_DESTROYSYNCHRONIZATIONOBJECT,                                 \
     destroy_synchronization_object, "D3DKMTDestroySynchronizationObject")   \
   X(PFND3DKMT_SIGNALSYNCHRONIZATIONOBJECTFROMGPU2,                          \
     signal_synchronization_object_from_gpu2,                                \
     "D3DKMTSignalSynchronizationObjectFromGpu2")                            \
   X(PFND3DKMT_WAITFORSYNCHRONIZATIONOBJECTFROMGPU,                          \
     wait_for_synchronization_object_from_gpu,                               \
     "D3DKMTWaitForSynchronizationObjectFromGpu")                            \
   X(PFND3DKMT_SIGNALSYNCHRONIZATIONOBJECTFROMCPU,                           \
     signal_synchronization_object_from_cpu,                                 \
     "D3DKMTSignalSynchronizationObjectFromCpu")                             \
   X(PFND3DKMT_WAITFORSYNCHRONIZATIONOBJECTFROMCPU,                          \
     wait_for_synchronization_object_from_cpu,                               \
     "D3DKMTWaitForSynchronizationObjectFromCpu")

struct wddm_ioctl {
   /* NULL selects the D3DKMT backend.  Not copied: the owner keeps it alive
    * for as long as the wddm_ioctl is in use. */
   const struct wddm_ioctl_ddicb *ddicb;

   struct {
      D3DKMT_HANDLE adapter;
      D3DKMT_HANDLE device;
      LUID luid;
      HMODULE lib;
      struct {
#define X(type, name, fun) type name;
         WDDM_IOCTL_D3DKMT_FUNCTIONS
#undef X
      } cb;
   } d3dkmt;

   struct {
      D3DKMT_HANDLE queue;
      D3DKMT_HANDLE sync_object;
      void *fence_value;
   } paging;

   /* Optional: failures the caller could not have caused are reported here. */
   void (*log)(void *data, const char *msg);
   void *log_data;
};

/* Open the device: with ddicb, adopt the runtime's; without, find the adapter
 * with these PCI ids by enumeration (which also works in session 0, where no
 * display device exists to open by name) and create a device on it. */
NTSTATUS
wddm_ioctl_open(struct wddm_ioctl *wddm,
                const struct wddm_ioctl_ddicb *ddicb,
                uint16_t pci_vendor_id,
                uint16_t pci_device_id);

/* Destroys the device and adapter of the D3DKMT backend.  Contexts, sync
 * objects and allocations are the caller's to destroy first. */
void
wddm_ioctl_close(struct wddm_ioctl *wddm);

static inline LUID
wddm_ioctl_luid(const struct wddm_ioctl *wddm)
{
   return wddm->ddicb ? wddm->ddicb->AdapterLuid : wddm->d3dkmt.luid;
}

/* KMTQAITYPE_UMDRIVERPRIVATE */
NTSTATUS
wddm_ioctl_query_adapter_info(struct wddm_ioctl *wddm,
                              void *priv,
                              unsigned priv_size);

/* Driver-private escape; ctx may be NULL. */
NTSTATUS
wddm_ioctl_escape(struct wddm_ioctl *wddm,
                  const union wddm_handle *ctx,
                  void *priv,
                  size_t priv_size);

/* STATUS_DEVICE_REMOVED once the device is lost. */
NTSTATUS
wddm_ioctl_get_device_state(struct wddm_ioctl *wddm);

NTSTATUS
wddm_ioctl_create_context_virtual(struct wddm_ioctl *wddm,
                                  unsigned node,
                                  union wddm_handle *ctx);

NTSTATUS
wddm_ioctl_destroy_context(struct wddm_ioctl *wddm,
                           const union wddm_handle *ctx);

/* A context for hardware queues, on the kernel driver's node for them. */
NTSTATUS
wddm_ioctl_create_context_hw(struct wddm_ioctl *wddm,
                             unsigned node,
                             union wddm_handle *ctx);

/* A hardware queue: what is submitted to it reaches the kernel driver at
 * once and in order, and its progress fence takes the id of a submission
 * when the kernel driver reports that one done. */
struct wddm_ioctl_hw_queue {
   union wddm_handle h;
   D3DKMT_HANDLE progress_fence;
   const volatile uint64_t *progress_value;
   /* The id of the last submission; ids go up by one. */
   uint64_t submitted;
};

/* no_gpu_timeout: the scheduler declares the queues' node hung when it has
 * pending submissions and no queue on it, of any process, completes one for
 * two seconds.  A queue whose submissions the host may hold for longer (GPU
 * work, a frame to be shown) is created without that timeout: while only
 * such queues are pending, the scheduler asks the kernel driver whether the
 * engine is responsive instead. */
NTSTATUS
wddm_ioctl_create_hw_queue(struct wddm_ioctl *wddm,
                           const union wddm_handle *ctx,
                           bool no_gpu_timeout,
                           struct wddm_ioctl_hw_queue *queue);

/* Before the queue's context: destroying the context takes its queues with
 * it, and their handles and progress-fence mappings go stale.  A queue
 * whose destroy failed is left as it was. */
NTSTATUS
wddm_ioctl_destroy_hw_queue(struct wddm_ioctl *wddm,
                            struct wddm_ioctl_hw_queue *queue);

/* Submit private driver data to the queue; *id receives the value its
 * progress fence takes when the kernel driver is done with it.  Not safe
 * against another submission to the same queue. */
NTSTATUS
wddm_ioctl_submit_to_hw_queue(struct wddm_ioctl *wddm,
                              struct wddm_ioctl_hw_queue *queue,
                              void *priv,
                              unsigned priv_size,
                              const D3DKMT_HANDLE *written_primaries,
                              uint32_t num_primaries,
                              uint64_t *id);

/* Signal a monitored fence when the queue gets here, i.e. once everything
 * submitted to it before is done. */
NTSTATUS
wddm_ioctl_hw_queue_signal(struct wddm_ioctl *wddm,
                           const struct wddm_ioctl_hw_queue *queue,
                           D3DKMT_HANDLE sync,
                           uint64_t value);

/* Hold what is submitted to the queue after this until the fence has the
 * value. */
NTSTATUS
wddm_ioctl_hw_queue_wait(struct wddm_ioctl *wddm,
                         const struct wddm_ioctl_hw_queue *queue,
                         D3DKMT_HANDLE sync,
                         uint64_t value);

/* A command for the scheduler: it carries no DMA buffer, only private driver
 * data, and names the primaries it writes. */
NTSTATUS
wddm_ioctl_submit_command(struct wddm_ioctl *wddm,
                          const union wddm_handle *ctx,
                          void *priv,
                          unsigned priv_size,
                          const D3DKMT_HANDLE *written_primaries,
                          uint32_t num_primaries);

NTSTATUS
wddm_ioctl_create_paging_queue(struct wddm_ioctl *wddm);

/* Make an allocation resident and wait for the paging operation. */
NTSTATUS
wddm_ioctl_make_resident(struct wddm_ioctl *wddm, D3DKMT_HANDLE alloc);

struct wddm_ioctl_allocation {
   /* in */
   const void *res_priv; /* per-resource private data */
   unsigned res_priv_size;
   void *alloc_priv; /* per-allocation private data; the KMD writes into it */
   unsigned alloc_priv_size;
   HANDLE rt_resource; /* D3DDDICB: the runtime's resource, or NULL */
   bool shared;
   bool nt_shared;
   bool primary;
   D3DDDI_VIDEO_PRESENT_SOURCE_ID vidpn_source_id;

   /* out */
   D3DKMT_HANDLE alloc;
   D3DKMT_HANDLE res_kmt;    /* the resource (D3DKMT), 0 for a device allocation */
   D3DKMT_HANDLE res_global; /* legacy global share handle, if shared */
};

/* One resource holding one allocation, made resident before returning. */
NTSTATUS
wddm_ioctl_create_allocation(struct wddm_ioctl *wddm,
                             struct wddm_ioctl_allocation *a);

/* By resource when the allocation has one (rt_resource under D3DDDICB,
 * res_kmt under D3DKMT), otherwise by allocation handle. */
NTSTATUS
wddm_ioctl_destroy_allocation(struct wddm_ioctl *wddm,
                              D3DKMT_HANDLE alloc,
                              D3DKMT_HANDLE res_kmt,
                              HANDLE rt_resource);

/* Monitored fences. */
NTSTATUS
wddm_ioctl_create_monitored_fence(struct wddm_ioctl *wddm,
                                  uint64_t initial_value,
                                  bool shared,
                                  D3DKMT_HANDLE *sync_object,
                                  volatile uint64_t **value_map);

NTSTATUS
wddm_ioctl_destroy_sync_object(struct wddm_ioctl *wddm,
                               D3DKMT_HANDLE sync_object);

/* Queued on the context behind what was submitted to it before. */
NTSTATUS
wddm_ioctl_signal_from_gpu(struct wddm_ioctl *wddm,
                           const union wddm_handle *ctx,
                           const D3DKMT_HANDLE *sync_objects,
                           const uint64_t *values,
                           uint32_t count);

/* Holds what is submitted to the context afterwards until the fences reach
 * the values. */
NTSTATUS
wddm_ioctl_wait_from_gpu(struct wddm_ioctl *wddm,
                         const union wddm_handle *ctx,
                         const D3DKMT_HANDLE *sync_objects,
                         const uint64_t *values,
                         uint32_t count);

NTSTATUS
wddm_ioctl_signal_from_cpu(struct wddm_ioctl *wddm,
                           D3DKMT_HANDLE sync_object,
                           uint64_t value);

/* Blocks without async_event; with one, returns at once and the event is set
 * when the fences have reached the values. */
NTSTATUS
wddm_ioctl_wait_from_cpu(struct wddm_ioctl *wddm,
                         const D3DKMT_HANDLE *sync_objects,
                         const uint64_t *values,
                         uint32_t count,
                         bool wait_any,
                         HANDLE async_event);

/*
 * VirtIO GPU escapes of the kernel driver (wddm_hw.h).
 */

/* False when the adapter is not the VirtIO GPU kernel driver. */
bool
wddm_virtgpu_adapter_info(struct wddm_ioctl *wddm,
                          VIRTIO_WDDM_AdapterInfo *info);

NTSTATUS
wddm_virtgpu_get_caps(struct wddm_ioctl *wddm,
                      uint32_t capset_id,
                      uint32_t version,
                      void *capset,
                      size_t capset_size);

/* Create the device's virtio context.  Once per device. */
NTSTATUS
wddm_virtgpu_context_init(struct wddm_ioctl *wddm,
                          uint32_t capset_id,
                          uint32_t num_rings,
                          const char *debug_name);

/* Map / unmap a mappable blob into this process. */
NTSTATUS
wddm_virtgpu_blob_map(struct wddm_ioctl *wddm, D3DKMT_HANDLE alloc, void **ptr);

NTSTATUS
wddm_virtgpu_blob_unmap(struct wddm_ioctl *wddm, D3DKMT_HANDLE alloc, void *ptr);

/* The largest command either submit path takes. */
#define WDDM_VIRTGPU_MAX_COMMAND_SIZE (4096 - 32)

/* Send a command to the host at once, bypassing the scheduler.  The fence of
 * the virtio command is returned; wddm_virtgpu_submit_fence makes a context
 * wait for it. */
NTSTATUS
wddm_virtgpu_exec(struct wddm_ioctl *wddm,
                  const union wddm_handle *ctx,
                  bool use_ring_idx,
                  uint8_t ring_idx,
                  const void *cmd,
                  size_t cmd_size,
                  uint64_t *virtio_fence);

/* Submit a command through the scheduler: the context's work that follows
 * runs once the host has completed it. */
NTSTATUS
wddm_virtgpu_submit(struct wddm_ioctl *wddm,
                    const union wddm_handle *ctx,
                    bool use_ring_idx,
                    uint8_t ring_idx,
                    const void *cmd,
                    size_t cmd_size,
                    const D3DKMT_HANDLE *written_primaries,
                    uint32_t num_primaries);

/* Submit a command to a hardware queue.  The kernel driver sends it to the
 * host with a fence of its own and reports the submission done when the host
 * signals that one, which on a ring the host holds is when the GPU is done. */
NTSTATUS
wddm_virtgpu_submit_hw(struct wddm_ioctl *wddm,
                       struct wddm_ioctl_hw_queue *queue,
                       bool use_ring_idx,
                       uint8_t ring_idx,
                       const void *cmd,
                       size_t cmd_size,
                       uint64_t *id);

/* Submit a wait for a wddm_virtgpu_exec fence through the scheduler. */
NTSTATUS
wddm_virtgpu_submit_fence(struct wddm_ioctl *wddm,
                          const union wddm_handle *ctx,
                          uint64_t virtio_fence,
                          const D3DKMT_HANDLE *written_primaries,
                          uint32_t num_primaries);

#ifdef __cplusplus
}
#endif

#endif /* WDDM_IOCTL_H */
