/*
 * Copyright 2026 Turing Software, LLC
 * SPDX-License-Identifier: MIT
 *
 * Derived from the Venus Windows renderer backend
 * (src/virtio/vulkan/vn_renderer_virtgpu_win32.c).
 */

#include <windows.h>

#include <winddk_compat.h>
#include <d3d10umddi.h>

#include "wddm_ioctl.h"

#include <assert.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "util/macros.h"

static void
wddm_log(struct wddm_ioctl *wddm, const char *fmt, ...)
{
   if (!wddm->log)
      return;

   char msg[256];
   va_list ap;
   va_start(ap, fmt);
   vsnprintf(msg, sizeof(msg), fmt, ap);
   va_end(ap);
   wddm->log(wddm->log_data, msg);
}

static NTSTATUS
hr_to_nt(struct wddm_ioctl *wddm, HRESULT hr)
{
   switch (hr) {
   case S_OK:
      return STATUS_SUCCESS;
   case E_OUTOFMEMORY:
      return STATUS_NO_MEMORY;
   case E_INVALIDARG:
      return STATUS_INVALID_PARAMETER;
   case E_PENDING:
      return STATUS_PENDING;
   case E_NOTIMPL:
      return STATUS_NOT_SUPPORTED;
   case D3DDDIERR_DEVICEREMOVED:
   case DXGI_ERROR_DEVICE_REMOVED:
   case DXGI_ERROR_DEVICE_HUNG:
   case DXGI_ERROR_DEVICE_RESET:
      return STATUS_DEVICE_REMOVED;
   default:
      if (SUCCEEDED(hr))
         return STATUS_SUCCESS;
      /* HRESULT_FROM_NT: the status itself */
      if (hr & FACILITY_NT_BIT)
         return (NTSTATUS)(hr & ~FACILITY_NT_BIT);
      wddm_log(wddm, "unknown HRESULT 0x%lx", (unsigned long)hr);
      return STATUS_INVALID_PARAMETER;
   }
}

static NTSTATUS
wddm_find_adapter(struct wddm_ioctl *wddm,
                  uint16_t pci_vendor_id,
                  uint16_t pci_device_id)
{
   D3DKMT_ENUMADAPTERS2 adapters = { 0 };
   NTSTATUS status = wddm->d3dkmt.cb.enum_adapters2(&adapters);
   if (!NT_SUCCESS(status))
      return status;
   if (!adapters.NumAdapters)
      return STATUS_NO_SUCH_DEVICE;

   adapters.pAdapters =
      calloc(adapters.NumAdapters, sizeof(*adapters.pAdapters));
   if (!adapters.pAdapters)
      return STATUS_NO_MEMORY;

   status = wddm->d3dkmt.cb.enum_adapters2(&adapters);
   if (!NT_SUCCESS(status)) {
      free(adapters.pAdapters);
      return status;
   }

   bool found = false;
   for (ULONG i = 0; i < adapters.NumAdapters; i++) {
      D3DKMT_QUERY_DEVICE_IDS device_ids = { 0 };
      D3DKMT_QUERYADAPTERINFO query = {
         .hAdapter = adapters.pAdapters[i].hAdapter,
         .Type = KMTQAITYPE_PHYSICALADAPTERDEVICEIDS,
         .pPrivateDriverData = &device_ids,
         .PrivateDriverDataSize = sizeof(device_ids),
      };
      status = wddm->d3dkmt.cb.query_adapter_info(&query);

      if (!found && NT_SUCCESS(status) &&
          device_ids.DeviceIds.VendorID == pci_vendor_id &&
          device_ids.DeviceIds.DeviceID == pci_device_id) {
         wddm->d3dkmt.adapter = adapters.pAdapters[i].hAdapter;
         wddm->d3dkmt.luid = adapters.pAdapters[i].AdapterLuid;
         found = true;
      } else {
         D3DKMT_CLOSEADAPTER close = {
            .hAdapter = adapters.pAdapters[i].hAdapter,
         };
         wddm->d3dkmt.cb.close_adapter(&close);
      }
   }

   free(adapters.pAdapters);
   return found ? STATUS_SUCCESS : STATUS_NO_SUCH_DEVICE;
}

NTSTATUS
wddm_ioctl_open(struct wddm_ioctl *wddm,
                const struct wddm_ioctl_ddicb *ddicb,
                uint16_t pci_vendor_id,
                uint16_t pci_device_id)
{
   /* Everything but the log callback, which the caller sets first */
   wddm->ddicb = ddicb;
   memset(&wddm->d3dkmt, 0, sizeof(wddm->d3dkmt));
   memset(&wddm->paging, 0, sizeof(wddm->paging));

   if (ddicb) {
      /* The runtime created the device already. */
      return STATUS_SUCCESS;
   }

   wddm->d3dkmt.lib = LoadLibraryA("gdi32.dll");
   if (!wddm->d3dkmt.lib)
      return STATUS_DLL_NOT_FOUND;

#define X(type, name, fun)                                                   \
   wddm->d3dkmt.cb.name = (type)(void *)GetProcAddress(wddm->d3dkmt.lib, fun); \
   if (!wddm->d3dkmt.cb.name) {                                              \
      wddm_log(wddm, "gdi32 has no %s", fun);                                \
      wddm_ioctl_close(wddm);                                                \
      return STATUS_ENTRYPOINT_NOT_FOUND;                                    \
   }
   WDDM_IOCTL_D3DKMT_FUNCTIONS
#undef X

   NTSTATUS status = wddm_find_adapter(wddm, pci_vendor_id, pci_device_id);
   if (!NT_SUCCESS(status)) {
      wddm_ioctl_close(wddm);
      return status;
   }

   D3DKMT_CREATEDEVICE create_device = {
      .hAdapter = wddm->d3dkmt.adapter,
   };
   status = wddm->d3dkmt.cb.create_device(&create_device);
   if (!NT_SUCCESS(status)) {
      wddm_ioctl_close(wddm);
      return status;
   }
   wddm->d3dkmt.device = create_device.hDevice;

   return STATUS_SUCCESS;
}

