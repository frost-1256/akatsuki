// SPDX-License-Identifier: MIT
#pragma once
#include "nt_shim.hxx"
#include <cwchar>
#include <algorithm>
#include <vector>
#include <string>
using UCHAR=unsigned char;
using WCHAR=wchar_t;
using PWCHAR=wchar_t*;
using PCWSTR=const wchar_t*;
#define _IRQL_requires_(x)
#define PASSIVE_LEVEL 0
#define PAGE_SIZE 4096
#define PAGE_READONLY 4
#define MmNonCached 0
#define NT_ASSERT(x) assert(x)
#define REG_BINARY 3
static void* t1CopyTrigger=nullptr;
static ULONG* t1CorruptTarget=nullptr;
static void* r1CopyTarget=nullptr;
static ULONG r1CopyBadDword=0xFFFFFFFF;
inline void RtlCopyMemory(void* a,const void* b,SIZE_T n) {
    std::memcpy(a,b,n);
    if(a==t1CopyTrigger && t1CorruptTarget) *t1CorruptTarget^=1;
    if(a==r1CopyTarget && r1CopyBadDword<n/4) static_cast<ULONG*>(a)[r1CopyBadDword]^=1;
}
inline void RtlFillMemory(void* a,SIZE_T n,UCHAR value) { std::memset(a,value,n); }
template<class... T> inline void RtlStringCchPrintfW(wchar_t* p,SIZE_T n,const wchar_t* f,T... args) {
    _snwprintf_s(p,n,_TRUNCATE,f,args...);
}
inline void RtlStringCchCatW(wchar_t* p,SIZE_T n,const wchar_t* a) { wcsncat_s(p,n,a,_TRUNCATE); }
static bool rsccWakeFails=false;
static ULONG gPages[9][4096];
static ULONG secvidPage[PAGE_SIZE/sizeof(ULONG)];
static ULONG hwcgIsdbPage[PAGE_SIZE/sizeof(ULONG)], hwcgSpPage[PAGE_SIZE/sizeof(ULONG)];
static std::vector<std::pair<ULONG,ULONG>> hwcgWrites;
static ULONG failHwcgDword=0xFFFFFFFF;
static bool failHwcgSpSet=false;
inline ULONG HwcgDword(volatile ULONG* p) {
    if(p==hwcgSpPage+0x80) return 0x1A880;
    for(ULONG i=0;i<3;++i) if(p==gPages[2]+0x309+i) return 0x23B09+i;
    for(ULONG i=0;i<PAGE_SIZE/sizeof(ULONG);++i) {
        if(p==gPages[8]+i) return i;
        if(p==hwcgIsdbPage+i) return 0x400+i;
    }
    return 0xFFFFFFFF;
}
static std::vector<ULONG> secvidWrites;
static ULONG failSecvidOffset=0xFFFFFFFF;
static ULONG addrPages[10][PAGE_SIZE/sizeof(ULONG)];
static const ULONG addrPageOffsets[]={0x02000,0x03000,0x21000,0x23000,0x27000,
                                      0x2F000,0x29000,0x25000,0x2B000,0x2D000};
static const ULONG addrDwords[]={0x0842,0x0C01,0x8601,0x8E05,0x9E01,0xBE05,
                                 0xA601,0x9601,0x0E00,0xAE01,0xB601,0xF810};
