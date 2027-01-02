// SPDX-License-Identifier: MIT
// Portions Copyright (c) Microsoft Corporation. See ../LICENSE-ROS-MIT.txt and ../epi_wddm.cxx.
// Included by ../epi_wddm.cxx in declaration order.
// ---- start / stop ----

NTSTATUS EpiWddmAllocVidMem(_Outptr_ PUCHAR* ppVidMem, _Out_ PHYSICAL_ADDRESS* pPa, _Out_ SIZE_T* pSize,
                            BOOLEAN PreferLow4G)
{
    *ppVidMem = NULL;
    pPa->QuadPart = 0;
    *pSize = 0;
    PHYSICAL_ADDRESS low, skip;
    low.QuadPart = 0;
    skip.QuadPart = 0;
    const LONGLONG limits[2] = { 0xFFFFFFFFLL, (1LL << 36) - 1 };
    const ULONG firstPass = PreferLow4G ? 0UL : 1UL;
    for (ULONG pass = firstPass; pass < 2UL; ++pass)
    {
        PHYSICAL_ADDRESS high;
        high.QuadPart = limits[pass];
        for (SIZE_T size = EPI_WDDM_VIDMEM_MAX; size >= EPI_WDDM_VIDMEM_MIN; size /= 2)
        {
            // W-5a: Normal Non-Cacheable (Write-Combined) VidMem matches user-mode Lock2 WC mappings
            // and Adreno SMMU non-coherent accesses with zero CPU D-cache aliasing.
            PUCHAR mem = static_cast<PUCHAR>(MmAllocateContiguousMemorySpecifyCache(size, low, high, skip, MmWriteCombined));
            if (mem != NULL)
            {
                RtlZeroMemory(mem, size);
                *ppVidMem = mem;
                *pPa = MmGetPhysicalAddress(mem);
                *pSize = size;
                return STATUS_SUCCESS;
            }
        }
    }
    return STATUS_INSUFFICIENT_RESOURCES;
}

VOID EpiWddmFreeVidMem(_Inout_ PUCHAR* ppVidMem, _Inout_ SIZE_T* pSize)
{
    if (*ppVidMem == NULL) { return; }
    // Never free VidMem while a GPU session may still reference its SMMU boot-root mapping (KeepCx quarantine).
    if (EpiGpuSessionQuiesced())
    {
        MmFreeContiguousMemorySpecifyCache(*ppVidMem, *pSize, MmWriteCombined);
    }
    *ppVidMem = NULL;
    *pSize = 0;
}

