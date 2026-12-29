// SPDX-License-Identifier: MIT
// SM 6.0 compute shader for epid3d12demo (compiled to DXIL with dxc.exe).

RWStructuredBuffer<uint> OutBuf : register(u0);

[numthreads(64, 1, 1)]
void CSMain(uint3 dtid : SV_DispatchThreadID) {
    uint idx = dtid.x;
    if (idx < 1024u) {
        OutBuf[idx] = (idx * 0x01010101u) ^ 0xA55A1234u;
    }
}
