// SPDX-License-Identifier: MIT
// Included by ../epi_gmu.cxx in declaration order.
static BOOLEAN GmuCopy(GMU_TEST* S, HANDLE Params, const UCHAR* Fw, ULONG Length)
{
    ULONG mismatch=0;
    for (ULONG off=0; off<Length;)
    {
        EPI_GMU_FBLK b; RtlCopyMemory(&b,Fw+off,sizeof(b));
        const UCHAR* data=Fw+off+sizeof(b);
        if (b.Size != 0)
        {
            volatile ULONG* dst=NULL;
            if (GmuRange(b.Addr,b.Size,EPI_GMU_ITCM_BASE,EPI_GMU_TCM_SIZE))
            { dst=static_cast<volatile ULONG*>(S->Maps[3])+(b.Addr-EPI_GMU_ITCM_BASE)/4; }
            else if (GmuRange(b.Addr,b.Size,EPI_GMU_DTCM_BASE,EPI_GMU_TCM_SIZE))
            { dst=static_cast<volatile ULONG*>(S->Maps[4])+(b.Addr-EPI_GMU_DTCM_BASE)/4; }
            if (dst != NULL)
            {
                for (ULONG i=0; i<b.Size/4; ++i)
                {
                    ULONG v; RtlCopyMemory(&v,data+i*4,4);
                    // Persist the exact target dword before each TCM write.
                    if (!NT_SUCCESS(GmuStep(Params,0x80000000UL|((b.Addr+i*4)&0x1FFFFFFFUL)))) { return FALSE; }
                    WRITE_REGISTER_ULONG(dst+i,v);
                    if (READ_REGISTER_ULONG(dst+i)!=v) { ++mismatch; }
                }
            }
            else
            {
                GMU_REGION* r=GmuFind(S,b.Addr,b.Size);
                RtlCopyMemory(static_cast<UCHAR*>(r->Va)+b.Addr-r->Iova,data,b.Size);
            }
        }
        off+=sizeof(b)+b.Size;
    }
    KeMemoryBarrier(); return mismatch==0;
}