void
wddm_ioctl_close(struct wddm_ioctl *wddm)
{
   /* The paging queue goes with the device */
   memset(&wddm->paging, 0, sizeof(wddm->paging));

   if (wddm->ddicb) {
      wddm->ddicb = NULL;
      return;
   }

   if (wddm->d3dkmt.device) {
      D3DKMT_DESTROYDEVICE destroy = {
         .hDevice = wddm->d3dkmt.device,
      };
      wddm->d3dkmt.cb.destroy_device(&destroy);
      wddm->d3dkmt.device = 0;
   }
   if (wddm->d3dkmt.adapter) {
      D3DKMT_CLOSEADAPTER close = {
         .hAdapter = wddm->d3dkmt.adapter,
      };
      wddm->d3dkmt.cb.close_adapter(&close);
      wddm->d3dkmt.adapter = 0;
   }
   if (wddm->d3dkmt.lib) {
      FreeLibrary(wddm->d3dkmt.lib);
      wddm->d3dkmt.lib = NULL;
   }
}

NTSTATUS
wddm_ioctl_query_adapter_info(struct wddm_ioctl *wddm,
                              void *priv,
                              unsigned priv_size)
{
   if (wddm->ddicb) {
      D3DDDICB_QUERYADAPTERINFO query = {
         .pPrivateDriverData = priv,
         .PrivateDriverDataSize = priv_size,
      };
      return hr_to_nt(wddm,
                      wddm->ddicb->pAdapterCallbacks->pfnQueryAdapterInfoCb(
                         wddm->ddicb->hRTAdapter, &query));
   } else {
      D3DKMT_QUERYADAPTERINFO query = {
         .hAdapter = wddm->d3dkmt.adapter,
         .Type = KMTQAITYPE_UMDRIVERPRIVATE,
         .pPrivateDriverData = priv,
         .PrivateDriverDataSize = priv_size,
      };
      return wddm->d3dkmt.cb.query_adapter_info(&query);
   }
}

NTSTATUS
wddm_ioctl_escape(struct wddm_ioctl *wddm,
                  const union wddm_handle *ctx,
                  void *priv,
                  size_t priv_size)
{
   if (wddm->ddicb) {
      D3DDDICB_ESCAPE escape = {
         .hDevice = wddm->ddicb->hRTDevice,
         .pPrivateDriverData = priv,
         .PrivateDriverDataSize = (UINT)priv_size,
         .hContext = ctx ? ctx->h : NULL,
      };
      return hr_to_nt(wddm, wddm->ddicb->pKTCallbacks->pfnEscapeCb(
                               wddm->ddicb->hRTAdapter, &escape));
   } else {
      D3DKMT_ESCAPE escape = {
         .hAdapter = wddm->d3dkmt.adapter,
         .hDevice = wddm->d3dkmt.device,
         .hContext = ctx ? ctx->kmt : 0,
         .Type = D3DKMT_ESCAPE_DRIVERPRIVATE,
         .pPrivateDriverData = priv,
         .PrivateDriverDataSize = (UINT)priv_size,
      };
      return wddm->d3dkmt.cb.escape(&escape);
   }
}

NTSTATUS
wddm_ioctl_get_device_state(struct wddm_ioctl *wddm)
{
   if (wddm->ddicb) {
      D3DDDI_EXECUTIONSTATEESCAPE state = { 0 };
      D3DDDICB_ESCAPE escape = {
         .hDevice = wddm->ddicb->hRTDevice,
         .Flags = {
            .DeviceStatusQuery = 1,
         },
         .pPrivateDriverData = &state,
         .PrivateDriverDataSize = sizeof(state),
      };
      NTSTATUS status = hr_to_nt(wddm, wddm->ddicb->pKTCallbacks->pfnEscapeCb(
                                          wddm->ddicb->hRTAdapter, &escape));
      if (NT_SUCCESS(status) &&
          state.State != D3DDDI_DEVICEEXECUTION_ACTIVE)
         return STATUS_DEVICE_REMOVED;
      return status;
   } else {
      D3DKMT_GETDEVICESTATE state = {
         .hDevice = wddm->d3dkmt.device,
         .StateType = D3DKMT_DEVICESTATE_EXECUTION,
      };
      NTSTATUS status = wddm->d3dkmt.cb.get_device_state(&state);
      if (NT_SUCCESS(status) &&
          state.ExecutionState != D3DKMT_DEVICEEXECUTION_ACTIVE)
         return STATUS_DEVICE_REMOVED;
      return status;
   }
}

static NTSTATUS
wddm_create_context(struct wddm_ioctl *wddm,
                    unsigned node,
                    bool hw_queue,
                    union wddm_handle *ctx)
{
   memset(ctx, 0, sizeof(*ctx));