static std::vector<ULONG> addrWrites;
static std::vector<std::pair<ULONG,ULONG>> cfgWrites;
static ULONG failCfgDword=0xFFFFFFFF;
static std::vector<std::pair<ULONG,ULONG>> stageEWrites;
static ULONG failStageEDword=0xFFFFFFFF;
static bool allowStageFWrite=false, ignoreStageFWrite=false;
static std::vector<ULONG> stageFWrites;
static ULONG dropGxAtStep=0xFFFFFFFF;
static std::vector<std::pair<ULONG,ULONG>> g1Writes;
static bool allowG1Writes=false;
static ULONG failG1Dword=0xFFFFFFFF;
static const ULONG g1Dwords[]={0x830,0x831,0x800,0x801,0x802,0x804,0x805};
static bool allowG2Writes=false, g2Completes=true, g2FenceForever=false, g2Hang=false;
static bool g2RbbmBusy=false, g2GmuBusy=false;
static bool g2KeepGxOn=false;
static ULONG g2FenceDrops=0;
static ULONG* g2Ring=nullptr;
static ULONG* g2Shadow=nullptr;
static std::vector<std::pair<ULONG,ULONG>> g2Writes;
static bool allowG3Writes=false, g3Completes=true, g3Scratch=true, g3Mem=true, g3Reg=true;
static bool g3BadGuard1=false, g3BadGuard3=false, g3FenceForever=false;
static ULONG g3FenceDrops=0, g3ErrorBits=0;
static std::vector<ULONG> g3Writes;
static bool allowG3bWrites=false, g3bCompletes=true, g3bEvent=true, g3bBadGuard=false, g3bFenceForever=false;
static ULONG g3bFenceDrops=0, g3bErrorBits=0, g3bDamage=0;
static std::vector<ULONG> g3bWrites;
static bool allowG3cWrites=false, g3cCompletes=true, g3cEvent=true, g3cBadGuard=false, g3cFenceForever=false;
static bool g3cShowStatus=true, g3cShowUnmasked=true, g3cIgnoreClear=false, g3cPending=false, g3cPolling=false;
static ULONG g3cFenceDrops=0, g3cErrorBits=0, g3cDamage=0, g3cStatusDelay=0, g3cUnmaskedDelay=0, g3cSample=0;
static ULONG g3cMaskChangeStep=0xFFFFFFFF;
static std::vector<ULONG> g3cWrites, g3cClearWrites;
static bool allowG4Writes=false, g4Completes=true, g4Scratch=true, g4Mem=true, g4Event=true, g4FenceForever=false;
static bool g4Scratch2Damage=false;
static ULONG g4FenceDrops=0, g4ErrorBits=0, g4Damage=0, g4BadGuards=0;
static std::vector<ULONG> g4Writes;
static bool allowG5Writes=false, g5Completes=true, g5Flush=true, g5Event=true, g5Fill=true, g5FenceForever=false;
static bool g5BadRptr=false;
static ULONG g5FenceDrops=0, g5ErrorBits=0, g5Color=0x78563412, g5BadPixel=0xFFFFFFFF, g5BadSentinel=0xFFFFFFFF;
static std::vector<ULONG> g5Writes;
static bool allowG5bWrites=false, g5bCompletes=true, g5bFill=true, g5bEvent=true, g5bFenceForever=false, g5bBadRptr=false;
static ULONG g5bFenceDrops=0, g5bErrorBits=0, g5bBadSentinel=0xFFFFFFFF;
static std::vector<ULONG> g5bWrites;
static bool allowZ1Writes=false, z1Completes=true, z1Fill=true, z1Event=true, z1Authorized=false;
static ULONG z1Reserved[0x1000/4]={};
static std::vector<ULONG> z1Writes;
static bool allowS1Writes=false,s1Completes=true,s1Store=true,s1Event=true,s1FenceForever=false,s1BadRptr=false;
static ULONG s1FenceDrops=0,s1ErrorBits=0,s1BadGuard=0xFFFFFFFF,s1Scatter=0xFFFFFFFF;
static std::vector<ULONG> s1Writes;
static bool allowR1Writes=false,r1Completes=true,r1Draw=true,r1Ccu=true,r1Event=true,r1FenceForever=false,r1BadRptr=false;
static ULONG r1FenceDrops=0,r1ErrorBits=0,r1BadSentinel=0xFFFFFFFF,r1BadPixel=0xFFFFFFFF,r1Color=0x000033FF,r1Scatter=0xFFFFFFFF;
static ULONG r1RectEnd=12;
static std::vector<ULONG> r1Writes;
// D-1 framebuffer peer: emulate two draws, not shader/graphics instruction execution.
static bool allowD1Writes=false,d1Completes=true,d1Odd=true,d1Fences=true,d1Outside=false,d1FenceForever=false;
static bool d1MapFails=false,d1Restoring=false;
static ULONG d1RestoreDrop=0xFFFFFFFF,d1ErrorBits=0,d1FenceDrops=0,d1Maps=0,d1Unmaps=0;
static std::vector<ULONG> d1Band(0x120000/4),d1Writes;
static ULONG* d1Offscreen=nullptr;
inline ULONG* D1BandBuf() { return d1Offscreen ? d1Offscreen : d1Band.data(); }
static bool allowV1Writes=false,v1Completes=true,v1Odd=true,v1BadAlpha=false,v1Outside=false,v1CoreOut=false,v1EdgeOnly=false;
static bool v1FenceForever=false,v1BadRptr=false,v1SaveFails=false;
static LONG v1Delta[3]={};
static ULONG v1Fences=7,v1FenceDrops=0,v1ErrorBits=0,v1Scatter=0xFFFFFFFF,v1BadCore=0xFFFFFFFF;
static std::vector<ULONG> v1Writes;
// Independent barycentric reference for the peer: generic cross products, not the driver's simplified formula.
inline LONG V1PeerEdge(LONG ax,LONG ay,LONG bx,LONG by,LONG x,LONG y) {
    return (bx-ax)*(y-ay)-(by-ay)*(x-ax);
}
inline bool V1PeerColor(ULONG col,ULONG row,ULONG* value) {
    const LONG x=static_cast<LONG>(2*col+1),y=static_cast<LONG>(2*row+1);
    const LONG w[]={-V1PeerEdge(824,256,1336,256,x,y),-V1PeerEdge(1336,256,1080,0,x,y),-V1PeerEdge(1080,0,824,256,x,y)};
    if(w[0]<0 || w[1]<0 || w[2]<0) return false;
    *value=0xFF000000;
    for(ULONG channel=0;channel<3;++channel) {
        LONG c=(510*w[2-channel]+131072)/262144+v1Delta[channel];
        if(c<0) c=0; if(c>255) c=255;
        *value|=static_cast<ULONG>(c)<<(channel*8);
    }
    if(v1BadAlpha) *value&=0x00FFFFFF;
    return true;
}
static bool allowA1Writes=false,a1FenceForever=false,a1BadSq=false,a1BadBg=false,a1Outside=false,a1Odd=true,a1SaveFails=false;
static ULONG a1StopFrame=0xFFFFFFFF,a1WrongFrame=0xFFFFFFFF,a1ErrorFrame=0xFFFFFFFF,a1FenceDrops=0,a1DelayUs=0,a1Fences=3;
static ULONG a1Pending=0xFFFFFFFF;
static ULONGLONG a1Due=0;
static ULONG a1ProgressDelayUs=0,a1ResumeFrame=0xFFFFFFFF,a1ResumeDelayUs=0;
static bool a1ResumeUsed=false;
static ULONG a1TimingSnapshot[9]={};
static std::vector<ULONG> a1Writes,a1Frames,a1Progress;
static std::vector<std::vector<ULONG>> a1Vertices;
inline ULONG* GmuCfgReg(ULONG reg);
inline ULONG A1PeerColor(ULONG col,ULONG row) {
    const LONG pt[4][2]={{920,48},{1240,48},{1240,208},{920,208}};
    const ULONG tris[2][3]={{0,1,2},{0,2,3}};
    const LONG colors[4][3]={{1,0,0},{0,1,0},{0,0,1},{1,1,1}};
    const LONG x=static_cast<LONG>(col*2+1),y=static_cast<LONG>(row*2+1);
    for(const auto& tri:tris) {
        LONG w[3];
        for(ULONG j=0;j<3;++j) {const auto a=tri[(j+1)%3],b=tri[(j+2)%3]; w[j]=V1PeerEdge(pt[a][0],pt[a][1],pt[b][0],pt[b][1],x,y);}
        if(w[0]<0 || w[1]<0 || w[2]<0) continue;
        ULONG result=0xFF000000;
        for(ULONG channel=0;channel<3;++channel) {
            LONG num=0; for(ULONG j=0;j<3;++j) num+=w[j]*colors[tri[j]][channel];
            result|=static_cast<ULONG>((510*num+51200)/102400)<<((2-channel)*8);
        }
        return result;
    }
    return 0xFF202020;
}
inline void A1PeerComplete(ULONG f) {
    a1Pending=0xFFFFFFFF;
    if(f==240) {
        for(ULONG y=1072;y<1328;++y) if(a1Odd || !(y&1)) for(ULONG x=412;x<668;++x)
            D1BandBuf()[(y*4320+x*4-0x462000)/4]=A1PeerColor(x,(y-1072)/2);
        if(a1BadSq) D1BandBuf()[(1200*4320+540*4-0x462000)/4]=0;
        if(a1BadBg) D1BandBuf()[(1076*4320+414*4-0x462000)/4]=0;
        if(a1Outside) D1BandBuf()[(1072*4320+411*4-0x462000)/4]^=1;
    }
    if(a1Fences&1) g2Ring[0x705C/4]=0xCAFE0015;
    if(a1Fences&2) g2Ring[0x7060/4]=0xCAFE0016;
    g2Ring[0x7064/4]=0xA1000000|(f==a1WrongFrame ? 0xFFFF : f);
    *g2Shadow=109+9*(f+1); *GmuCfgReg(0x806)=*g2Shadow; *GmuCfgReg(0x92A)=0;
}
static bool allowT1Writes=false,t1Completes=true,t1Zero=false,t1Black=false,t1Pad=false,t1Transpose=false,t1FlipX=false,t1FlipY=false;
static bool t1Outside=false,t1BoxDamage=false,t1Odd=true,t1FenceForever=false,t1BadRemaining=false,t1SaveFails=false,t1Pending=false;
static ULONG t1Fences=7,t1FenceDrops=0,t1ErrorBits=0,t1DelayUs=0,t1BadTexel=0xFFFFFFFF;
static ULONGLONG t1Due=0;
static std::vector<ULONG> t1Writes;
inline void T1PeerComplete() {
    t1Pending=false;
    for(ULONG y=1120;y<1280;++y) if(t1Odd || !(y&1)) for(ULONG x=460;x<620;++x) {
        ULONG i=(x-460)/20,j=((y-1072)/2-24)/10;
        if(t1FlipX) i=7-i; if(t1FlipY) j=7-j; if(t1Transpose) {const ULONG temp=i; i=j; j=temp;}
        ULONG color=g2Ring[0x6C00/4+j*16+i];
        if(j*8+i==t1BadTexel) color^=1;
        if(t1Zero) color=0; if(t1Black) color=0xFF000000; if(t1Pad) color=0xFFFF00FF;
        D1BandBuf()[(y*4320+x*4-0x462000)/4]=color;
    }
    if(t1BoxDamage) D1BandBuf()[(1076*4320+414*4-0x462000)/4]^=1;
    if(t1Outside) D1BandBuf()[(1072*4320+411*4-0x462000)/4]^=1;
    if(t1Fences&1) g2Ring[0x7068/4]=0xCAFE0017;
    if(t1Fences&2) g2Ring[0x706C/4]=0xCAFE0018;
    if(t1Fences&4) g2Ring[0x7070/4]=0xCAFE0019;
    *g2Shadow=2287; *GmuCfgReg(0x806)=2287; *GmuCfgReg(0x92A)=t1BadRemaining ? 1 : 0;
}
static bool allowW1Writes=false,w1Active=false,w1FenceForever=false,w1Pending=false,w1ShadowOnly=false,w1SaveFails=false;
static ULONG w1FenceDrops=0,w1StopPub=0xFFFFFFFF,w1BadSizePub=0xFFFFFFFF,w1WrongPub=0xFFFFFFFF,w1ErrorPub=0xFFFFFFFF;
static ULONG w1DamageRing=0xFFFFFFFF,w1DamageOutside=0xFFFFFFFF,w1Cursor=2287,w1NextPacket=0,w1DelayUs=0;
static ULONG w1PendingTarget=0,w1PendingLast=0,w1PendingPub=0;
static ULONGLONG w1Due=0;
static std::vector<ULONG> w1Writes,w1Pubs,w1ReadPackets,w1Progress;
inline void W1PeerComplete(ULONG pub,ULONG target,ULONG last) {
    w1Pending=false;
    if(pub==649) T1PeerComplete(); // only the final image is rasterized by this protocol peer
    g2Ring[0x7074/4]=0xB1000000|(pub==w1WrongPub ? 0xFFFF : last);
    *g2Shadow=target; *GmuCfgReg(0x806)=target; *GmuCfgReg(0x92A)=0; w1Cursor=target;
    if(pub==649) {
        *GmuCfgReg(0x8E07)=0x10000000; // final T-1 sysmem state
        if(w1DamageRing<4096) g2Ring[w1DamageRing]^=1;
        if(w1DamageOutside>=0x4000 && w1DamageOutside<0x8000) g2Ring[w1DamageOutside/4]^=1;
    }
}
// M-1 protocol peer: interprets the submitted IB/event order and a single software tile.
// This validates command transport and diagnostics, not GMEM hardware semantics.
static bool allowM1Writes=false,m1Active=false,m1Pending=false,m1Completes=true,m1SaveFails=false;
static bool m1NoClear=false,m1NoLoad=false,m1NoStore=false,m1FenceForever=false,m1BadSize=false,m1ShadowOnly=false;
static ULONG m1DelayUs=0,m1StopTile=0xFFFFFFFF,m1ErrorBits=0,m1FenceDrops=0,m1WrongTile=0xFFFFFFFF;
static ULONG m1DamageRing=0xFFFFFFFF,m1DamageOutside=0xFFFFFFFF,m1DamagePixel=0xFFFFFFFF;
static ULONGLONG m1Due=0;
static std::vector<ULONG> m1Writes,m1Tiles,m1TileMemory(128*64);
// Command-stream registers outside the pages modelled by GmuCfgReg (GRAS/RB/VFD/SP_TP) live in m1Regs.
static std::map<ULONG,ULONG> m1Regs;
inline ULONG& M1Reg(ULONG reg) {
    const ULONG page=reg*4&~0xFFFUL;
    for(ULONG i=0;i<RTL_NUMBER_OF(addrPageOffsets);++i) if(page==addrPageOffsets[i]) return *GmuCfgReg(reg);
    return m1Regs[reg];
}
inline void M1Blit(ULONG info) {
    const ULONG off=M1Reg(0x8890),ox=off&0xFFFF,oy=off>>16;
    const ULONG tl=M1Reg(0x88D1),br=M1Reg(0x88D2);
    const ULONG base=M1Reg(0x88D8),pitch=(M1Reg(0x88DA))*64;
    if(info==0xF2) {if(!m1NoClear) std::fill(m1TileMemory.begin(),m1TileMemory.end(),M1Reg(0x88DF)); return;}
    if(info==3 && m1NoLoad) return;
    if(info==0 && m1NoStore) return;
    assert((info==0 || info==3) && pitch==8640 && M1Reg(0x88D7)==0x1800);
    for(ULONG y=0;y<64;++y) for(ULONG x=0;x<128;++x) {
        const ULONG px=ox+x,py=oy+y;
        if(px<(tl&0xFFFF) || px>(br&0xFFFF) || py<(tl>>16) || py>(br>>16)) continue;
        const ULONG byte=base-0x71000000+py*pitch+px*4; assert(byte<0x120000);
        if(info==3) m1TileMemory[y*128+x]=D1BandBuf()[byte/4];
        else D1BandBuf()[byte/4]=m1TileMemory[y*128+x];
    }
}
inline bool M1Execute(ULONG begin,ULONG count,ULONG depth=0) {
    assert(depth<3 && begin+count<=0x8000/4);
    for(ULONG p=begin;p<begin+count;) {
        const ULONG h=g2Ring[p++],kind=h>>28;
        if(kind==4) {
            const ULONG reg=(h>>8)&0x3FFFF,n=h&0x7F; assert(p+n<=begin+count);
            for(ULONG j=0;j<n;++j) M1Reg(reg+j)=g2Ring[p++];
        } else {
            assert(kind==7); const ULONG op=(h>>16)&0x7F,n=h&0x3FFF; assert(p+n<=begin+count);
            if(op==0x3F) {assert(n==3 && g2Ring[p+1]==0); if(!M1Execute((g2Ring[p]-0x70010000)/4,g2Ring[p+2],depth+1)) return false;}
            else if(op==0x46) {
                const ULONG event=g2Ring[p];
                if(event==30) {assert(n==1); M1Blit(M1Reg(0x88E3));}
                else if(n==4) {
                    const ULONG dest=(g2Ring[p+1]-0x70010000)/4; assert(dest<0x8000/4 && g2Ring[p+2]==0);
                    const ULONG value=g2Ring[p+3]; g2Ring[dest]=value;
                    if(event==26) {
                        const ULONG tile=value&0xFF; assert(tile==m1Tiles.size()); m1Tiles.push_back(tile);
                        if(tile==m1WrongTile) g2Ring[dest]^=1;
                        if(tile==m1StopTile) return false;
                    }
                }
            } else if(op==0x38) {
                assert(n==3 && g2Ring[p]==0x84 && g2Ring[p+1]==1 && g2Ring[p+2]==6);
                const ULONG off=M1Reg(0x8890),ox=off&0xFFFF,oy=off>>16;
                const ULONG shift=M1Reg(0xA010)==0x700169C0 ? 8 : 0;
                for(ULONG y=0;y<64;++y) for(ULONG x=0;x<128;++x) {
                    const ULONG px=ox+x,py=oy+y;
                    if(px>=460+shift && px<620+shift && py>=24 && py<104)
                        m1TileMemory[y*128+x]=g2Ring[0x6C00/4+((py-24)/10)*16+(px-460-shift)/20];
                }
            }
            p+=n;
        }
    }
    return true;
}
inline void M1PeerComplete() {
    m1Pending=false;
    const bool done=M1Execute(3095,177);
    *g2Shadow=done ? 3272 : 3095; *GmuCfgReg(0x806)=*g2Shadow; *GmuCfgReg(0x92A)=done ? 0 : 23;
    if(m1DamageRing<4096) g2Ring[m1DamageRing]^=1;
    if(m1DamageOutside>=0x4000 && m1DamageOutside<0x8000) g2Ring[m1DamageOutside/4]^=1;
    if(m1DamagePixel<d1Band.size()) D1BandBuf()[m1DamagePixel]^=1;
}
// Q-1 peer checks each unique fence and VB publication; only its final frame is rasterized.
static bool allowQ1Writes=false,q1Active=false,q1Pending=false,q1FenceForever=false,q1ShadowOnly=false,q1SaveFails=false;
static bool q1Zero=false,q1Pad=false,q1Bg=false,q1Outside=false,q1BackgroundBad=false;
static ULONG q1StopFrame=0xFFFFFFFF,q1WrongFrame=0xFFFFFFFF,q1ErrorFrame=0xFFFFFFFF,q1BadSizeFrame=0xFFFFFFFF;
static ULONG q1FenceDrops=0,q1DelayUs=0,q1PendingFrame=0,q1DamageRing=0xFFFFFFFF,q1DamageOutside=0xFFFFFFFF;
static ULONGLONG q1Due=0;
static std::vector<ULONG> q1Writes,q1Frames,q1Progress;
static std::vector<std::vector<ULONG>> q1Vertices;
inline void Q1PeerComplete(ULONG frame) {
    q1Pending=false;
    if(frame==120) {
        for(ULONG y=1072;y<1328;++y) for(ULONG x=412;x<668;++x) {
            const ULONG view=(y-1072)/2;
            const bool square=x>=460 && x<620 && view>=24 && view<104;
            ULONG color=square ? g2Ring[0x7E00/4+((view-24)/10)*16+(x-460)/20] : 0xFF202020;
            if(square && q1Zero) color=0;
            if(square && q1Pad) color=0xFFFF00FF;
            if(square && q1Bg) color=0xFF202020;
            D1BandBuf()[(y*4320+x*4-0x462000)/4]=color;
        }
        if(q1Outside) D1BandBuf()[(1072*4320+411*4-0x462000)/4]^=1;
        if(q1BackgroundBad) D1BandBuf()[(1076*4320+414*4-0x462000)/4]^=1;
        if(q1DamageRing<4096) g2Ring[q1DamageRing]^=1;
    }
    g2Ring[0x70B4/4]=0xCAFE001B; g2Ring[0x70B8/4]=0xCAFE001C;
    g2Ring[0x70BC/4]=0xA2000000|(frame==q1WrongFrame ? 0xFFFF : frame);
    // Damage after the TS/fence writes so a damaged data[45..47] word is not overwritten here.
    if(frame==120 && q1DamageOutside>=0x4000 && q1DamageOutside<0x8000) g2Ring[q1DamageOutside/4]^=1;
    *g2Shadow=(3272+9*(frame+1))%4096; *GmuCfgReg(0x806)=*g2Shadow; *GmuCfgReg(0x92A)=0;
}
// H-1 peer retains ordered jobs until their simulated completion, checking that their IB/VB is never reused early.
static ULONG* h1Heap=nullptr;
static bool allowH1Writes=false,h1Active=false,h1FenceForever=false,h1ShadowOnly=false,h1SaveFails=false;
static bool h1NoDraw=false,h1Outside=false,h1BackgroundBad=false;
static ULONG h1DelayUs=0,h1FenceDrops=0,h1StopFrame=0xFFFFFFFF,h1BadSizeFrame=0xFFFFFFFF;
static ULONG h1BadFenceFrame=0xFFFFFFFF,h1BackwardsFrame=0xFFFFFFFF,h1ErrorFrame=0xFFFFFFFF;
static ULONG h1DamageHeap=0xFFFFFFFF,h1DamageOldTail=0xFFFFFFFF,h1DamageRing=0xFFFFFFFF;
static ULONG h1InitialFence=0xFFFFFFFF;
struct H1_JOB { ULONG Frame,Ib,Vb,Target; ULONGLONG Due; std::vector<ULONG> Commands,Vertices; };
static std::vector<H1_JOB> h1Jobs;
static std::vector<ULONG> h1Writes,h1Progress;
static ULONG h1DoneJobs=0;
inline void H1Drain() {
    while(h1DoneJobs<h1Jobs.size()) {
        const auto& job=h1Jobs[h1DoneJobs];
        if(job.Frame==h1StopFrame || testInterruptTime<job.Due) return;
        for(ULONG i=0;i<107;++i) assert(h1Heap[job.Ib/4+i]==job.Commands[i]);
        for(ULONG i=0;i<192;++i) assert(h1Heap[job.Vb/4+i]==job.Vertices[i]);
        if(job.Frame==60) {
            if(!h1NoDraw) for(ULONG y=1072;y<1328;++y) for(ULONG x=412;x<668;++x) {
                const ULONG v=(y-1072)/2;
                const ULONG color=x>=460 && x<620 && v>=24 && v<104 ? h1Heap[0x200/4+(v-24)/10*16+(x-460)/20] : 0xFF202020;
                D1BandBuf()[(y*4320+x*4-0x462000)/4]=color;
            }
            if(h1Outside) D1BandBuf()[(1072*4320+411*4-0x462000)/4]^=1;
            if(h1BackgroundBad) D1BandBuf()[(1076*4320+414*4-0x462000)/4]^=1;
            if(h1DamageOldTail>=0x4000 && h1DamageOldTail<0x8000) g2Ring[h1DamageOldTail/4]^=1;
            if(h1DamageRing<4096) g2Ring[h1DamageRing]^=1;
        }
        // Model the GPU: the PC_CCU_FLUSH_COLOR_TS payloads are the values inside the submitted IB (dw 76 / 105).
        h1Heap[0]=h1Heap[job.Ib/4+76]; h1Heap[1]=h1Heap[job.Ib/4+105];
        h1Heap[2]=job.Frame==h1BadFenceFrame ? 0x12340000 : (0xA3000000|(job.Frame==h1BackwardsFrame ? 0 : job.Frame));
        // Damage after the TS/fence writes so a damaged TS word is not overwritten here.
        if(job.Frame==60 && h1DamageHeap<0x40000) h1Heap[h1DamageHeap/4]^=1;
        *g2Shadow=job.Target; *GmuCfgReg(0x806)=job.Target;
        *GmuCfgReg(0x928)=0x70100000+job.Ib; *GmuCfgReg(0x929)=0; *GmuCfgReg(0x92A)=0;
        if(job.Frame==h1ErrorFrame) gPages[8][0x201]|=1UL<<9;
        ++h1DoneJobs;
    }
}
// B-1 peer: an ordered GPU model. CP_WAIT_REG_MEM (IB dw 0..6) holds a job, and every later job, until the gate word equals REF.
static bool allowB1Writes=false,b1Active=false,b1NoDraw=false,b1IgnoreGate=false,b1Outside=false,b1SaveFails=false;
static ULONG b1StopFrame=0xFFFFFFFF,b1ErrorAtSubmit=0xFFFFFFFF,b1DamageHeap=0xFFFFFFFF,b1BadFenceFrame=0xFFFFFFFF,b1BackwardsFrame=0xFFFFFFFF;
struct B1_JOB { ULONG Frame,Ib,Vb,Target; std::vector<ULONG> Commands,Vertices; };
static std::vector<B1_JOB> b1Jobs;
static std::vector<ULONG> b1Writes,b1Held;
static ULONG b1DoneJobs=0,b1MaxPending=0;
inline void B1Drain() {
    while(b1DoneJobs<b1Jobs.size()) {
        const auto& job=b1Jobs[b1DoneJobs];
        if(job.Frame==b1StopFrame) break;
        if(!b1IgnoreGate && h1Heap[0x1FC/4]!=job.Commands[4]) {
            bool seen=false; for(ULONG f:b1Held) if(f==job.Frame) seen=true;
            if(!seen) b1Held.push_back(job.Frame);
            break;
        }
        // A job in flight must still see exactly what was published (the CPU never reuses its IB/VB early).
        for(ULONG i=0;i<701;++i) assert(h1Heap[job.Ib/4+i]==job.Commands[i]);
        for(ULONG i=0;i<192;++i) assert(h1Heap[job.Vb/4+i]==job.Vertices[i]);
        const ULONG* c=job.Commands.data();
        for(ULONG k=0;k<12;++k) {
            const ULONG d=k<6 ? 163+44*k : 448+44*(k-6);
            assert(c[d]==0x701001C0+4*k && c[d+2]==(0xB4000000UL|(job.Frame<<8)|k));
            h1Heap[0x1C0/4+k]=c[d+2];
        }
        h1Heap[0x1F0/4]=c[60]; h1Heap[0x1F4/4]=c[65]; // IB10S flush TS payloads
        h1Heap[0x1F8/4]=job.Frame==b1BadFenceFrame ? 0x12340000 : (0xA4000000|(job.Frame==b1BackwardsFrame ? 0 : job.Frame));
        if(job.Frame==60) {
            if(!b1NoDraw) for(ULONG y=1072;y<1328;++y) for(ULONG x=412;x<668;++x) {
                const ULONG v=(y-1072)/2;
                const ULONG color=x>=460 && x<620 && v>=24 && v<104 ? h1Heap[0x200/4+(v-24)/10*16+(x-460)/20] : 0xFF202020;
                D1BandBuf()[(y*4320+x*4-0x462000)/4]=color;
            }
            if(b1Outside) D1BandBuf()[(1072*4320+411*4-0x462000)/4]^=1;
            if(b1DamageHeap<0x40000) h1Heap[b1DamageHeap/4]^=1;
        }
        *g2Shadow=job.Target; *GmuCfgReg(0x806)=job.Target;
        ++b1DoneJobs;
    }
    if(b1DoneJobs<b1Jobs.size()) {*GmuCfgReg(0x928)=0x70100000+b1Jobs[b1DoneJobs].Ib; *GmuCfgReg(0x929)=0; *GmuCfgReg(0x92A)=1;}
    else *GmuCfgReg(0x92A)=0;
}
// P-1 peer and session hooks. Beats complete immediately; EpiGpuSessionWait models the 100-ms StopEvent wait.
static bool allowP1Writes=false,p1Active=false,p1Session=true,p1NoReturn=false;
static ULONG p1StopAfter=0xFFFFFFFF,p1Waits=0,p1Handovers=0,p1Cause=0,p1Beats=0;
static ULONG p1NoFenceBeat=0xFFFFFFFF,p1BadSlotBeat=0xFFFFFFFF,p1ErrorBeat=0xFFFFFFFF,p1BackwardsBeat=0xFFFFFFFF,p1BadFenceBeat=0xFFFFFFFF;
static ULONGLONG p1StopTime=0,p1ReturnTime=0;
static std::vector<ULONG> p1Writes;
static ULONG p1ExtraWords=0;
static bool w3bTrial=false,w3b1Events=false,w3b1Hang=false;
static bool w3PipePeer=false,w3PipeShadowHold=false;
struct W3PipePacket { ULONG Target,Seq; };
static std::vector<W3PipePacket> w3PipePackets;
static ULONG w3PipePosted=0,w3PipeAutoEvery=0,w3PipePartial=0;
static void W3PipeComplete(ULONG through);
// Delayed CP: a packet completes w3PipeDelayUs after its WPTR write, then RBBM_STATUS stays busy for w3PipeBusyUs.
static bool w3PipeTimed=false;
static ULONG w3PipeDelayUs=0,w3PipeBusyUs=0;
static ULONGLONG w3PipeDue=0,w3PipeIdleAt=0;
static void W3PipeTick();
static void (*w3IrqNotify)(ULONG)=nullptr;
static bool w3Active=false,w3Hang=false,w3WrongFence=false;
static volatile ULONG* w3Fence=nullptr;
static ULONG w3Pubs=0;
static bool w3cPeer=false,w3cDetached=false,w3cDirty=false,w3cIdle=true;
static ULONGLONG w3cRoot=0x1000080000000ULL,w3cUserRoot=0x180000200ULL;
static const ULONGLONG w3cMemoryBase=0xF00000000ULL;
static std::vector<ULONG> w3cMemory(0x80000/4,0);
static ULONG w3cRegs[0xB500]={};
static ULONG w3cSubmits=0,w3cSwitches=0,w3cBlits=0,w3cFlushes=0,w3cPacketUs=20,w3cHangSubmit=0;
static ULONG w3cLastStamp=0;
static ULONG* w3cInjectFsr=nullptr;
static bool w3cCpError=false;
static void W3cExecute(ULONG,ULONG);