NTSTATUS EpiWddmStart(_In_ BASIC_DISPLAY_DRIVER* Bdd, _Outptr_ EPI_WDDM** ppW,
                      _In_opt_ PUCHAR PreVidMem, PHYSICAL_ADDRESS PreVidMemPa, SIZE_T PreVidMemSize,
                      _In_opt_ const EPI_HW_RESOURCES* Res, BOOLEAN W4bFlip)
{
    *ppW = NULL;
    EPI_WDDM* W = static_cast<EPI_WDDM*>(ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(EPI_WDDM), EPI_WDDM_TAG));
    if (W == NULL) { return STATUS_NO_MEMORY; }
    W->Bdd = Bdd;
    W->Dxgk = Bdd->GetDxgkInterface();
    W->Pdo = Bdd->EpiPdo();
    W->Vsync = Bdd->EpiVsyncMut();
    W->T.Version = 19;
    W->W4a.Version = 1;
    W->W4a.Bytes = sizeof(W->W4a);
    W->W5.Version = 3;
    W->W5.Bytes = sizeof(W->W5);
    W->T.Mode = g_EpiWddmMode;
    W->Profile = g_EpiWddmProfile;
    W->WddmVersion = EpiWddmVersionFor(W->Profile);
    W->T.Profile = W->Profile;
    W->T.WddmVersion = (ULONG)W->WddmVersion;
    W->T.PreQaiMask = (ULONG)g_EpiPreQaiMask;
    W->T.PreQaiLast = (ULONG)g_EpiPreQaiLast;
    W->T.DdiVersion = EpiWddmDdiVersionFor(W->Profile);
    for (SIZE_T pages = EPI_WDDM_APERTURE_MAX_PAGES; pages >= EPI_WDDM_APERTURE_MIN_PAGES; pages /= 2)
    {
        W->Aperture = static_cast<PFN_NUMBER*>(ExAllocatePool2(POOL_FLAG_NON_PAGED, pages * sizeof(PFN_NUMBER), EPI_WDDM_TAG));
        if (W->Aperture != NULL)
        {
            W->AperturePages = pages;
            W->ApertureSize = (ULONGLONG)pages * PAGE_SIZE;
            break;
        }
    }
    if (W->Aperture == NULL)
    {
        ExFreePoolWithTag(W, EPI_WDDM_TAG);
        return STATUS_NO_MEMORY;
    }
    const SIZE_T singleMdlBytes = sizeof(MDL) + sizeof(PFN_NUMBER);
    const SIZE_T batchMdlBytes = sizeof(MDL) + EPI_BATCH_PAGES * sizeof(PFN_NUMBER);
    for (ULONG i = 0; i < RTL_NUMBER_OF(W->MapMdl); ++i)
    {
        const SIZE_T bytes = (i < 2) ? batchMdlBytes : singleMdlBytes;
        W->MapMdl[i] = static_cast<PMDL>(ExAllocatePool2(POOL_FLAG_NON_PAGED, bytes, EPI_WDDM_TAG));
        if (W->MapMdl[i] == NULL)
        {
            for (ULONG j = 0; j < i; ++j) { ExFreePoolWithTag(W->MapMdl[j], EPI_WDDM_TAG); }
            ExFreePoolWithTag(W->Aperture, EPI_WDDM_TAG);
            ExFreePoolWithTag(W, EPI_WDDM_TAG);
            return STATUS_NO_MEMORY;
        }
    }
    for (ULONG i = 0; i < EPI_PT_LEVELS; ++i)
    {
        W->PtCache[i].Mdl = static_cast<PMDL>(ExAllocatePool2(POOL_FLAG_NON_PAGED, singleMdlBytes, EPI_WDDM_TAG));
        if (W->PtCache[i].Mdl == NULL)
        {
            for (ULONG j = 0; j < i; ++j) { ExFreePoolWithTag(W->PtCache[j].Mdl, EPI_WDDM_TAG); }
            for (ULONG j = 0; j < RTL_NUMBER_OF(W->MapMdl); ++j) { ExFreePoolWithTag(W->MapMdl[j], EPI_WDDM_TAG); }
            ExFreePoolWithTag(W->Aperture, EPI_WDDM_TAG);
            ExFreePoolWithTag(W, EPI_WDDM_TAG);
            return STATUS_NO_MEMORY;
        }
    }

    BOOLEAN ownsVidMem = FALSE;
    if (PreVidMem != NULL && PreVidMemSize != 0)
    {
        W->VidMem = PreVidMem;
        W->VidMemPa = PreVidMemPa;
        W->VidMemSize = PreVidMemSize;
    }
    else
    {
        if (!NT_SUCCESS(EpiWddmAllocVidMem(&W->VidMem, &W->VidMemPa, &W->VidMemSize, W4bFlip)))
        {
            for (ULONG i = 0; i < EPI_PT_LEVELS; ++i) { ExFreePoolWithTag(W->PtCache[i].Mdl, EPI_WDDM_TAG); }
            for (ULONG i = 0; i < RTL_NUMBER_OF(W->MapMdl); ++i) { ExFreePoolWithTag(W->MapMdl[i], EPI_WDDM_TAG); }
            ExFreePoolWithTag(W->Aperture, EPI_WDDM_TAG);
            ExFreePoolWithTag(W, EPI_WDDM_TAG);
            return STATUS_INSUFFICIENT_RESOURCES;
        }
        ownsVidMem = TRUE;
    }
    EpiW4bOpen(W, Res, W4bFlip);
    W->ZeroPagePa = (ULONGLONG)MmGetPhysicalAddress(W->ZeroPage).QuadPart;   // ExAllocatePool2 zeroed it
    EpiW2Cache(W->ZeroPage,PAGE_SIZE,FALSE);
    W->PrrActive = FALSE;
    {
        EPI_PRR_STATUS prr = {};
        if (EpiSmmuQueryLastPrr(&prr) && prr.Supported != 0u && prr.TzLocked == 0u && prr.PrrPa != 0ULL)
        {
            W->ZeroPagePa = prr.PrrPa;
            W->PrrActive = TRUE;
        }
    }
    W->T.ZeroPagePaLow = (ULONG)W->ZeroPagePa;
    W->T.ZeroPagePaHigh = (ULONG)(W->ZeroPagePa >> 32);
    W->T.VidMemBytes = (ULONG)W->VidMemSize;
    W->T.VidMemPaLow = W->VidMemPa.LowPart;
    W->T.VidMemPaHigh = (ULONG)W->VidMemPa.HighPart;

    {
        const EPI_SOC_PROFILE* soc = EpiActiveSocProfile(&g_EpiActiveProfiles);
        if (soc->TsensSrotBase != 0ULL && soc->TsensTmBase != 0ULL)
        {
            PHYSICAL_ADDRESS srotPa, tmPa;
            srotPa.QuadPart = (LONGLONG)soc->TsensSrotBase;
            tmPa.QuadPart = (LONGLONG)soc->TsensTmBase;
            W->TsensSrot = static_cast<PUCHAR>(MmMapIoSpaceEx(srotPa, PAGE_SIZE, PAGE_READONLY | PAGE_NOCACHE));
            W->TsensTm = static_cast<PUCHAR>(MmMapIoSpaceEx(tmPa, PAGE_SIZE, PAGE_READONLY | PAGE_NOCACHE));
            if (W->TsensSrot == NULL || W->TsensTm == NULL)
            {
                if (W->TsensSrot != NULL) { MmUnmapIoSpace(W->TsensSrot, PAGE_SIZE); W->TsensSrot = NULL; }
                if (W->TsensTm != NULL) { MmUnmapIoSpace(W->TsensTm, PAGE_SIZE); W->TsensTm = NULL; }
            }
        }
    }

    KeInitializeSpinLock(&W->QueueLock);
    InitializeListHead(&W->Queue);
    InitializeListHead(&W->Free);
    for (ULONG i = 0; i < EPI_WDDM_QUEUE_LENGTH; ++i) { InsertTailList(&W->Free, &W->Subs[i].Entry); }
    KeInitializeEvent(&W->WorkerIdle, NotificationEvent, TRUE);
    KeInitializeEvent(&W->WorkEvent, SynchronizationEvent, FALSE);
    KeInitializeEvent(&W->ScanLock, SynchronizationEvent, TRUE);
    KeInitializeEvent(&W->PofxWorkIdle, NotificationEvent, TRUE);
    KeInitializeEvent(&W->PofxF0Event, NotificationEvent, TRUE);
    W->PofxPendingFState = -1L;
    W->PofxWorkQueued = 0L;
    W->PofxWorkItem = (W->Pdo != NULL) ? IoAllocateWorkItem(W->Pdo) : NULL;
    KeInitializeDpc(&W->FlipDpc, EpiWddmFlipDpc, W);

    OBJECT_ATTRIBUTES oa;
    InitializeObjectAttributes(&oa, NULL, OBJ_KERNEL_HANDLE, NULL, NULL);
    HANDLE hThread = NULL;
    NTSTATUS st = PsCreateSystemThread(&hThread, THREAD_ALL_ACCESS, &oa, NULL, NULL, EpiWddmWorker, W);
    if (NT_SUCCESS(st))
    {
        st = ObReferenceObjectByHandle(hThread, THREAD_ALL_ACCESS, *PsThreadType, KernelMode,
                                       reinterpret_cast<PVOID*>(&W->Thread), NULL);
        if (!NT_SUCCESS(st))
        {
            // The thread runs but cannot be waited for: stop it before freeing anything.
            InterlockedExchange(&W->Exit, 1);
            KeSetEvent(&W->WorkEvent, 0, FALSE);
            ZwWaitForSingleObject(hThread, FALSE, NULL);
        }
        ZwClose(hThread);
    }
    if (NT_SUCCESS(st))
    {   // Optional: without it the worker writes the trace as before.
        HANDLE hWatch = NULL;
        if (NT_SUCCESS(PsCreateSystemThread(&hWatch, THREAD_ALL_ACCESS, &oa, NULL, NULL, EpiWddmWatch, W)))
        {
            PKTHREAD t = NULL;
            if (NT_SUCCESS(ObReferenceObjectByHandle(hWatch, THREAD_ALL_ACCESS, *PsThreadType, KernelMode,
                                                     reinterpret_cast<PVOID*>(&t), NULL)))
            {
                W->WatchThread = t;
            }
            else
            {   // Stop could not wait for it: end it now.
                InterlockedExchange(&W->WatchExit, 1);
                ZwWaitForSingleObject(hWatch, FALSE, NULL);
            }
            ZwClose(hWatch);
        }
    }
    if (!NT_SUCCESS(st))
    {
        if (W->TsensSrot != NULL) { MmUnmapIoSpace(W->TsensSrot, PAGE_SIZE); W->TsensSrot = NULL; }
        if (W->TsensTm != NULL) { MmUnmapIoSpace(W->TsensTm, PAGE_SIZE); W->TsensTm = NULL; }
        if (W->PofxWorkItem != NULL) { IoFreeWorkItem(W->PofxWorkItem); W->PofxWorkItem = NULL; }
        EpiW4bClose(W);
        if (ownsVidMem && W->VidMem != NULL && W->W4b.SafeToFreeVidMem)
        {
            MmFreeContiguousMemorySpecifyCache(W->VidMem, W->VidMemSize, MmWriteCombined);
            W->VidMem = NULL;
            W->VidMemSize = 0;
        }
        for (ULONG i = 0; i < EPI_PT_LEVELS; ++i) { ExFreePoolWithTag(W->PtCache[i].Mdl, EPI_WDDM_TAG); }
        for (ULONG i = 0; i < RTL_NUMBER_OF(W->MapMdl); ++i) { ExFreePoolWithTag(W->MapMdl[i], EPI_WDDM_TAG); }
        ExFreePoolWithTag(W->Aperture, EPI_WDDM_TAG);
        ExFreePoolWithTag(W, EPI_WDDM_TAG);
        return st;
    }
    *ppW = W;
    InterlockedIncrement(&W->Changes);
    return STATUS_SUCCESS;
}

