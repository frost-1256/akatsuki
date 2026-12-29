// SPDX-License-Identifier: MIT
// SM 6.0 vertex and pixel shaders for epid3d12demo (compiled to DXIL with dxc.exe).

struct VSOut {
    float4 pos : SV_Position;
    float3 col : COLOR0;
};

// Test 2: Exact dyadic-rational RGB triangle centered at pixel (128.5, 128.5) of a 256x256 RT.
// Vertices in pixel space:
//   V0 = (128.5,  38.5) Red   (1,0,0)  -> NDC (  1/256,  179/256)
//   V1 = (218.5, 173.5) Green (0,1,0)  -> NDC (181/256,  -91/256)
//   V2 = ( 38.5, 173.5) Blue  (0,0,1)  -> NDC (-179/256, -91/256)
// Front-facing clockwise in screen space.
// Exact integer UNORM8 samples:
//   (128, 128) -> (85, 85, 85, 255)   = (0x55, 0x55, 0x55, 0xFF)
//   (128,  74) -> (187, 34, 34, 255)  = (0xBB, 0x22, 0x22, 0xFF)
//   (182, 155) -> (34, 187, 34, 255)  = (0x22, 0xBB, 0x22, 0xFF)
//   ( 74, 155) -> (34, 34, 187, 255)  = (0x22, 0x22, 0xBB, 0xFF)
VSOut VSMain(uint vid : SV_VertexID) {
    static const float2 kPos[3] = {
        float2(  1.0f / 256.0f,  179.0f / 256.0f),
        float2(181.0f / 256.0f,  -91.0f / 256.0f),
        float2(-179.0f / 256.0f, -91.0f / 256.0f),
    };
    static const float3 kCol[3] = {
        float3(1.0f, 0.0f, 0.0f),
        float3(0.0f, 1.0f, 0.0f),
        float3(0.0f, 0.0f, 1.0f),
    };
    VSOut o;
    o.pos = float4(kPos[vid], 0.0f, 1.0f);
    o.col = kCol[vid];
    return o;
}

float4 PSMain(VSOut i) : SV_Target {
    return float4(i.col, 1.0f);
}

// Test 4 (--window): Animated rotating & pulsing RGB triangle driven by root constants.
cbuffer AnimParams : register(b0) {
    float gAngle;
    float gScale;
    float gPulse;
    float gPad;
};

VSOut VSAnimMain(uint vid : SV_VertexID) {
    static const float2 kPos[3] = {
        float2( 0.0f,    0.72f),
        float2( 0.6235f, -0.36f),
        float2(-0.6235f, -0.36f),
    };
    static const float3 kCol[3] = {
        float3(1.0f, 0.15f, 0.2f),
        float3(0.15f, 1.0f, 0.3f),
        float3(0.2f, 0.35f, 1.0f),
    };
    float c = cos(gAngle);
    float s = sin(gAngle);
    float2 p = kPos[vid] * gScale;
    float2 r = float2(p.x * c - p.y * s, p.x * s + p.y * c);
    VSOut o;
    o.pos = float4(r, 0.0f, 1.0f);
    o.col = saturate(kCol[vid] * (0.75f + 0.25f * gPulse));
    return o;
}