   if (wddm->ddicb) {
      D3DDDICB_CREATECONTEXTVIRTUAL context = {
         .NodeOrdinal = node,
         .Flags = {
            .HwQueueSupported = hw_queue,
         },
      };
      NTSTATUS status =
         hr_to_nt(wddm, wddm->ddicb->pKTCallbacks->pfnCreateContextVirtualCb(
                           wddm->ddicb->hRTDevice, &context));
      if (NT_SUCCESS(status))
         ctx->h = context.hContext;
      return status;
   } else {
      D3DKMT_CREATECONTEXTVIRTUAL context = {
         .hDevice = wddm->d3dkmt.device,
         .NodeOrdinal = node,
         .Flags = {
            .HwQueueSupported = hw_queue,
         },
         .ClientHint = D3DKMT_CLIENTHINT_UNKNOWN,
      };
      NTSTATUS status = wddm->d3dkmt.cb.create_context_virtual(&context);
      if (NT_SUCCESS(status))
         ctx->kmt = context.hContext;
      return status;
   }
}

NTSTATUS
wddm_ioctl_create_context_virtual(struct wddm_ioctl *wddm,
                                  unsigned node,
                                  union wddm_handle *ctx)
{
   return wddm_create_context(wddm, node, false, ctx);
}

NTSTATUS
wddm_ioctl_create_context_hw(struct wddm_ioctl *wddm,
                             unsigned node,
                             union wddm_handle *ctx)
{
   return wddm_create_context(wddm, node, true, ctx);
}

NTSTATUS
wddm_ioctl_create_hw_queue(struct wddm_ioctl *wddm,
                           const union wddm_handle *ctx,
                           bool no_gpu_timeout,
                           struct wddm_ioctl_hw_queue *queue)
{
   memset(queue, 0, sizeof(*queue));

   if (wddm->ddicb) {
      /* A runtime before WDDM 2.2 has none of the queue callbacks: no queue
       * then, so none of the other calls is ever made on one. */
      const D3DDDI_DEVICECALLBACKS *cb = wddm->ddicb->pKTCallbacks;
      if (!cb->pfnCreateHwQueueCb || !cb->pfnDestroyHwQueueCb ||
          !cb->pfnSubmitCommandToHwQueueCb ||
          !cb->pfnSubmitSignalSyncObjectsToHwQueueCb ||
          !cb->pfnSubmitWaitForSyncObjectsToHwQueueCb)
         return STATUS_NOT_SUPPORTED;
      D3DDDICB_CREATEHWQUEUE create = {
         .hHwContext = ctx->h,
         .Flags = { .DisableGpuTimeout = no_gpu_timeout },
      };
      NTSTATUS status =
         hr_to_nt(wddm, wddm->ddicb->pKTCallbacks->pfnCreateHwQueueCb(
                           wddm->ddicb->hRTDevice, &create));
      if (!NT_SUCCESS(status))
         return status;
      queue->h.h = create.hHwQueue;
      queue->progress_fence = create.hHwQueueProgressFence;
      queue->progress_value = create.HwQueueProgressFenceCPUVirtualAddress;
   } else {
      D3DKMT_CREATEHWQUEUE create = {
         .hHwContext = ctx->kmt,
         .Flags = { .DisableGpuTimeout = no_gpu_timeout },
      };
      NTSTATUS status = wddm->d3dkmt.cb.create_hw_queue(&create);
      if (!NT_SUCCESS(status))
         return status;
      queue->h.kmt = create.hHwQueue;
      queue->progress_fence = create.hHwQueueProgressFence;
      queue->progress_value = create.HwQueueProgressFenceCPUVirtualAddress;
   }
   return STATUS_SUCCESS;
}

NTSTATUS
wddm_ioctl_destroy_hw_queue(struct wddm_ioctl *wddm,
                            struct wddm_ioctl_hw_queue *queue)
{
   NTSTATUS status;
   if (!queue->h.kmt && !queue->h.h)
      return STATUS_SUCCESS;
   if (wddm->ddicb) {
      D3DDDICB_DESTROYHWQUEUE destroy = {
         .hHwQueue = queue->h.h,
      };
      status = hr_to_nt(wddm, wddm->ddicb->pKTCallbacks->pfnDestroyHwQueueCb(
                                 wddm->ddicb->hRTDevice, &destroy));
   } else {
      D3DKMT_DESTROYHWQUEUE destroy = {
         .hHwQueue = queue->h.kmt,
      };
      status = wddm->d3dkmt.cb.destroy_hw_queue(&destroy);
   }
   /* Kept on failure: the caller may try again. */
   if (NT_SUCCESS(status))
      memset(queue, 0, sizeof(*queue));
   return status;
}

NTSTATUS
wddm_ioctl_submit_to_hw_queue(struct wddm_ioctl *wddm,
                              struct wddm_ioctl_hw_queue *queue,
                              void *priv,
                              unsigned priv_size,
                              const D3DKMT_HANDLE *written_primaries,
                              uint32_t num_primaries,
                              uint64_t *id)
{
   const uint64_t next = queue->submitted + 1;
   NTSTATUS status;

   /* As for wddm_ioctl_submit_command, the length must not be zero. */
   if (wddm->ddicb) {
      D3DDDICB_SUBMITCOMMANDTOHWQUEUE submit = {
         .hHwQueue = queue->h.h,
         .HwQueueProgressFenceId = next,
         .CommandLength = priv_size,
         .pPrivateDriverData = priv,
         .PrivateDriverDataSize = priv_size,
         .NumPrimaries = num_primaries,
         .WrittenPrimaries = written_primaries,
      };
      status = hr_to_nt(wddm,
                        wddm->ddicb->pKTCallbacks->pfnSubmitCommandToHwQueueCb(
                           wddm->ddicb->hRTDevice, &submit));
   } else {
      D3DKMT_SUBMITCOMMANDTOHWQUEUE submit = {
         .hHwQueue = queue->h.kmt,
         .HwQueueProgressFenceId = next,
         .CommandLength = priv_size,
         .pPrivateDriverData = priv,
         .PrivateDriverDataSize = priv_size,
         .NumPrimaries = num_primaries,
         .WrittenPrimaries = written_primaries,
      };
      status = wddm->d3dkmt.cb.submit_command_to_hw_queue(&submit);
   }
   if (NT_SUCCESS(status)) {
      queue->submitted = next;
      if (id)
         *id = next;
   }
   return status;
}