// W-2b transport peer: decode the actual ring and IB, checking parity, roots,
// address-space selection, switch-back order and high aliases independently.
static bool w2Active=false,w2Hang=false;
static ULONGLONG w2UserRoot=0,w2Va=0,w2CurrentRoot=0;
static ULONG w2Value=0,w2Switches=0,w2Dwords=0;
static bool w2InSession=false; // jobs come through GmuRunSession, not from a direct call
static bool dropGxAtCpSave=false,dropGxAfterW2=false; // GX is lost in the W-2b registry write / after the job has finished
inline void W2Execute(ULONG first,ULONG count,bool ring) {
    for(ULONG p=0;p<count;) {
        const auto word=[&](ULONG i) {return g2Ring[ring ? (first+i)%4096 : first+i];};
        const ULONG h=word(p++),op=(h>>16)&0x7F,n=h&0x3FFF;
        assert((h>>28)==7 && p+n<=count);
        ULONG nc=n,oc=op,np=0,oparity=0;
        while(nc) {np^=nc&1;nc>>=1;} while(oc) {oparity^=oc&1;oc>>=1;}
        assert(((h>>15)&1)==(np^1) && ((h>>23)&1)==(oparity^1));
        if(op==0x53) {
            assert(n==4 && ring && word(p+2)==0 && word(p+3)==0);
            w2CurrentRoot=word(p)|(static_cast<ULONGLONG>(word(p+1))<<32);
            assert(w2CurrentRoot==(w2Switches%2==0 ? w2UserRoot|(2ULL<<48) : 0x1000080000000ULL)); ++w2Switches;
        } else if(op==0x3F) {
            assert(n==3 && ring && word(p)==0x70017E00 && word(p+1)==0xFFFFFFFF);
            W2Execute(0x7E00/4,word(p+2),false);
        } else if(op==0x3D) {
            const ULONGLONG va=word(p)|(static_cast<ULONGLONG>(word(p+1))<<32);
            assert(n==3 && !ring && va==w2Va && w2CurrentRoot==(w2UserRoot|(2ULL<<48)));
            w2Value=word(p+2);
        } else if(op==0x46) {
            if(n==1) {assert(word(p)==0x31);}
            else {
                assert(n==4 && word(p)==4 && word(p+1)==0x70017FC0 && word(p+2)==0xFFFFFFFF);
                const ULONG value=word(p+3); assert(value==w2Switches);
                g2Ring[0x7FC0/4]=value;
            }
        } else {assert(op==0x26 && n==0);}
        p+=n;
    }
}
BOOLEAN EpiGpuSessionActive(VOID) { return p1Session; }
static void (*p1HandoverHook)()=nullptr;
VOID EpiGpuSessionHandover(VOID) { ++p1Handovers; if(p1HandoverHook) p1HandoverHook(); }
BOOLEAN EpiGpuSessionWait(ULONG Milliseconds)
{
    ++p1Waits; KeStallExecutionProcessor(static_cast<int>(Milliseconds*1000));
    if(p1ReturnTime==0 && p1Handovers && !p1NoReturn) p1ReturnTime=testInterruptTime; // StartDevice returned
    if(p1Waits>p1StopAfter) { if(p1Cause==0) {p1Cause=1; p1StopTime=testInterruptTime;} return TRUE; }
    return FALSE;
}
ULONG EpiGpuSessionCause(VOID) { return p1Cause; }
VOID EpiGpuSessionSetCause(ULONG Cause) { if(p1Cause==0) p1Cause=Cause; }
ULONGLONG EpiGpuSessionStopTime(VOID) { return p1StopTime; }
ULONGLONG EpiGpuSessionReturnTime(VOID) { return p1ReturnTime; }
// P-2 GPU model: draws a chunk's two passes from the IB it was given (scissor, texture and MRT base are read from the
// IB and the heap, never assumed). fbShim is the whole screen; the D-1 band mirrors the part of it that it covers.
static std::vector<ULONG> fbShim(0x9E4000/4,0);
static ULONG p2PixelsDrawn=0,p2CorruptAt=0xFFFFFFFF;
inline void P2Render(const ULONG* ib) {
    for(ULONG pass=0;pass<2;++pass) {
        const ULONG g0=pass ? 85 : 49;
        const ULONG tl=ib[g0+1],br=ib[g0+2];
        assert(ib[g0+4]==tl && ib[g0+5]==br && ib[g0+7]==tl && ib[g0+8]==br && ib[g0+12]==0xC0 && ib[g0+22]==6);
        const ULONG texAddr=pass ? ib[78+2] : ib[37]; assert((pass ? ib[78+5] : ib[40])==texAddr);
        const ULONG vbase=ib[g0+10],mrt=ib[g0+17];
        const ULONG* vb=h1Heap+(vbase-0x70100000)/4;
        bool degenerate=true; for(ULONG k=1;k<6;++k) if(vb[k*8]!=vb[0] || vb[k*8+1]!=vb[1]) degenerate=false;
        if(degenerate) continue; // an empty pass: six identical vertices draw nothing
        const ULONG* tc=h1Heap+(texAddr-0x70100000)/4;
        const ULONG w=tc[1]&0x7FFF,h=(tc[1]>>15)&0x7FFF,pitch=(tc[2]&0x1FFFFFFF)>>7,base=tc[4];
        assert(tc[0]==0x0C006880 && (tc[2]>>29)==1 && !(base&63) && !(pitch&63) && pitch>=w*4);
        const ULONG x0=tl&0xFFFF,y0=tl>>16,x1=br&0xFFFF,y1=br>>16;
        const bool offMrt=(mrt==0x71000000 || mrt==0x710010C0);
        assert(w==x1-x0+1 && h==y1-y0+1 && (offMrt || mrt==0x72000000 || mrt==0x720010C0));
        for(ULONG v=y0;v<=y1;++v) for(ULONG x=x0;x<=x1;++x) {
            ULONG texel=h1Heap[(base-0x70100000)/4+(v-y0)*pitch/4+(x-x0)];
            if(p2PixelsDrawn==p2CorruptAt) texel^=1; // injected GPU error
            if(offMrt) {
                assert(d1Offscreen!=nullptr);
                const ULONG off=(mrt-0x71000000)+v*8640+x*4;
                assert(off+4<=0x120000);
                d1Offscreen[off/4]=texel; ++p2PixelsDrawn;
            } else {
                const ULONG off=(mrt-0x72000000)+v*8640+x*4;
                assert(off+4<=0x9E4000);
                fbShim[off/4]=texel; ++p2PixelsDrawn;
                if(off>=0x462000 && off<0x582000) d1Band[(off-0x462000)/4]=texel;
            }
        }
    }
}
inline bool D1BandPointer(volatile ULONG* p) {
    const auto address=reinterpret_cast<std::uintptr_t>(p),base=reinterpret_cast<std::uintptr_t>(d1Band.data());
    if(address>=base && address<base+0x120000) return true;
    if(d1Offscreen) {
        const auto ob=reinterpret_cast<std::uintptr_t>(d1Offscreen);
        if(address>=ob && address<ob+0x120000) return true;
    }
    return false;
}
inline void GmuUnmap(void* p,SIZE_T n) {
    if(p==d1Band.data()) {assert(n==0x120000); ++d1Unmaps;}
    MmUnmapIoSpace(p,n);
}
inline ULONG GmuStageEReg(ULONG i) {
    const ULONG prefix[]={0x8E08,0xB604,0xAE02,0xE01,0x534,0x84F};
    return i<6 ? prefix[i] : (i==46 ? 0x87F : 0x850+i-6);
}
static const ULONG cfgDwords[]={0x011,0x50B,0xE05,0xE06,0xE09,0xE0A,0xE07,0xE08,0xE18,0xE17,
    0x8C2,0x8C1,0xB34,0x8C3,0x9E00,0x500,0x8D0,0x01F,0xE19,0xB608,0xB609,0xB60A,0xB60B,0xB60C,
    0x23B0E,0x1F841,0x1F840,0x841,0x011,0x844};
