// SPDX-License-Identifier: MIT
// Epinephrine Vulkan-backed D3D11 UMD (epiumd_vk.dll) - VideoProcessorBlt NV12/RGB shader.
// Compiled offline with EWDK fxc.exe into epiumd_vk_video_shaders.h (vs_5_0 / ps_5_0 DXBC containers).

cbuffer VpParams : register(b0)
{
    float4 g_DstRect;    // ndcLeft, ndcTop, ndcRight, ndcBottom (D3D clip space: +1 top, -1 bottom)
    float4 g_SrcUvRect;  // u0, v0, u1, v1
    float4 g_RowR;       // dot(rowR, float4(Y, U, V, 1))
    float4 g_RowG;       // dot(rowG, float4(Y, U, V, 1))
    float4 g_RowB;       // dot(rowB, float4(Y, U, V, 1))
    float4 g_Misc;       // x = isRgb (0=NV12, 1=RGB), y = alphaScale, z = forceOpaque, w = rotMode (0..3)
    float4 g_Flip;       // x = flipH, y = flipV, z = outRgbScale (0=full range), w = outRgbBias
};

Texture2D<float4> g_Tex0 : register(t0); // Y plane (NV12) or full RGB texture
Texture2D<float4> g_Tex1 : register(t1); // UV plane (NV12) or unused
SamplerState g_Smp : register(s0);

struct VsOut
{
    float4 pos : SV_Position;
    float2 uv  : TEXCOORD0;
};

VsOut VSMain(uint vid : SV_VertexID)
{
    float2 q = float2((vid & 1u) ? 1.0 : 0.0, (vid & 2u) ? 1.0 : 0.0);
    VsOut o;
    o.pos = float4(lerp(g_DstRect.x, g_DstRect.z, q.x),
                   lerp(g_DstRect.y, g_DstRect.w, q.y),
                   0.0, 1.0);
    float2 t = q;
    if (g_Flip.x > 0.5) t.x = 1.0 - t.x;
    if (g_Flip.y > 0.5) t.y = 1.0 - t.y;
    int rot = (int)(g_Misc.w + 0.5);
    float2 r = t;
    if (rot == 1)      r = float2(t.y, 1.0 - t.x);
    else if (rot == 2) r = float2(1.0 - t.x, 1.0 - t.y);
    else if (rot == 3) r = float2(1.0 - t.y, t.x);
    o.uv = lerp(g_SrcUvRect.xy, g_SrcUvRect.zw, r);
    return o;
}

float4 PSMain(VsOut i) : SV_Target0
{
    float3 rgb;
    float a = 1.0;
    if (g_Misc.x > 0.5) {
        float4 c = g_Tex0.SampleLevel(g_Smp, i.uv, 0.0);
        rgb = c.rgb;
        a = c.a;
    } else {
        float y = g_Tex0.SampleLevel(g_Smp, i.uv, 0.0).r;
        float2 uv = g_Tex1.SampleLevel(g_Smp, i.uv, 0.0).rg;
        float4 yuv = float4(y, uv.x, uv.y, 1.0);
        rgb = float3(dot(g_RowR, yuv), dot(g_RowG, yuv), dot(g_RowB, yuv));
    }
    rgb = saturate(rgb);
    if (g_Flip.z > 0.0) {
        rgb = saturate(rgb * g_Flip.z + g_Flip.w);
    }
    if (g_Misc.z > 0.5) {
        a = 1.0;
    }
    a = saturate(a * g_Misc.y);
    return float4(rgb, a);
}