NTSTATUS
wddm_ioctl_hw_queue_signal(struct wddm_ioctl *wddm,
                           const struct wddm_ioctl_hw_queue *queue,
                           D3DKMT_HANDLE sync,
                           uint64_t value)
{
   if (wddm->ddicb) {
      HANDLE h = queue->h.h;
      D3DDDICB_SUBMITSIGNALSYNCOBJECTSTOHWQUEUE signal = {
         .BroadcastHwQueueCount = 1,
         .BroadcastHwQueueArray = &h,
         .ObjectCount = 1,
         .ObjectHandleArray = &sync,
         .FenceValueArray = &value,
      };
      return hr_to_nt(
         wddm, wddm->ddicb->pKTCallbacks->pfnSubmitSignalSyncObjectsToHwQueueCb(
                  wddm->ddicb->hRTDevice, &signal));
   } else {
      D3DKMT_HANDLE h = queue->h.kmt;
      D3DKMT_SUBMITSIGNALSYNCOBJECTSTOHWQUEUE signal = {
         .BroadcastHwQueueCount = 1,
         .BroadcastHwQueueArray = &h,
         .ObjectCount = 1,
         .ObjectHandleArray = &sync,
         .FenceValueArray = &value,
      };
      return wddm->d3dkmt.cb.submit_signal_sync_objects_to_hw_queue(&signal);
   }
}

NTSTATUS
wddm_ioctl_hw_queue_wait(struct wddm_ioctl *wddm,
                         const struct wddm_ioctl_hw_queue *queue,
                         D3DKMT_HANDLE sync,
                         uint64_t value)
{
   if (wddm->ddicb) {
      D3DDDICB_SUBMITWAITFORSYNCOBJECTSTOHWQUEUE wait = {
         .hHwQueue = queue->h.h,
         .ObjectCount = 1,
         .ObjectHandleArray = &sync,
         .FenceValueArray = &value,
      };
      return hr_to_nt(
         wddm, wddm->ddicb->pKTCallbacks->pfnSubmitWaitForSyncObjectsToHwQueueCb(
                  wddm->ddicb->hRTDevice, &wait));
   } else {
      D3DKMT_SUBMITWAITFORSYNCOBJECTSTOHWQUEUE wait = {
         .hHwQueue = queue->h.kmt,
         .ObjectCount = 1,
         .ObjectHandleArray = &sync,
         .FenceValueArray = &value,
      };
      return wddm->d3dkmt.cb.submit_wait_for_sync_objects_to_hw_queue(&wait);
   }
}

NTSTATUS
wddm_ioctl_destroy_context(struct wddm_ioctl *wddm,
                           const union wddm_handle *ctx)
{
   if (wddm->ddicb) {
      D3DDDICB_DESTROYCONTEXT destroy = {
         .hContext = ctx->h,
      };
      return hr_to_nt(wddm, wddm->ddicb->pKTCallbacks->pfnDestroyContextCb(
                               wddm->ddicb->hRTDevice, &destroy));
   } else {
      D3DKMT_DESTROYCONTEXT destroy = {
         .hContext = ctx->kmt,
      };
      return wddm->d3dkmt.cb.destroy_context(&destroy);
   }
}

NTSTATUS
wddm_ioctl_submit_command(struct wddm_ioctl *wddm,
                          const union wddm_handle *ctx,
                          void *priv,
                          unsigned priv_size,
                          const D3DKMT_HANDLE *written_primaries,
                          uint32_t num_primaries)
{
   num_primaries = MIN2(num_primaries, D3DDDI_MAX_WRITTEN_PRIMARIES);

   /* There is no DMA buffer, but the length must not be zero: dxgkrnl
    * completes a zero-length command by itself, without calling the kernel
    * driver, and the private data would never be seen. */
   if (wddm->ddicb) {
      D3DDDICB_SUBMITCOMMAND submit = {
         .CommandLength = priv_size,
         .BroadcastContextCount = 1,
         .BroadcastContext = {
            ctx->h,
         },
         .pPrivateDriverData = priv,
         .PrivateDriverDataSize = priv_size,
         .NumPrimaries = num_primaries,
      };
      for (uint32_t i = 0; i < num_primaries; i++)
         submit.WrittenPrimaries[i] = written_primaries[i];
      return hr_to_nt(wddm, wddm->ddicb->pKTCallbacks->pfnSubmitCommandCb(
                               wddm->ddicb->hRTDevice, &submit));
   } else {
      D3DKMT_SUBMITCOMMAND submit = {
         .CommandLength = priv_size,
         .BroadcastContextCount = 1,
         .BroadcastContext = {
            ctx->kmt,
         },
         .pPrivateDriverData = priv,
         .PrivateDriverDataSize = priv_size,
         .NumPrimaries = num_primaries,
      };
      for (uint32_t i = 0; i < num_primaries; i++)
         submit.WrittenPrimaries[i] = written_primaries[i];
      return wddm->d3dkmt.cb.submit_command(&submit);
   }
}