inline ULONG* GmuCfgReg(ULONG reg) {
    if(reg>=0x23800) return gPages[2]+reg-0x23800;
    if(reg>=0x1F800) return gPages[1]+reg-0x1F800;
    if(reg<0x400) return gPages[8]+reg;
    if(reg<0x800) return hwcgIsdbPage+reg-0x400;
    for(ULONG i=0;i<RTL_NUMBER_OF(addrPageOffsets);++i)
        if((reg*4&~0xFFFUL)==addrPageOffsets[i]) return addrPages[i]+(reg&0x3FF);
    assert(false); return nullptr;
}
static ULONG failAddrWrite=0xFFFFFFFF, failAddrMap=0xFFFFFFFF;
inline ULONG* GmuAddrReg(ULONG i) {
    const ULONG byte=addrDwords[i]*4, page=byte&~0xFFFUL;
    if(page==0x3E000) return secvidPage+(byte&0xFFF)/4;
    for(ULONG j=0;j<RTL_NUMBER_OF(addrPageOffsets);++j)
        if(page==addrPageOffsets[j]) return addrPages[j]+(byte&0xFFF)/4;
    assert(false); return nullptr;
}
static bool bootCompletes=true, resetFails=false;
static bool smmuEnableFails=false, smmuDisableFails=false;
static ULONG gmuWrites=0;
static bool dropDrainAck=false, dropHaltAck=false, dropSlumber=false;
static std::vector<ULONG> haltWrites;
static ULONG slumberCalls=0;
static ULONG failGmuStep=0xFFFFFFFF;
static bool failCxHaltClear=false, failRbbmHaltClear=false;
static ULONG gxPageProtection=0;
static const ULONG gxRegExpected[]={1,0x213,0x201,0xAE,0x16,0x17};
inline void GmuSeedGxRegs() {
    gPages[8][0x210]=gxRegExpected[0]; gPages[8][0x213]=gxRegExpected[1];
    gPages[8][0x201]=gxRegExpected[2]; gPages[8][0x0AE]=gxRegExpected[3];
    gPages[8][0x016]=gxRegExpected[4]; gPages[8][0x017]=gxRegExpected[5];
}
static ULONG* hfiMemory=nullptr;
static std::map<std::wstring,ULONG> diagnostics;
static std::vector<std::pair<std::wstring,ULONG>> stepHistory;
inline void* GmuMap(PHYSICAL_ADDRESS a,SIZE_T size,ULONG protection) {
    if(a.QuadPart==0xE1462000) {
        assert((allowD1Writes || allowV1Writes || allowA1Writes || allowT1Writes || allowW1Writes || allowM1Writes || allowQ1Writes || allowH1Writes) && size==0x120000 && protection==(PAGE_READWRITE|PAGE_NOCACHE));
        if(d1MapFails) return nullptr;
        ++d1Maps; d1Restoring=false; return d1Band.data();
    }
    if(a.QuadPart==0x8B110000) { assert(allowZ1Writes && size==0x1000 && protection==(PAGE_READWRITE|PAGE_NOCACHE)); return z1Reserved; }
    if(a.QuadPart==0x03D01000) return hwcgIsdbPage;
    if(a.QuadPart==0x03D6A000) return hwcgSpPage;
    for(ULONG i=0;i<RTL_NUMBER_OF(addrPageOffsets);++i) if(a.QuadPart==0x03D00000+addrPageOffsets[i]) {
        assert(protection==(PAGE_READWRITE|PAGE_NOCACHE));
        return failAddrMap==i ? nullptr : addrPages[i];
    }
    if(a.QuadPart==0x03D3E000) { assert(protection==(PAGE_READWRITE|PAGE_NOCACHE)); return secvidPage; }
    if(a.QuadPart==0x03D00000) gxPageProtection=protection;
    const ULONGLONG bases[]={0x03D7D000,0x03D7E000,0x03D8E000,0x03D6D000,0x03D71000,0x03DE0000,
                            0x03D0F000,0x00152000,0x03D00000};
    for(ULONG i=0;i<RTL_NUMBER_OF(bases);++i) if(static_cast<ULONGLONG>(a.QuadPart)==bases[i]) return gPages[i];
    assert(false); return nullptr;
}
static void W3PipeComplete(ULONG through) {
    ULONG seen=0;
    while(!w3PipePackets.empty() && w3PipePackets.front().Seq<=through) {
        const auto packet=w3PipePackets.front(); w3PipePackets.erase(w3PipePackets.begin());
        *w3Fence=packet.Seq; seen=packet.Seq;
        *GmuCfgReg(0x806)=packet.Target;
        if(!w3PipeShadowHold) *g2Shadow=packet.Target;
        *GmuCfgReg(0x92A)=0; *GmuCfgReg(0x210)=1;
    }
    if(seen && w3IrqNotify) w3IrqNotify(seen);
}
static void W3PipeTick() {
    if(w3PipeDue && testInterruptTime>=w3PipeDue) {
        const ULONGLONG at=w3PipeDue; w3PipeDue=0; W3PipeComplete(0xFFFFFFFF);
        if(w3PipeBusyUs) {*GmuCfgReg(0x210)=3; w3PipeIdleAt=at+static_cast<ULONGLONG>(w3PipeBusyUs)*10;}
    }
    if(w3PipeIdleAt && testInterruptTime>=w3PipeIdleAt) {w3PipeIdleAt=0; *GmuCfgReg(0x210)=1;}
}
static ULONG& W3cMemory(ULONGLONG va) {
    assert(!(va&3) && va>=w3cMemoryBase && va-w3cMemoryBase<w3cMemory.size()*4);
    return w3cMemory[static_cast<size_t>((va-w3cMemoryBase)/4)];
}
static unsigned W3cBits(ULONG v) {unsigned n=0;while(v){n+=v&1;v>>=1;}return n;}
static void W3cExecute(ULONG pos,ULONG target) {
    ++w3cSubmits; testInterruptTime+=static_cast<ULONGLONG>(w3cPacketUs)*10;
    if(w3cSubmits==w3cHangSubmit) return;
    const ULONG n=(target+4096-pos)%4096;
    const auto word=[&](ULONG i) {assert(i<n); return g2Ring[(pos+i)%4096];};
    for(ULONG i=0;i<n;) {
        const ULONG h=word(i++);
        if((h>>28)==4) {
            const ULONG reg=(h>>8)&0x3FFFF,count=h&0x7F;
            assert(((W3cBits(reg)+(h>>27&1))&1)==1 && ((W3cBits(count)+(h>>7&1))&1)==1);
            assert(count==1 && reg<RTL_NUMBER_OF(w3cRegs) && reg!=0xE19 && reg!=0xF400);
            if(reg==0x8E07) assert(w3cIdle);
            w3cRegs[reg]=word(i++); continue;
        }
        assert((h>>28)==7);
        const ULONG op=(h>>16)&0x7F,count=h&0x3FFF;
        assert(((W3cBits(op)+(h>>23&1))&1)==1 && ((W3cBits(count)+(h>>15&1))&1)==1);
        if(op==0x26) {assert(count==0); w3cIdle=true;}
        else if(op==0x53) {
            assert(count==4 && !w3cDirty && w3cIdle);
            w3cRoot=word(i)|(static_cast<ULONGLONG>(word(i+1))<<32);
            assert(word(i+2)==0 && word(i+3)==0);
            assert(w3cRoot==(w3cSwitches%2==0 ? w3cUserRoot|(2ULL<<48) : 0x1000080000000ULL));
            if(w3cSwitches%2) assert(w3cLastStamp==1);
            ++w3cSwitches; // table-update TLB invalidate is required on EACH entry, even same RootPa
        } else if(op==0x46) {
            const ULONG event=word(i); assert(!(event&0x80000000)); // W-3c never alters W-3 Seq IRQs
            if(event==0x19) assert(!w3cDirty && w3cIdle);
            if(event==0x1D) {assert(count==4); w3cDirty=false; w3cIdle=false; ++w3cFlushes;}
            if(count==4) {
                const ULONGLONG va=word(i+1)|(static_cast<ULONGLONG>(word(i+2))<<32);
                assert(va==0xFFFFFFFF70300008ULL || va==0xFFFFFFFF7030000CULL);
                if(event==4) assert(!w3cDirty && w3cIdle);
                w3Fence[(va&0xFFF)/4]=word(i+3);
                if((va&0xFFF)==8) {w3cLastStamp=word(i+3); if(w3cLastStamp==2) assert(w3cRoot==0x1000080000000ULL);}
            } else assert(count==1 && (event==0x19 || event==0x31));
        } else if(op==0x2C) {
            assert(count==1 && word(i)==3 && w3cIdle);
            assert(w3cRoot==(w3cUserRoot|(2ULL<<48)));
            const bool fill=(w3cRegs[0x8C00]&0x80)!=0;
            assert(w3cRegs[0x8C00]==(fill ? 0x07F04B80UL : 0x07F04B00UL));
            assert(w3cRegs[0x8400]==w3cRegs[0x8C00] && w3cRegs[0xACC0]==0xF25C);
            assert(w3cRegs[0x8C17]==0x4B && w3cRegs[0x8C1A]==0 && w3cRegs[0x8C01]==0);
            const ULONG dx=w3cRegs[0x8405],end=w3cRegs[0x8406],width=end-dx+1,sx=w3cRegs[0x8401]>>8;
            assert(dx<16 && width && dx+width<=0x4000 && (end>>16)==0);
            ULONGLONG dst=w3cRegs[0x8C18]|(static_cast<ULONGLONG>(w3cRegs[0x8C19])<<32);
            assert(!(dst&63)); dst+=dx*4;
            ULONGLONG src=0;
            if(!fill) {
                assert(w3cRegs[0xB4C0]==0x50004B && w3cRegs[0xB4C1]==((sx+width)|0x8000) && w3cRegs[0xB4C4]==0);
                assert(sx<16 && sx+width<=0x4000 && w3cRegs[0x8402]==((sx+width-1)<<8));
                assert(!w3cRegs[0x8403] && !w3cRegs[0x8404]);
                src=w3cRegs[0xB4C2]|(static_cast<ULONGLONG>(w3cRegs[0xB4C3])<<32);
                assert(!(src&63)); src+=sx*4;
            }
            for(ULONG x=0;x<width;++x) W3cMemory(dst+4*x)=fill ? w3cRegs[0x8C2C] : W3cMemory(src+4*x);
            ++w3cBlits; w3cDirty=true; w3cIdle=false;
            if(w3cInjectFsr) *w3cInjectFsr|=2;
            if(w3cCpError) *GmuCfgReg(0x201)|=1UL<<9;
        } else assert(false);
        i+=count;
    }
    assert(w3cIdle && !w3cDirty);
    *GmuCfgReg(0x806)=target; *g2Shadow=target; *GmuCfgReg(0x92A)=0; *GmuCfgReg(0x210)=1;
}
inline ULONG GmuMmioRead(volatile ULONG* p) {
    if(D1BandPointer(p)) return *p;
    if(a1Pending!=0xFFFFFFFF && a1Pending==a1ResumeFrame && !a1ResumeUsed) {
        testInterruptTime+=static_cast<ULONGLONG>(a1ResumeDelayUs)*10; a1ResumeUsed=true;
    }
    if(a1Pending!=0xFFFFFFFF && testInterruptTime>=a1Due) A1PeerComplete(a1Pending);
    if(t1Pending && testInterruptTime>=t1Due) T1PeerComplete();
    if(h1Active) H1Drain();
    if(b1Active) B1Drain();
    if(w3PipeTimed) W3PipeTick();
    if(q1Pending && testInterruptTime>=q1Due) Q1PeerComplete(q1PendingFrame);
    if(m1Pending && testInterruptTime>=m1Due) M1PeerComplete();
    if(w1Pending && testInterruptTime>=w1Due) W1PeerComplete(w1PendingPub,w1PendingTarget,w1PendingLast);
    if(g3cPolling && g3cPending) {
        if(p==gPages[2]+0x315 && g3cShowUnmasked && g3cSample>=g3cUnmaskedDelay) *p|=1UL<<20;
        if(p==GmuCfgReg(0x201) && g3cShowStatus && g3cSample>=g3cStatusDelay) *p|=1UL<<20;
    }
    if(dropGxAfterW2 && w2Switches==2 && p==GmuCfgReg(0x210)) gPages[1][0xD0]=0xC0;
    const ULONG value=READ_REGISTER_ULONG(p);
    if(g3cPolling && p==GmuCfgReg(0x201)) ++g3cSample;
    return value;
}
inline void GmuMmioWrite(volatile ULONG* p,ULONG v) {
    if(D1BandPointer(p)) {
        assert(d1Restoring);
        if(static_cast<ULONG>(p-d1Band.data())!=d1RestoreDrop) *p=v;
        return;
    }
    ++gmuWrites;
    assert(p!=GmuCfgReg(0x38)); // MASK is never written, including in G-3c
    if(w3cPeer && p==GmuCfgReg(0x807)) {
        const ULONG pos=*p; *p=v; gPages[2][0x313]=0;
        p1ExtraWords+=(v+4096-pos)%4096; W3cExecute(pos,v); return;
    }
    if(w3PipePeer && p==GmuCfgReg(0x807) && g2Ring[*p]==0x70460004) {
        const ULONG pos=*p,count=(v+4096-pos)%4096;
        const bool trial=g2Ring[(pos+2)%4096]==0x70300004;
        assert(count==5 && g2Ring[(pos+1)%4096]==0x80000004);
        assert(g2Ring[(pos+2)%4096]==(trial ? 0x70300004UL : 0x70300000UL));
        assert(g2Ring[(pos+3)%4096]==0xFFFFFFFF && w3Fence);
        const ULONG seq=g2Ring[(pos+4)%4096];
        *p=v; ++w3Pubs; p1ExtraWords+=5; gPages[2][0x313]=0;
        if(trial) {
            w3Fence[1]=seq; *GmuCfgReg(0x806)=v; *g2Shadow=v; return;
        }
        w3PipePackets.push_back({v,seq}); ++w3PipePosted;
        if(w3PipeTimed) {w3PipeDue=testInterruptTime+static_cast<ULONGLONG>(w3PipeDelayUs)*10; return;}
        if(w3PipeAutoEvery && w3PipePosted%w3PipeAutoEvery==0) W3PipeComplete(w3PipePartial ? w3PipePartial : seq);
        return;
    }
    if(w3Active && (p==GmuCfgReg(0x831) || p==GmuCfgReg(0x801) || p==GmuCfgReg(0x805))) { assert(false); }
    if(w3Active && p==GmuCfgReg(0x807) && g2Ring[*GmuCfgReg(0x806)]==0x70460004) {
        const ULONG pos=*GmuCfgReg(0x806),count=(v+4096-pos)%4096;
        const bool irq=(w3bTrial || w3b1Events) && g2Ring[(pos+1)%4096]==0x80000004;
        const bool trial=irq && g2Ring[(pos+2)%4096]==0x70300004;
        assert(count==5 && g2Ring[(pos+1)%4096]==(irq ? 0x80000004UL : 4UL) && g2Ring[(pos+2)%4096]==(trial ? 0x70300004UL : 0x70300000UL) &&
            g2Ring[(pos+3)%4096]==0xFFFFFFFF && w3Fence);
        assert((*GmuCfgReg(0x801)&0x1FFFF)==0x1FFFF);
        ++w3Pubs; *p=v; gPages[2][0x313]=0;
        if(!w3Hang && !(irq && !trial && w3b1Hang)) {
            w3Fence[trial ? 1 : 0]=g2Ring[(pos+4)%4096]^(w3WrongFence ? 0x100UL : 0UL);
            *g2Shadow=v; *GmuCfgReg(0x806)=v; *GmuCfgReg(0x92A)=0; *GmuCfgReg(0x210)=1;
            p1ExtraWords+=5;
            if (irq && !trial && w3IrqNotify) { w3IrqNotify(g2Ring[(pos+4)%4096]); }
        }
        return;
    }
    // v128: any CP base write after startup is a regression, even while idle.
    if(w2Active && (p==GmuCfgReg(0x831) || p==GmuCfgReg(0x801) || p==GmuCfgReg(0x805))) { assert(false); }
    if(w2Active && p==GmuCfgReg(0x807) && (!w2InSession || g2Ring[*GmuCfgReg(0x806)]==0x70D30004)) {
        if(w2InSession) { w2Switches=0; p1ExtraWords+=(v+4096-*GmuCfgReg(0x806))%4096; } // heartbeats share the ring
        assert((*GmuCfgReg(0x831)&0x1FFFF)==0x1FFFF && (*GmuCfgReg(0x801)&0x1FFFF)==0x1FFFF &&
               (*GmuCfgReg(0x805)&0x1FFFF)==0x1FFFF);
        *p=v; gPages[2][0x313]=0;
        if(!w2Hang) {
            const ULONG first=*GmuCfgReg(0x806),count=(v+4096-first)%4096;
            w2Dwords=count; W2Execute(first,count,true);
            *g2Shadow=v; *GmuCfgReg(0x806)=v; *GmuCfgReg(0x92A)=0;
            *GmuCfgReg(0x210)=1;
        }
        return;
    }
    if(p==GmuCfgReg(0x807) && allowP1Writes && p1Active) {
        const ULONG n=p1Beats,pos=1363+9*n+p1ExtraWords,target=(pos+9)%4096;
        assert(h1Heap && v==target && *GmuCfgReg(0x802)==0x20B && *GmuCfgReg(0x38)==(w3b1Events && *GmuCfgReg(0x38) ? (1UL<<20) : 0UL));
        p1Writes.push_back(v); g2Writes.push_back({0x807,v});
        *p=v; gPages[2][0x313]=0;
        ULONG packet[9]; for(ULONG i=0;i<9;++i) packet[i]=g2Ring[(pos+i)%4096];
        if(packet[3]==0x72) { // P-2 chunk: 114-dword IB inside a 256-aligned heap chunk
            assert(packet[4]==0x70460004 && packet[5]==4 && packet[6]==0x70100400 && packet[7]==0 && packet[8]==(0xA6000000|n));
            const ULONG ibOff=packet[1]-0x70100000; assert(packet[1]>=0x70100200 && ibOff>=0x200 && !((ibOff-0x200)&255) && ibOff+456<=0x40000);
            const ULONG* ib=h1Heap+ibOff/4;
            for(ULONG i=0;i<114;++i) assert(!(ib[i]>=0x70010000 && ib[i]<0x70018000)); // no stale ring address
            assert(ib[76]==0xCAFE001B && ib[112]==0xCAFE001C && ib[49+25]==0x70100404 && ib[85+25]==0x70100408);
            P2Render(ib);
            h1Heap[0x404/4]=ib[76]; h1Heap[0x408/4]=ib[112];
            ULONG fence=0xA6000000|n; if(n==p1BackwardsBeat) fence=0xA6000000; if(n==p1BadFenceBeat) fence=0x12340000|n;
            if(n!=p1NoFenceBeat) h1Heap[0x400/4]=fence;
            *g2Shadow=target; *GmuCfgReg(0x806)=target; *GmuCfgReg(0x92A)=0;
            gPages[8][0x210]=1; gPages[8][0x201]=0; gPages[2][0x30C]=0;
            if(n==p1ErrorBeat) gPages[8][0x201]|=1UL<<9;
            ++p1Beats; return;
        }
        assert(packet[0]==0x70BF8003 && packet[2]==0 && packet[3]==6 && packet[4]==0x70460004 && packet[5]==4);
        assert(packet[6]==0x70100400 && packet[7]==0 && packet[8]==(0xA6000000|n));
        const ULONG ib=packet[1]-0x70100000; assert(packet[1]>=0x70100440 && ib+64<=0x40000 && !(ib&63));
        const ULONG* cmd=h1Heap+ib/4;
        assert(cmd[0]==0x70460004 && cmd[1]==4 && cmd[2]==packet[1]+32 && cmd[3]==0 && cmd[4]==(0xA7000000|n) && cmd[5]==0x70268000 && cmd[8]==0xFFFFFFFF);
        h1Heap[ib/4+8]=n==p1BadSlotBeat ? 0x12345678 : cmd[4]; // the GPU executed this very IB: it wrote the slot inside it
        ULONG fence=0xA6000000|n; if(n==p1BackwardsBeat) fence=0xA6000000; if(n==p1BadFenceBeat) fence=0x12340000|n;
        if(n!=p1NoFenceBeat) h1Heap[0x400/4]=fence;
        *g2Shadow=target; *GmuCfgReg(0x806)=target; *GmuCfgReg(0x92A)=0;
        gPages[8][0x210]=1; gPages[8][0x201]=0; gPages[2][0x30C]=0;
        if(n==p1ErrorBeat) gPages[8][0x201]|=1UL<<9;
        ++p1Beats; return;
    }
    if(p==GmuCfgReg(0x807) && allowB1Writes && b1Active) {
        const ULONG frame=static_cast<ULONG>(b1Jobs.size());
        assert(frame<61 && h1Heap && v==814+9*(frame+1) && *GmuCfgReg(0x802)==0x20B && *GmuCfgReg(0x38)==0);
        b1Writes.push_back(v); g2Writes.push_back({0x807,v});
        *p=v; gPages[2][0x313]=0;
        const ULONG* packet=g2Ring+814+9*frame;
        assert(packet[0]==0x70BF8003 && packet[1]>=0x70100000 && packet[1]<0x70140000 && packet[2]==0 && packet[3]==701);
        assert(packet[4]==0x70460004 && packet[5]==4 && packet[6]==0x701001F8 && packet[7]==0 && packet[8]==(0xA4000000|frame));
        const ULONG ib=packet[1]-0x70100000; assert(ib+2804<=0x40000 && !(ib&63));
        const ULONG* cmd=h1Heap+ib/4;
        const ULONG gate=0xA5000000|(frame>=50 ? 50 : frame>=30 ? 30 : frame>=10 ? 10 : 0);
        assert(cmd[0]==0x70BC8006 && cmd[1]==0x13 && cmd[2]==0x701001FC && cmd[3]==0 && cmd[4]==gate && cmd[5]==0xFFFFFFFF && cmd[6]==16);
        const ULONG b=7; // IB11 group S
        assert(cmd[b+12]==0x70100080 && cmd[b+20]==0x70100080 && cmd[b+23]==0x70100100 && cmd[b+26]==0x70100100);
        assert(cmd[b+30]==0x70100040 && cmd[b+33]==0x70100040 && cmd[b+37]==0x70100180 && cmd[b+40]==0x70100180);
        assert(cmd[58]==0x701001F0 && cmd[63]==0x701001F4 && cmd[60]==0xB2000100 && cmd[65]==0xB2000101);
        assert(cmd[107]==0x180 && cmd[392]==0x180 && cmd[390]==cmd[105]+384 && cmd[105]>=0x70100000);
        for(ULONG i=0;i<701;++i) assert(!(cmd[i]>=0x70010000 && cmd[i]<0x70018000)); // no stale ring address
        const ULONG vb=cmd[105]-0x70100000; assert(vb+768<=0x40000 && !(vb&63));
        if(frame==0) assert(ib==0x400 && vb==0xF00);
        b1Jobs.push_back({frame,ib,vb,v,std::vector<ULONG>(cmd,cmd+701),std::vector<ULONG>(h1Heap+vb/4,h1Heap+vb/4+192)});
        gPages[8][0x210]=1; gPages[8][0x201]=0; gPages[2][0x30C]=0;
        if(frame==b1ErrorAtSubmit) gPages[8][0x201]|=1UL<<9;
        B1Drain();
        const ULONG pending=static_cast<ULONG>(b1Jobs.size())-b1DoneJobs; if(pending>b1MaxPending) b1MaxPending=pending;
        return;
    }
    if(p==GmuCfgReg(0x807) && allowH1Writes && h1Active) {
        const ULONG frame=static_cast<ULONG>(h1Jobs.size());
        assert(frame<61 && h1Heap && v==265+9*(frame+1) && *GmuCfgReg(0x802)==0x20B && *GmuCfgReg(0x38)==0);
        h1Writes.push_back(v); g2Writes.push_back({0x807,v});
        if(frame==h1BadSizeFrame) {*p=v; *g2Shadow=4096; *GmuCfgReg(0x806)=h1ShadowOnly ? 265+9*frame : 4096; gPages[2][0x313]=h1FenceForever ? 1 : 0; return;}
        if(h1FenceForever || h1FenceDrops) {if(h1FenceDrops) --h1FenceDrops; gPages[2][0x313]=1; return;}
        gPages[2][0x313]=0; *p=v;
        const ULONG* packet=g2Ring+265+9*frame;
        assert(packet[0]==0x70BF8003 && packet[1]>=0x70100000 && packet[1]<0x70140000 && packet[2]==0 && packet[3]==107);
        assert(packet[4]==0x70460004 && packet[5]==4 && packet[6]==0x70100008 && packet[7]==0 && packet[8]==(0xA3000000|frame));
        const ULONG ib=packet[1]-0x70100000; assert(ib+428<=0x40000 && !(ib&63));
        const ULONG* cmd=h1Heap+ib/4;
        assert(cmd[12]==0x70100080 && cmd[20]==0x70100080 && cmd[23]==0x70100100 && cmd[26]==0x70100100);
        assert(cmd[30]==0x70100040 && cmd[33]==0x70100040 && cmd[37]==0x70100180 && cmd[40]==0x70100180);
        assert(cmd[74]==0x70100000 && cmd[103]==0x70100004 && cmd[88]==cmd[59]+384 && cmd[59]>=0x70100000);
        const ULONG vb=cmd[59]-0x70100000; assert(vb+768<=0x40000 && !(vb&63));
        if(frame==0) assert(ib==0x400 && vb==0x5C0);
        H1_JOB job={frame,ib,vb,v,testInterruptTime+h1DelayUs*10,std::vector<ULONG>(cmd,cmd+107),std::vector<ULONG>(h1Heap+vb/4,h1Heap+vb/4+192)};
        if(!h1Jobs.empty() && job.Due<h1Jobs.back().Due+h1DelayUs*10) job.Due=h1Jobs.back().Due+h1DelayUs*10;
        h1Jobs.push_back(job); gPages[8][0x210]=1; gPages[8][0x201]=0; gPages[2][0x30C]=0;
        H1Drain(); return;
    }
    if(p==GmuCfgReg(0x807) && allowQ1Writes && q1Active) {
        const ULONG frame=static_cast<ULONG>(q1Frames.size()),target=(3272+9*(frame+1))%4096;
        assert(frame<121 && v==target && *GmuCfgReg(0x802)==0x20B && *GmuCfgReg(0x38)==(w3b1Events && *GmuCfgReg(0x38) ? (1UL<<20) : 0UL));
        q1Writes.push_back(v); g2Writes.push_back({0x807,v});
        if(frame==q1BadSizeFrame) {
            *p=v; *g2Shadow=4096; *GmuCfgReg(0x806)=q1ShadowOnly ? (3272+9*frame)%4096 : 4096;
            gPages[2][0x313]=q1FenceForever ? 1 : 0; return;
        }
        if(q1FenceForever || q1FenceDrops) {if(q1FenceDrops) --q1FenceDrops; gPages[2][0x313]=1; return;}
        gPages[2][0x313]=0;
        const ULONG expected[]={0x70BF8003,0x70017C40,0,107,0x70460004,4,0x700170BC,0,0xA2000000|frame};
        for(ULONG j=0;j<9;++j) assert(g2Ring[(3272+9*frame+j)%4096]==expected[j]);
        // Previous frame's fence must be visible before accepting another VB (including a wrapped WPTR).
        if(frame) assert(g2Ring[0x70BC/4]==(0xA2000000|(frame-1)) && *g2Shadow==(3272+9*frame)%4096);
        std::vector<ULONG> vertices(g2Ring+0x7100/4,g2Ring+0x7400/4); q1Vertices.push_back(vertices);
        q1Frames.push_back(frame); *p=v;
        *GmuCfgReg(0x928)=0x70017C40; *GmuCfgReg(0x929)=0; *GmuCfgReg(0x92A)=107;
        gPages[8][0x210]=1; gPages[8][0x201]=frame==q1ErrorFrame ? (1UL<<9) : 0; gPages[2][0x30C]=0;
        if(frame!=q1StopFrame) {
            if(q1DelayUs) {q1Pending=true; q1PendingFrame=frame; q1Due=testInterruptTime+q1DelayUs*10;}
            else Q1PeerComplete(frame);
        }
        return;
    }
    if(p==GmuCfgReg(0x807) && allowM1Writes && m1Active) {
        assert(v==3272 && *GmuCfgReg(0x802)==0x20B && *GmuCfgReg(0x38)==0);
        m1Writes.push_back(v); g2Writes.push_back({0x807,v});
        if(m1BadSize) {*p=v; *g2Shadow=4096; *GmuCfgReg(0x806)=m1ShadowOnly ? 3095 : 4096; gPages[2][0x313]=m1FenceForever ? 1 : 0; return;}
        if(m1FenceForever || m1FenceDrops) {if(m1FenceDrops) --m1FenceDrops; gPages[2][0x313]=1; return;}
        gPages[2][0x313]=0; *p=v; *GmuCfgReg(0x928)=0x70015B80; *GmuCfgReg(0x929)=0; *GmuCfgReg(0x92A)=45;
        gPages[8][0x210]=1; gPages[8][0x201]=m1ErrorBits; gPages[2][0x30C]=0;
        if(m1Completes) {
            if(m1DelayUs) {m1Pending=true; m1Due=testInterruptTime+m1DelayUs*10;}
            else M1PeerComplete();
        }
        return;
    }
    if(p==GmuCfgReg(0x807) && allowW1Writes && w1Active) {
        assert(*GmuCfgReg(0x802)==0x20B && v<4096 && *GmuCfgReg(0x38)==0);
        w1Writes.push_back(v); g2Writes.push_back({0x807,v});
        const ULONG pub=static_cast<ULONG>(w1Pubs.size()); assert(pub<650);
        if(pub==w1BadSizePub) {
            w1Pubs.push_back(v); *p=v;
            *GmuCfgReg(0x806)=w1ShadowOnly ? w1Cursor : 4096; *g2Shadow=4096;
            gPages[2][0x313]=w1FenceForever ? 1 : 0; return;
        }
        if(w1FenceForever || w1FenceDrops) {if(w1FenceDrops) --w1FenceDrops; gPages[2][0x313]=1; return;}
        gPages[2][0x313]=0;
        const ULONG count=pub<600 ? 1 : 8,first=w1NextPacket,last=first+count-1;
        assert(v==((w1Cursor+count*9)%4096) && first==(pub<600 ? pub : 600+(pub-600)*8));
        for(ULONG i=first;i<=last;++i) {
            const ULONG expected[]={0x70BF8003,0x70016400,0,107,0x70460004,4,0x70017074,0,0xB1000000|i};
            for(ULONG j=0;j<9;++j) assert(g2Ring[(w1Cursor+(i-first)*9+j)%4096]==expected[j]);
            w1ReadPackets.push_back(i);
        }
        w1NextPacket+=count; w1Pubs.push_back(v); *p=v;
        *GmuCfgReg(0x928)=0x70016400; *GmuCfgReg(0x929)=0; *GmuCfgReg(0x92A)=107;
        gPages[8][0x210]=1; gPages[8][0x201]=pub==w1ErrorPub ? (1UL<<9) : 0; gPages[2][0x30C]=0;
        if(pub!=w1StopPub) {
            if(w1DelayUs) {w1Pending=true; w1Due=testInterruptTime+w1DelayUs*10; w1PendingTarget=v; w1PendingLast=last; w1PendingPub=pub;}
            else W1PeerComplete(pub,v,last);
        }
        return;
    }
    if(p==GmuCfgReg(0x807) && v==2287) {
        assert(allowG2Writes && allowT1Writes && z1Authorized && *GmuCfgReg(0x38)==0);
        const ULONG packet[]={0x70BF8003,0x70016400,0,107,0x70460004,4,0x70017070,0,0xCAFE0019};
        const ULONG desc[16]={0x0C006880,0x00040008,0x20002000,0,0x70016C00,0};
        const ULONG sampler[]={0x60920,0x60,0,0};
        assert(std::memcmp(g2Ring+2278,packet,sizeof(packet))==0 && std::memcmp(g2Ring+0x6A80/4,desc,sizeof(desc))==0);
        assert(std::memcmp(g2Ring+0x6AC0/4,sampler,sizeof(sampler))==0 && g2Ring[0x6884/4]==0x13000000);
        assert(g2Ring[0x6400/4+46]==0x23C40000 && g2Ring[0x6400/4+9]==0x85400100);
        for(ULONG i=0;i<32;++i) assert(g2Ring[0x6B00/4+i]==0);
        g2Writes.push_back({0x807,v}); t1Writes.push_back(v);
        if(t1FenceForever || t1FenceDrops) {if(t1FenceDrops) --t1FenceDrops; gPages[2][0x313]=1; return;}
        gPages[2][0x313]=0; *p=v;
        *GmuCfgReg(0x928)=0x70016400; *GmuCfgReg(0x929)=0; *GmuCfgReg(0x92A)=107;
        gPages[8][0x210]=1; gPages[8][0x201]=t1ErrorBits; gPages[2][0x30C]=0;
        if(t1Completes) {
            if(t1DelayUs) {t1Pending=true; t1Due=testInterruptTime+t1DelayUs*10;}
            else T1PeerComplete();
        }
        return;
    }
    if(p==GmuCfgReg(0x807) && v>=118 && v<=2278 && (v-109)%9==0) {
        assert(allowG2Writes && allowA1Writes && z1Authorized && *GmuCfgReg(0x38)==0);
        const ULONG f=(v-109)/9-1;
        const ULONG packet[]={0x70BF8003,0x70015600,0,61,0x70460004,4,0x70017064,0,0xA1000000|f};
        assert(std::memcmp(g2Ring+109+9*f,packet,sizeof(packet))==0 && v<4096);
        assert(g2Ring[0x5600/4]==0x70460001 && g2Ring[0x5600/4+1]==0x31 && g2Ring[0x5600/4+25]==12);
        g2Writes.push_back({0x807,v}); a1Writes.push_back(v);
        if(a1FenceForever || a1FenceDrops) {if(a1FenceDrops) --a1FenceDrops; gPages[2][0x313]=1; return;}
        gPages[2][0x313]=0;
        assert(f==a1Frames.size()); a1Frames.push_back(f);
        a1Vertices.emplace_back(g2Ring+0x58C0/4,g2Ring+0x5980/4);
        a1Vertices.back().insert(a1Vertices.back().end(),g2Ring+0x5AC0/4,g2Ring+0x5B80/4);
        *GmuCfgReg(0x928)=0x70015600; *GmuCfgReg(0x929)=0; *GmuCfgReg(0x92A)=61; *p=v;
        gPages[8][0x210]=1; gPages[8][0x201]=f==a1ErrorFrame ? (1UL<<9) : 0; gPages[2][0x30C]=0;
        if(f!=a1StopFrame) {
            if(a1DelayUs) {a1Pending=f; a1Due=testInterruptTime+a1DelayUs*10;}
            else A1PeerComplete(f);
        }
        return;
    }
    if(p==GmuCfgReg(0x807) && v==109) {
        assert(allowG2Writes && allowV1Writes && z1Authorized && *GmuCfgReg(0x38)==0);
        const ULONG packet[]={0x70BF8003,0x70015100,0,115,0x70460004,4,0x70017058,0,0xCAFE0014};
        const ULONG fs[32]={0x2000,0x47308B04,0,0x500,0,0x03000000};
        assert(std::memcmp(g2Ring+100,packet,sizeof(packet))==0 && std::memcmp(g2Ring+0x5400/4,fs,sizeof(fs))==0);
        assert(g2Ring[0x5100/4+72]==135 && g2Ring[0x5100/4+74]==0x71008A00 && g2Ring[0x5100/4+103]==0x71009AC0);
        assert(g2Ring[0x5100/4+77]==0x84 && g2Ring[0x5100/4+79]==3 && g2Ring[0x5100/4+106]==0x84);
        assert(g2Ring[0x5480/4]==0x44070000 && g2Ring[0x5500/4]==0x44090000);
        g2Writes.push_back({0x807,v}); v1Writes.push_back(v);
        if(v1FenceForever || v1FenceDrops) {
            if(v1FenceDrops) --v1FenceDrops;
            gPages[2][0x313]=1; return;
        }
        gPages[2][0x313]=0;
        *GmuCfgReg(0x928)=0x70015100; *GmuCfgReg(0x929)=0; *GmuCfgReg(0x92A)=115;
        if(v1Completes) {
            for(ULONG y=1072;y<1328;++y) if(v1Odd || !(y&1)) for(ULONG x=412;x<668;++x) {
                ULONG color=0; if(V1PeerColor(x,(y-1072)/2,&color)) D1BandBuf()[(y*4320+x*4-0x462000)/4]=color;
            }
            if(v1BadCore<d1Band.size()) D1BandBuf()[v1BadCore]=0;
            if(v1Outside) D1BandBuf()[(1072*4320+411*4-0x462000)/4]^=1;
            if(v1CoreOut) D1BandBuf()[(1072*4320+412*4-0x462000)/4]^=1;
            if(v1EdgeOnly) D1BandBuf()[(1072*4320+540*4-0x462000)/4]=0x12345678;
            if(v1Scatter<0x8000) g2Ring[v1Scatter/4]=0xFF123456;
            if(v1Fences&1) g2Ring[0x7050/4]=0xCAFE0012;
            if(v1Fences&2) g2Ring[0x7054/4]=0xCAFE0013;
            if(v1Fences&4) g2Ring[0x7058/4]=0xCAFE0014;
            *g2Shadow=109; *GmuCfgReg(0x806)=v1BadRptr ? 108 : 109; *GmuCfgReg(0x92A)=0;
        }
        gPages[8][0x210]=g2RbbmBusy ? 2 : 1; gPages[8][0x201]=v1ErrorBits|(g2Hang ? (1UL<<23) : 0);
        gPages[2][0x30C]=g2GmuBusy ? (1UL<<23) : 0; *p=v; return;
    }
    if(p==GmuCfgReg(0x807) && v==100) {
        assert(allowG2Writes && allowD1Writes && z1Authorized && *GmuCfgReg(0x38)==0);
        const ULONG packet[]={0x70BF8003,0x70014500,0,72,0x70460004,4,0x7001704C,0,0xCAFE0011};
        const ULONG fs[32]={0,0x204CC000,0x3E4CCCCD,0x204CC001,0x3F800000,0x204CC002,
                            0x3F800000,0x204CC003,0,0x500,0,0x03000000};
        assert(std::memcmp(g2Ring+91,packet,sizeof(packet))==0 && std::memcmp(g2Ring+0x4A00/4,fs,sizeof(fs))==0);
        assert(g2Ring[0x4500/4+29]==135 && g2Ring[0x4500/4+31]==0x71008A00 && g2Ring[0x4500/4+60]==0x71009AC0);
        assert(g2Ring[0x4500/4+33]==0x70388003 && g2Ring[0x4500/4+62]==0x70388003);
        g2Writes.push_back({0x807,v}); d1Writes.push_back(v);
        if(d1FenceForever || d1FenceDrops) {
            if(d1FenceDrops) --d1FenceDrops;
            gPages[2][0x313]=1; return;
        }
        gPages[2][0x313]=0;
        *GmuCfgReg(0x928)=0x70014500; *GmuCfgReg(0x929)=0; *GmuCfgReg(0x92A)=72;
        if(d1Completes) {
            for(ULONG y=1072;y<1328;++y) if(d1Odd || !(y&1)) for(ULONG x=412;x<668;++x)
                D1BandBuf()[(y*4320+x*4-0x462000)/4]=0xFFFF3300;
            if(d1Outside) D1BandBuf()[(1072*4320+411*4-0x462000)/4]^=1;
            if(d1Fences) {g2Ring[0x7044/4]=0xCAFE000F; g2Ring[0x7048/4]=0xCAFE0010; g2Ring[0x704C/4]=0xCAFE0011;}
            *g2Shadow=100; *GmuCfgReg(0x806)=100; *GmuCfgReg(0x92A)=0;
        }
        gPages[8][0x210]=g2RbbmBusy ? 2 : 1; gPages[8][0x201]=d1ErrorBits|(g2Hang ? (1UL<<23) : 0);
        gPages[2][0x30C]=g2GmuBusy ? (1UL<<23) : 0; *p=v; return;
    }
    if(p==GmuCfgReg(0x807) && v==91) {
        assert(allowG2Writes && allowR1Writes && z1Authorized && *GmuCfgReg(0x38)==0);
        const ULONG packet[]={0x70BF8003,0x70014000,0,314,0x70460004,4,0x70017040,0,0xCAFE000E};
        const ULONG vs[32]={0,0,0,0x03000000};
        const ULONG fs[32]={0x3F800000,0x204CC000,0x3E4CCCCD,0x204CC001,0,0x204CC002,
                            0,0x204CC003,0,0x500,0,0x03000000};
        const ULONG vb[]={0x40800000,0x40800000,0,0x3F800000,0x41400000,0x41400000,0,0x3F800000};
        assert(std::memcmp(g2Ring+82,packet,sizeof(packet))==0 && std::memcmp(g2Ring+0x4800/4,vs,sizeof(vs))==0);
        assert(std::memcmp(g2Ring+0x4880/4,fs,sizeof(fs))==0 && std::memcmp(g2Ring+0x4900/4,vb,sizeof(vb))==0);
        assert(g2Ring[0x4000/4+304]==0x70388003 && g2Ring[0x4000/4+308]==0x70460004 && g2Ring[0x4000/4+313]==0x70268000);
        g2Writes.push_back({0x807,v}); r1Writes.push_back(v);
        if(r1FenceForever || r1FenceDrops) {
            if(r1FenceDrops) --r1FenceDrops;
            gPages[2][0x313]=1; return;
        }
        gPages[2][0x313]=0;
        *GmuCfgReg(0x928)=0x70014000; *GmuCfgReg(0x929)=0; *GmuCfgReg(0x92A)=314;
        if(r1Completes) {
            if(r1Draw) for(ULONG y=4;y<r1RectEnd;++y) for(ULONG x=4;x<r1RectEnd;++x) g2Ring[0x4C00/4+y*16+x]=r1Color;
            if(r1BadPixel<256) g2Ring[0x4C00/4+r1BadPixel]=0;
            if(r1BadSentinel<16) g2Ring[0x5000/4+r1BadSentinel]=0;
            if(r1Scatter<0x8000) g2Ring[r1Scatter/4]=r1Color;
            if(r1Ccu) g2Ring[0x703C/4]=0xCAFE000D;
            if(r1Event) g2Ring[0x7040/4]=0xCAFE000E;
            *g2Shadow=91; *GmuCfgReg(0x806)=r1BadRptr ? 90 : 91; *GmuCfgReg(0x92A)=0;
        }
        gPages[8][0x210]=g2RbbmBusy ? 2 : 1; gPages[8][0x201]=r1ErrorBits|(g2Hang ? (1UL<<23) : 0);
        gPages[2][0x30C]=g2GmuBusy ? (1UL<<23) : 0; *p=v; return;
    }
    if(p==GmuCfgReg(0x807) && v==82) {
        assert(allowG2Writes && allowS1Writes && z1Authorized && *GmuCfgReg(0x38)==0);
        const ULONG packet[]={0x70BF8003,0x70016300,0,53,0x70460004,4,0x70017038,0,0xCAFE000C};
        const ULONG shader[32]={0x70017C00,0x204CC000,0,0x204CC001,0xC0DE5EED,0x204CC004,
                              0,0x500,0x01800008,0xC0C60100,0,0x03000000};
        assert(std::memcmp(g2Ring+73,packet,sizeof(packet))==0 && std::memcmp(g2Ring+0x6800/4,shader,sizeof(shader))==0);
        // Check key protocol fields without pretending to execute the shader ISA on the host.
        assert(g2Ring[0x6300/4+0]==0x40AB0001 && g2Ring[0x6300/4+29]==0x70348003);
        assert(g2Ring[0x6300/4+47]==0x70B30004 && g2Ring[0x6300/4+52]==0x70268000);
        g2Writes.push_back({0x807,v}); s1Writes.push_back(v);
        if(s1FenceForever || s1FenceDrops) {
            if(s1FenceDrops) --s1FenceDrops;
            gPages[2][0x313]=1; return;
        }
        gPages[2][0x313]=0;
        *GmuCfgReg(0x928)=0x70016300; *GmuCfgReg(0x929)=0; *GmuCfgReg(0x92A)=53;
        if(s1Completes) {
            if(s1Store) g2Ring[0x7C00/4]=0xC0DE5EED;
            if(s1BadGuard<16) g2Ring[0x7C00/4+s1BadGuard]=0;
            if(s1Scatter<0x8000) g2Ring[s1Scatter/4]=0xC0DE5EED;
            if(s1Event) g2Ring[0x7038/4]=0xCAFE000C;
            *g2Shadow=82; *GmuCfgReg(0x806)=s1BadRptr ? 81 : 82; *GmuCfgReg(0x92A)=0;
        }
        gPages[8][0x210]=g2RbbmBusy ? 2 : 1; gPages[8][0x201]=s1ErrorBits|(g2Hang ? (1UL<<23) : 0);
        gPages[2][0x30C]=g2GmuBusy ? (1UL<<23) : 0; *p=v; return;
    }
    if(p==GmuCfgReg(0x807) && v==73) {
        assert(allowG2Writes && allowZ1Writes && z1Authorized && *GmuCfgReg(0x38)==0);
        const ULONG packet[]={0x70E60001,0,0x70268000,0x70BF8003,0x70016100,0,36,0x70460004,4,0x70017034,0,0xCAFE000B};
        assert(std::memcmp(g2Ring+61,packet,sizeof(packet))==0);
        g2Writes.push_back({0x807,v}); z1Writes.push_back(v); gPages[2][0x313]=0;
        if(z1Completes) {
            if(z1Fill) for(ULONG i=0;i<256;++i) g2Ring[0x7400/4+i]=0x78563412;
            if(z1Event) g2Ring[0x7034/4]=0xCAFE000B;
            *g2Shadow=73; *GmuCfgReg(0x806)=73; *GmuCfgReg(0x928)=0x70016100; *GmuCfgReg(0x92A)=0;
        }
        gPages[8][0x210]=g2RbbmBusy ? 2 : 1; gPages[8][0x201]=g2Hang ? (1UL<<23) : 0;
        gPages[2][0x30C]=g2GmuBusy ? (1UL<<23) : 0; *p=v; return;
    }
    if(p==GmuCfgReg(0x37)) {
        assert(allowG3cWrites && v==(1UL<<20) && !g3cWrites.empty());
        g3cClearWrites.push_back(v);
        if(!g3cIgnoreClear) {
            *GmuCfgReg(0x201)&=~(1UL<<20); gPages[2][0x315]&=~(1UL<<20); g3cPending=false;
        }
        *p=v; return;
    }
    if(p==GmuCfgReg(0x808) || p==GmuCfgReg(0x807)) {
        assert(allowG2Writes); const ULONG reg=p==GmuCfgReg(0x808) ? 0x808 : 0x807;
        g2Writes.push_back({reg,v});
        assert(reg==0x808 ? v==1 : (v==9 || (allowG3Writes && v==20) || (allowG3bWrites && v==25) ||
                                  (allowG3cWrites && v==30) || (allowG4Writes && v==39) || (allowG5Writes && v==48) || (allowG5bWrites && v==61)));
        if(reg==0x807) {
            const ULONG packet[]={0x70C80008,0x2F,3,0x20000000,0,0,0,0,0};
            assert(g2Ring && g2Shadow && std::memcmp(g2Ring,packet,sizeof(packet))==0);
            if(v==20 || v==25 || v==30 || v==39 || v==48 || v==61) {
                const ULONG extra[]={0x48088501,0xCAFE0001,0x703D8003,0x70017000,0,0xCAFE0002,
                                     0x703E8003,0x00040885,0x70017008,0,0x70268000};
                assert(std::memcmp(g2Ring+9,extra,sizeof(extra))==0);
                if(v==20) g3Writes.push_back(v);
            }
            if(v==25 || v==30 || v==39 || v==48 || v==61) {
                const ULONG event[]={0x70460004,4,0x70017010,0,0xCAFE0003};
                assert(std::memcmp(g2Ring+20,event,sizeof(event))==0);
                if(v==25) g3bWrites.push_back(v);
            }
            if(v==30 || v==39 || v==48 || v==61) {
                const ULONG irqEvent[]={0x70460004,0x80000004,0x70017018,0,0xCAFE0004};
                assert(std::memcmp(g2Ring+25,irqEvent,sizeof(irqEvent))==0 && *GmuCfgReg(0x38)==0);
                if(v==30) g3cWrites.push_back(v);
            }
            if(v==39 || v==48 || v==61) {
                const ULONG ib[]={0x48088601,0xCAFE0005,0x703D8003,0x70017020,0,0xCAFE0006};
                const ULONG call[]={0x70BF8003,0x70016000,0,6,0x70460004,4,0x70017024,0,0xCAFE0007};
                assert(std::memcmp(g2Ring+0x6000/4,ib,sizeof(ib))==0 && std::memcmp(g2Ring+30,call,sizeof(call))==0);
                if(v==39) g4Writes.push_back(v);
            }
            if(v==48 || v==61) {
                const ULONG ib[]={0x70460001,25,0x70460001,24,0x70268000,0x408E0701,0x10000000,
                    0x488C0101,0,0x408C0001,0x10F03080,0x48840001,0x10F03080,0x48ACC001,0xF180,
                    0x408C1704,0x30,0x70017400,0,1,0x488C2C04,0x12,0x34,0x56,0x78,
                    0x48840502,0,0xF000F,0x702C0001,3,0x70460004,29,0x70017028,0,0xCAFE0008,0x70268000};
                const ULONG call[]={0x70BF8003,0x70016100,0,36,0x70460004,4,0x7001702C,0,0xCAFE0009};
                assert(std::memcmp(g2Ring+0x6100/4,ib,sizeof(ib))==0 && std::memcmp(g2Ring+39,call,sizeof(call))==0);
                if(v==48) g5Writes.push_back(v);
            }
            if(v==61) {
                const ULONG ib[]={0x70460001,49,0x70268000,0x408E0401,0x04100000,0x408E0101,0,0x400E1201,1,0x70268000};
                const ULONG call[]={0x70BF8003,0x70016200,0,10,0x70BF8003,0x70016100,0,36,0x70460004,4,0x70017030,0,0xCAFE000A};
                assert(std::memcmp(g2Ring+0x6200/4,ib,sizeof(ib))==0 && std::memcmp(g2Ring+48,call,sizeof(call))==0);
                g5bWrites.push_back(v);
            }
            ULONG& drops=v==61 ? g5bFenceDrops : (v==48 ? g5FenceDrops : (v==39 ? g4FenceDrops : (v==30 ? g3cFenceDrops : (v==25 ? g3bFenceDrops : (v==20 ? g3FenceDrops : g2FenceDrops)))));
            if((v==61 ? g5bFenceForever : (v==48 ? g5FenceForever : (v==39 ? g4FenceForever : (v==30 ? g3cFenceForever : (v==25 ? g3bFenceForever : (v==20 ? g3FenceForever : g2FenceForever)))))) || drops!=0) {
                if(drops!=0) --drops;
                gPages[2][0x313]=1; return;
            }
            gPages[2][0x313]=0;
            if(v==9 && g2Completes) { *g2Shadow=9; *GmuCfgReg(0x806)=9; }
            if(v==20 && g3Completes) {
                ULONG* data=g2Ring+0x7000/4;
                if(g3Scratch) *GmuCfgReg(0x885)=0xCAFE0001;
                if(g3Mem) data[0]=0xCAFE0002;
                if(g3Reg) data[2]=*GmuCfgReg(0x885);
                if(g3BadGuard1) data[1]=0;
                if(g3BadGuard3) data[3]=0;
                *g2Shadow=20; *GmuCfgReg(0x806)=20;
            }
            if(v==25 && g3bCompletes) {
                ULONG* data=g2Ring+0x7000/4;
                if(g3bEvent) data[4]=0xCAFE0003;
                if(g3bBadGuard) data[5]=0;
                for(ULONG i=0;i<4;++i) if(g3bDamage&(1UL<<i)) data[i]^=1;
                *g2Shadow=25; *GmuCfgReg(0x806)=25;
            }
            if(v==30 && g3cCompletes) {
                ULONG* data=g2Ring+0x7000/4;
                if(g3cEvent) data[6]=0xCAFE0004;
                if(g3cBadGuard) data[7]=0;
                for(ULONG i=0;i<6;++i) if(g3cDamage&(1UL<<i)) data[i]^=1;
                *g2Shadow=30; *GmuCfgReg(0x806)=30; g3cPending=true;
                if(g3cShowUnmasked && g3cUnmaskedDelay==0) gPages[2][0x315]|=1UL<<20;
            }
            if(v==39) {
                *GmuCfgReg(0x928)=0x70016000; *GmuCfgReg(0x929)=0; *GmuCfgReg(0x92A)=6;
                if(g4Completes) {
                    ULONG* data=g2Ring+0x7000/4;
                    if(g4Scratch) *GmuCfgReg(0x886)=0xCAFE0005;
                    if(g4Mem) data[8]=0xCAFE0006;
                    if(g4Event) data[9]=0xCAFE0007;
                    for(ULONG i=0;i<8;++i) if(g4Damage&(1UL<<i)) data[i]^=1;
                    for(ULONG i=0;i<2;++i) if(g4BadGuards&(1UL<<i)) data[10+i]=0;
                    if(g4Scratch2Damage) *GmuCfgReg(0x885)^=1;
                    *g2Shadow=39; *GmuCfgReg(0x806)=39; *GmuCfgReg(0x92A)=0;
                }
            }
            if(v==48) {
                *GmuCfgReg(0x928)=0x70016100; *GmuCfgReg(0x929)=0; *GmuCfgReg(0x92A)=36;
                if(g5Completes) {
                    *GmuCfgReg(0x8E07)=0x10000000;
                    if(g5Fill) for(ULONG i=0;i<256;++i) g2Ring[0x7400/4+i]=g5Color;
                    if(g5BadPixel<256) g2Ring[0x7400/4+g5BadPixel]=0;
                    if(g5BadSentinel<16) g2Ring[0x7800/4+g5BadSentinel]=0;
                    if(g5Flush) g2Ring[0x7028/4]=0xCAFE0008;
                    if(g5Event) g2Ring[0x702C/4]=0xCAFE0009;
                    *g2Shadow=48; *GmuCfgReg(0x806)=g5BadRptr ? 47 : 48; *GmuCfgReg(0x92A)=0;
                }
            }
            if(v==61) {
                *GmuCfgReg(0x928)=0x70016200; *GmuCfgReg(0x929)=0; *GmuCfgReg(0x92A)=10;
                if(g5bCompletes) {
                    *GmuCfgReg(0x8E04)=0x04100000; *GmuCfgReg(0x8E01)=0; *GmuCfgReg(0xE12)=1;
                    *GmuCfgReg(0x928)=0x70016100; *GmuCfgReg(0x8E07)=0x10000000;
                    if(g5bFill) for(ULONG i=0;i<256;++i) g2Ring[0x7400/4+i]=0x78563412;
                    if(g5bBadSentinel<16) g2Ring[0x7800/4+g5bBadSentinel]=0;
                    g2Ring[0x7028/4]=0xCAFE0008;
                    if(g5bEvent) g2Ring[0x7030/4]=0xCAFE000A;
                    *g2Shadow=61; *GmuCfgReg(0x806)=g5bBadRptr ? 60 : 61; *GmuCfgReg(0x92A)=0;
                }
            }
            gPages[8][0x210]=g2RbbmBusy ? 2 : 1;
            const ULONG other=(v==30 || v==39 || v==48 || v==61) ? gPages[8][0x201] : 0;
            gPages[8][0x201]=other | (g2Hang ? (1UL<<23) : 0) |
                            (v==61 ? g5bErrorBits : (v==48 ? g5ErrorBits : (v==39 ? g4ErrorBits : (v==30 ? g3cErrorBits : (v==25 ? g3bErrorBits : (v==20 ? g3ErrorBits : 0))))));
            if(v==30 && g3cCompletes && g3cShowStatus && g3cStatusDelay==0) gPages[8][0x201]|=1UL<<20;
            gPages[2][0x30C]=g2GmuBusy ? (1UL<<23) : 0;
        }
    }
    assert(p!=GmuCfgReg(0x885)); // scratch must be written by the packet peer, never by the CPU driver
    assert(p!=GmuCfgReg(0x886)); // G-4 scratch[3] is also written only by CP
    assert(p!=GmuCfgReg(0x8E07)); // G-5 CCU configuration is written only by the IB, never by the CPU
    assert(p!=GmuCfgReg(0x8E04) && p!=GmuCfgReg(0x8E01) && p!=GmuCfgReg(0xE12)); // G-5b magic writes are CP-only
    for(ULONG i=0;i<7;++i) if(p==GmuCfgReg(g1Dwords[i])) {
        assert(allowG1Writes); g1Writes.push_back({g1Dwords[i],v});
        if(g1Dwords[i]==failG1Dword) return;
        break;
    }
    if(p==GmuCfgReg(0x98D)) {
        assert(allowStageFWrite); stageFWrites.push_back(v);
        if(ignoreStageFWrite) return;
    }
    for(ULONG reg=0x878;reg<=0x87E;++reg) assert(p!=GmuCfgReg(reg));
    for(ULONG i=0;i<47;++i) {
        const ULONG reg=GmuStageEReg(i);
        if(p==GmuCfgReg(reg)) {
            stageEWrites.push_back({reg,v});
            if(reg==failStageEDword) return;
            break;
        }
    }
    for(ULONG i=0;i<RTL_NUMBER_OF(cfgDwords);++i) if(p==GmuCfgReg(cfgDwords[i])) {
        cfgWrites.push_back({cfgDwords[i],v});
        if(cfgDwords[i]==failCfgDword) return;
        break; // QOS occurs twice in the table, but this is one write
    }
    const ULONG hw=HwcgDword(p);
    if(hw!=0xFFFFFFFF) {
        hwcgWrites.push_back({hw,v});
        if(hw==failHwcgDword || (hw==0x1A880 && (v&1) && failHwcgSpSet)) return;
    }
    for(ULONG i=0;i<RTL_NUMBER_OF(addrDwords);++i) if(p==GmuAddrReg(i)) {
        assert(v==1); addrWrites.push_back(addrDwords[i]);
        if(i!=failAddrWrite) *p=v;
        return;
    }
    for(ULONG i=0;i<4;++i) if(p==secvidPage+i) {
        secvidWrites.push_back(i);
        if(i!=failSecvidOffset) *p=v;
        return;
    }
    if(p==gPages[1] && v==1 && resetFails) return;
    if(v==0 && ((p==gPages[6]+0x45 && failCxHaltClear) || (p==gPages[8]+0x16 && failRbbmHaltClear))) return;
    if(p==gPages[5]+4) { *p=(v&~0x0001FFFFUL)|(*p&0x0001FFFFUL); return; } // STATUS0 bits 0..16 are RO status/sleep bits
    *p=v;
    if ((p==cc+0x1120/4 || p==cc+0x117C/4) && (v&1)) { *p=v&~1UL; } // RCG UPDATE self-clears
    if(p==gPages[1] && v==0 && bootCompletes) {
        gPages[1][0x1C]=0x100; gPages[1][0xEC]=0xF;
    }
    // Minimal firmware peer for the existing host smoke tests; no hardware access.
    if(p==gPages[1]+0x186 && v==1) gPages[1][0x180]=1;
    if(p==gPages[1]+0x191) gPages[1][0x192]&=~v;
    if(p==gPages[1]+0x194 && v==0x40000000UL) {
        gPages[1][0x192]|=0x80000000UL;
        cc[0x100C/4]=(cc[0x100C/4]&~1UL)|0x80000000UL;
        gPages[1][0xD0]=0; gPages[1][0xEC]=0;
    }
    if(p==gPages[6]+0x45) {
        haltWrites.push_back(v);
        gPages[6][0x46]=(dropDrainAck && v==2) ? 0 : (dropHaltAck && v==3) ? 2 : v;
    }
    if(p==gPages[8]+0x16) gPages[8][0x17]=v;
    if(p==gPages[2]+0x307 && v==1) {
        gPages[5][4]|=1UL<<16; gPages[5][0x101]=1; // sleeping RSCC remains busy after REQ clears
    }
    if(p==gPages[2]+0x307 && v==(1UL<<1)) {
        // Real SM7325 hardware requires RSCC microcode, PDC_ENABLE (STATUS0 bit24), and GMU_RPMH_CTRL=0xF11 before wake.
        assert((gPages[5][4]&0x01000000UL)!=0 && gPages[5][0x180]==0xEAAAE5A0UL && gPages[1][0xE8]==0xF11UL);
        if(!rsccWakeFails) {
            gPages[2][0x308]|=(1UL<<1);
            gPages[5][4]&=~(1UL<<16);
            gPages[5][0x101]=0;
        }
    }
    if(p==gPages[2]+0x307 && v==0) {
        gPages[2][0x308]&=~(1UL<<1);
    }
    if(p==gPages[1]+0x194 && v==1 && hfiMemory) {
        ULONG* cmd=hfiMemory+6; ULONG* rsp=hfiMemory+18;
        const ULONG header=hfiMemory[0x400+cmd[10]], w=rsp[11];
        if((header&0xFF)==33) {
            ++slumberCalls;
            assert(gPages[6][0x45]==0 && gPages[6][0x46]==0);
            if(dropSlumber) return;
        }
        ULONG* data=hfiMemory+0x800;
        data[w]=(1UL<<16)|(3UL<<8)|126;
        data[(w+1)&0x3FF]=header; data[(w+2)&0x3FF]=0; data[(w+3)&0x3FF]=0xFAFAFAFA;
        cmd[10]=cmd[11]; rsp[11]=(w+4)&0x3FF; gPages[1][0x192]|=1;
        if((header&0xFF)==33 && !g2KeepGxOn) {
            cc[0x100C/4]=(cc[0x100C/4]&~0x80000000UL)|1;
            gPages[1][0xD0]=0xC0; gPages[1][0xEC]=0xF;
        }
    }
}
inline NTSTATUS GmuDword(HANDLE,const wchar_t* name,ULONG v) {
    const bool stepName=std::wcscmp(name,L"EpiGpuProbeStep")==0 || std::wcscmp(name,L"GpuSessionStep")==0;
    if(std::wcscmp(name,L"EpiGpuProbeStep")==0) {
        if(v==0x2003 && allowH1Writes) h1Active=true;
        if(v==0x2103 && allowB1Writes) b1Active=true;
        if(v>=0x2040 && v<=0x2043) {h1Progress.push_back(v); if(v==0x2040 && h1InitialFence!=0xFFFFFFFF) h1Heap[2]=h1InitialFence;}
        if(v==0x1F03 && allowQ1Writes) q1Active=true;
        if(v>=0x1F40 && v<=0x1F47) q1Progress.push_back(v);
        if(v==0x1E03 && allowM1Writes) m1Active=true;
        if(v==0x1D03 && allowW1Writes) w1Active=true;
        if(v>=0x1D40 && v<=0x1D4A) w1Progress.push_back(v);
        if(v>=0x1B40 && v<=0x1B4F) {
            a1Progress.push_back(v);
            testInterruptTime+=static_cast<ULONGLONG>(a1ProgressDelayUs)*10;
        }
        if(v==0x1931 || v==0x1A31 || v==0x1B31 || v==0x1C31 || v==0x1D31 || v==0x1E31 || v==0x1F31 || v==0x2031 || v==0x2131) d1Restoring=true;
        if(v==g3cMaskChangeStep) *GmuCfgReg(0x38)=1;
        if(v==0x1009) { g3cPolling=true; g3cSample=0; }
        if(v==0x100A) g3cPolling=false;
    }
    if(stepName && v==0x2306) d1Restoring=true; // P-2 self-test: the CPU puts the saved screen values back
    if(stepName && v==dropGxAtStep) gPages[1][0xD0]=0xC0;
    if(stepName && v==failGmuStep) return STATUS_IO_DEVICE_ERROR;
    if(stepName) stepHistory.push_back({name,v});
    diagnostics[name]=v; return 0;
}
static std::vector<std::vector<UCHAR>> zapQuerySnapshots;
static std::vector<std::vector<UCHAR>> w2FaultSnapshots;
static std::vector<UCHAR> smmuIdSnapshotSaved;
static ULONG failW2FaultSaveAt=0xFFFFFFFF;
static ULONG failZapQuerySave=0xFFFFFFFF;
inline NTSTATUS EpiSetValue(HANDLE,const wchar_t* name,ULONG,const void* value,ULONG size) {
    if(std::wcscmp(name,L"GpuSmmuIdSnapshot")==0) {
        smmuIdSnapshotSaved.clear();
        if(value && size) {
            const UCHAR* p=static_cast<const UCHAR*>(value); smmuIdSnapshotSaved.assign(p,p+size);
        }
    }
    if(std::wcscmp(name,L"GpuGmuA1Timing")==0 && value && size) {
        assert(size==sizeof(a1TimingSnapshot)); std::memcpy(a1TimingSnapshot,value,size);
    }
    if(std::wcscmp(name,L"GpuWddmMmuFault")==0 && value && size) {
        if(w2FaultSnapshots.size()==failW2FaultSaveAt) return STATUS_IO_DEVICE_ERROR;
        const UCHAR* p=static_cast<const UCHAR*>(value); w2FaultSnapshots.emplace_back(p,p+size);
    }
    if(std::wcscmp(name,L"GpuWddmMmuCp")==0 && dropGxAtCpSave) gPages[1][0xD0]=0xC0;
    if(std::wcscmp(name,L"GpuGmuH1")==0 && value && size && h1SaveFails) return STATUS_IO_DEVICE_ERROR;
    if(std::wcscmp(name,L"GpuGmuB1")==0 && value && size && b1SaveFails) return STATUS_IO_DEVICE_ERROR;
    if(std::wcscmp(name,L"GpuGmuQ1")==0 && value && size && q1SaveFails) return STATUS_IO_DEVICE_ERROR;
    if(std::wcscmp(name,L"GpuGmuM1")==0 && value && size && m1SaveFails) return STATUS_IO_DEVICE_ERROR;
    if(std::wcscmp(name,L"GpuGmuW1")==0 && value && size && w1SaveFails) return STATUS_IO_DEVICE_ERROR;
    if(std::wcscmp(name,L"GpuGmuT1")==0 && value && size && t1SaveFails) return STATUS_IO_DEVICE_ERROR;
    if(std::wcscmp(name,L"GpuGmuA1")==0 && value && size && a1SaveFails) return STATUS_IO_DEVICE_ERROR;
    if(std::wcscmp(name,L"GpuGmuV1")==0 && value && size && v1SaveFails) return STATUS_IO_DEVICE_ERROR;
    if(std::wcscmp(name,L"GpuZapQuery")==0 && value && size) {
        if(zapQuerySnapshots.size()==failZapQuerySave) {failZapQuerySave=0xFFFFFFFF; return STATUS_IO_DEVICE_ERROR;}
        const UCHAR* p=static_cast<const UCHAR*>(value); zapQuerySnapshots.emplace_back(p,p+size);
    }
    return 0;
}
inline void* GmuAlloc(SIZE_T n,PHYSICAL_ADDRESS,PHYSICAL_ADDRESS,PHYSICAL_ADDRESS,int) {
    if(FailAllocation()) return nullptr;
    void* p=_aligned_malloc(n,4096); if(p) {allocations[p]=nextPa; nextPa+=(n+4095)&~4095ULL;} return p;
}
inline void GmuFree(void* p,SIZE_T,int) { assert(allocations.erase(p)==1); _aligned_free(p); }
#define MmMapIoSpaceEx GmuMap
#define MmUnmapIoSpace GmuUnmap
#define WRITE_REGISTER_ULONG GmuMmioWrite
#define READ_REGISTER_ULONG GmuMmioRead
#define EpiSetDword GmuDword
#define MmAllocateContiguousMemorySpecifyCache GmuAlloc
#define MmFreeContiguousMemorySpecifyCache GmuFree

