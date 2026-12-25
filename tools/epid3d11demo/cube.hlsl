cbuffer Transform : register(b0)
{
    float4x4 mvp;
};

struct VSIn
{
    float3 pos : POSITION;
    float3 col : COLOR;
};

struct PSIn
{
    float4 pos : SV_POSITION;
    float3 col : COLOR;
};

PSIn VSMain(VSIn input)
{
    PSIn o;
    o.pos = mul(float4(input.pos, 1.0f), mvp);
    o.col = input.col;
    return o;
}

float4 PSMain(PSIn input) : SV_TARGET
{
    return float4(input.col, 1.0f);
}