NTSTATUS
wddm_ioctl_create_paging_queue(struct wddm_ioctl *wddm)
{
   if (wddm->ddicb) {
      D3DDDICB_CREATEPAGINGQUEUE paging_queue = {
         .Priority = D3DDDI_PAGINGQUEUE_PRIORITY_NORMAL,
         .PhysicalAdapterIndex = 0,
      };
      NTSTATUS status =
         hr_to_nt(wddm, wddm->ddicb->pKTCallbacks->pfnCreatePagingQueueCb(
                           wddm->ddicb->hRTDevice, &paging_queue));
      if (!NT_SUCCESS(status))
         return status;
      wddm->paging.queue = paging_queue.hPagingQueue;
      wddm->paging.sync_object = paging_queue.hSyncObject;
      wddm->paging.fence_value = paging_queue.FenceValueCPUVirtualAddress;
      return STATUS_SUCCESS;
   } else {
      D3DKMT_CREATEPAGINGQUEUE paging_queue = {
         .hDevice = wddm->d3dkmt.device,
         .Priority = D3DDDI_PAGINGQUEUE_PRIORITY_NORMAL,
         .PhysicalAdapterIndex = 0,
      };
      NTSTATUS status = wddm->d3dkmt.cb.create_paging_queue(&paging_queue);
      if (!NT_SUCCESS(status))
         return status;
      wddm->paging.queue = paging_queue.hPagingQueue;
      wddm->paging.sync_object = paging_queue.hSyncObject;
      wddm->paging.fence_value = paging_queue.FenceValueCPUVirtualAddress;
      return STATUS_SUCCESS;
   }
}

NTSTATUS
wddm_ioctl_make_resident(struct wddm_ioctl *wddm, D3DKMT_HANDLE alloc)
{
   D3DDDI_MAKERESIDENT make_resident = {
      .hPagingQueue = wddm->paging.queue,
      .NumAllocations = 1,
      .AllocationList = &alloc,
      .PriorityList = NULL,
      /* Over the current budget is fine, over the maximum fails this
       * allocation alone.  MustSucceed would put the whole device in error
       * instead (d3dukmdt.h). */
      .Flags = {
         .CantTrimFurther = 1,
      },
   };

   NTSTATUS status;
   if (wddm->ddicb) {
      status = hr_to_nt(wddm, wddm->ddicb->pKTCallbacks->pfnMakeResidentCb(
                                 wddm->ddicb->hRTDevice, &make_resident));
   } else {
      status = wddm->d3dkmt.cb.make_resident(&make_resident);
   }

   if (status == STATUS_PENDING) {
      const uint64_t value = make_resident.PagingFenceValue;
      status = wddm_ioctl_wait_from_cpu(wddm, &wddm->paging.sync_object,
                                        &value, 1, false, NULL);
   }

   return status;
}

NTSTATUS
wddm_ioctl_create_allocation(struct wddm_ioctl *wddm,
                             struct wddm_ioctl_allocation *a)
{
   D3DDDI_ALLOCATIONINFO alloc_info = {
      .pPrivateDriverData = a->alloc_priv,
      .PrivateDriverDataSize = a->alloc_priv_size,
   };

   a->alloc = 0;
   a->res_kmt = 0;
   a->res_global = 0;

   if (wddm->ddicb) {
      if (a->primary) {
         alloc_info.VidPnSourceId = a->vidpn_source_id;
         alloc_info.Flags.Primary = 1;
      }

      D3DDDICB_ALLOCATE alloc = {
         .pPrivateDriverData = a->res_priv,
         .PrivateDriverDataSize = a->res_priv_size,
         .hResource = a->rt_resource,
         .NumAllocations = 1,
         .pAllocationInfo = &alloc_info,
      };
      NTSTATUS status = hr_to_nt(
         wddm, wddm->ddicb->allocate
                  ? wddm->ddicb->allocate(wddm->ddicb->allocate_data, &alloc)
                  : wddm->ddicb->pKTCallbacks->pfnAllocateCb(
                       wddm->ddicb->hRTDevice, &alloc));
      if (!NT_SUCCESS(status))
         return status;

      a->res_kmt = alloc.hKMResource;
   } else {
      D3DKMT_CREATEALLOCATION alloc = {
         .hDevice = wddm->d3dkmt.device,
         .pPrivateDriverData = a->res_priv,
         .PrivateDriverDataSize = a->res_priv_size,
         .NumAllocations = 1,
         .pAllocationInfo = &alloc_info,
         .Flags = {
            .CreateResource = 1,
            .CreateShared = a->shared,
            .NtSecuritySharing = a->nt_shared,
         },
      };
      NTSTATUS status = wddm->d3dkmt.cb.create_allocation(&alloc);
      if (!NT_SUCCESS(status))
         return status;

      a->res_kmt = alloc.hResource;
      a->res_global = alloc.hGlobalShare;
   }
   a->alloc = alloc_info.hAllocation;

   NTSTATUS status = wddm_ioctl_make_resident(wddm, a->alloc);
   if (!NT_SUCCESS(status)) {
      wddm_ioctl_destroy_allocation(wddm, a->alloc, a->res_kmt,
                                    a->rt_resource);
      a->alloc = 0;
      a->res_kmt = 0;
      a->res_global = 0;
   }

   return status;
}