static ULONG gmuPerfLevelOverride = 0xFFFFFFFFUL;
inline ULONG EpiQueryDword(HANDLE, const wchar_t* name, ULONG def) {
    if (std::wcscmp(name, L"EpiGpuPerfLevel") == 0 && gmuPerfLevelOverride != 0xFFFFFFFFUL) return gmuPerfLevelOverride;
    return def;
}
#ifndef KernelMode
#define KernelMode 0
#endif
using LARGE_INTEGER = PHYSICAL_ADDRESS;
inline NTSTATUS KeDelayExecutionThread(int, BOOLEAN, LARGE_INTEGER* interval) {
    if (interval && interval->QuadPart < 0) testInterruptTime += static_cast<ULONGLONG>(-interval->QuadPart);
    return 0;
}

static ULONG gmuW5IrqArms = 0, gmuW5IrqDisarms = 0, gmuW5IrqWaits = 0;
inline VOID EpiGpuIrqW5Arm() { ++gmuW5IrqArms; }
inline VOID EpiGpuIrqW5Disarm() { ++gmuW5IrqDisarms; }
inline VOID EpiGpuIrqW5Wait(ULONG ms) { ++gmuW5IrqWaits; testInterruptTime += static_cast<ULONGLONG>(ms) * 10000ULL; }

#ifndef STATUS_DEVICE_NOT_READY
#define STATUS_DEVICE_NOT_READY (-11)
#endif
