// SPDX-License-Identifier: MIT
// Portions Copyright (c) Microsoft Corporation. See ../LICENSE-ROS-MIT.txt and ../epi_wddm.cxx.
// Included by ../epi_wddm.cxx in declaration order.
// ---- start / stop ----

NTSTATUS EpiWddmStart(_In_ BASIC_DISPLAY_DRIVER* Bdd, _Outptr_ EPI_WDDM** ppW)
{
    *ppW = NULL;
    EPI_WDDM* W = static_cast<EPI_WDDM*>(ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(EPI_WDDM), EPI_WDDM_TAG));
    if (W == NULL) { return STATUS_NO_MEMORY; }
    W->Bdd = Bdd;
    W->Dxgk = Bdd->GetDxgkInterface();
    W->Pdo = Bdd->EpiPdo();
    W->Vsync = Bdd->EpiVsyncMut();
    W->T.Version = 19;
    W->T.Mode = g_EpiWddmMode;
    W->Profile = g_EpiWddmProfile;
    W->WddmVersion = EpiWddmVersionFor(W->Profile);
    W->T.Profile = W->Profile;
    W->T.WddmVersion = (ULONG)W->WddmVersion;
    W->T.PreQaiMask = (ULONG)g_EpiPreQaiMask;
    W->T.PreQaiLast = (ULONG)g_EpiPreQaiLast;
    W->T.DdiVersion = EpiWddmDdiVersionFor(W->Profile);
    const SIZE_T singleMdlBytes = sizeof(MDL) + sizeof(PFN_NUMBER);
    const SIZE_T batchMdlBytes = sizeof(MDL) + EPI_BATCH_PAGES * sizeof(PFN_NUMBER);
    for (ULONG i = 0; i < RTL_NUMBER_OF(W->MapMdl); ++i)
    {
        const SIZE_T bytes = (i < 2) ? batchMdlBytes : singleMdlBytes;
        W->MapMdl[i] = static_cast<PMDL>(ExAllocatePool2(POOL_FLAG_NON_PAGED, bytes, EPI_WDDM_TAG));
        if (W->MapMdl[i] == NULL)
        {
            for (ULONG j = 0; j < i; ++j) { ExFreePoolWithTag(W->MapMdl[j], EPI_WDDM_TAG); }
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
            ExFreePoolWithTag(W, EPI_WDDM_TAG);
            return STATUS_NO_MEMORY;
        }
    }

    PHYSICAL_ADDRESS low, high, skip;
    low.QuadPart = 0;
    high.QuadPart = -1;
    skip.QuadPart = 0;
    for (SIZE_T size = EPI_WDDM_VIDMEM_MAX; size >= EPI_WDDM_VIDMEM_MIN; size /= 2)
    {
        W->VidMem = static_cast<PUCHAR>(MmAllocateContiguousMemorySpecifyCache(size, low, high, skip, MmCached));
        if (W->VidMem != NULL) { W->VidMemSize = size; break; }
    }
    if (W->VidMem == NULL)
    {
        for (ULONG i = 0; i < EPI_PT_LEVELS; ++i) { ExFreePoolWithTag(W->PtCache[i].Mdl, EPI_WDDM_TAG); }
        for (ULONG i = 0; i < RTL_NUMBER_OF(W->MapMdl); ++i) { ExFreePoolWithTag(W->MapMdl[i], EPI_WDDM_TAG); }
        ExFreePoolWithTag(W, EPI_WDDM_TAG);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    RtlZeroMemory(W->VidMem, W->VidMemSize);
    W->VidMemPa = MmGetPhysicalAddress(W->VidMem);
    W->ZeroPagePa = (ULONGLONG)MmGetPhysicalAddress(W->ZeroPage).QuadPart;   // ExAllocatePool2 zeroed it
    EpiW2Cache(W->ZeroPage,PAGE_SIZE,FALSE);
    W->T.ZeroPagePaLow = (ULONG)W->ZeroPagePa;
    W->T.ZeroPagePaHigh = (ULONG)(W->ZeroPagePa >> 32);
    W->T.VidMemBytes = (ULONG)W->VidMemSize;
    W->T.VidMemPaLow = W->VidMemPa.LowPart;
    W->T.VidMemPaHigh = (ULONG)W->VidMemPa.HighPart;

    KeInitializeSpinLock(&W->QueueLock);
    InitializeListHead(&W->Queue);
    InitializeListHead(&W->Free);
    for (ULONG i = 0; i < EPI_WDDM_QUEUE_LENGTH; ++i) { InsertTailList(&W->Free, &W->Subs[i].Entry); }
    KeInitializeEvent(&W->WorkerIdle, NotificationEvent, TRUE);
    KeInitializeEvent(&W->WorkEvent, SynchronizationEvent, FALSE);
    KeInitializeEvent(&W->ScanLock, SynchronizationEvent, TRUE);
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
        MmFreeContiguousMemorySpecifyCache(W->VidMem, W->VidMemSize, MmCached);
        for (ULONG i = 0; i < EPI_PT_LEVELS; ++i) { ExFreePoolWithTag(W->PtCache[i].Mdl, EPI_WDDM_TAG); }
        for (ULONG i = 0; i < RTL_NUMBER_OF(W->MapMdl); ++i) { ExFreePoolWithTag(W->MapMdl[i], EPI_WDDM_TAG); }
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
    EpiW3ForgetAfterStop();   // the worker is gone
    EpiPtCacheFlush(W);
    EpiWddmWriteTrace(W);
    *ppW = NULL;
    MmFreeContiguousMemorySpecifyCache(W->VidMem, W->VidMemSize, MmCached);
    for (ULONG i = 0; i < EPI_PT_LEVELS; ++i) { ExFreePoolWithTag(W->PtCache[i].Mdl, EPI_WDDM_TAG); }
    for (ULONG i = 0; i < RTL_NUMBER_OF(W->MapMdl); ++i) { ExFreePoolWithTag(W->MapMdl[i], EPI_WDDM_TAG); }
    ExFreePoolWithTag(W, EPI_WDDM_TAG);
}