NTSTATUS
wddm_ioctl_destroy_allocation(struct wddm_ioctl *wddm,
                              D3DKMT_HANDLE alloc,
                              D3DKMT_HANDLE res_kmt,
                              HANDLE rt_resource)
{
   if (wddm->ddicb) {
      D3DDDICB_DEALLOCATE destroy = {
         .hResource = rt_resource,
         .NumAllocations = rt_resource == NULL ? 1 : 0,
         .HandleList = rt_resource == NULL ? &alloc : NULL,
      };
      return hr_to_nt(
         wddm, wddm->ddicb->deallocate
                  ? wddm->ddicb->deallocate(wddm->ddicb->allocate_data,
                                            &destroy)
                  : wddm->ddicb->pKTCallbacks->pfnDeallocateCb(
                       wddm->ddicb->hRTDevice, &destroy));
   } else {
      D3DKMT_DESTROYALLOCATION destroy = {
         .hDevice = wddm->d3dkmt.device,
         .hResource = res_kmt,
         .AllocationCount = res_kmt == 0 ? 1 : 0,
         .phAllocationList = res_kmt == 0 ? &alloc : NULL,
      };
      return wddm->d3dkmt.cb.destroy_allocation(&destroy);
   }
}

NTSTATUS
wddm_ioctl_create_monitored_fence(struct wddm_ioctl *wddm,
                                  uint64_t initial_value,
                                  bool shared,
                                  D3DKMT_HANDLE *sync_object,
                                  volatile uint64_t **value_map)
{
   D3DDDI_SYNCHRONIZATIONOBJECTINFO2 info = {
      .Type = D3DDDI_MONITORED_FENCE,
      .Flags = {
         .Shared = shared,
         .NtSecuritySharing = shared,
         .NoGPUAccess = 1,
      },
      .MonitoredFence = {
         .InitialFenceValue = initial_value,
      },
   };

   NTSTATUS status;
   if (wddm->ddicb) {
      D3DDDICB_CREATESYNCHRONIZATIONOBJECT2 create = {
         .Info = info,
      };
      status = hr_to_nt(
         wddm, wddm->ddicb->pKTCallbacks->pfnCreateSynchronizationObject2Cb(
                  wddm->ddicb->hRTDevice, &create));
      *sync_object = create.hSyncObject;
      info = create.Info;
   } else {
      D3DKMT_CREATESYNCHRONIZATIONOBJECT2 create = {
         .hDevice = wddm->d3dkmt.device,
         .Info = info,
      };
      status = wddm->d3dkmt.cb.create_synchronization_object2(&create);
      *sync_object = create.hSyncObject;
      info = create.Info;
   }

   if (NT_SUCCESS(status) && value_map)
      *value_map = info.MonitoredFence.FenceValueCPUVirtualAddress;

   return status;
}

NTSTATUS
wddm_ioctl_destroy_sync_object(struct wddm_ioctl *wddm,
                               D3DKMT_HANDLE sync_object)
{
   if (wddm->ddicb) {
      D3DDDICB_DESTROYSYNCHRONIZATIONOBJECT destroy = {
         .hSyncObject = sync_object,
      };
      return hr_to_nt(
         wddm, wddm->ddicb->pKTCallbacks->pfnDestroySynchronizationObjectCb(
                  wddm->ddicb->hRTDevice, &destroy));
   } else {
      D3DKMT_DESTROYSYNCHRONIZATIONOBJECT destroy = {
         .hSyncObject = sync_object,
      };
      return wddm->d3dkmt.cb.destroy_synchronization_object(&destroy);
   }
}

NTSTATUS
wddm_ioctl_signal_from_gpu(struct wddm_ioctl *wddm,
                           const union wddm_handle *ctx,
                           const D3DKMT_HANDLE *sync_objects,
                           const uint64_t *values,
                           uint32_t count)
{
   if (wddm->ddicb) {
      HANDLE context = ctx->h;
      D3DDDICB_SIGNALSYNCHRONIZATIONOBJECTFROMGPU2 signal = {
         .BroadcastContextCount = 1,
         .BroadcastContextArray = &context,
         .ObjectCount = count,
         .ObjectHandleArray = sync_objects,
         .MonitoredFenceValueArray = values,
      };
      return hr_to_nt(
         wddm,
         wddm->ddicb->pKTCallbacks->pfnSignalSynchronizationObjectFromGpu2Cb(
            wddm->ddicb->hRTDevice, &signal));
   } else {
      D3DKMT_HANDLE context = ctx->kmt;
      D3DKMT_SIGNALSYNCHRONIZATIONOBJECTFROMGPU2 signal = {
         .BroadcastContextCount = 1,
         .BroadcastContextArray = &context,
         .ObjectCount = count,
         .ObjectHandleArray = sync_objects,
         .MonitoredFenceValueArray = values,
      };
      return wddm->d3dkmt.cb.signal_synchronization_object_from_gpu2(&signal);
   }
}

NTSTATUS
wddm_ioctl_wait_from_gpu(struct wddm_ioctl *wddm,
                         const union wddm_handle *ctx,
                         const D3DKMT_HANDLE *sync_objects,
                         const uint64_t *values,
                         uint32_t count)
{
   if (wddm->ddicb) {
      D3DDDICB_WAITFORSYNCHRONIZATIONOBJECTFROMGPU wait = {
         .hContext = ctx->h,
         .ObjectCount = count,
         .ObjectHandleArray = sync_objects,
         .MonitoredFenceValueArray = values,
      };
      return hr_to_nt(
         wddm,
         wddm->ddicb->pKTCallbacks->pfnWaitForSynchronizationObjectFromGpuCb(
            wddm->ddicb->hRTDevice, &wait));
   } else {
      D3DKMT_WAITFORSYNCHRONIZATIONOBJECTFROMGPU wait = {
         .hContext = ctx->kmt,
         .ObjectCount = count,
         .ObjectHandleArray = sync_objects,
         .MonitoredFenceValueArray = values,
      };
      return wddm->d3dkmt.cb.wait_for_synchronization_object_from_gpu(&wait);
   }
}

