/*
 * Copyright 2026 Turing Software LLC
 * SPDX-License-Identifier: MIT
 *
 * Triton's kernel plumbing on the D3D runtime's device.  See tritonKm.h.
 */

#include "triton.h"
#include "triton_log.h"
#include "tritonSharedBridge.h"
#include "npt_shared_texture.h"

#include "virtio/virtio-gpu/virgl_hw.h"

static void
tritonKmLog(void *data, const char *msg)
{
    (void)data;
    TR_LOG("km: %s", msg);
}

void
tritonKmInit(TRITON_KM *km, HANDLE hRTAdapter, HANDLE hRTDevice,
             const D3DDDI_ADAPTERCALLBACKS *pAdapterCallbacks,
             const D3DDDI_DEVICECALLBACKS *pCallbacks)
{
    memset(km, 0, sizeof(*km));
    km->Ddicb.hRTAdapter        = hRTAdapter;
    km->Ddicb.hRTDevice         = hRTDevice;
    km->AdapterCallbacks        = *pAdapterCallbacks;
    km->Ddicb.pAdapterCallbacks = &km->AdapterCallbacks;
    km->Ddicb.pKTCallbacks      = pCallbacks;
    km->Wddm.log                = tritonKmLog;
    wddm_ioctl_open(&km->Wddm, &km->Ddicb, 0, 0);
}

void
tritonKmDestroy(TRITON_KM *km)
{
    /* The paging queue and what it made resident go with the runtime's
     * device. */
    wddm_ioctl_close(&km->Wddm);
}

void
tritonKmRequestResidency(TRITON_KM *km, D3DKMT_HANDLE hAllocation)
{
    if (!hAllocation)
        return;

    if (km->pLock)
        EnterCriticalSection(km->pLock);
    if (!km->PagingQueueTried) {
        km->PagingQueueTried = TRUE;
        NTSTATUS status = wddm_ioctl_create_paging_queue(&km->Wddm);
        if (!NT_SUCCESS(status))
            TR_LOG("km: creating the paging queue failed 0x%08lx",
                   (unsigned long)status);
    }
    const BOOL havePagingQueue = km->Wddm.paging.queue != 0;
    if (km->pLock)
        LeaveCriticalSection(km->pLock);
    if (!havePagingQueue)
        return;

    NTSTATUS status = wddm_ioctl_make_resident(&km->Wddm, hAllocation);
    if (!NT_SUCCESS(status))
        TR_LOG("km: MakeResident(alloc=0x%x) FAILED 0x%08lx -- a blt-model "
               "present referencing it will remove the device",
               hAllocation, (unsigned long)status);
}

BOOL
tritonKmFillSharedAlloc(TRITON_ALLOC_PRIVATE *ap, void *pResourceWrapper,
                        const TRITON_KM_SHARED_DESC *d, BOOL primary)
{
    memset(ap, 0, sizeof(*ap));

    struct triton_shared_texture_desc exp;
    memset(&exp, 0, sizeof(exp));
    if (!tritonSharedBridgeExportBlob(pResourceWrapper, &exp)) {
        TR_LOG("km: shared export failed %llux%u fmt=%d",
               (unsigned long long)d->Width, d->Height, (int)d->Format);
        return FALSE;
    }
    if (exp.plane_count < 1 || exp.plane_count > 4) {
        TR_LOG("km: shared export has %u planes", exp.plane_count);
        return FALSE;
    }

    /* The export refuses a size of 0. */
    const UINT64 size = (exp.allocation_size + 4095ull) & ~4095ull;

    /* Every shared blob carries a texture description for the host's virgl
     * context: without one the kernel driver has nothing to type the blob
     * with when it is the source of a blt present or a scanout.  A
     * single-sample 2D non-primary is typed with its exact copy format, so
     * the blt reads it in the layout it was rendered in; anything else (or a
     * primary) takes the scanout mapping. */
    const uint32_t copyFmt = (!primary && d->Is2D && d->SampleCount <= 1)
        ? npt_shared_texture_virgl_copy_format(d->Format) : 0;

    VIRTIO_WDDM_CreateAllocation *k = &ap->Kmd;
    k->base.blob.tag         = VIRTIO_WDDM_ALLOCATE_BLOB_TAG;
    k->base.blob.id          = exp.blob_id;
    k->base.blob.mem         = VIRTIO_WDDM_BLOB_MEM_HOST3D;
    k->base.blob.flags       = VIRTIO_WDDM_BLOB_FLAG_SHAREABLE;
    k->base.blob.size        = size;
    k->base.blob.info.width  = (uint32_t)d->Width;
    k->base.blob.info.height = d->Height;
    k->base.blob.info.format =
        copyFmt ? copyFmt : npt_shared_texture_virgl_format(d->Format);
    k->base.blob.info.bind   = VIRGL_BIND_RENDER_TARGET |
                               VIRGL_BIND_SAMPLER_VIEW |
                               VIRGL_BIND_SHARED |
                               (primary ? VIRGL_BIND_SCANOUT : 0);
    k->num_planes            = exp.plane_count;
    /* 0 is DRM_FORMAT_MOD_LINEAR, which the kernel driver's scanout and
     * the host's import (macOS: always linear) take it as. */
    k->modifier              = exp.modifier;
    for (UINT i = 0; i < exp.plane_count; i++) {
        k->planes[i].offset = exp.planes[i].offset;
        k->planes[i].stride = exp.planes[i].pitch;
        k->planes[i].size   = i == 0 ? size : 0;
    }

    ap->Magic          = TRITON_ALLOC_MAGIC;
    ap->Size           = sizeof(*ap);
    ap->Width          = (UINT32)d->Width;
    ap->Height         = d->Height;
    ap->MipLevels      = d->MipLevels ? d->MipLevels : 1;
    ap->ArraySize      = d->ArraySize ? d->ArraySize : 1;
    ap->Format         = (UINT32)d->Format;
    ap->SampleCount    = d->SampleCount ? d->SampleCount : 1;
    ap->Usage          = d->Usage;
    ap->BindFlags      = d->BindFlags;
    ap->CpuAccessFlags = d->CpuAccessFlags;
    ap->MiscFlags      = d->MiscFlags;
    ap->TextureLayout  = exp.texture_layout;
    ap->Primary        = primary ? 1u : 0u;
    ap->ExportSize     = exp.allocation_size;
    return TRUE;
}

HRESULT
tritonKmResourceInfo(TRITON_KM *km, D3DKMT_HANDLE hAllocation,
                     VIRTIO_WDDM_CreateAllocation *pInfo)
{
    VIRTIO_WDDM_Escape esc;
    memset(&esc, 0, sizeof(esc));
    esc.res_info.tag    = VIRTIO_WDDM_ESCAPE_RESOURCE_INFO_TAG;
    esc.res_info.handle = hAllocation;

    NTSTATUS status = wddm_ioctl_escape(&km->Wddm, NULL, &esc, sizeof(esc));
    if (!NT_SUCCESS(status))
        return E_FAIL;

    *pInfo = esc.res_info.info;
    return S_OK;
}