VOID EpiWddmStop(_Inout_ EPI_WDDM** ppW)
{
    EPI_WDDM* W = *ppW;
    if (W == NULL) { return; }
    InterlockedExchange(&W->Exit, 1);
    KeSetEvent(&W->WorkEvent, 0, FALSE);
    KeWaitForSingleObject(W->Thread, Executive, KernelMode, FALSE, NULL);
    ObDereferenceObject(W->Thread);
    W->Thread = NULL;
    if (W->WatchThread != NULL)
    {
        KeWaitForSingleObject(W->WatchThread, Executive, KernelMode, FALSE, NULL);
        ObDereferenceObject(W->WatchThread);
        W->WatchThread = NULL;
    }
    KeRemoveQueueDpc(&W->FlipDpc);
    KeFlushQueuedDpcs();
    if (W->PofxWorkItem != NULL)
    {
        KeWaitForSingleObject(&W->PofxWorkIdle, Executive, KernelMode, FALSE, NULL);
        IoFreeWorkItem(W->PofxWorkItem);
        W->PofxWorkItem = NULL;
    }
    EpiW4bClose(W);
    if (W->TsensSrot != NULL) { MmUnmapIoSpace(W->TsensSrot, PAGE_SIZE); W->TsensSrot = NULL; }
    if (W->TsensTm != NULL) { MmUnmapIoSpace(W->TsensTm, PAGE_SIZE); W->TsensTm = NULL; }
    EpiW3ForgetAfterStop();   // the worker is gone
    EpiPtCacheFlush(W);
    EpiWddmWriteTrace(W);
    *ppW = NULL;
    if (W->W4b.SafeToFreeVidMem && !EpiGpuQuarantined()) { EpiWddmFreeVidMem(&W->VidMem, &W->VidMemSize); }
    for (ULONG i = 0; i < EPI_PT_LEVELS; ++i) { ExFreePoolWithTag(W->PtCache[i].Mdl, EPI_WDDM_TAG); }
    for (ULONG i = 0; i < RTL_NUMBER_OF(W->MapMdl); ++i) { ExFreePoolWithTag(W->MapMdl[i], EPI_WDDM_TAG); }
    if (W->Aperture != NULL) { ExFreePoolWithTag(W->Aperture, EPI_WDDM_TAG); W->Aperture = NULL; }
    ExFreePoolWithTag(W, EPI_WDDM_TAG);
}