NTSTATUS
wddm_ioctl_signal_from_cpu(struct wddm_ioctl *wddm,
                           D3DKMT_HANDLE sync_object,
                           uint64_t value)
{
   if (wddm->ddicb) {
      D3DDDICB_SIGNALSYNCHRONIZATIONOBJECTFROMCPU signal = {
         .ObjectCount = 1,
         .ObjectHandleArray = &sync_object,
         .FenceValueArray = &value,
      };
      return hr_to_nt(
         wddm,
         wddm->ddicb->pKTCallbacks->pfnSignalSynchronizationObjectFromCpuCb(
            wddm->ddicb->hRTDevice, &signal));
   } else {
      D3DKMT_SIGNALSYNCHRONIZATIONOBJECTFROMCPU signal = {
         .hDevice = wddm->d3dkmt.device,
         .ObjectCount = 1,
         .ObjectHandleArray = &sync_object,
         .FenceValueArray = &value,
      };
      return wddm->d3dkmt.cb.signal_synchronization_object_from_cpu(&signal);
   }
}

NTSTATUS
wddm_ioctl_wait_from_cpu(struct wddm_ioctl *wddm,
                         const D3DKMT_HANDLE *sync_objects,
                         const uint64_t *values,
                         uint32_t count,
                         bool wait_any,
                         HANDLE async_event)
{
   if (wddm->ddicb) {
      D3DDDICB_WAITFORSYNCHRONIZATIONOBJECTFROMCPU wait = {
         .ObjectCount = count,
         .ObjectHandleArray = sync_objects,
         .FenceValueArray = values,
         .hAsyncEvent = async_event,
         .Flags = {
            .WaitAny = wait_any,
         },
      };
      return hr_to_nt(
         wddm,
         wddm->ddicb->pKTCallbacks->pfnWaitForSynchronizationObjectFromCpuCb(
            wddm->ddicb->hRTDevice, &wait));
   } else {
      D3DKMT_WAITFORSYNCHRONIZATIONOBJECTFROMCPU wait = {
         .hDevice = wddm->d3dkmt.device,
         .ObjectCount = count,
         .ObjectHandleArray = sync_objects,
         .FenceValueArray = values,
         .hAsyncEvent = async_event,
         .Flags = {
            .WaitAny = wait_any,
         },
      };
      return wddm->d3dkmt.cb.wait_for_synchronization_object_from_cpu(&wait);
   }
}

bool
wddm_virtgpu_adapter_info(struct wddm_ioctl *wddm,
                          VIRTIO_WDDM_AdapterInfo *info)
{
   memset(info, 0, sizeof(*info));
   NTSTATUS status = wddm_ioctl_query_adapter_info(wddm, info, sizeof(*info));
   return NT_SUCCESS(status) && info->tag == VIRTIO_WDDM_ADAPTER_INFO_TAG;
}

NTSTATUS
wddm_virtgpu_get_caps(struct wddm_ioctl *wddm,
                      uint32_t capset_id,
                      uint32_t version,
                      void *capset,
                      size_t capset_size)
{
   const size_t caps_size = sizeof(VIRTIO_WDDM_Capset) + capset_size;
   VIRTIO_WDDM_Capset *caps = calloc(1, caps_size);
   if (!caps)
      return STATUS_NO_MEMORY;

   *caps = (VIRTIO_WDDM_Capset){
      .tag = VIRTIO_WDDM_ESCAPE_CAPSET_TAG,
      .capset_id = capset_id,
      .version = version,
   };

   NTSTATUS status = wddm_ioctl_escape(wddm, NULL, caps, caps_size);
   if (NT_SUCCESS(status))
      memcpy(capset, caps->capset, capset_size);

   free(caps);

   return status;
}

NTSTATUS
wddm_virtgpu_context_init(struct wddm_ioctl *wddm,
                          uint32_t capset_id,
                          uint32_t num_rings,
                          const char *debug_name)
{
   VIRTIO_WDDM_Escape ctx_init = {
      .ctx_init = {
         .tag = VIRTIO_WDDM_ESCAPE_CONTEXT_INIT_TAG,
         .capset_id = capset_id,
         .num_rings = num_rings,
      },
   };
   snprintf((char *)ctx_init.ctx_init.debug_name,
            sizeof(ctx_init.ctx_init.debug_name), "%s", debug_name);

   return wddm_ioctl_escape(wddm, NULL, &ctx_init, sizeof(ctx_init));
}

NTSTATUS
wddm_virtgpu_blob_map(struct wddm_ioctl *wddm, D3DKMT_HANDLE alloc, void **ptr)
{
   VIRTIO_WDDM_Escape blob_map = {
      .blob_map = {
         .tag = VIRTIO_WDDM_ESCAPE_BLOB_MAP_TAG,
         .handle = alloc,
         .flags = 0,
      },
   };
   NTSTATUS status = wddm_ioctl_escape(wddm, NULL, &blob_map, sizeof(blob_map));
   *ptr = NT_SUCCESS(status) ? blob_map.blob_map.ptr.ptr : NULL;
   return status;
}

NTSTATUS
wddm_virtgpu_blob_unmap(struct wddm_ioctl *wddm, D3DKMT_HANDLE alloc, void *ptr)
{
   VIRTIO_WDDM_Escape blob_map = {
      .blob_map = {
         .tag = VIRTIO_WDDM_ESCAPE_BLOB_MAP_TAG,
         .handle = alloc,
         .flags = VIRTIO_WDDM_BLOB_MAP_FLAGS_UNMAP,
         .ptr = {
            .ptr = ptr,
         },
      },
   };
   return wddm_ioctl_escape(wddm, NULL, &blob_map, sizeof(blob_map));
}

