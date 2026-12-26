// SPDX-License-Identifier: MIT
// Included by ../epi_gmu.cxx in declaration order.
// ---- P-2: dirty rects of a DXGK present are copied by the CPU into heap staging; the GPU draws them 1:1 onto the screen ----
// FB region: IOVA 0x72000000, 0x9E4000 B, PA 0xE1000000, External. Pass A = even screen rows (base = FB start, pitch 8640),
// pass B = odd rows (base = FB + 4288, x + 8). Chunk (one heap Alloc, max 96 KB, align 256):
//   0x000 TEX_CONST A, 0x040 TEX_CONST B, 0x080 VB (A then B), 0x200 IB (114 dw), 0x400 staging A, then staging B.
// The fence/slot sequence number is shared with the heartbeat: fence 0xA6000000|seq in SESS[0] (heap 0x400).
#define GMU_P2_FB_IOVA  0x72000000UL
#define GMU_P2_FB_SIZE  0x9E4000UL
#define GMU_P2_CHUNK_MAX 0x18000UL
struct GMU_P2_TRACE {
    ULONG Checks,State,FbIova,FbSize,FbPaLow,FbMapped,Prepared;
    ULONG SelfBad[2],SelfFirst[2],SelfValue[2],SelfExpected[2],SelfChunks;
    ULONG Requests,Chunks,MaxChunksInFlight,MaxChunkBytes,Seq,FailRequests,FailReason,FailStatus,AllocRetries,SelfStatus;
    ULONG GpuPresents,GpuFail,VerifyBad,GpuPresentDisabled;
    ULONG PresentStats[64]; // EPI_P2_STATS::Raw: the present side's EPI_PRESENT_STATS, in its field order
    ULONG PresentStatsCount;
};
static_assert(sizeof(GMU_P2_TRACE)==4*(7+2+2+2+2+1+10+4+64+1),"P-2 diagnostic ABI");
struct GMU_P2_CHUNK { ULONG Off,Size,Seq,X0,W,P,Na,Nb,Va0,Vb0,Y0,DstBase; };
static VOID GmuP2TraceInit(GMU_P2_TRACE* t)
{
    RtlFillMemory(t,sizeof(*t),0xFF);
    t->Checks=0; t->State=0; t->Prepared=0; t->Requests=t->Chunks=t->MaxChunksInFlight=t->MaxChunkBytes=0;
    t->FailRequests=0; t->FailReason=0; t->AllocRetries=0; t->Seq=0; t->SelfChunks=0;
    t->GpuPresents=t->GpuFail=t->VerifyBad=t->GpuPresentDisabled=0; t->PresentStatsCount=0; t->SelfStatus=0xFFFFFFFF;
    RtlZeroMemory(t->PresentStats,sizeof(t->PresentStats));
}
static BOOLEAN GmuP2Plan(GMU_TEST* S)
{
    if (S->Count==EPI_GMU_MAX_REGIONS) { return FALSE; }
    for (ULONG i=0;i<S->Count;++i)
    {
        const GMU_REGION* r=&S->Regions[i];
        if (static_cast<ULONGLONG>(GMU_P2_FB_IOVA)<static_cast<ULONGLONG>(r->Iova)+r->Size && r->Iova<static_cast<ULONGLONG>(GMU_P2_FB_IOVA)+GMU_P2_FB_SIZE) { return FALSE; }
    }
    GMU_REGION* r=&S->Regions[S->Count++];
    r->Iova=GMU_P2_FB_IOVA; r->Size=GMU_P2_FB_SIZE; r->Flags=EPI_SMMU_READ|EPI_SMMU_WRITE;
    r->Va=NULL; r->Pa.QuadPart=0xE1000000; r->Mapped=FALSE; r->External=TRUE;
    return TRUE;
}
// Small non-negative integers as IEEE-754 single bits (no floating point in the kernel).
static ULONG GmuP2F(ULONG V)
{
    if (V==0) { return 0; }
    ULONG msb=31; while (!(V&(1UL<<msb))) { --msb; }
    return ((127+msb)<<23)|((V<<(23-msb))&0x7FFFFF); // V < 2^24
}
static ULONG GmuP2Up(ULONG N,ULONG A) { return (N+A-1)/A*A; }
static ULONG GmuP2Xy(ULONG X,ULONG Y) { return X|(Y<<16); }
static VOID GmuP2Layout(GMU_P2_CHUNK* C,ULONG X0,ULONG X1,ULONG Cy0,ULONG Cy1,ULONG DstBase = GMU_P2_FB_IOVA)
{
    C->X0=X0; C->W=X1-X0; C->P=GmuP2Up(4*C->W,64); C->Y0=Cy0; C->DstBase=DstBase;
    C->Na=(Cy1+1)/2-(Cy0+1)/2; C->Nb=Cy1/2-Cy0/2;
    C->Va0=C->Na ? (Cy0+(Cy0&1))/2 : 0;                 // first even row / 2
    C->Vb0=C->Nb ? ((Cy0&1 ? Cy0 : Cy0+1)-1)/2 : 0;     // (first odd row - 1) / 2
    C->Size=0x400+(C->Na+C->Nb)*C->P;
}
static ULONG GmuP2Vertex(const GMU_P2_CHUNK* C,ULONG Index) // Index 0..95: pass (0/1) * 48 + vertex * 8 + component
{
    const BOOLEAN second=Index>=48; const ULONG k=(Index%48)/8,comp=Index%8;
    const ULONG rows=second ? C->Nb : C->Na;
    if (comp==3 || comp==7) { return 0x3F800000; }
    if (rows==0) { return 0; }
    const ULONG v0=second ? C->Vb0 : C->Va0,x0=C->X0+(second ? 8 : 0);
    static const ULONG corner[6]={0,1,2,0,2,3};
    const ULONG c=corner[k];
    const ULONG right=(c==1 || c==2),bottom=(c==2 || c==3);
    switch (comp)
    {
    case 0: return GmuP2F(x0+(right ? C->W : 0));
    case 1: return GmuP2F(v0+(bottom ? rows : 0));
    case 2: case 6: return 0;
    case 4: return GmuP2F(right ? C->W : 0);
    default: return GmuP2F(bottom ? rows : 0); // 5
    }
}
static ULONG GmuP2TexWord(const GMU_P2_CHUNK* C,BOOLEAN B,ULONG Word)
{
    const ULONG rows=B ? C->Nb : C->Na;
    const ULONG base=0x70100000UL+C->Off+(rows==0 ? 0 : 0x400+(B ? C->Na*C->P : 0));
    if (Word==0) { return 0x0C006880; }
    if (Word==1) { return C->W|((rows ? rows : 1)<<15); }
    if (Word==2) { return (C->P<<7)|(1UL<<29); }
    if (Word==4) { return base; }
    return 0;
}
static ULONG GmuP2IbWord(ULONG Word,const GMU_P2_CHUNK* C)
{
    const ULONG base=0x70100000UL+C->Off;
    if (Word<49)
    {
        switch (Word)
        {
        case 12: case 20: return 0x70100080;
        case 23: case 26: return 0x70100100;
        case 30: case 33: return 0x70100040;
        case 37: case 40: return base;
        default: return GmuQ1Ib[Word];
        }
    }
    if (Word>=78 && Word<85)
    {
        const ULONG r=Word-78; // texture B load (IB11 dw 35..41)
        return (r==2 || r==5) ? base+0x40 : GmuQ1Ib[35+r];
    }
    const BOOLEAN second=Word>=85;
    const ULONG g=Word-(second ? 85 : 49),src=second ? 78+g : 49+g;
    const ULONG rows=second ? C->Nb : C->Na;
    ULONG tl,br;
    if (rows==0) { tl=br=second ? GmuP2Xy(8,0) : 0; }
    else if (!second) { tl=GmuP2Xy(C->X0,C->Va0); br=GmuP2Xy(C->X0+C->W-1,C->Va0+rows-1); }
    else { tl=GmuP2Xy(C->X0+8,C->Vb0); br=GmuP2Xy(C->X0+C->W+7,C->Vb0+rows-1); }
    switch (g)
    {
    case 1: case 4: case 7: return tl;
    case 2: case 5: case 8: return br;
    case 10: return base+0x80+(second ? 192 : 0);
    case 12: return 0xC0;
    case 17: return second ? C->DstBase+4320-32 : C->DstBase;
    case 22: return 6;
    case 25: return 0x70100404UL+(second ? 4 : 0);
    default: return GmuQ1Ib[src];
    }
}
struct GMU_P2_CTX {
    GMU_TEST* S; volatile ULONG* Cc; const GMU_GX_TRACE* T; GMU_P1_TRACE* G; GMU_P2_TRACE* Q; GMU_H1_WORK* W;
    volatile ULONG *Cp,*Gpu,*Shadow,*Hw,*Words;
};
// Wait until the fence of Seq (and, if Target != ~0, an idle ring at Target) is seen. 100 ms bound (Reason 16).
static NTSTATUS GmuP2WaitSeq(GMU_P2_CTX* X,ULONG Seq,ULONG Target)
{
    const ULONGLONG begin=KeQueryInterruptTime(); GMU_G2_TRACE* C=&X->G->Cp;
    for (;;)
    {
        NTSTATUS st=GmuP1Live(X->S,X->Cc,X->T,X->G,X->Cp,X->Gpu,X->Shadow); if (!NT_SUCCESS(st)) { return st; }
        st=GmuP1Observe(X->G,X->W,X->Hw+0x400/4); if (!NT_SUCCESS(st)) { return st; }
        if (X->W->Completed!=0xFFFFFFFF && X->W->Completed>=Seq &&
            (Target==0xFFFFFFFF || (C->Rptr==Target && C->WptrAfter==Target && C->ShadowAfter==Target))) { return STATUS_SUCCESS; }
        if (KeQueryInterruptTime()-begin>=1000000) { C->Reason=16; return STATUS_IO_TIMEOUT; }
        KeStallExecutionProcessor(20);
    }
}
// Fills the chunk from the source and submits it. *Seq is the fence sequence used; the allocation is retired with it.
static NTSTATUS GmuP2Submit(GMU_P2_CTX* X,const UCHAR* Src,LONG SrcPitch,const GMU_P2_CHUNK* In,ULONG* SeqOut,ULONG* TargetOut)
{
    GMU_G2_TRACE* C=&X->G->Cp; GMU_H1_WORK* W=X->W; volatile ULONG* hw=X->Hw;
    GMU_P2_CHUNK c=*In;
    NTSTATUS st=GmuP1Live(X->S,X->Cc,X->T,X->G,X->Cp,X->Gpu,X->Shadow); if (!NT_SUCCESS(st)) { return st; }
    st=GmuP1Observe(X->G,W,hw+0x400/4); if (!NT_SUCCESS(st)) { return st; }
    c.Off=EpiGpuHeapAlloc(&W->Heap,c.Size,256);
    if (c.Off==0xFFFFFFFF)
    {
        // Fragmentation: wait for everything in flight, reclaim, and try once more.
        ++X->Q->AllocRetries;
        if (W->Submitted!=0)
        {
            st=GmuP2WaitSeq(X,W->Submitted-1,0xFFFFFFFF); if (!NT_SUCCESS(st)) { return st; }
        }
        c.Off=EpiGpuHeapAlloc(&W->Heap,c.Size,256);
        if (c.Off==0xFFFFFFFF) { C->Reason=19; return STATUS_INSUFFICIENT_RESOURCES; }
    }
    c.Seq=W->Submitted;
    if (c.Size>X->Q->MaxChunkBytes) { X->Q->MaxChunkBytes=c.Size; }
    volatile ULONG* ch=hw+c.Off/4;
    // Staging: even rows (pass A) then odd rows (pass B), straight from the locked source.
    UCHAR* stagingA=reinterpret_cast<UCHAR*>(const_cast<ULONG*>(hw))+c.Off+0x400;
    UCHAR* stagingB=stagingA+static_cast<SIZE_T>(c.Na)*c.P;
    const ULONG y1=c.Y0+((c.Na+c.Nb));
    for (ULONG y=c.Y0;y<y1;++y)
    {
        const BOOLEAN odd=(y&1)!=0;
        const ULONG first=odd ? (c.Y0&1 ? c.Y0 : c.Y0+1) : c.Y0+(c.Y0&1);
        UCHAR* row=(odd ? stagingB : stagingA)+static_cast<SIZE_T>((y-first)/2)*c.P;
        RtlCopyMemory(row,Src+static_cast<LONG_PTR>(y)*SrcPitch+static_cast<LONG_PTR>(c.X0)*4,static_cast<SIZE_T>(c.W)*4);
    }
    for (ULONG i=0;i<16;++i) { ch[i]=GmuP2TexWord(&c,FALSE,i); ch[16+i]=GmuP2TexWord(&c,TRUE,i); }
    for (ULONG i=0;i<96;++i) { ch[0x80/4+i]=GmuP2Vertex(&c,i); }
    for (ULONG i=0;i<114;++i) { ch[0x200/4+i]=GmuP2IbWord(i,&c); }
    KeMemoryBarrier();
    for (ULONG i=0;i<16;++i) if (ch[i]!=GmuP2TexWord(&c,FALSE,i) || ch[16+i]!=GmuP2TexWord(&c,TRUE,i)) { C->Reason=13; return STATUS_IO_DEVICE_ERROR; }
    for (ULONG i=0;i<96;++i) if (ch[0x80/4+i]!=GmuP2Vertex(&c,i)) { C->Reason=13; return STATUS_IO_DEVICE_ERROR; }
    for (ULONG i=0;i<114;++i) if (ch[0x200/4+i]!=GmuP2IbWord(i,&c)) { C->Reason=13; return STATUS_IO_DEVICE_ERROR; }
    const ULONG pos=1363+9*c.Seq+W->W2Extra,target=(pos+9)%4096;
    const ULONG packet[9]={0x70BF8003,0x70100000UL+c.Off+0x200,0,0x72,0x70460004,4,0x70100400,0,0xA6000000UL|(c.Seq&0xFFFFFF)};
    for (ULONG i=0;i<9;++i) { X->Words[(pos+i)%4096]=packet[i]; }
    KeMemoryBarrier();
    for (ULONG i=0;i<9;++i) { if (X->Words[(pos+i)%4096]!=packet[i]) { C->Reason=13; return STATUS_IO_DEVICE_ERROR; } }
    const ULONGLONG begin=KeQueryInterruptTime();
    W->Submitted=c.Seq+1; C->Attempted=1;
    WRITE_REGISTER_ULONG(X->Cp+7,target); KeMemoryBarrier(); ++C->WptrWrites;
    if (!EpiGpuHeapRetire(&W->Heap,c.Off,c.Size,c.Seq)) { C->Reason=19; return STATUS_IO_DEVICE_ERROR; }
    st=GmuP1Ahb(X->S,X->Cc,X->T,X->G,X->Cp,X->Gpu,X->Shadow,target,begin); if (!NT_SUCCESS(st)) { return st; }
    ++X->Q->Chunks; X->Q->Seq=c.Seq; *SeqOut=c.Seq; *TargetOut=target;
    return STATUS_SUCCESS;
}
// One request (a present, or the self-test): every rect, in chunks, at most two chunks in flight.
// Handle != NULL: EpiP2SourceReleased is called once the last staging row is written.
static NTSTATUS GmuPresentDirtyRects(GMU_P2_CTX* X,PVOID Handle,const UCHAR* Src,LONG SrcPitch,ULONG NumRects,const EPI_P2_RECT* Rects,
                             ULONG* ChunksOut,ULONG* MaxInFlightOut,ULONG DstBase = GMU_P2_FB_IOVA)
{
    NTSTATUS st=STATUS_SUCCESS; ULONG chunks=0,maxInFlight=0;
    ULONG prevSeq=0xFFFFFFFF,lastSeq=0xFFFFFFFF,lastTarget=0xFFFFFFFF;
    for (ULONG i=0;i<NumRects && NT_SUCCESS(st);++i)
    {
        const EPI_P2_RECT& r=Rects[i];
        if (r.Left<0 || r.Top<0 || r.Right>1080 || r.Bottom>2400 || r.Left>=r.Right || r.Top>=r.Bottom)
        { X->G->Cp.Reason=13; st=STATUS_INVALID_PARAMETER; break; }
        const ULONG w=static_cast<ULONG>(r.Right-r.Left),p=GmuP2Up(4*w,64);
        const ULONG rowsPer=((GMU_P2_CHUNK_MAX-0x400)/p)&~1UL;
        for (ULONG cy0=static_cast<ULONG>(r.Top);cy0<static_cast<ULONG>(r.Bottom) && NT_SUCCESS(st);)
        {
            const ULONG cy1=(static_cast<ULONG>(r.Bottom)-cy0>rowsPer) ? cy0+rowsPer : static_cast<ULONG>(r.Bottom);
            GMU_P2_CHUNK c; GmuP2Layout(&c,static_cast<ULONG>(r.Left),static_cast<ULONG>(r.Right),cy0,cy1,DstBase);
            ULONG seq=0,target=0;
            st=GmuP2Submit(X,Src,SrcPitch,&c,&seq,&target);
            if (!NT_SUCCESS(st)) { break; }
            ++chunks;
            // seq's chunk is in flight alongside the previous one at most (prev is waited for right below).
            const ULONG inFlight=(prevSeq!=0xFFFFFFFF && (X->W->Completed==0xFFFFFFFF || X->W->Completed<prevSeq)) ? 2 : 1;
            if (inFlight>maxInFlight) { maxInFlight=inFlight; }
            if (prevSeq!=0xFFFFFFFF) { st=GmuP2WaitSeq(X,prevSeq,0xFFFFFFFF); if (!NT_SUCCESS(st)) { break; } }
            prevSeq=seq; lastSeq=seq; lastTarget=target; cy0=cy1;
        }
    }
    if (NT_SUCCESS(st) && Handle!=NULL) { EpiP2SourceReleased(Handle); } // the last CPU read of the source is behind us
    if (NT_SUCCESS(st) && lastSeq!=0xFFFFFFFF) { st=GmuP2WaitSeq(X,lastSeq,lastTarget); }
    *ChunksOut=chunks; *MaxInFlightOut=maxInFlight;
    if (maxInFlight>X->Q->MaxChunksInFlight) { X->Q->MaxChunksInFlight=maxInFlight; }
    return st;
}
static ULONG GmuP2Pattern(ULONG X,ULONG Y) { return 0xFF000000UL|((Y&0xFF)<<16)|((X&0xFF)<<8)|(((X+Y)&1) ? 0xC0UL : 0x40UL); }
// Self-test on the D-1 box (412..667 x 1072..1327): pattern by GPU, then the saved screen values back by GPU.
// Both must match exactly. The saved values are written back by the CPU if either step fails.
static NTSTATUS GmuP2SelfTest(GMU_P2_CTX* X,HANDLE Params)
{
    GMU_P2_TRACE* Q=X->Q; GMU_G2_TRACE* C=&X->G->Cp;
    const BOOLEAN offscreen=X->S->OffscreenDiag;
    const ULONG x0=412,y0=offscreen ? 0UL : 1072UL,n=256,pitch=n*4;
    const ULONG dstBase=offscreen ? 0x71000000UL : GMU_P2_FB_IOVA;
    ULONG* saved=static_cast<ULONG*>(ExAllocatePool2(POOL_FLAG_NON_PAGED,n*n*4,EPI_GMU_TAG));
    ULONG* pattern=static_cast<ULONG*>(ExAllocatePool2(POOL_FLAG_NON_PAGED,n*n*4,EPI_GMU_TAG));
    PVOID band=NULL; NTSTATUS st=STATUS_SUCCESS;
    if (saved==NULL || pattern==NULL) { st=STATUS_INSUFFICIENT_RESOURCES; C->Reason=19; }
    else
    {
        band=GmuD1BandMap(X->S);
        if (band==NULL) { st=STATUS_INSUFFICIENT_RESOURCES; C->Reason=GX_REG_MAP_FAILED; }
    }
    volatile ULONG* b=static_cast<volatile ULONG*>(band);
    const auto off=[offscreen](ULONG x,ULONG y)->ULONG { return offscreen ? ((y*4320+x*4)/4) : ((y*4320+x*4-0x462000)/4); };
    if (NT_SUCCESS(st))
    {
        st=GmuStep(Params,0x2300);
        if (offscreen)
        {
            RtlZeroMemory(band,0x120000);
            for (ULONG y=0;y<n && NT_SUCCESS(st);++y) for (ULONG x=0;x<n;++x)
            {
                const ULONG seed=0xFF000000UL|(((x^y)&0xFF)<<8)|((x+y)&0xFF);
                saved[y*n+x]=seed;
                b[off(x0+x,y0+y)]=seed;
                pattern[y*n+x]=GmuP2Pattern(x0+x,1072+y);
            }
            KeMemoryBarrier();
        }
        else
        {
            for (ULONG y=0;y<n && NT_SUCCESS(st);++y) for (ULONG x=0;x<n;++x)
            { saved[y*n+x]=READ_REGISTER_ULONG(b+off(x0+x,y0+y)); pattern[y*n+x]=GmuP2Pattern(x0+x,y0+y); }
        }
    }
    BOOLEAN wrote=FALSE;
    if (NT_SUCCESS(st))
    {
        Q->Prepared=1; Q->Checks|=1;
        const EPI_P2_RECT rect={static_cast<LONG>(x0),static_cast<LONG>(y0),static_cast<LONG>(x0+n),static_cast<LONG>(y0+n)};
        for (ULONG step=0;step<2 && NT_SUCCESS(st);++step)
        {
            st=GmuStep(Params,0x2301+step*3);
            if (!NT_SUCCESS(st)) { break; }
            const ULONG* source=step==0 ? pattern : saved;
            // Src is such that pixel (x, y) is at Src + y * pitch + x * 4; only the box rows are touched.
            const UCHAR* src=reinterpret_cast<const UCHAR*>(source)-static_cast<LONG_PTR>(y0)*pitch-static_cast<LONG_PTR>(x0)*4;
            ULONG chunks=0,inFlight=0;
            wrote=TRUE;
            st=GmuPresentDirtyRects(X,NULL,src,static_cast<LONG>(pitch),1,&rect,&chunks,&inFlight,dstBase);
            if (step==0) { Q->SelfChunks=chunks; }
            if (!NT_SUCCESS(st)) { break; }
            st=GmuStep(Params,0x2302+step*3);
            ULONG bad=0;
            for (ULONG y=0;y<n;++y) for (ULONG x=0;x<n;++x)
            {
                const ULONG got=READ_REGISTER_ULONG(b+off(x0+x,y0+y)),want=source[y*n+x];
                if (got!=want) { if (bad==0) { Q->SelfFirst[step]=y*n+x; Q->SelfValue[step]=got; Q->SelfExpected[step]=want; } ++bad; }
            }
            Q->SelfBad[step]=bad;
        }
        if (NT_SUCCESS(st) && Q->SelfBad[0]==0 && Q->SelfBad[1]==0) { Q->Checks|=2; }
    }
    Q->SelfStatus=static_cast<ULONG>(st);
    if (wrote && band!=NULL && !offscreen)
    {
        // Whatever happened, the saved screen values go back (a no-op after a successful second step).
        GmuStep(Params,0x2306);
        for (ULONG y=0;y<n;++y) for (ULONG x=0;x<n;++x)
        { if (READ_REGISTER_ULONG(b+off(x0+x,y0+y))!=saved[y*n+x]) { WRITE_REGISTER_ULONG(b+off(x0+x,y0+y),saved[y*n+x]); } }
        KeMemoryBarrier();
        GmuCleanupStep(Params,0x2307,&st,&C->Reason); // mandatory CPU restore complete
    }
    GmuD1BandUnmap(X->S,band);
    GmuCleanupStep(Params,0x2308,&st,&C->Reason);
    if (saved!=NULL) { ExFreePoolWithTag(saved,EPI_GMU_TAG); }
    if (pattern!=NULL) { ExFreePoolWithTag(pattern,EPI_GMU_TAG); }
    GmuCleanupStep(Params,0x2309,&st,&C->Reason); // self-test resources released
    Q->SelfStatus=static_cast<ULONG>(st);
    return st;
}
static VOID GmuP2Refresh(GMU_P2_TRACE* Q)
{
    EPI_P2_STATS s; RtlZeroMemory(&s,sizeof(s)); EpiP2Stats(&s);
    Q->GpuPresents=s.GpuPresents; Q->GpuFail=s.GpuFail; Q->VerifyBad=s.VerifyBad; Q->GpuPresentDisabled=s.Disabled;
    Q->PresentStatsCount=s.RawCount>64 ? 64 : s.RawCount;
    for (ULONG i=0;i<Q->PresentStatsCount;++i) { Q->PresentStats[i]=s.Raw[i]; }
}