static void
wddm_virtgpu_command_header(VIRTIO_WDDM_CommandHeader *hdr,
                            bool use_ring_idx,
                            uint8_t ring_idx,
                            size_t cmd_size)
{
   hdr->id = VIRTIO_WDDM_COMMAND_ID_SUBMIT;
   hdr->flags = use_ring_idx ? VIRTIO_WDDM_COMMAND_FLAG_RING_IDX : 0;
   hdr->ring = use_ring_idx ? ring_idx : 0;
   hdr->size = (uint32_t)cmd_size;
}

NTSTATUS
wddm_virtgpu_exec(struct wddm_ioctl *wddm,
                  const union wddm_handle *ctx,
                  bool use_ring_idx,
                  uint8_t ring_idx,
                  const void *cmd,
                  size_t cmd_size,
                  uint64_t *virtio_fence)
{
   if (cmd_size > WDDM_VIRTGPU_MAX_COMMAND_SIZE)
      return STATUS_INVALID_PARAMETER;

   struct {
      VIRTIO_WDDM_ExecBuffer exec_buf;
      VIRTIO_WDDM_CommandHeader hdr;
      uint8_t command[WDDM_VIRTGPU_MAX_COMMAND_SIZE];
   } priv;

   memset(&priv.exec_buf, 0, sizeof(priv.exec_buf));
   priv.exec_buf.tag = VIRTIO_WDDM_ESCAPE_EXEC_BUF_TAG;
   wddm_virtgpu_command_header(&priv.hdr, use_ring_idx, ring_idx, cmd_size);
   if (cmd_size)
      memcpy(priv.command, cmd, cmd_size);

   NTSTATUS status =
      wddm_ioctl_escape(wddm, ctx, &priv,
                        sizeof(priv.exec_buf) + sizeof(priv.hdr) + cmd_size);
   if (NT_SUCCESS(status) && virtio_fence)
      *virtio_fence = priv.exec_buf.fence_id;

   return status;
}

NTSTATUS
wddm_virtgpu_submit(struct wddm_ioctl *wddm,
                    const union wddm_handle *ctx,
                    bool use_ring_idx,
                    uint8_t ring_idx,
                    const void *cmd,
                    size_t cmd_size,
                    const D3DKMT_HANDLE *written_primaries,
                    uint32_t num_primaries)
{
   if (cmd_size > WDDM_VIRTGPU_MAX_COMMAND_SIZE)
      return STATUS_INVALID_PARAMETER;

   struct {
      VIRTIO_WDDM_SubmitCommand submit;
      VIRTIO_WDDM_CommandHeader hdr;
      uint8_t command[WDDM_VIRTGPU_MAX_COMMAND_SIZE];
   } priv;

   priv.submit.tag = VIRTIO_WDDM_SUBMIT_COMMAND_VIRTUAL_TAG;
   wddm_virtgpu_command_header(&priv.hdr, use_ring_idx, ring_idx, cmd_size);
   memcpy(priv.command, cmd, cmd_size);

   return wddm_ioctl_submit_command(
      wddm, ctx, &priv,
      (unsigned)(sizeof(priv.submit) + sizeof(priv.hdr) + cmd_size),
      written_primaries, num_primaries);
}

NTSTATUS
wddm_virtgpu_submit_hw(struct wddm_ioctl *wddm,
                       struct wddm_ioctl_hw_queue *queue,
                       bool use_ring_idx,
                       uint8_t ring_idx,
                       const void *cmd,
                       size_t cmd_size,
                       uint64_t *id)
{
   if (cmd_size > WDDM_VIRTGPU_MAX_COMMAND_SIZE)
      return STATUS_INVALID_PARAMETER;

   struct {
      VIRTIO_WDDM_SubmitCommand submit;
      VIRTIO_WDDM_CommandHeader hdr;
      uint8_t command[WDDM_VIRTGPU_MAX_COMMAND_SIZE];
   } priv;

   priv.submit.tag = VIRTIO_WDDM_SUBMIT_COMMAND_VIRTUAL_TAG;
   wddm_virtgpu_command_header(&priv.hdr, use_ring_idx, ring_idx, cmd_size);
   if (cmd_size)
      memcpy(priv.command, cmd, cmd_size);

   return wddm_ioctl_submit_to_hw_queue(
      wddm, queue, &priv,
      (unsigned)(sizeof(priv.submit) + sizeof(priv.hdr) + cmd_size), NULL, 0,
      id);
}

NTSTATUS
wddm_virtgpu_submit_fence(struct wddm_ioctl *wddm,
                          const union wddm_handle *ctx,
                          uint64_t virtio_fence,
                          const D3DKMT_HANDLE *written_primaries,
                          uint32_t num_primaries)
{
   struct {
      VIRTIO_WDDM_SubmitCommand submit;
      VIRTIO_WDDM_CommandHeader hdr;
      uint64_t fence_id;
   } priv = {
      .submit = {
         .tag = VIRTIO_WDDM_SUBMIT_COMMAND_VIRTUAL_TAG,
      },
      .hdr = {
         .id = VIRTIO_WDDM_COMMAND_ID_FENCE,
         .size = sizeof(priv.fence_id),
      },
      .fence_id = virtio_fence,
   };

   return wddm_ioctl_submit_command(wddm, ctx, &priv, sizeof(priv),
                                    written_primaries, num_primaries);
}
