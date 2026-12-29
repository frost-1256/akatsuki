// SPDX-License-Identifier: MIT
// D3D11 feature test for the Epinephrine user-mode driver. Every test renders or computes something small, reads it
// back and compares it with values that follow from the D3D11 specification.
//
//   epid3dtest [--warp] [--list] [--no-check] [--window] [--loop N] [name ...]
//
// --warp runs on the Basic Render driver, which shows whether a test itself is right. --no-check only looks at HRESULTs
// (for runs where the GPU does not execute anything). --window adds the tests that look at the screen; they need an
// interactive session. Runs on the phone only.
#include <windows.h>
#include <d3d11_4.h>
#include <d3dcompiler.h>
#include <dxgi1_4.h>
#include <dwmapi.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <algorithm>
#include <string>
#include <utility>
#include <vector>
#include <wrl/client.h>

using Microsoft::WRL::ComPtr;

static ComPtr<ID3D11Device> g_Dev;
static ComPtr<ID3D11DeviceContext> g_Ctx;
static D3D_FEATURE_LEVEL g_Level;
static bool g_Check = true, g_Warp = false;
static int g_Errors = 0;      // of the running test

static void Fail(const char* fmt, ...)
{
    if (++g_Errors > 6) return;
    va_list a;
    va_start(a, fmt);
    printf("    ");
    vprintf(fmt, a);
    printf("\n");
    va_end(a);
}
#define HR(x) do { const HRESULT hr_ = (x); if (FAILED(hr_)) { Fail("line %d: %s -> 0x%08lX", __LINE__, #x, (unsigned long)hr_); return; } } while (0)
#define EXPECT(cond, ...) do { if (g_Check && !(cond)) Fail(__VA_ARGS__); } while (0)

// ---- Helpers ----

static ComPtr<ID3DBlob> Compile(const char* src, const char* entry, const char* target)
{
    ComPtr<ID3DBlob> code, err;
    const HRESULT hr = D3DCompile(src, strlen(src), nullptr, nullptr, nullptr, entry, target, D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &err);
    if (FAILED(hr)) Fail("%s %s: 0x%08lX %s", target, entry, (unsigned long)hr, err ? (const char*)err->GetBufferPointer() : "");
    return code;
}

struct Shaders {
    ComPtr<ID3D11VertexShader> vs;
    ComPtr<ID3D11PixelShader> ps;
    ComPtr<ID3DBlob> vsCode;
};

static bool Load(Shaders& s, const char* src, const char* vs = "vs", const char* ps = "ps")
{
    s.vsCode = Compile(src, vs, "vs_5_0");
    if (!s.vsCode || FAILED(g_Dev->CreateVertexShader(s.vsCode->GetBufferPointer(), s.vsCode->GetBufferSize(), nullptr, &s.vs))) { Fail("vertex shader %s", vs); return false; }
    if (!ps) return true;
    ComPtr<ID3DBlob> p = Compile(src, ps, "ps_5_0");
    if (!p || FAILED(g_Dev->CreatePixelShader(p->GetBufferPointer(), p->GetBufferSize(), nullptr, &s.ps))) { Fail("pixel shader %s", ps); return false; }
    return true;
}

static ComPtr<ID3D11ComputeShader> LoadCs(const char* src, const char* entry = "cs")
{
    ComPtr<ID3D11ComputeShader> cs;
    ComPtr<ID3DBlob> c = Compile(src, entry, "cs_5_0");
    if (!c || FAILED(g_Dev->CreateComputeShader(c->GetBufferPointer(), c->GetBufferSize(), nullptr, &cs))) Fail("compute shader %s", entry);
    return cs;
}

static void Bind(const Shaders& s, D3D11_PRIMITIVE_TOPOLOGY t = D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST)
{
    g_Ctx->VSSetShader(s.vs.Get(), nullptr, 0);
    g_Ctx->PSSetShader(s.ps.Get(), nullptr, 0);
    g_Ctx->IASetPrimitiveTopology(t);
}

struct Target {
    ComPtr<ID3D11Texture2D> tex;
    ComPtr<ID3D11RenderTargetView> rtv;
    ComPtr<ID3D11ShaderResourceView> srv;
    UINT w = 0, h = 0;
    DXGI_FORMAT fmt = DXGI_FORMAT_UNKNOWN;
};

static bool MakeTarget(Target& t, UINT w, UINT h, DXGI_FORMAT f = DXGI_FORMAT_R8G8B8A8_UNORM, UINT samples = 1, UINT layers = 1, UINT mips = 1, UINT misc = 0, UINT bind = 0)
{
    D3D11_TEXTURE2D_DESC d = { w, h, mips, layers, f, { samples, 0 }, D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE | bind, 0, misc };
    HRESULT hr = g_Dev->CreateTexture2D(&d, nullptr, &t.tex);
    if (SUCCEEDED(hr)) hr = g_Dev->CreateRenderTargetView(t.tex.Get(), nullptr, &t.rtv);
    if (SUCCEEDED(hr)) hr = g_Dev->CreateShaderResourceView(t.tex.Get(), nullptr, &t.srv);
    t.w = w; t.h = h; t.fmt = f;
    if (FAILED(hr)) { Fail("target %ux%u format %d: 0x%08lX", w, h, (int)f, (unsigned long)hr); return false; }
    return true;
}

static void SetTarget(const Target& t, ID3D11DepthStencilView* dsv = nullptr)
{
    g_Ctx->OMSetRenderTargets(1, t.rtv.GetAddressOf(), dsv);
    const D3D11_VIEWPORT vp = { 0, 0, (float)t.w, (float)t.h, 0, 1 };
    g_Ctx->RSSetViewports(1, &vp);
}

static void Clear(const Target& t, float r, float g, float b, float a) { const float c[4] = { r, g, b, a }; g_Ctx->ClearRenderTargetView(t.rtv.Get(), c); }

template <typename T> struct Image {
    UINT w = 0, h = 0, d = 0;
    std::vector<T> px;
    const T& at(UINT x, UINT y, UINT z = 0) const { return px[((size_t)z * h + y) * w + x]; }
};

// Copies a subresource into system memory.
template <typename T> static bool Read(ID3D11Resource* res, UINT sub, Image<T>& out)
{
    D3D11_RESOURCE_DIMENSION dim;
    res->GetType(&dim);
    ComPtr<ID3D11Resource> st;
    HRESULT hr = E_FAIL;
    if (dim == D3D11_RESOURCE_DIMENSION_TEXTURE2D) {
        D3D11_TEXTURE2D_DESC d;
        static_cast<ID3D11Texture2D*>(res)->GetDesc(&d);
        const UINT mip = sub % d.MipLevels;
        out.w = d.Width >> mip ? d.Width >> mip : 1u;
        out.h = d.Height >> mip ? d.Height >> mip : 1u;
        out.d = 1;
        D3D11_TEXTURE2D_DESC s = { out.w, out.h, 1, 1, d.Format, { 1, 0 }, D3D11_USAGE_STAGING, 0, D3D11_CPU_ACCESS_READ, 0 };
        ComPtr<ID3D11Texture2D> t;
        hr = g_Dev->CreateTexture2D(&s, nullptr, &t);
        st = t;
    } else if (dim == D3D11_RESOURCE_DIMENSION_TEXTURE3D) {
        D3D11_TEXTURE3D_DESC d;
        static_cast<ID3D11Texture3D*>(res)->GetDesc(&d);
        out.w = d.Width; out.h = d.Height; out.d = d.Depth;
        D3D11_TEXTURE3D_DESC s = { d.Width, d.Height, d.Depth, 1, d.Format, D3D11_USAGE_STAGING, 0, D3D11_CPU_ACCESS_READ, 0 };
        ComPtr<ID3D11Texture3D> t;
        hr = g_Dev->CreateTexture3D(&s, nullptr, &t);
        st = t;
    } else if (dim == D3D11_RESOURCE_DIMENSION_BUFFER) {
        D3D11_BUFFER_DESC d;
        static_cast<ID3D11Buffer*>(res)->GetDesc(&d);
        out.w = d.ByteWidth / (UINT)sizeof(T); out.h = out.d = 1;
        D3D11_BUFFER_DESC s = { d.ByteWidth, D3D11_USAGE_STAGING, 0, D3D11_CPU_ACCESS_READ, 0, 0 };
        ComPtr<ID3D11Buffer> t;
        hr = g_Dev->CreateBuffer(&s, nullptr, &t);
        st = t;
    }
    if (FAILED(hr)) { Fail("staging resource: 0x%08lX", (unsigned long)hr); return false; }
    g_Ctx->CopySubresourceRegion(st.Get(), 0, 0, 0, 0, res, sub, nullptr);
    D3D11_MAPPED_SUBRESOURCE m = {};
    hr = g_Ctx->Map(st.Get(), 0, D3D11_MAP_READ, 0, &m);
    if (FAILED(hr)) { Fail("Map: 0x%08lX", (unsigned long)hr); return false; }
    out.px.resize((size_t)out.w * out.h * out.d);
    for (UINT z = 0; z < out.d; ++z)
        for (UINT y = 0; y < out.h; ++y)
            memcpy(&out.px[((size_t)z * out.h + y) * out.w], (const BYTE*)m.pData + (size_t)z * m.DepthPitch + (size_t)y * m.RowPitch, out.w * sizeof(T));
    g_Ctx->Unmap(st.Get(), 0);
    return true;
}

static bool Near(UINT a, UINT b, int tol = 1)
{
    for (int s = 0; s < 32; s += 8) if (abs((int)((a >> s) & 255u) - (int)((b >> s) & 255u)) > tol) return false;
    return true;
}
static UINT Rgba(UINT r, UINT g, UINT b, UINT a) { return r | (g << 8) | (b << 16) | (a << 24); }

// A pixel of an RGBA8 image, compared with a tolerance for rounding
#define PIXEL(img, x, y, want) EXPECT(Near((img).at((x), (y)), (want)), "line %d: pixel (%u,%u) is %08X, not %08X", __LINE__, (UINT)(x), (UINT)(y), (img).at((x), (y)), (UINT)(want))

template <typename T> static ComPtr<ID3D11Buffer> Buffer(const std::vector<T>& data, UINT bind, D3D11_USAGE usage = D3D11_USAGE_DEFAULT, UINT misc = 0, UINT stride = 0)
{
    D3D11_BUFFER_DESC d = { (UINT)(data.size() * sizeof(T)), usage, bind, usage == D3D11_USAGE_DYNAMIC ? (UINT)D3D11_CPU_ACCESS_WRITE : 0u, misc, stride };
    D3D11_SUBRESOURCE_DATA s = { data.data(), 0, 0 };
    ComPtr<ID3D11Buffer> b;
    const HRESULT hr = g_Dev->CreateBuffer(&d, &s, &b);
    if (FAILED(hr)) Fail("buffer of %u bytes, bind 0x%X: 0x%08lX", d.ByteWidth, bind, (unsigned long)hr);
    return b;
}

static ComPtr<ID3D11SamplerState> Sampler(D3D11_FILTER f, D3D11_TEXTURE_ADDRESS_MODE m, const float* border = nullptr)
{
    D3D11_SAMPLER_DESC d = {};
    d.Filter = f;
    d.AddressU = d.AddressV = d.AddressW = m;
    d.MaxLOD = D3D11_FLOAT32_MAX;
    d.MaxAnisotropy = 1;
    d.ComparisonFunc = D3D11_COMPARISON_NEVER;
    if (border) memcpy(d.BorderColor, border, 16);
    ComPtr<ID3D11SamplerState> s;
    if (FAILED(g_Dev->CreateSamplerState(&d, &s))) Fail("sampler");
    return s;
}

static const char c_Fullscreen[] =
    "float4 vs(uint id : SV_VertexID) : SV_Position { return float4(id == 1 ? 3 : -1, id == 2 ? -3 : 1, 0, 1); }\n";

// ---- Tests: basics ----

static void TestClear()
{
    Target t;
    if (!MakeTarget(t, 33, 17)) return;
    Clear(t, 1, 0.5f, 0.25f, 0);
    Image<UINT> i;
    if (!Read(t.tex.Get(), 0, i)) return;
    PIXEL(i, 0, 0, Rgba(255, 128, 64, 0));
    PIXEL(i, 32, 16, Rgba(255, 128, 64, 0));
}

static void TestTriangle()
{
    Shaders s;
    if (!Load(s, "float4 vs(uint id : SV_VertexID) : SV_Position { return float4(id == 1 ? 1 : -1, id == 2 ? -1 : 1, 0.5, 1); }\n"
                 "float4 ps(float4 p : SV_Position) : SV_Target { return float4(p.x / 64, p.y / 64, p.z, 1); }")) return;
    Target t;
    if (!MakeTarget(t, 64, 64)) return;
    SetTarget(t);
    Clear(t, 0, 0, 0, 0);
    Bind(s);
    g_Ctx->Draw(3, 0);
    Image<UINT> i;
    if (!Read(t.tex.Get(), 0, i)) return;
    // The triangle covers the upper left half: top left, top right, bottom left. Y points up in clip space.
    PIXEL(i, 0, 0, Rgba(2, 2, 128, 255));
    PIXEL(i, 40, 10, Rgba(161, 42, 128, 255));
    PIXEL(i, 10, 40, Rgba(42, 161, 128, 255));
    PIXEL(i, 50, 50, 0u);
    PIXEL(i, 63, 63, 0u);
}

static void TestVertexFormats()
{
    // One vertex carries the same number in many formats. Formats from 0x80 on in A6xx were garbled (bug 1).
    struct V { float f4[4]; float f3[3]; float f2[2]; float f1; UINT8 un[4]; INT16 sn[2]; UINT16 h4[4]; UINT u4[4]; INT8 s8[4]; UINT rgb10; UINT8 bgra[4]; };
    const V v = { { 0.1f, 0.2f, 0.3f, 0.4f }, { 0.5f, 0.6f, 0.7f }, { 0.8f, 0.9f }, 1.0f, { 255, 0, 51, 102 }, { 32767, -32767 },
                  { 0x3800, 0x3C00, 0x4000, 0xBC00 }, { 1, 0x80000000u, 3, 0xFFFFFFFFu }, { -1, 2, -128, 127 }, 1023u | (511u << 10) | (1u << 30), { 51, 102, 153, 204 } };
    const std::vector<V> data(3, v);
    const D3D11_INPUT_ELEMENT_DESC il[] = {
        { "A", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, offsetof(V, f4), D3D11_INPUT_PER_VERTEX_DATA, 0 },
        { "A", 1, DXGI_FORMAT_R32G32B32_FLOAT, 0, offsetof(V, f3), D3D11_INPUT_PER_VERTEX_DATA, 0 },
        { "A", 2, DXGI_FORMAT_R32G32_FLOAT, 0, offsetof(V, f2), D3D11_INPUT_PER_VERTEX_DATA, 0 },
        { "A", 3, DXGI_FORMAT_R32_FLOAT, 0, offsetof(V, f1), D3D11_INPUT_PER_VERTEX_DATA, 0 },
        { "A", 4, DXGI_FORMAT_R8G8B8A8_UNORM, 0, offsetof(V, un), D3D11_INPUT_PER_VERTEX_DATA, 0 },
        { "A", 5, DXGI_FORMAT_R16G16_SNORM, 0, offsetof(V, sn), D3D11_INPUT_PER_VERTEX_DATA, 0 },
        { "A", 6, DXGI_FORMAT_R16G16B16A16_FLOAT, 0, offsetof(V, h4), D3D11_INPUT_PER_VERTEX_DATA, 0 },
        { "U", 0, DXGI_FORMAT_R32G32B32A32_UINT, 0, offsetof(V, u4), D3D11_INPUT_PER_VERTEX_DATA, 0 },
        { "I", 0, DXGI_FORMAT_R8G8B8A8_SINT, 0, offsetof(V, s8), D3D11_INPUT_PER_VERTEX_DATA, 0 },
        { "A", 7, DXGI_FORMAT_R10G10B10A2_UNORM, 0, offsetof(V, rgb10), D3D11_INPUT_PER_VERTEX_DATA, 0 },
        { "A", 8, DXGI_FORMAT_B8G8R8A8_UNORM, 0, offsetof(V, bgra), D3D11_INPUT_PER_VERTEX_DATA, 0 },
    };
    const float want[11][4] = {
        { 0.1f, 0.2f, 0.3f, 0.4f }, { 0.5f, 0.6f, 0.7f, 1 }, { 0.8f, 0.9f, 0, 1 }, { 1, 0, 0, 1 }, { 1, 0, 0.2f, 0.4f }, { 1, -1, 0, 1 },
        { 0.5f, 1, 2, -1 }, { 1, 2147483648.0f, 3, 4294967295.0f }, { -1, 2, -128, 127 }, { 1, 511 / 1023.0f, 0, 1 / 3.0f }, { 0.6f, 0.4f, 0.2f, 0.8f } };
    Shaders s;
    if (!Load(s, "struct I { float4 a[9] : A; uint4 u : U; int4 i : I; uint id : SV_VertexID; };\n"
                 "struct O { float4 p : SV_Position; nointerpolation float4 v[11] : V; };\n"
                 "O vs(I i) { O o; o.p = float4(i.id == 1 ? 3 : -1, i.id == 2 ? -3 : 1, 0, 1);\n"
                 "  [unroll] for (uint k = 0; k < 7; ++k) o.v[k] = i.a[k]; o.v[7] = i.u; o.v[8] = i.i; o.v[9] = i.a[7]; o.v[10] = i.a[8]; return o; }\n"
                 "float4 ps(O o) : SV_Target { uint n = (uint)o.p.x; return o.v[n]; }")) return;
    ComPtr<ID3D11InputLayout> layout;
    HR(g_Dev->CreateInputLayout(il, ARRAYSIZE(il), s.vsCode->GetBufferPointer(), s.vsCode->GetBufferSize(), &layout));
    ComPtr<ID3D11Buffer> vb = Buffer(data, D3D11_BIND_VERTEX_BUFFER);
    Target t;
    if (!MakeTarget(t, 11, 1, DXGI_FORMAT_R32G32B32A32_FLOAT)) return;
    SetTarget(t);
    Bind(s);
    g_Ctx->IASetInputLayout(layout.Get());
    const UINT stride = sizeof(V), off = 0;
    g_Ctx->IASetVertexBuffers(0, 1, vb.GetAddressOf(), &stride, &off);
    g_Ctx->Draw(3, 0);
    struct F4 { float v[4]; };
    Image<F4> i;
    if (!Read(t.tex.Get(), 0, i)) return;
    for (UINT x = 0; x < 11; ++x)
        for (UINT c = 0; c < 4; ++c)
            EXPECT(fabsf(i.at(x, 0).v[c] - want[x][c]) <= 0.002f + fabsf(want[x][c]) * 1e-6f, "attribute %u channel %u is %g, not %g", x, c, i.at(x, 0).v[c], want[x][c]);
}

static void TestInstancing()
{
    // Per-instance data with step rates 1 and 2, and a start instance
    Shaders s;
    if (!Load(s, "struct O { float4 p : SV_Position; nointerpolation float4 c : C; };\n"
                 "O vs(float a : A, float b : B, uint id : SV_VertexID, uint inst : SV_InstanceID) { O o;\n"
                 "  float x = (inst + (id == 1 || id == 3 ? 1 : 0)) / 4.0 * 2 - 1; o.p = float4(x, id < 2 ? 1 : -1, 0, 1); o.c = float4(a, b, inst / 4.0, 1); return o; }\n"
                 "float4 ps(O o) : SV_Target { return o.c; }")) return;
    const D3D11_INPUT_ELEMENT_DESC il[] = { { "A", 0, DXGI_FORMAT_R32_FLOAT, 0, 0, D3D11_INPUT_PER_INSTANCE_DATA, 1 }, { "B", 0, DXGI_FORMAT_R32_FLOAT, 1, 0, D3D11_INPUT_PER_INSTANCE_DATA, 2 } };
    ComPtr<ID3D11InputLayout> layout;
    HR(g_Dev->CreateInputLayout(il, 2, s.vsCode->GetBufferPointer(), s.vsCode->GetBufferSize(), &layout));
    ComPtr<ID3D11Buffer> a = Buffer<float>({ 9, 0.1f, 0.2f, 0.3f, 0.4f }, D3D11_BIND_VERTEX_BUFFER), b = Buffer<float>({ 9, 0.5f, 1.0f, 0.7f }, D3D11_BIND_VERTEX_BUFFER);
    Target t;
    if (!MakeTarget(t, 4, 1)) return;
    SetTarget(t);
    Clear(t, 0, 0, 0, 0);
    Bind(s, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
    g_Ctx->IASetInputLayout(layout.Get());
    ID3D11Buffer* vb[2] = { a.Get(), b.Get() };
    const UINT stride[2] = { 4, 4 }, off[2] = { 0, 0 };
    g_Ctx->IASetVertexBuffers(0, 2, vb, stride, off);
    g_Ctx->DrawInstanced(4, 4, 0, 1);
    Image<UINT> i;
    if (!Read(t.tex.Get(), 0, i)) return;
    PIXEL(i, 0, 0, Rgba(26, 128, 0, 255));
    PIXEL(i, 1, 0, Rgba(51, 128, 64, 255));
    PIXEL(i, 2, 0, Rgba(77, 255, 128, 255));
    PIXEL(i, 3, 0, Rgba(102, 255, 191, 255));
}

static const char c_Pos[] = "float4 vs(float2 p : P) : SV_Position { return float4(p, 0, 1); }\nfloat4 ps() : SV_Target { return float4(1, 1, 1, 1); }";

static bool PosLayout(const Shaders& s, ComPtr<ID3D11InputLayout>& layout)
{
    const D3D11_INPUT_ELEMENT_DESC il = { "P", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0 };
    if (SUCCEEDED(g_Dev->CreateInputLayout(&il, 1, s.vsCode->GetBufferPointer(), s.vsCode->GetBufferSize(), &layout))) return true;
    Fail("input layout");
    return false;
}

static void TestIndexed()
{
    // Two quads as triangle strips, separated by the restart index, with 16 and 32-bit indices, an offset and a base vertex
    Shaders s;
    ComPtr<ID3D11InputLayout> layout;
    if (!Load(s, c_Pos) || !PosLayout(s, layout)) return;
    ComPtr<ID3D11Buffer> vb = Buffer<float>({ 9, 9, -1, 1, -0.5f, 1, -1, -1, -0.5f, -1, 0.5f, 1, 1, 1, 0.5f, -1, 1, -1 }, D3D11_BIND_VERTEX_BUFFER);
    ComPtr<ID3D11Buffer> ib16 = Buffer<UINT16>({ 77, 77, 0, 1, 2, 3, 0xFFFF, 4, 5, 6, 7, 0 }, D3D11_BIND_INDEX_BUFFER);
    ComPtr<ID3D11Buffer> ib32 = Buffer<UINT>({ 77, 0, 1, 2, 3, 0xFFFFFFFFu, 4, 5, 6, 7 }, D3D11_BIND_INDEX_BUFFER);
    for (int wide = 0; wide < 2; ++wide) {
        Target t;
        if (!MakeTarget(t, 16, 4)) return;
        SetTarget(t);
        Clear(t, 0, 0, 0, 0);
        Bind(s, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
        g_Ctx->IASetInputLayout(layout.Get());
        const UINT stride = 8, off = 0;
        g_Ctx->IASetVertexBuffers(0, 1, vb.GetAddressOf(), &stride, &off);
        if (wide) g_Ctx->IASetIndexBuffer(ib32.Get(), DXGI_FORMAT_R32_UINT, 4);
        else g_Ctx->IASetIndexBuffer(ib16.Get(), DXGI_FORMAT_R16_UINT, 2);
        g_Ctx->DrawIndexed(9, wide ? 0 : 1, 1);
        Image<UINT> i;
        if (!Read(t.tex.Get(), 0, i)) return;
        const UINT on = 0xFFFFFFFFu;
        PIXEL(i, 0, 0, on); PIXEL(i, 3, 3, on); PIXEL(i, 5, 1, 0u); PIXEL(i, 8, 2, 0u); PIXEL(i, 10, 0, 0u); PIXEL(i, 12, 0, on); PIXEL(i, 15, 3, on);
    }
}

// Draws one pixel per call with other constants each time.
static const char c_OnePixel[] =
    "cbuffer C : register(b0) { float4 color; float2 pos; float2 size; };\n"
    "float4 vs(uint id : SV_VertexID) : SV_Position { float2 q = float2(id & 1, id >> 1); float2 p = (pos + q) / size * 2 - 1; return float4(p.x, -p.y, 0, 1); }\n"
    "float4 ps() : SV_Target { return color; }";
struct OnePixel { float color[4]; float pos[2]; float size[2]; };

static OnePixel PixelConstants(UINT n, UINT w, UINT h) { return { { (n & 255) / 255.0f, ((n >> 8) & 255) / 255.0f, 0.2f, 1 }, { (float)(n % w), (float)(n / w) }, { (float)w, (float)h } }; }

static void CheckPixels(const Target& t, const char* what)
{
    Image<UINT> i;
    if (!Read(t.tex.Get(), 0, i)) return;
    for (UINT n = 0; n < t.w * t.h; ++n) {
        const UINT want = Rgba(n & 255, (n >> 8) & 255, 51, 255), got = i.at(n % t.w, n / t.w);
        if (g_Check && !Near(got, want)) { Fail("%s: draw %u gave %08X, not %08X", what, n, got, want); return; }
    }
}

static void TestDynamicConstants()
{
    // More discards per frame than any driver keeps copies for
    Shaders s;
    if (!Load(s, c_OnePixel)) return;
    ComPtr<ID3D11Buffer> cb = Buffer(std::vector<OnePixel>(1), D3D11_BIND_CONSTANT_BUFFER, D3D11_USAGE_DYNAMIC);
    ComPtr<ID3D11Buffer> def = Buffer(std::vector<OnePixel>(1), D3D11_BIND_CONSTANT_BUFFER);
    for (int mode = 0; mode < 2; ++mode) {
        Target t;
        if (!MakeTarget(t, 40, 30)) return;
        SetTarget(t);
        Clear(t, 0, 0, 0, 0);
        Bind(s, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
        ID3D11Buffer* b = mode ? def.Get() : cb.Get();
        g_Ctx->VSSetConstantBuffers(0, 1, &b);
        g_Ctx->PSSetConstantBuffers(0, 1, &b);
        for (UINT n = 0; n < t.w * t.h; ++n) {
            const OnePixel c = PixelConstants(n, t.w, t.h);
            if (mode) {
                g_Ctx->UpdateSubresource(b, 0, nullptr, &c, 0, 0);
            } else {
                D3D11_MAPPED_SUBRESOURCE m;
                HR(g_Ctx->Map(b, 0, D3D11_MAP_WRITE_DISCARD, 0, &m));
                memcpy(m.pData, &c, sizeof(c));
                g_Ctx->Unmap(b, 0);
            }
            g_Ctx->Draw(4, 0);
        }
        CheckPixels(t, mode ? "UpdateSubresource" : "Map discard");
    }
}

static void TestNoOverwrite()
{
    // Vertices are appended to a dynamic buffer that is renamed whenever it is full, as Direct2D does.
    Shaders s;
    if (!Load(s, "struct O { float4 p : SV_Position; float4 c : C; };\nO vs(float2 p : P, float4 c : C) { O o; o.p = float4(p, 0, 1); o.c = c; return o; }\n"
                 "float4 ps(O o) : SV_Target { return o.c; }")) return;
    const D3D11_INPUT_ELEMENT_DESC il[] = { { "P", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0 }, { "C", 0, DXGI_FORMAT_R8G8B8A8_UNORM, 0, 8, D3D11_INPUT_PER_VERTEX_DATA, 0 } };
    ComPtr<ID3D11InputLayout> layout;
    HR(g_Dev->CreateInputLayout(il, 2, s.vsCode->GetBufferPointer(), s.vsCode->GetBufferSize(), &layout));
    struct V { float x, y; UINT c; };
    ComPtr<ID3D11Buffer> vb = Buffer(std::vector<V>(100), D3D11_BIND_VERTEX_BUFFER, D3D11_USAGE_DYNAMIC);
    Target t;
    if (!MakeTarget(t, 40, 30)) return;
    SetTarget(t);
    Clear(t, 0, 0, 0, 0);
    Bind(s, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
    g_Ctx->IASetInputLayout(layout.Get());
    const UINT stride = sizeof(V), off = 0;
    g_Ctx->IASetVertexBuffers(0, 1, vb.GetAddressOf(), &stride, &off);
    UINT at = 100;
    for (UINT n = 0; n < t.w * t.h; ++n) {
        D3D11_MAP how = D3D11_MAP_WRITE_NO_OVERWRITE;
        if (at + 4 > 100) { at = 0; how = D3D11_MAP_WRITE_DISCARD; }
        D3D11_MAPPED_SUBRESOURCE m;
        HR(g_Ctx->Map(vb.Get(), 0, how, 0, &m));
        V* v = static_cast<V*>(m.pData) + at;
        const float x0 = (n % t.w) * 2.0f / t.w - 1, y0 = 1 - (n / t.w) * 2.0f / t.h, dx = 2.0f / t.w, dy = -2.0f / t.h;
        const UINT c = Rgba(n & 255, (n >> 8) & 255, 51, 255);
        for (UINT k = 0; k < 4; ++k) v[k] = { x0 + (k & 1) * dx, y0 + (k >> 1) * dy, c };
        g_Ctx->Unmap(vb.Get(), 0);
        g_Ctx->Draw(4, at);
        at += 4;
    }
    CheckPixels(t, "no-overwrite");
}

static void TestPartialUpdate()
{
    // Box updates of a buffer between draws that read it: every draw sees the state at its time.
    Shaders s;
    if (!Load(s, "Buffer<uint> b : register(t0);\nfloat4 vs(uint id : SV_VertexID) : SV_Position { return float4(id == 1 ? 3 : -1, id == 2 ? -3 : 1, 0, 1); }\n"
                 "uint4 ps(float4 p : SV_Position) : SV_Target { return b[(uint)p.x]; }")) return;
    ComPtr<ID3D11Buffer> b = Buffer(std::vector<UINT>(16, 5u), D3D11_BIND_SHADER_RESOURCE);
    ComPtr<ID3D11ShaderResourceView> srv;
    const CD3D11_SHADER_RESOURCE_VIEW_DESC sd(D3D11_SRV_DIMENSION_BUFFER, DXGI_FORMAT_R32_UINT, 0, 16);
    HR(g_Dev->CreateShaderResourceView(b.Get(), &sd, &srv));
    Target t[3];
    g_Ctx->PSSetShaderResources(0, 1, srv.GetAddressOf());
    for (UINT k = 0; k < 3; ++k) {
        if (!MakeTarget(t[k], 16, 1, DXGI_FORMAT_R32G32B32A32_UINT)) return;
        SetTarget(t[k]);
        Bind(s);
        const UINT v[2] = { 100 + k, 200 + k };
        const D3D11_BOX box = { 4 * (k + 1), 0, 0, 4 * (k + 3), 1, 1 };
        g_Ctx->UpdateSubresource(b.Get(), 0, &box, v, 0, 0);
        g_Ctx->Draw(3, 0);
    }
    const UINT want[3][6] = { { 5, 100, 200, 5, 5, 5 }, { 5, 100, 101, 201, 5, 5 }, { 5, 100, 101, 102, 202, 5 } };
    struct U4 { UINT v[4]; };
    for (UINT k = 0; k < 3; ++k) {
        Image<U4> i;
        if (!Read(t[k].tex.Get(), 0, i)) return;
        for (UINT x = 0; x < 6; ++x) EXPECT(i.at(x, 0).v[0] == want[k][x], "draw %u element %u is %u, not %u", k, x, i.at(x, 0).v[0], want[k][x]);
    }
}

// ---- Tests: textures ----

static const char c_Sample[] =
    "float4 vs(uint id : SV_VertexID) : SV_Position { return float4(id == 1 ? 3 : -1, id == 2 ? -3 : 1, 0, 1); }\n"
    "Texture2D t : register(t0); SamplerState s : register(s0); cbuffer C : register(b0) { float4 k; };\n"
    "float4 ps(float4 p : SV_Position) : SV_Target { return t.SampleLevel(s, p.xy * k.xy + k.zw, 0); }\n"
    "float4 mip(float4 p : SV_Position) : SV_Target { return t.SampleLevel(s, float2(0.5, 0.5), floor(p.x)); }\n"
    "float4 load(float4 p : SV_Position) : SV_Target { return t.Load(int3(p.xy, 0)); }";

static void SetConstants(const std::vector<float>& v)
{
    ComPtr<ID3D11Buffer> cb = Buffer(v, D3D11_BIND_CONSTANT_BUFFER);
    g_Ctx->PSSetConstantBuffers(0, 1, cb.GetAddressOf());
    g_Ctx->VSSetConstantBuffers(0, 1, cb.GetAddressOf());
}

static void TestSampling()
{
    const UINT texels[4] = { Rgba(255, 0, 0, 255), Rgba(0, 255, 0, 255), Rgba(0, 0, 255, 255), Rgba(255, 255, 255, 255) };
    const D3D11_TEXTURE2D_DESC d = { 2, 2, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, { 1, 0 }, D3D11_USAGE_IMMUTABLE, D3D11_BIND_SHADER_RESOURCE, 0, 0 };
    const D3D11_SUBRESOURCE_DATA sd = { texels, 8, 0 };
    ComPtr<ID3D11Texture2D> tex;
    ComPtr<ID3D11ShaderResourceView> srv;
    HR(g_Dev->CreateTexture2D(&d, &sd, &tex));
    HR(g_Dev->CreateShaderResourceView(tex.Get(), nullptr, &srv));
    Shaders s;
    Target t;
    if (!Load(s, c_Sample) || !MakeTarget(t, 8, 8)) return;
    SetTarget(t);
    Bind(s);
    g_Ctx->PSSetShaderResources(0, 1, srv.GetAddressOf());
    SetConstants({ 1 / 4.0f, 1 / 4.0f, -0.5f, -0.5f });     // [-0.5, 1.5]
    const float border[4] = { 0.2f, 0.4f, 0.6f, 0.8f };
    struct { D3D11_TEXTURE_ADDRESS_MODE mode; UINT corner; } modes[] = {
        { D3D11_TEXTURE_ADDRESS_CLAMP, texels[0] }, { D3D11_TEXTURE_ADDRESS_WRAP, texels[3] }, { D3D11_TEXTURE_ADDRESS_MIRROR, texels[0] },
        { D3D11_TEXTURE_ADDRESS_BORDER, Rgba(51, 102, 153, 204) }, { D3D11_TEXTURE_ADDRESS_MIRROR_ONCE, texels[0] } };
    for (const auto& m : modes) {
        ComPtr<ID3D11SamplerState> smp = Sampler(D3D11_FILTER_MIN_MAG_MIP_POINT, m.mode, border);
        g_Ctx->PSSetSamplers(0, 1, smp.GetAddressOf());
        g_Ctx->Draw(3, 0);
        Image<UINT> i;
        if (!Read(t.tex.Get(), 0, i)) return;
        PIXEL(i, 2, 2, texels[0]); PIXEL(i, 5, 2, texels[1]); PIXEL(i, 2, 5, texels[2]); PIXEL(i, 5, 5, texels[3]);
        EXPECT(Near(i.at(1, 1), m.corner), "address mode %d: %08X, not %08X", (int)m.mode, i.at(1, 1), m.corner);
    }
    // Linear filter: the middle is the average.
    ComPtr<ID3D11SamplerState> lin = Sampler(D3D11_FILTER_MIN_MAG_MIP_LINEAR, D3D11_TEXTURE_ADDRESS_CLAMP);
    g_Ctx->PSSetSamplers(0, 1, lin.GetAddressOf());
    SetConstants({ 0, 0, 0.5f, 0.5f });
    g_Ctx->Draw(3, 0);
    Image<UINT> i;
    if (!Read(t.tex.Get(), 0, i)) return;
    EXPECT(Near(i.at(3, 3), Rgba(128, 128, 128, 255), 2), "linear filter gives %08X", i.at(3, 3));
}

static void TestTexture3DPitch()
{
    // Bug 5: the depth pitch of 3D uploads was ignored. Use source data with gaps between rows and slices.
    const UINT w = 5, h = 3, d = 4, rowPitch = 32, slicePitch = 160;
    std::vector<BYTE> src(slicePitch * d, 0xEE);
    for (UINT z = 0; z < d; ++z) for (UINT y = 0; y < h; ++y) for (UINT x = 0; x < w; ++x) { const UINT v = 1000 * z + 100 * y + x; memcpy(&src[z * slicePitch + y * rowPitch + x * 4], &v, 4); }
    const D3D11_TEXTURE3D_DESC td = { w, h, d, 1, DXGI_FORMAT_R32_UINT, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE, 0, 0 };
    const D3D11_SUBRESOURCE_DATA sd = { src.data(), rowPitch, slicePitch };
    ComPtr<ID3D11Texture3D> a, b;
    HR(g_Dev->CreateTexture3D(&td, &sd, &a));
    HR(g_Dev->CreateTexture3D(&td, nullptr, &b));
    g_Ctx->UpdateSubresource(b.Get(), 0, nullptr, src.data(), rowPitch, slicePitch);
    for (ID3D11Texture3D* t : { a.Get(), b.Get() }) {
        Image<UINT> i;
        if (!Read(t, 0, i)) return;
        for (UINT z = 0; z < d; ++z) for (UINT y = 0; y < h; ++y) for (UINT x = 0; x < w; ++x)
            EXPECT(i.at(x, y, z) == 1000 * z + 100 * y + x, "%s (%u,%u,%u) is %u", t == a.Get() ? "initial data" : "update", x, y, z, i.at(x, y, z));
    }
    // A box that starts in the middle
    const UINT box[2][2] = { { 1, 2 }, { 3, 4 } };
    std::vector<UINT> part(2 * 8, 0xDDDDDDDDu);
    for (UINT z = 0; z < 2; ++z) { part[z * 8] = box[z][0]; part[z * 8 + 1] = box[z][1]; }
    const D3D11_BOX bx = { 2, 1, 2, 4, 2, 4 };
    g_Ctx->UpdateSubresource(b.Get(), 0, &bx, part.data(), 32, 32);
    Image<UINT> i;
    if (!Read(b.Get(), 0, i)) return;
    EXPECT(i.at(2, 1, 2) == 1 && i.at(3, 1, 2) == 2 && i.at(2, 1, 3) == 3 && i.at(3, 1, 3) == 4 && i.at(4, 1, 3) == 3104 && i.at(2, 1, 1) == 1102,
           "box update: %u %u %u %u %u %u", i.at(2, 1, 2), i.at(3, 1, 2), i.at(2, 1, 3), i.at(3, 1, 3), i.at(4, 1, 3), i.at(2, 1, 1));
}

static void TestBlockCompressed()
{
    // BC1 blocks of one colour each, uploaded one by one, with small mip levels
    const D3D11_TEXTURE2D_DESC d = { 12, 8, 4, 1, DXGI_FORMAT_BC1_UNORM, { 1, 0 }, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE, 0, 0 };
    ComPtr<ID3D11Texture2D> tex, copy;
    ComPtr<ID3D11ShaderResourceView> srv;
    HR(g_Dev->CreateTexture2D(&d, nullptr, &tex));
    HR(g_Dev->CreateTexture2D(&d, nullptr, &copy));
    const UINT16 colors[7] = { 0xF800, 0x07E0, 0x001F, 0xFFFF, 0xFFE0, 0x07FF, 0xF81F };
    const auto block = [](UINT16 c) { return (UINT64)c | ((UINT64)c << 16); };
    for (UINT n = 0; n < 6; ++n) {
        const UINT64 b = block(colors[n]);
        const D3D11_BOX bx = { (n % 3) * 4, (n / 3) * 4, 0, (n % 3) * 4 + 4, (n / 3) * 4 + 4, 1 };
        g_Ctx->UpdateSubresource(tex.Get(), 0, &bx, &b, 8, 8);
    }
    const UINT64 tail[2] = { block(colors[6]), block(colors[6]) };
    for (UINT m = 1; m < 4; ++m) g_Ctx->UpdateSubresource(tex.Get(), m, nullptr, tail, 16, 16);
    g_Ctx->CopyResource(copy.Get(), tex.Get());
    HR(g_Dev->CreateShaderResourceView(copy.Get(), nullptr, &srv));
    Shaders s;
    Target t;
    if (!Load(s, "float4 vs(uint id : SV_VertexID) : SV_Position { return float4(id == 1 ? 3 : -1, id == 2 ? -3 : 1, 0, 1); }\nTexture2D t : register(t0);\n"
                 "float4 ps(float4 p : SV_Position) : SV_Target { return p.y < 8 ? t.Load(int3(p.xy, 0)) : t.Load(int3(0, 0, p.x + 1)); }") || !MakeTarget(t, 12, 9)) return;
    SetTarget(t);
    Bind(s);
    g_Ctx->PSSetShaderResources(0, 1, srv.GetAddressOf());
    g_Ctx->Draw(3, 0);
    Image<UINT> i;
    if (!Read(t.tex.Get(), 0, i)) return;
    const UINT want[7] = { Rgba(255, 0, 0, 255), Rgba(0, 255, 0, 255), Rgba(0, 0, 255, 255), 0xFFFFFFFFu, Rgba(255, 255, 0, 255), Rgba(0, 255, 255, 255), Rgba(255, 0, 255, 255) };
    for (UINT n = 0; n < 6; ++n) { PIXEL(i, (n % 3) * 4, (n / 3) * 4, want[n]); PIXEL(i, (n % 3) * 4 + 3, (n / 3) * 4 + 3, want[n]); }
    for (UINT m = 1; m < 4; ++m) PIXEL(i, m - 1, 8, want[6]);
}

static void TestTypedBufferGlyphs()
{
    // Direct2D sends glyph bitmaps through one dynamic R8 buffer that is discarded for every run of text.
    Shaders s;
    if (!Load(s, "cbuffer C : register(b0) { float4 color; float2 pos; float2 size; };\nBuffer<float> b : register(t0);\n"
                 "float4 vs(uint id : SV_VertexID) : SV_Position { float2 q = float2(id & 1, id >> 1); float2 p = (pos + q) / size * 2 - 1; return float4(p.x, -p.y, 0, 1); }\n"
                 "float4 ps(float4 p : SV_Position) : SV_Target { return float4(b[0], b[(uint)p.x], b[299], 1); }")) return;
    ComPtr<ID3D11Buffer> cb = Buffer(std::vector<OnePixel>(1), D3D11_BIND_CONSTANT_BUFFER, D3D11_USAGE_DYNAMIC);
    ComPtr<ID3D11Buffer> glyphs = Buffer(std::vector<BYTE>(300), D3D11_BIND_SHADER_RESOURCE, D3D11_USAGE_DYNAMIC);
    ComPtr<ID3D11ShaderResourceView> srv;
    const CD3D11_SHADER_RESOURCE_VIEW_DESC sd(D3D11_SRV_DIMENSION_BUFFER, DXGI_FORMAT_R8_UNORM, 0, 300);
    HR(g_Dev->CreateShaderResourceView(glyphs.Get(), &sd, &srv));
    Target t;
    if (!MakeTarget(t, 40, 5)) return;
    SetTarget(t);
    Clear(t, 0, 0, 0, 0);
    Bind(s, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
    g_Ctx->VSSetConstantBuffers(0, 1, cb.GetAddressOf());
    g_Ctx->PSSetShaderResources(0, 1, srv.GetAddressOf());
    for (UINT n = 0; n < 200; ++n) {
        D3D11_MAPPED_SUBRESOURCE m;
        HR(g_Ctx->Map(cb.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &m));
        const OnePixel c = PixelConstants(n, t.w, t.h);
        memcpy(m.pData, &c, sizeof(c));
        g_Ctx->Unmap(cb.Get(), 0);
        HR(g_Ctx->Map(glyphs.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &m));
        for (UINT k = 0; k < 300; ++k) static_cast<BYTE*>(m.pData)[k] = (BYTE)(k == 0 ? n : k == 299 ? 255 - n : n / 2 + k);
        g_Ctx->Unmap(glyphs.Get(), 0);
        g_Ctx->Draw(4, 0);
    }
    Image<UINT> i;
    if (!Read(t.tex.Get(), 0, i)) return;
    for (UINT n = 0; n < 200; ++n) {
        const UINT x = n % 40, want = Rgba(n, x == 0 ? n : n / 2 + x, 255 - n, 255);
        if (g_Check && !Near(i.at(x, n / 40), want)) { Fail("glyph run %u gave %08X, not %08X", n, i.at(x, n / 40), want); return; }
    }
}

static void TestCopies()
{
    std::vector<UINT> px(64 * 64);
    for (UINT n = 0; n < px.size(); ++n) px[n] = n * 0x01010101u ^ (n << 7);
    D3D11_TEXTURE2D_DESC d = { 64, 64, 1, 2, DXGI_FORMAT_R8G8B8A8_UNORM, { 1, 0 }, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE, 0, 0 };
    const D3D11_SUBRESOURCE_DATA sd[2] = { { px.data(), 256, 0 }, { px.data(), 256, 0 } };
    ComPtr<ID3D11Texture2D> a, b, st;
    HR(g_Dev->CreateTexture2D(&d, sd, &a));
    HR(g_Dev->CreateTexture2D(&d, nullptr, &b));
    const UINT zero[64 * 64] = {};
    g_Ctx->UpdateSubresource(b.Get(), 1, nullptr, zero, 256, 0);
    // Region into another layer, then inside one texture, then through a staging texture that the CPU changes
    D3D11_BOX bx = { 3, 5, 0, 40, 33, 1 };
    g_Ctx->CopySubresourceRegion(b.Get(), 1, 10, 20, 0, a.Get(), 0, &bx);
    bx = { 10, 20, 0, 14, 24, 1 };
    g_Ctx->CopySubresourceRegion(b.Get(), 1, 60, 0, 0, b.Get(), 1, &bx);
    d.ArraySize = 1; d.Usage = D3D11_USAGE_STAGING; d.BindFlags = 0; d.CPUAccessFlags = D3D11_CPU_ACCESS_READ | D3D11_CPU_ACCESS_WRITE;
    HR(g_Dev->CreateTexture2D(&d, nullptr, &st));
    g_Ctx->CopySubresourceRegion(st.Get(), 0, 0, 0, 0, a.Get(), 1, nullptr);
    D3D11_MAPPED_SUBRESOURCE m;
    HR(g_Ctx->Map(st.Get(), 0, D3D11_MAP_READ_WRITE, 0, &m));
    EXPECT(memcmp((BYTE*)m.pData + 63 * m.RowPitch, &px[63 * 64], 256) == 0, "readback of layer 1");
    reinterpret_cast<UINT*>((BYTE*)m.pData + 2 * m.RowPitch)[1] = 0x11223344u;
    g_Ctx->Unmap(st.Get(), 0);
    bx = { 0, 0, 0, 4, 4, 1 };
    g_Ctx->CopySubresourceRegion(b.Get(), 1, 0, 60, 0, st.Get(), 0, &bx);
    Image<UINT> i;
    if (!Read(b.Get(), 1, i)) return;
    EXPECT(i.at(9, 20) == 0 && i.at(47, 20) == 0 && i.at(10, 48) == 0, "copied too much");
    EXPECT(i.at(10, 20) == px[5 * 64 + 3] && i.at(46, 47) == px[32 * 64 + 39], "region: %08X %08X", i.at(10, 20), i.at(46, 47));
    EXPECT(i.at(60, 0) == px[5 * 64 + 3] && i.at(63, 3) == px[8 * 64 + 6], "same texture: %08X %08X", i.at(60, 0), i.at(63, 3));
    EXPECT(i.at(0, 60) == px[0] && i.at(3, 63) == px[3 * 64 + 3] && i.at(1, 62) == 0x11223344u, "from staging: %08X %08X %08X", i.at(0, 60), i.at(3, 63), i.at(1, 62));
}

static void TestDynamicTexture()
{
    D3D11_TEXTURE2D_DESC d = { 9, 7, 1, 1, DXGI_FORMAT_B8G8R8A8_UNORM, { 1, 0 }, D3D11_USAGE_DYNAMIC, D3D11_BIND_SHADER_RESOURCE, D3D11_CPU_ACCESS_WRITE, 0 };
    ComPtr<ID3D11Texture2D> tex;
    ComPtr<ID3D11ShaderResourceView> srv;
    HR(g_Dev->CreateTexture2D(&d, nullptr, &tex));
    HR(g_Dev->CreateShaderResourceView(tex.Get(), nullptr, &srv));
    Shaders s;
    if (!Load(s, c_Sample, "vs", "load")) return;
    Target t[3];
    g_Ctx->PSSetShaderResources(0, 1, srv.GetAddressOf());
    for (UINT k = 0; k < 3; ++k) {
        D3D11_MAPPED_SUBRESOURCE m;
        HR(g_Ctx->Map(tex.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &m));
        for (UINT y = 0; y < 7; ++y) for (UINT x = 0; x < 9; ++x) reinterpret_cast<UINT*>((BYTE*)m.pData + y * m.RowPitch)[x] = 0xFF000000u | (k * 80 + y * 10 + x);
        g_Ctx->Unmap(tex.Get(), 0);
        if (!MakeTarget(t[k], 9, 7)) return;
        SetTarget(t[k]);
        Bind(s);
        g_Ctx->Draw(3, 0);
    }
    for (UINT k = 0; k < 3; ++k) {
        Image<UINT> i;
        if (!Read(t[k].tex.Get(), 0, i)) return;
        PIXEL(i, 0, 0, Rgba(0, 0, k * 80, 255));      // BGRA: the low byte is blue
        PIXEL(i, 8, 6, Rgba(0, 0, k * 80 + 68, 255));
    }
}

static void TestMips()
{
    Target t;
    if (!MakeTarget(t, 16, 8, DXGI_FORMAT_R8G8B8A8_UNORM, 1, 2, 0, D3D11_RESOURCE_MISC_GENERATE_MIPS)) return;
    std::vector<UINT> px(16 * 8);
    for (UINT n = 0; n < px.size(); ++n) px[n] = (n % 16) < 8 ? Rgba(200, 0, 0, 255) : Rgba(0, 100, 0, 255);
    g_Ctx->UpdateSubresource(t.tex.Get(), 5, nullptr, px.data(), 64, 0);     // layer 1; 16x8 has 5 levels
    g_Ctx->UpdateSubresource(t.tex.Get(), 0, nullptr, std::vector<UINT>(128, 0xFFFFFFFFu).data(), 64, 0);
    g_Ctx->GenerateMips(t.srv.Get());
    Image<UINT> m3, m4, w;
    if (!Read(t.tex.Get(), 5 + 3, m3) || !Read(t.tex.Get(), 5 + 4, m4) || !Read(t.tex.Get(), 4, w)) return;
    PIXEL(m3, 0, 0, Rgba(200, 0, 0, 255));
    PIXEL(m3, 1, 0, Rgba(0, 100, 0, 255));
    PIXEL(m4, 0, 0, Rgba(100, 50, 0, 255));
    PIXEL(w, 0, 0, 0xFFFFFFFFu);
}

static void TestCube()
{
    D3D11_TEXTURE2D_DESC d = { 4, 4, 1, 6, DXGI_FORMAT_R8G8B8A8_UNORM, { 1, 0 }, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET, 0, D3D11_RESOURCE_MISC_TEXTURECUBE };
    ComPtr<ID3D11Texture2D> tex;
    HR(g_Dev->CreateTexture2D(&d, nullptr, &tex));
    for (UINT f = 0; f < 6; ++f) {
        ComPtr<ID3D11RenderTargetView> rtv;
        const CD3D11_RENDER_TARGET_VIEW_DESC rd(D3D11_RTV_DIMENSION_TEXTURE2DARRAY, DXGI_FORMAT_R8G8B8A8_UNORM, 0, f, 1);
        HR(g_Dev->CreateRenderTargetView(tex.Get(), &rd, &rtv));
        const float c[4] = { (f + 1) * 0.1f, 0, 0, 1 };
        g_Ctx->ClearRenderTargetView(rtv.Get(), c);
    }
    ComPtr<ID3D11ShaderResourceView> srv;
    HR(g_Dev->CreateShaderResourceView(tex.Get(), nullptr, &srv));
    Shaders s;
    Target t;
    if (!Load(s, "float4 vs(uint id : SV_VertexID) : SV_Position { return float4(id == 1 ? 3 : -1, id == 2 ? -3 : 1, 0, 1); }\nTextureCube t : register(t0); SamplerState s : register(s0);\n"
                 "float4 ps(float4 p : SV_Position) : SV_Target { uint f = (uint)p.x; float v = f & 1 ? -1 : 1; return t.Sample(s, float3(f / 2 == 0 ? v : 0, f / 2 == 1 ? v : 0, f / 2 == 2 ? v : 0)); }") || !MakeTarget(t, 6, 1)) return;
    SetTarget(t);
    Bind(s);
    g_Ctx->PSSetShaderResources(0, 1, srv.GetAddressOf());
    ComPtr<ID3D11SamplerState> smp = Sampler(D3D11_FILTER_MIN_MAG_MIP_LINEAR, D3D11_TEXTURE_ADDRESS_CLAMP);
    g_Ctx->PSSetSamplers(0, 1, smp.GetAddressOf());
    g_Ctx->Draw(3, 0);
    Image<UINT> i;
    if (!Read(t.tex.Get(), 0, i)) return;
    for (UINT f = 0; f < 6; ++f) PIXEL(i, f, 0, Rgba((UINT)((f + 1) * 25.5f + 0.5f), 0, 0, 255));
}

static void TestTargetFormats()
{
    // What a shader writes arrives in every format; shown by sampling it again.
    Shaders s, r;
    if (!Load(s, (std::string(c_Fullscreen) + "float4 ps() : SV_Target { return float4(0.25, 0.5, 0.75, 0.2); }").c_str()) || !Load(r, c_Sample, "vs", "load")) return;
    struct { DXGI_FORMAT f; float want[4]; } c[] = {
        { DXGI_FORMAT_R8G8B8A8_UNORM, { 0.25f, 0.5f, 0.75f, 0.2f } }, { DXGI_FORMAT_B8G8R8A8_UNORM, { 0.25f, 0.5f, 0.75f, 0.2f } }, { DXGI_FORMAT_B8G8R8X8_UNORM, { 0.25f, 0.5f, 0.75f, 1 } },
        { DXGI_FORMAT_A8_UNORM, { 0, 0, 0, 0.2f } }, { DXGI_FORMAT_R8_UNORM, { 0.25f, 0, 0, 1 } }, { DXGI_FORMAT_R8G8_UNORM, { 0.25f, 0.5f, 0, 1 } },
        { DXGI_FORMAT_R10G10B10A2_UNORM, { 0.25f, 0.5f, 0.75f, 1 / 3.0f } }, { DXGI_FORMAT_R11G11B10_FLOAT, { 0.25f, 0.5f, 0.75f, 1 } },
        { DXGI_FORMAT_R16G16B16A16_FLOAT, { 0.25f, 0.5f, 0.75f, 0.2f } }, { DXGI_FORMAT_R32G32B32A32_FLOAT, { 0.25f, 0.5f, 0.75f, 0.2f } }, { DXGI_FORMAT_R16_FLOAT, { 0.25f, 0, 0, 1 } },
        { DXGI_FORMAT_R8G8B8A8_UNORM_SRGB, { 0.25f, 0.5f, 0.75f, 0.2f } }, { DXGI_FORMAT_B8G8R8A8_UNORM_SRGB, { 0.25f, 0.5f, 0.75f, 0.2f } }, { DXGI_FORMAT_B5G6R5_UNORM, { 0.25f, 0.5f, 0.75f, 1 } } };
    for (const auto& k : c) {
        Target a, b;
        if (!MakeTarget(a, 4, 4, k.f) || !MakeTarget(b, 4, 4)) continue;
        ID3D11ShaderResourceView* none = nullptr;
        g_Ctx->PSSetShaderResources(0, 1, &none);
        SetTarget(a);
        Bind(s);
        g_Ctx->Draw(3, 0);
        SetTarget(b);
        Bind(r);
        g_Ctx->PSSetShaderResources(0, 1, a.srv.GetAddressOf());
        g_Ctx->Draw(3, 0);
        Image<UINT> i;
        if (!Read(b.tex.Get(), 0, i)) return;
        const UINT want = Rgba((UINT)(k.want[0] * 255 + 0.5f), (UINT)(k.want[1] * 255 + 0.5f), (UINT)(k.want[2] * 255 + 0.5f), (UINT)(k.want[3] * 255 + 0.5f));
        EXPECT(Near(i.at(1, 2), want, k.f == DXGI_FORMAT_B5G6R5_UNORM ? 5 : 1), "format %d: %08X, not %08X", (int)k.f, i.at(1, 2), want);
    }
    // The bytes of an sRGB target, and a clear of one
    Target a;
    if (!MakeTarget(a, 4, 4, DXGI_FORMAT_R8G8B8A8_UNORM_SRGB)) return;
    Clear(a, 0.5f, 0, 1, 0.5f);
    Image<UINT> i;
    if (Read(a.tex.Get(), 0, i)) PIXEL(i, 0, 0, Rgba(188, 0, 255, 128));
}

// ---- Tests: output merger ----

static void TestBlend()
{
    Shaders s;
    if (!Load(s, (std::string(c_Fullscreen) + "float4 ps() : SV_Target { return float4(1, 0.5, 0, 0.25); }").c_str())) return;
    const auto state = [](D3D11_BLEND src, D3D11_BLEND dst, D3D11_BLEND srcA, D3D11_BLEND dstA, UINT8 mask) {
        D3D11_BLEND_DESC d = {};
        d.RenderTarget[0] = { TRUE, src, dst, D3D11_BLEND_OP_ADD, srcA, dstA, D3D11_BLEND_OP_ADD, mask };
        ComPtr<ID3D11BlendState> b;
        if (FAILED(g_Dev->CreateBlendState(&d, &b))) Fail("blend state");
        return b;
    };
    ComPtr<ID3D11BlendState> over = state(D3D11_BLEND_SRC_ALPHA, D3D11_BLEND_INV_SRC_ALPHA, D3D11_BLEND_ONE, D3D11_BLEND_INV_SRC_ALPHA, 15);
    ComPtr<ID3D11BlendState> dstA = state(D3D11_BLEND_DEST_ALPHA, D3D11_BLEND_INV_DEST_ALPHA, D3D11_BLEND_ZERO, D3D11_BLEND_ONE, 15);
    ComPtr<ID3D11BlendState> factor = state(D3D11_BLEND_BLEND_FACTOR, D3D11_BLEND_ZERO, D3D11_BLEND_BLEND_FACTOR, D3D11_BLEND_ZERO, 5);
    const float k[4] = { 0.5f, 1, 1, 0.5f };
    const struct { DXGI_FORMAT f; ID3D11BlendState* b; UINT want; } c[] = {
        { DXGI_FORMAT_R8G8B8A8_UNORM, over.Get(), Rgba(64 + 38, 32 + 38, 38, 64 + 153) },        // over 0.2, 0.2, 0.2, 0.8
        { DXGI_FORMAT_R8G8B8A8_UNORM, dstA.Get(), Rgba(204 + 10, 102 + 10, 10, 204) },
        { DXGI_FORMAT_B8G8R8X8_UNORM, dstA.Get(), Rgba(255, 128, 0, 255) },                      // X8: destination alpha is 1
        { DXGI_FORMAT_A8_UNORM, over.Get(), Rgba(0, 0, 0, 64 + 153) },
        { DXGI_FORMAT_R8G8B8A8_UNORM, factor.Get(), Rgba(128, 51, 0, 204) } };                   // write mask: red and blue
    Shaders r;
    if (!Load(r, c_Sample, "vs", "load")) return;
    for (const auto& t : c) {
        Target a, out;
        if (!MakeTarget(a, 4, 4, t.f) || !MakeTarget(out, 4, 4)) return;
        ID3D11ShaderResourceView* none = nullptr;
        g_Ctx->PSSetShaderResources(0, 1, &none);
        SetTarget(a);
        Clear(a, 0.2f, 0.2f, 0.2f, 0.8f);
        Bind(s);
        g_Ctx->OMSetBlendState(t.b, k, 0xFFFFFFFFu);
        g_Ctx->Draw(3, 0);
        g_Ctx->OMSetBlendState(nullptr, nullptr, 0xFFFFFFFFu);
        SetTarget(out);
        Bind(r);
        g_Ctx->PSSetShaderResources(0, 1, a.srv.GetAddressOf());
        g_Ctx->Draw(3, 0);
        Image<UINT> i;
        if (!Read(out.tex.Get(), 0, i)) return;
        EXPECT(Near(i.at(2, 1), t.want, 2), "case %d: %08X, not %08X", (int)(&t - c), i.at(2, 1), t.want);
    }
}

static void TestDualSource()
{
    // ClearType: one blend factor per colour channel
    Shaders s;
    if (!Load(s, (std::string(c_Fullscreen) + "struct O { float4 c : SV_Target0; float4 a : SV_Target1; };\nO ps() { O o; o.c = float4(1, 1, 1, 1); o.a = float4(0, 0.5, 1, 1); return o; }").c_str())) return;
    D3D11_BLEND_DESC d = {};
    d.RenderTarget[0] = { TRUE, D3D11_BLEND_SRC1_COLOR, D3D11_BLEND_INV_SRC1_COLOR, D3D11_BLEND_OP_ADD, D3D11_BLEND_ONE, D3D11_BLEND_ZERO, D3D11_BLEND_OP_ADD, 15 };
    ComPtr<ID3D11BlendState> b;
    HR(g_Dev->CreateBlendState(&d, &b));
    Target t;
    if (!MakeTarget(t, 4, 4, DXGI_FORMAT_B8G8R8A8_UNORM)) return;
    SetTarget(t);
    Clear(t, 0.2f, 0.2f, 0.2f, 1);
    Bind(s);
    g_Ctx->OMSetBlendState(b.Get(), nullptr, 0xFFFFFFFFu);
    g_Ctx->Draw(3, 0);
    Image<UINT> i;
    if (!Read(t.tex.Get(), 0, i)) return;
    PIXEL(i, 1, 1, Rgba(255, 153, 51, 255));       // memory order B, G, R, A
}

static void TestMrt()
{
    Shaders s;
    if (!Load(s, (std::string(c_Fullscreen) + "struct O { float4 a : SV_Target0; uint4 b : SV_Target1; float2 d : SV_Target3; };\n"
                                              "O ps(float4 p : SV_Position) { O o; o.a = float4(1, 0, 0, 1); o.b = uint4(p.xy, 7, 0xFFFFFFFF); o.d = float2(-2.5, 1e6); return o; }").c_str())) return;
    Target a, b, c, d;
    if (!MakeTarget(a, 8, 8) || !MakeTarget(b, 8, 8, DXGI_FORMAT_R16G16B16A16_UINT) || !MakeTarget(c, 8, 8) || !MakeTarget(d, 8, 8, DXGI_FORMAT_R32G32_FLOAT)) return;
    Clear(c, 0, 1, 0, 1);
    SetTarget(a);
    ID3D11RenderTargetView* rtv[4] = { a.rtv.Get(), b.rtv.Get(), nullptr, d.rtv.Get() };
    g_Ctx->OMSetRenderTargets(4, rtv, nullptr);
    Bind(s);
    g_Ctx->Draw(3, 0);
    Image<UINT> ia, ic;
    struct U4 { UINT16 v[4]; };
    struct F2 { float v[2]; };
    Image<U4> ib;
    Image<F2> id;
    if (!Read(a.tex.Get(), 0, ia) || !Read(b.tex.Get(), 0, ib) || !Read(c.tex.Get(), 0, ic) || !Read(d.tex.Get(), 0, id)) return;
    PIXEL(ia, 5, 6, Rgba(255, 0, 0, 255));
    PIXEL(ic, 5, 6, Rgba(0, 255, 0, 255));
    const U4 u = ib.at(5, 6);
    EXPECT(u.v[0] == 5 && u.v[1] == 6 && u.v[2] == 7 && u.v[3] == 0xFFFF, "uint target: %u %u %u %u", u.v[0], u.v[1], u.v[2], u.v[3]);
    EXPECT(id.at(5, 6).v[0] == -2.5f && id.at(5, 6).v[1] == 1e6f, "float target: %g %g", id.at(5, 6).v[0], id.at(5, 6).v[1]);
}

struct Depth {
    ComPtr<ID3D11Texture2D> tex;
    ComPtr<ID3D11DepthStencilView> dsv, ro;
    ComPtr<ID3D11ShaderResourceView> srv;
};
static bool MakeDepth(Depth& z, UINT w, UINT h, DXGI_FORMAT tf, DXGI_FORMAT df, DXGI_FORMAT sf, UINT samples = 1)
{
    const D3D11_TEXTURE2D_DESC d = { w, h, 1, 1, tf, { samples, 0 }, D3D11_USAGE_DEFAULT, D3D11_BIND_DEPTH_STENCIL | D3D11_BIND_SHADER_RESOURCE, 0, 0 };
    CD3D11_DEPTH_STENCIL_VIEW_DESC v(samples > 1 ? D3D11_DSV_DIMENSION_TEXTURE2DMS : D3D11_DSV_DIMENSION_TEXTURE2D, df);
    const CD3D11_SHADER_RESOURCE_VIEW_DESC sd(samples > 1 ? D3D11_SRV_DIMENSION_TEXTURE2DMS : D3D11_SRV_DIMENSION_TEXTURE2D, sf, 0, 1);
    HRESULT hr = g_Dev->CreateTexture2D(&d, nullptr, &z.tex);
    if (SUCCEEDED(hr)) hr = g_Dev->CreateDepthStencilView(z.tex.Get(), &v, &z.dsv);
    v.Flags = D3D11_DSV_READ_ONLY_DEPTH | (df == DXGI_FORMAT_D24_UNORM_S8_UINT ? D3D11_DSV_READ_ONLY_STENCIL : 0);
    if (SUCCEEDED(hr)) hr = g_Dev->CreateDepthStencilView(z.tex.Get(), &v, &z.ro);
    if (SUCCEEDED(hr)) hr = g_Dev->CreateShaderResourceView(z.tex.Get(), &sd, &z.srv);
    if (FAILED(hr)) Fail("depth buffer format %d: 0x%08lX", (int)tf, (unsigned long)hr);
    return SUCCEEDED(hr);
}

static const char c_DepthQuad[] =
    "cbuffer C : register(b0) { float4 color; float4 rect; };\n"
    "float4 vs(uint id : SV_VertexID) : SV_Position { float2 q = float2(id & 1, id >> 1); return float4(lerp(rect.xy, rect.zw, q), color.w, 1); }\n"
    "float4 ps() : SV_Target { return float4(color.xyz, 1); }";
static void DepthQuad(float r, float g, float b, float z, float x0, float x1)
{
    SetConstants({ r, g, b, z, x0, 1, x1, -1 });
    g_Ctx->Draw(4, 0);
}

static void TestDepthStencil()
{
    Shaders s, r;
    if (!Load(s, c_DepthQuad) || !Load(r, c_Sample, "vs", "load")) return;
    struct { DXGI_FORMAT t, d, s; } f[] = { { DXGI_FORMAT_R24G8_TYPELESS, DXGI_FORMAT_D24_UNORM_S8_UINT, DXGI_FORMAT_R24_UNORM_X8_TYPELESS },
                                            { DXGI_FORMAT_R32_TYPELESS, DXGI_FORMAT_D32_FLOAT, DXGI_FORMAT_R32_FLOAT }, { DXGI_FORMAT_R16_TYPELESS, DXGI_FORMAT_D16_UNORM, DXGI_FORMAT_R16_UNORM } };
    for (const auto& k : f) {
        Target t, o;
        Depth z;
        if (!MakeTarget(t, 16, 4) || !MakeTarget(o, 16, 4, DXGI_FORMAT_R32G32B32A32_FLOAT) || !MakeDepth(z, 16, 4, k.t, k.d, k.s)) return;
        SetTarget(t, z.dsv.Get());
        Clear(t, 0, 0, 0, 0);
        g_Ctx->ClearDepthStencilView(z.dsv.Get(), D3D11_CLEAR_DEPTH | D3D11_CLEAR_STENCIL, 0.75f, 3);
        Bind(s, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
        DepthQuad(1, 0, 0, 0.5f, -1, 0);           // in front of 0.75: left half
        DepthQuad(0, 1, 0, 0.6f, -0.5f, 0.5f);     // behind red
        DepthQuad(0, 0, 1, 0.9f, -1, 1);           // behind everything
        // Read-only depth buffer, bound to the pixel shader as well
        g_Ctx->OMSetRenderTargets(1, o.rtv.GetAddressOf(), z.ro.Get());
        g_Ctx->PSSetShaderResources(0, 1, z.srv.GetAddressOf());
        D3D11_DEPTH_STENCIL_DESC dd = { FALSE, D3D11_DEPTH_WRITE_MASK_ZERO, D3D11_COMPARISON_ALWAYS };
        ComPtr<ID3D11DepthStencilState> off;
        HR(g_Dev->CreateDepthStencilState(&dd, &off));
        g_Ctx->OMSetDepthStencilState(off.Get(), 0);
        Bind(r);
        g_Ctx->Draw(3, 0);
        g_Ctx->OMSetDepthStencilState(nullptr, 0);
        ID3D11ShaderResourceView* none = nullptr;
        g_Ctx->PSSetShaderResources(0, 1, &none);
        Image<UINT> i;
        struct F4 { float v[4]; };
        Image<F4> d;
        if (!Read(t.tex.Get(), 0, i) || !Read(o.tex.Get(), 0, d)) return;
        PIXEL(i, 2, 1, Rgba(255, 0, 0, 255)); PIXEL(i, 6, 1, Rgba(255, 0, 0, 255)); PIXEL(i, 10, 1, Rgba(0, 255, 0, 255)); PIXEL(i, 14, 1, 0u);
        const float want[3] = { 0.5f, 0.6f, 0.75f };
        const UINT xs[3] = { 2, 10, 14 };
        for (int n = 0; n < 3; ++n) EXPECT(fabsf(d.at(xs[n], 2).v[0] - want[n]) < 1e-4f, "format %d: depth %g, not %g", (int)k.d, d.at(xs[n], 2).v[0], want[n]);
    }
    // Stencil: mark a part, then draw only there and only elsewhere
    Target t;
    Depth z;
    if (!MakeTarget(t, 16, 4) || !MakeDepth(z, 16, 4, DXGI_FORMAT_R24G8_TYPELESS, DXGI_FORMAT_D24_UNORM_S8_UINT, DXGI_FORMAT_R24_UNORM_X8_TYPELESS)) return;
    SetTarget(t, z.dsv.Get());
    Clear(t, 0, 0, 0, 0);
    g_Ctx->ClearDepthStencilView(z.dsv.Get(), D3D11_CLEAR_STENCIL, 0, 0x10);
    D3D11_DEPTH_STENCIL_DESC sd = {};
    sd.StencilEnable = TRUE;
    sd.StencilReadMask = 0xF0;
    sd.StencilWriteMask = 0xFF;
    sd.FrontFace = sd.BackFace = { D3D11_STENCIL_OP_KEEP, D3D11_STENCIL_OP_KEEP, D3D11_STENCIL_OP_REPLACE, D3D11_COMPARISON_ALWAYS };
    ComPtr<ID3D11DepthStencilState> mark, equal, less;
    HR(g_Dev->CreateDepthStencilState(&sd, &mark));
    sd.FrontFace = sd.BackFace = { D3D11_STENCIL_OP_KEEP, D3D11_STENCIL_OP_KEEP, D3D11_STENCIL_OP_KEEP, D3D11_COMPARISON_EQUAL };
    HR(g_Dev->CreateDepthStencilState(&sd, &equal));
    sd.FrontFace.StencilFunc = sd.BackFace.StencilFunc = D3D11_COMPARISON_GREATER;
    HR(g_Dev->CreateDepthStencilState(&sd, &less));
    Bind(s, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
    g_Ctx->OMSetDepthStencilState(mark.Get(), 0x25);
    DepthQuad(0, 0, 0, 0, -1, 0);
    g_Ctx->OMSetDepthStencilState(equal.Get(), 0x2F);
    DepthQuad(1, 0, 0, 0, -1, 1);
    g_Ctx->OMSetDepthStencilState(less.Get(), 0x20);
    DepthQuad(0, 0, 1, 0, -1, 1);
    Image<UINT> i;
    if (!Read(t.tex.Get(), 0, i)) return;
    PIXEL(i, 3, 1, Rgba(255, 0, 0, 255));
    PIXEL(i, 12, 1, Rgba(0, 0, 255, 255));
}

static void TestDepthCopy()
{
    // Copies between a depth buffer and a colour texture of the same typeless family
    Depth z;
    if (!MakeDepth(z, 8, 8, DXGI_FORMAT_R32_TYPELESS, DXGI_FORMAT_D32_FLOAT, DXGI_FORMAT_R32_FLOAT)) return;
    g_Ctx->ClearDepthStencilView(z.dsv.Get(), D3D11_CLEAR_DEPTH, 0.375f, 0);
    const D3D11_TEXTURE2D_DESC d = { 8, 8, 1, 1, DXGI_FORMAT_R32_FLOAT, { 1, 0 }, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE, 0, 0 };
    ComPtr<ID3D11Texture2D> c;
    HR(g_Dev->CreateTexture2D(&d, nullptr, &c));
    g_Ctx->CopyResource(c.Get(), z.tex.Get());
    Image<float> i, j;
    if (!Read(c.Get(), 0, i) || !Read(z.tex.Get(), 0, j)) return;
    EXPECT(i.at(0, 0) == 0.375f && i.at(7, 7) == 0.375f, "depth to colour: %g", i.at(7, 7));
    EXPECT(j.at(3, 4) == 0.375f, "depth to staging: %g", j.at(3, 4));
}

static void TestMultisample()
{
    UINT q = 0;
    HR(g_Dev->CheckMultisampleQualityLevels(DXGI_FORMAT_R8G8B8A8_UNORM, 4, &q));
    if (q == 0) { Fail("no 4x multisampling for RGBA8"); return; }
    Shaders s, r;
    if (!Load(s, "float4 vs(uint id : SV_VertexID) : SV_Position { return float4(id == 1 ? 1 : -1, id == 2 ? -1 : 1, 0, 1); }\nfloat4 ps() : SV_Target { return float4(1, 1, 1, 1); }") ||
        !Load(r, (std::string(c_Fullscreen) + "Texture2DMS<float4> t : register(t0);\nfloat4 ps(float4 p : SV_Position) : SV_Target { uint w, h, n; t.GetDimensions(w, h, n); float s = 0; [loop] for (uint k = 0; k < n; ++k) s += t.Load(int2(p.xy), k).x; return float4(s / 4, n / 16.0, 0, 1); }").c_str())) return;
    Target m, o, l;
    if (!MakeTarget(m, 16, 16, DXGI_FORMAT_R8G8B8A8_UNORM, 4) || !MakeTarget(o, 16, 16) || !MakeTarget(l, 16, 16)) return;
    SetTarget(m);
    Clear(m, 0, 0, 0, 0);
    Bind(s);
    g_Ctx->Draw(3, 0);
    g_Ctx->ResolveSubresource(o.tex.Get(), 0, m.tex.Get(), 0, DXGI_FORMAT_R8G8B8A8_UNORM);
    SetTarget(l);
    Bind(r);
    g_Ctx->PSSetShaderResources(0, 1, m.srv.GetAddressOf());
    g_Ctx->Draw(3, 0);
    Image<UINT> i, j;
    if (!Read(o.tex.Get(), 0, i) || !Read(l.tex.Get(), 0, j)) return;
    PIXEL(i, 2, 2, 0xFFFFFFFFu);
    PIXEL(i, 13, 13, 0u);
    UINT edge = 0;
    for (UINT k = 0; k < 16; ++k) {
        const UINT v = i.at(k, 15 - k) & 255u;
        edge += v > 16 && v < 240;
        EXPECT(abs((int)v - (int)(j.at(k, 15 - k) & 255u)) <= 1, "edge pixel %u: resolve %u, loads %u", k, v, j.at(k, 15 - k) & 255u);
    }
    EXPECT(edge >= 12, "only %u of 16 edge pixels are blended", edge);
    EXPECT(Near(j.at(2, 2), Rgba(255, 64, 0, 255)), "GetDimensions samples: %08X", j.at(2, 2));
    // The sample mask keeps one sample of four.
    SetTarget(m);
    Clear(m, 0, 0, 0, 0);
    Bind(s);
    g_Ctx->OMSetBlendState(nullptr, nullptr, 0xF2u);
    ID3D11ShaderResourceView* none = nullptr;
    g_Ctx->PSSetShaderResources(0, 1, &none);
    g_Ctx->Draw(3, 0);
    g_Ctx->OMSetBlendState(nullptr, nullptr, 0xFFFFFFFFu);
    g_Ctx->ResolveSubresource(o.tex.Get(), 0, m.tex.Get(), 0, DXGI_FORMAT_R8G8B8A8_UNORM);
    if (Read(o.tex.Get(), 0, i)) PIXEL(i, 2, 2, Rgba(64, 64, 64, 64));
}

static void TestScissorViewport()
{
    Shaders s;
    if (!Load(s, (std::string(c_Fullscreen) + "float4 ps(float4 p : SV_Position) : SV_Target { return float4(1, p.z, 0, 1); }").c_str())) return;
    Target t;
    if (!MakeTarget(t, 16, 16)) return;
    SetTarget(t);
    Clear(t, 0, 0, 0, 0);
    Bind(s);
    const D3D11_VIEWPORT vp = { 2, 3, 8, 4, 0.5f, 1 };
    g_Ctx->RSSetViewports(1, &vp);
    g_Ctx->Draw(3, 0);
    D3D11_RASTERIZER_DESC rd = { D3D11_FILL_SOLID, D3D11_CULL_NONE, FALSE, 0, 0, 0, TRUE, TRUE, FALSE, FALSE };
    ComPtr<ID3D11RasterizerState> rs;
    HR(g_Dev->CreateRasterizerState(&rd, &rs));
    g_Ctx->RSSetState(rs.Get());
    const D3D11_VIEWPORT full = { 0, 0, 16, 16, 0, 1 };
    g_Ctx->RSSetViewports(1, &full);
    const D3D11_RECT rc = { 12, 10, 15, 13 };
    g_Ctx->RSSetScissorRects(1, &rc);
    g_Ctx->Draw(3, 0);
    // ClearView with rectangles
    ComPtr<ID3D11DeviceContext1> c1;
    if (SUCCEEDED(g_Ctx.As(&c1))) {
        const float blue[4] = { 0, 0, 1, 1 };
        const D3D11_RECT cr[2] = { { 0, 14, 4, 16 }, { 15, 0, 40, 1 } };
        c1->ClearView(t.rtv.Get(), blue, cr, 2);
    }
    Image<UINT> i;
    if (!Read(t.tex.Get(), 0, i)) return;
    const UINT a = Rgba(255, 128, 0, 255), b = Rgba(255, 0, 0, 255), c = Rgba(0, 0, 255, 255);
    PIXEL(i, 1, 3, 0u); PIXEL(i, 2, 3, a); PIXEL(i, 9, 6, a); PIXEL(i, 10, 6, 0u); PIXEL(i, 9, 7, 0u); PIXEL(i, 9, 2, 0u);
    PIXEL(i, 11, 10, 0u); PIXEL(i, 12, 10, b); PIXEL(i, 14, 12, b); PIXEL(i, 15, 12, 0u); PIXEL(i, 14, 13, 0u);
    PIXEL(i, 3, 15, c); PIXEL(i, 4, 15, 0u); PIXEL(i, 15, 0, c); PIXEL(i, 15, 1, 0u);
}

static void TestRenderToTexture()
{
    // A chain of passes, each reading what the one before has written, without anything in between
    Shaders s;
    if (!Load(s, (std::string(c_Fullscreen) + "Texture2D t : register(t0);\nfloat4 ps(float4 p : SV_Position) : SV_Target { float4 c = t.Load(int3(p.xy, 0)); return float4(c.x + 1 / 255.0, c.y, p.x < 8 ? c.z + 2 / 255.0 : 0, 1); }").c_str())) return;
    Target t[2];
    if (!MakeTarget(t[0], 16, 16) || !MakeTarget(t[1], 16, 16)) return;
    Clear(t[0], 0, 0.5f, 0, 1);
    Bind(s);
    ID3D11ShaderResourceView* none = nullptr;
    for (UINT n = 0; n < 100; ++n) {
        g_Ctx->PSSetShaderResources(0, 1, &none);
        SetTarget(t[(n + 1) & 1]);
        g_Ctx->PSSetShaderResources(0, 1, t[n & 1].srv.GetAddressOf());
        g_Ctx->Draw(3, 0);
    }
    Image<UINT> i;
    if (!Read(t[0].tex.Get(), 0, i)) return;
    PIXEL(i, 3, 3, Rgba(100, 128, 200, 255));
    PIXEL(i, 12, 9, Rgba(100, 128, 0, 255));
}

// ---- Tests: other shader stages ----

static void TestGeometryShader()
{
    // Points become quads in the layers of an array texture.
    const char src[] = "struct V { float4 p : P; }; struct G { float4 p : SV_Position; float4 c : C; uint l : SV_RenderTargetArrayIndex; };\n"
                       "V vs(uint id : SV_VertexID) { V v; v.p = float4(id, 0, 0, 1); return v; }\n"
                       "[maxvertexcount(4)] void gs(point V i[1], uint prim : SV_PrimitiveID, inout TriangleStream<G> s) {\n"
                       "  [unroll] for (uint k = 0; k < 4; ++k) { G g; g.p = float4(k & 1 ? 1 : -1, k >> 1 ? -1 : 1, 0, 1); g.c = float4((i[0].p.x + 1) / 4, prim / 4.0, 0, 1); g.l = prim; s.Append(g); } }\n"
                       "float4 ps(G g) : SV_Target { return g.c; }";
    Shaders s;
    if (!Load(s, src)) return;
    ComPtr<ID3DBlob> gc = Compile(src, "gs", "gs_5_0");
    ComPtr<ID3D11GeometryShader> gs;
    if (!gc) return;
    HR(g_Dev->CreateGeometryShader(gc->GetBufferPointer(), gc->GetBufferSize(), nullptr, &gs));
    Target t;
    if (!MakeTarget(t, 8, 8, DXGI_FORMAT_R8G8B8A8_UNORM, 1, 3)) return;
    SetTarget(t);
    Clear(t, 0, 0, 0, 0);
    Bind(s, D3D11_PRIMITIVE_TOPOLOGY_POINTLIST);
    g_Ctx->GSSetShader(gs.Get(), nullptr, 0);
    g_Ctx->Draw(3, 0);
    for (UINT l = 0; l < 3; ++l) {
        Image<UINT> i;
        if (!Read(t.tex.Get(), l, i)) return;
        PIXEL(i, 0, 0, Rgba((l + 1) * 64 - (l == 3), l * 64, 0, 255));
        PIXEL(i, 7, 7, Rgba((l + 1) * 64 - (l == 3), l * 64, 0, 255));
    }
}

static void TestTessellation()
{
    const char src[] = "struct V { float2 p : P; }; struct K { float e[4] : SV_TessFactor; float i[2] : SV_InsideTessFactor; float3 c : PC; }; struct D { float4 p : SV_Position; float4 c : C; };\n"
                       "V vs(uint id : SV_VertexID) { V v; v.p = float2(id & 1 ? 0.5 : -0.5, id >> 1 ? -0.5 : 0.5); return v; }\n"
                       "K pc(InputPatch<V, 4> p) { K k; k.e[0] = k.e[1] = k.e[2] = k.e[3] = 3; k.i[0] = k.i[1] = 5; k.c = float3(0.2, p[1].p.x, 0.6); return k; }\n"
                       "[domain(\"quad\")] [partitioning(\"integer\")] [outputtopology(\"triangle_cw\")] [outputcontrolpoints(4)] [patchconstantfunc(\"pc\")] V hs(InputPatch<V, 4> p, uint i : SV_OutputControlPointID) { V v; v.p = p[i].p * 2; return v; }\n"
                       "[domain(\"quad\")] D ds(K k, float2 uv : SV_DomainLocation, const OutputPatch<V, 4> p) { D d; d.p = float4(lerp(lerp(p[0].p, p[1].p, uv.x), lerp(p[2].p, p[3].p, uv.x), uv.y), 0, 1); d.c = float4(k.c.xy, uv.x, 1); return d; }\n"
                       "float4 ps(D d) : SV_Target { return d.c; }";
    Shaders s;
    if (!Load(s, src)) return;
    ComPtr<ID3DBlob> hc = Compile(src, "hs", "hs_5_0"), dc = Compile(src, "ds", "ds_5_0");
    ComPtr<ID3D11HullShader> hs;
    ComPtr<ID3D11DomainShader> ds;
    if (!hc || !dc) return;
    HR(g_Dev->CreateHullShader(hc->GetBufferPointer(), hc->GetBufferSize(), nullptr, &hs));
    HR(g_Dev->CreateDomainShader(dc->GetBufferPointer(), dc->GetBufferSize(), nullptr, &ds));
    Target t;
    if (!MakeTarget(t, 32, 32)) return;
    SetTarget(t);
    Clear(t, 0, 0, 0, 0);
    Bind(s, D3D11_PRIMITIVE_TOPOLOGY_4_CONTROL_POINT_PATCHLIST);
    g_Ctx->HSSetShader(hs.Get(), nullptr, 0);
    g_Ctx->DSSetShader(ds.Get(), nullptr, 0);
    g_Ctx->Draw(4, 0);
    Image<UINT> i;
    if (!Read(t.tex.Get(), 0, i)) return;
    for (UINT y = 1; y < 32; y += 6) for (UINT x = 1; x < 32; x += 6)
        EXPECT(Near(i.at(x, y), Rgba(51, 128, (UINT)((x + 0.5f) / 32 * 255 + 0.5f), 255), 2), "pixel (%u,%u) is %08X", x, y, i.at(x, y));
}

static void TestStreamOutput()
{
    const char src[] = "struct V { float4 p : SV_Position; float3 a : A; float b : B; }; V vs(uint id : SV_VertexID) { V v; v.p = float4(id == 1 ? 3 : -1, id == 2 ? -3 : 1, 0, 1); v.a = float3(id, id * 10, 0.5); v.b = id * 10; return v; }\n"
                       "[maxvertexcount(6)] void gs(triangle V i[3], inout TriangleStream<V> s) { [unroll] for (uint n = 0; n < 2; ++n) { [unroll] for (uint k = 0; k < 3; ++k) { V v = i[k]; v.a.z += n; s.Append(v); } s.RestartStrip(); } }\n"
                       "float4 ps(V v) : SV_Target { return float4(v.a.z, 0, 0, 1); }\n"
                       "V copy(float4 p : P, float3 a : A) { V v; v.p = p; v.a = a; v.b = 0; return v; }";
    Shaders s, draw;
    if (!Load(s, src) || !Load(draw, src, "copy")) return;
    ComPtr<ID3DBlob> gc = Compile(src, "gs", "gs_5_0");
    if (!gc) return;
    const D3D11_SO_DECLARATION_ENTRY so[] = { { 0, "SV_Position", 0, 0, 4, 0 }, { 0, "A", 0, 0, 3, 0 }, { 0, "B", 0, 0, 1, 1 } };
    const UINT strides[2] = { 28, 4 };
    ComPtr<ID3D11GeometryShader> gsSo, vsSo;
    HR(g_Dev->CreateGeometryShaderWithStreamOutput(gc->GetBufferPointer(), gc->GetBufferSize(), so, 3, strides, 2, D3D11_SO_NO_RASTERIZED_STREAM, nullptr, &gsSo));
    HR(g_Dev->CreateGeometryShaderWithStreamOutput(s.vsCode->GetBufferPointer(), s.vsCode->GetBufferSize(), so, 3, strides, 2, 0, nullptr, &vsSo));
    ComPtr<ID3D11Buffer> b0 = Buffer(std::vector<float>(7 * 16, -9.0f), D3D11_BIND_STREAM_OUTPUT | D3D11_BIND_VERTEX_BUFFER), b1 = Buffer(std::vector<float>(16, -9.0f), D3D11_BIND_STREAM_OUTPUT);
    const D3D11_QUERY_DESC qd = { D3D11_QUERY_SO_STATISTICS, 0 };
    ComPtr<ID3D11Query> q;
    HR(g_Dev->CreateQuery(&qd, &q));
    Target t;
    if (!MakeTarget(t, 8, 8)) return;
    SetTarget(t);
    Clear(t, 0, 0, 0, 0);
    Bind(s);
    ID3D11Buffer* bufs[2] = { b0.Get(), b1.Get() };
    const UINT zero[2] = { 0, 0 }, append[2] = { (UINT)-1, (UINT)-1 };
    g_Ctx->Begin(q.Get());
    g_Ctx->GSSetShader(gsSo.Get(), nullptr, 0);
    g_Ctx->SOSetTargets(2, bufs, zero);
    g_Ctx->Draw(3, 0);                                  // 6 vertices
    g_Ctx->GSSetShader(vsSo.Get(), nullptr, 0);         // the vertex shader's outputs, appended
    g_Ctx->SOSetTargets(2, bufs, append);
    g_Ctx->Draw(3, 0);                                  // 3 more
    g_Ctx->Draw(3, 0);                                  // and 3 more
    g_Ctx->End(q.Get());
    ID3D11Buffer* none[2] = {};
    g_Ctx->SOSetTargets(2, none, zero);
    g_Ctx->GSSetShader(nullptr, nullptr, 0);
    D3D11_QUERY_DATA_SO_STATISTICS st = {};
    while (g_Ctx->GetData(q.Get(), &st, sizeof(st), 0) == S_FALSE) {}
    EXPECT(st.NumPrimitivesWritten == 4 && st.PrimitivesStorageNeeded == 4, "SO statistics %llu %llu", st.NumPrimitivesWritten, st.PrimitivesStorageNeeded);
    Image<float> i, j;
    if (!Read(b0.Get(), 0, i) || !Read(b1.Get(), 0, j)) return;
    for (UINT n = 0; n < 12; ++n) {
        const float id = (float)(n % 3), z = n >= 3 && n < 6 ? 1.5f : 0.5f;
        const float* v = &i.px[n * 7];
        EXPECT(v[0] == (n % 3 == 1 ? 3.0f : -1.0f) && v[4] == id && v[5] == id * 10 && v[6] == z, "vertex %u: %g .. %g %g %g", n, v[0], v[4], v[5], v[6]);
        EXPECT(j.px[n] == id * 10, "second buffer %u: %g", n, j.px[n]);
    }
    EXPECT(i.px[12 * 7] == -9.0f && j.px[12] == -9.0f, "written too much");
    // DrawAuto takes the vertex count from the buffer.
    const D3D11_INPUT_ELEMENT_DESC il[] = { { "P", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0 }, { "A", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 16, D3D11_INPUT_PER_VERTEX_DATA, 0 } };
    ComPtr<ID3D11InputLayout> layout;
    HR(g_Dev->CreateInputLayout(il, 2, draw.vsCode->GetBufferPointer(), draw.vsCode->GetBufferSize(), &layout));
    g_Ctx->IASetInputLayout(layout.Get());
    Bind(draw);
    const UINT stride = 28, off = 0;
    g_Ctx->IASetVertexBuffers(0, 1, b0.GetAddressOf(), &stride, &off);
    Clear(t, 0, 0, 0, 0);
    g_Ctx->DrawAuto();
    Image<UINT> p;
    if (Read(t.tex.Get(), 0, p)) PIXEL(p, 4, 4, Rgba(128, 0, 0, 255));
}

// ---- Tests: compute and unordered access ----

static ComPtr<ID3D11UnorderedAccessView> Uav(ID3D11Resource* r, DXGI_FORMAT f = DXGI_FORMAT_UNKNOWN, UINT count = 0, UINT flags = 0, UINT first = 0)
{
    ComPtr<ID3D11UnorderedAccessView> u;
    HRESULT hr;
    if (count) {
        const CD3D11_UNORDERED_ACCESS_VIEW_DESC d(D3D11_UAV_DIMENSION_BUFFER, f, first, count, 0, flags);
        hr = g_Dev->CreateUnorderedAccessView(r, &d, &u);
    } else {
        hr = g_Dev->CreateUnorderedAccessView(r, nullptr, &u);
    }
    if (FAILED(hr)) Fail("unordered access view format %d: 0x%08lX", (int)f, (unsigned long)hr);
    return u;
}

static void TestCompute()
{
    const char src[] = "struct S { uint a; float3 b; };\nRWStructuredBuffer<S> s : register(u0); RWByteAddressBuffer raw : register(u1); RWBuffer<uint> t : register(u2); RWTexture2D<float4> img : register(u3);\n"
                       "StructuredBuffer<S> in0 : register(t0); cbuffer C : register(b0) { uint k; };\ngroupshared uint sum;\n"
                       "[numthreads(4, 4, 1)] void cs(uint3 id : SV_DispatchThreadID, uint i : SV_GroupIndex, uint3 g : SV_GroupID) {\n"
                       "  if (i == 0) sum = 0; GroupMemoryBarrierWithGroupSync(); InterlockedAdd(sum, i + 1); GroupMemoryBarrierWithGroupSync();\n"
                       "  uint n = id.y * 8 + id.x; S v; v.a = in0[n].a * k; v.b = in0[n].b + float3(id); s[n] = v; raw.Store(n * 4, sum + g.x); uint o; raw.InterlockedAdd(256, 1, o); t[n] = n * n; img[id.xy] = float4(id.xy / 8.0, 1, 0.5); }";
    struct S { UINT a; float b[3]; };
    std::vector<S> in(64);
    for (UINT n = 0; n < 64; ++n) in[n] = { n + 1, { 0.5f, n * 1.0f, -1 } };
    ComPtr<ID3D11ComputeShader> cs = LoadCs(src);
    ComPtr<ID3D11Buffer> sin = Buffer(in, D3D11_BIND_SHADER_RESOURCE, D3D11_USAGE_DEFAULT, D3D11_RESOURCE_MISC_BUFFER_STRUCTURED, 16);
    ComPtr<ID3D11Buffer> sb = Buffer(std::vector<S>(64), D3D11_BIND_UNORDERED_ACCESS, D3D11_USAGE_DEFAULT, D3D11_RESOURCE_MISC_BUFFER_STRUCTURED, 16);
    ComPtr<ID3D11Buffer> raw = Buffer(std::vector<UINT>(65), D3D11_BIND_UNORDERED_ACCESS, D3D11_USAGE_DEFAULT, D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS);
    ComPtr<ID3D11Buffer> typed = Buffer(std::vector<UINT>(64), D3D11_BIND_UNORDERED_ACCESS);
    ComPtr<ID3D11Buffer> cb = Buffer<UINT>({ 3, 0, 0, 0 }, D3D11_BIND_CONSTANT_BUFFER);
    Target img;
    if (g_Errors || !MakeTarget(img, 8, 8, DXGI_FORMAT_R8G8B8A8_UNORM, 1, 1, 1, 0, D3D11_BIND_UNORDERED_ACCESS)) return;
    ComPtr<ID3D11UnorderedAccessView> u0 = Uav(sb.Get()), u1 = Uav(raw.Get(), DXGI_FORMAT_R32_TYPELESS, 65, D3D11_BUFFER_UAV_FLAG_RAW), u2 = Uav(typed.Get(), DXGI_FORMAT_R32_UINT, 64), u3 = Uav(img.tex.Get());
    ComPtr<ID3D11ShaderResourceView> srv;
    HR(g_Dev->CreateShaderResourceView(sin.Get(), nullptr, &srv));
    ID3D11UnorderedAccessView* u[4] = { u0.Get(), u1.Get(), u2.Get(), u3.Get() };
    g_Ctx->CSSetShader(cs.Get(), nullptr, 0);
    g_Ctx->CSSetConstantBuffers(0, 1, cb.GetAddressOf());
    g_Ctx->CSSetShaderResources(0, 1, srv.GetAddressOf());
    g_Ctx->CSSetUnorderedAccessViews(0, 4, u, nullptr);
    g_Ctx->Dispatch(2, 2, 1);
    Image<S> is;
    Image<UINT> ir, it, ii;
    if (!Read(sb.Get(), 0, is) || !Read(raw.Get(), 0, ir) || !Read(typed.Get(), 0, it) || !Read(img.tex.Get(), 0, ii)) return;
    for (UINT n = 0; n < 64; ++n) {
        const UINT x = n % 8, y = n / 8;
        const S& v = is.px[n];
        EXPECT(v.a == (n + 1) * 3 && v.b[0] == 0.5f + x && v.b[1] == n * 1.0f + y && v.b[2] == -1, "structure %u: %u %g %g %g", n, v.a, v.b[0], v.b[1], v.b[2]);
        EXPECT(ir.px[n] == 136 + x / 4, "raw %u: %u", n, ir.px[n]);
        EXPECT(it.px[n] == n * n, "typed %u: %u", n, it.px[n]);
        EXPECT(Near(ii.px[n], Rgba(x * 32, y * 32, 255, 128)), "image %u: %08X", n, ii.px[n]);
    }
    EXPECT(ir.px[64] == 64, "atomic counter %u", ir.px[64]);
}

static void TestAppendConsume()
{
    ComPtr<ID3D11ComputeShader> app = LoadCs("AppendStructuredBuffer<uint> a : register(u0);\n[numthreads(8, 1, 1)] void cs(uint3 id : SV_DispatchThreadID) { if (id.x % 3 == 0) a.Append(id.x); }");
    ComPtr<ID3D11ComputeShader> con = LoadCs("ConsumeStructuredBuffer<uint> a : register(u0); RWStructuredBuffer<uint> o : register(u1);\n[numthreads(1, 1, 1)] void cs(uint3 id : SV_DispatchThreadID) { uint v = a.Consume(); uint x; InterlockedAdd(o[0], v, x); InterlockedAdd(o[1], 1, x); }");
    ComPtr<ID3D11Buffer> list = Buffer(std::vector<UINT>(64), D3D11_BIND_UNORDERED_ACCESS, D3D11_USAGE_DEFAULT, D3D11_RESOURCE_MISC_BUFFER_STRUCTURED, 4);
    ComPtr<ID3D11Buffer> sum = Buffer(std::vector<UINT>(4), D3D11_BIND_UNORDERED_ACCESS, D3D11_USAGE_DEFAULT, D3D11_RESOURCE_MISC_BUFFER_STRUCTURED, 4);
    ComPtr<ID3D11Buffer> args = Buffer<UINT>({ 99, 99, 1, 1, 77 }, 0, D3D11_USAGE_DEFAULT, D3D11_RESOURCE_MISC_DRAWINDIRECT_ARGS);
    if (g_Errors) return;
    ComPtr<ID3D11UnorderedAccessView> a = Uav(list.Get(), DXGI_FORMAT_UNKNOWN, 64, D3D11_BUFFER_UAV_FLAG_APPEND), s = Uav(sum.Get());
    ID3D11UnorderedAccessView* u[2] = { a.Get(), s.Get() };
    const UINT start[2] = { 0, 0 }, keep[2] = { (UINT)-1, (UINT)-1 };
    g_Ctx->CSSetShader(app.Get(), nullptr, 0);
    g_Ctx->CSSetUnorderedAccessViews(0, 2, u, start);
    g_Ctx->Dispatch(3, 1, 1);                       // 24 threads, 8 of them append: 0, 3, .. 21
    g_Ctx->CopyStructureCount(args.Get(), 4, a.Get());
    g_Ctx->CSSetShader(con.Get(), nullptr, 0);
    g_Ctx->CSSetUnorderedAccessViews(0, 2, u, keep);
    g_Ctx->DispatchIndirect(args.Get(), 4);         // as many threads as entries
    g_Ctx->CopyStructureCount(args.Get(), 16, a.Get());
    Image<UINT> i, j;
    if (!Read(sum.Get(), 0, i) || !Read(args.Get(), 0, j)) return;
    EXPECT(j.px[1] == 8 && j.px[0] == 99, "count after append %u", j.px[1]);
    EXPECT(i.px[0] == 84 && i.px[1] == 8, "consumed sum %u, count %u", i.px[0], i.px[1]);
    EXPECT(j.px[4] == 0, "count after consume %u", j.px[4]);
}

static void TestPixelUav()
{
    // A pixel shader writes u1 next to a render target, in two draws that depend on each other.
    Shaders s;
    if (!Load(s, (std::string(c_Fullscreen) + "RWTexture2D<uint> c : register(u1); RWByteAddressBuffer b : register(u2);\n"
                                              "float4 ps(float4 p : SV_Position) : SV_Target { uint v = c[p.xy]; c[p.xy] = v * 2 + 1; uint o; b.InterlockedAdd(4, 1, o); return float4(v / 255.0, 0, 0, 1); }").c_str())) return;
    Target t, c;
    if (!MakeTarget(t, 8, 8) || !MakeTarget(c, 8, 8, DXGI_FORMAT_R32_UINT, 1, 1, 1, 0, D3D11_BIND_UNORDERED_ACCESS)) return;
    ComPtr<ID3D11Buffer> raw = Buffer(std::vector<UINT>(4), D3D11_BIND_UNORDERED_ACCESS, D3D11_USAGE_DEFAULT, D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS);
    ComPtr<ID3D11UnorderedAccessView> u1 = Uav(c.tex.Get()), u2 = Uav(raw.Get(), DXGI_FORMAT_R32_TYPELESS, 4, D3D11_BUFFER_UAV_FLAG_RAW);
    if (g_Errors) return;
    const UINT five[4] = { 5, 5, 5, 5 };
    g_Ctx->ClearUnorderedAccessViewUint(u1.Get(), five);
    SetTarget(t);
    ID3D11UnorderedAccessView* u[2] = { u1.Get(), u2.Get() };
    g_Ctx->OMSetRenderTargetsAndUnorderedAccessViews(1, t.rtv.GetAddressOf(), nullptr, 1, 2, u, nullptr);
    Bind(s);
    for (int n = 0; n < 3; ++n) g_Ctx->Draw(3, 0);  // 5 -> 11 -> 23 -> 47
    g_Ctx->OMSetRenderTargets(0, nullptr, nullptr);
    Image<UINT> i, j, k;
    if (!Read(t.tex.Get(), 0, i) || !Read(c.tex.Get(), 0, j) || !Read(raw.Get(), 0, k)) return;
    PIXEL(i, 3, 5, Rgba(23, 0, 0, 255));
    EXPECT(j.at(3, 5) == 47 && j.at(7, 7) == 47, "u1 is %u, not 47", j.at(3, 5));
    EXPECT(k.px[1] == 192 && k.px[0] == 0, "u2 counts %u of 192 pixels", k.px[1]);
}

static void TestClearUav()
{
    ComPtr<ID3D11Buffer> raw = Buffer(std::vector<UINT>(32), D3D11_BIND_UNORDERED_ACCESS, D3D11_USAGE_DEFAULT, D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS);
    ComPtr<ID3D11Buffer> typed = Buffer(std::vector<UINT>(32), D3D11_BIND_UNORDERED_ACCESS), half = Buffer(std::vector<UINT>(32), D3D11_BIND_UNORDERED_ACCESS);
    ComPtr<ID3D11UnorderedAccessView> a = Uav(raw.Get(), DXGI_FORMAT_R32_TYPELESS, 8, D3D11_BUFFER_UAV_FLAG_RAW, 4), b = Uav(typed.Get(), DXGI_FORMAT_R8G8B8A8_UINT, 16, 0, 8),
                                      c = Uav(half.Get(), DXGI_FORMAT_R16G16B16A16_FLOAT, 4, 0, 1);
    Target img;
    if (g_Errors || !MakeTarget(img, 8, 8, DXGI_FORMAT_R16G16_FLOAT, 1, 1, 1, 0, D3D11_BIND_UNORDERED_ACCESS)) return;
    ComPtr<ID3D11UnorderedAccessView> d = Uav(img.tex.Get());
    const UINT u[4] = { 0x01020304u, 0x11, 0x122, 0x33 };
    const float f[4] = { 1, -2, 0.5f, 0 };
    g_Ctx->ClearUnorderedAccessViewUint(a.Get(), u);
    g_Ctx->ClearUnorderedAccessViewUint(b.Get(), u);
    g_Ctx->ClearUnorderedAccessViewFloat(c.Get(), f);
    g_Ctx->ClearUnorderedAccessViewFloat(d.Get(), f);
    Image<UINT> i, j, k, l;
    if (!Read(raw.Get(), 0, i) || !Read(typed.Get(), 0, j) || !Read(half.Get(), 0, k) || !Read(img.tex.Get(), 0, l)) return;
    EXPECT(i.px[3] == 0 && i.px[4] == u[0] && i.px[11] == u[0] && i.px[12] == 0, "raw: %08X %08X %08X %08X", i.px[3], i.px[4], i.px[11], i.px[12]);
    EXPECT(j.px[7] == 0 && j.px[8] == 0x33221104u && j.px[23] == 0x33221104u && j.px[24] == 0, "typed: %08X %08X", j.px[8], j.px[24]);
    EXPECT(k.px[1] == 0 && k.px[2] == 0xC0003C00u && k.px[3] == 0x00003800u && k.px[10] == 0, "half: %08X %08X", k.px[2], k.px[3]);
    EXPECT(l.at(7, 7) == 0xC0003C00u, "image: %08X", l.at(7, 7));
}

static void TestIndirect()
{
    // A compute shader writes the arguments of a draw.
    ComPtr<ID3D11ComputeShader> cs = LoadCs("RWByteAddressBuffer a : register(u0);\n[numthreads(1, 1, 1)] void cs() { a.Store4(0, uint4(4, 2, 0, 0)); a.Store4(16, uint4(4, 1, 0, 0)); a.Store(32, 2); }");
    ComPtr<ID3D11Buffer> args = Buffer(std::vector<UINT>(16), D3D11_BIND_UNORDERED_ACCESS, D3D11_USAGE_DEFAULT, D3D11_RESOURCE_MISC_DRAWINDIRECT_ARGS | D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS);
    ComPtr<ID3D11Buffer> ib = Buffer<UINT16>({ 0, 1, 2, 3 }, D3D11_BIND_INDEX_BUFFER);
    Shaders s;
    if (g_Errors || !Load(s, "struct O { float4 p : SV_Position; nointerpolation float4 c : C; };\nO vs(uint id : SV_VertexID, uint n : SV_InstanceID) { O o; float x = (n + (id & 1)) / 4.0 * 2 - 1; o.p = float4(x, id >> 1 ? -1 : 1, 0, 1); o.c = float4(1, n, 0, 1); return o; }\n"
                             "float4 ps(O o) : SV_Target { return o.c; }")) return;
    ComPtr<ID3D11UnorderedAccessView> u = Uav(args.Get(), DXGI_FORMAT_R32_TYPELESS, 16, D3D11_BUFFER_UAV_FLAG_RAW);
    g_Ctx->CSSetShader(cs.Get(), nullptr, 0);
    g_Ctx->CSSetUnorderedAccessViews(0, 1, u.GetAddressOf(), nullptr);
    g_Ctx->Dispatch(1, 1, 1);
    ID3D11UnorderedAccessView* none = nullptr;
    g_Ctx->CSSetUnorderedAccessViews(0, 1, &none, nullptr);
    Target t, v;
    if (!MakeTarget(t, 4, 1) || !MakeTarget(v, 4, 1)) return;
    SetTarget(t);
    Clear(t, 0, 0, 0, 0);
    Bind(s, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
    g_Ctx->DrawInstancedIndirect(args.Get(), 0);
    SetTarget(v);
    Clear(v, 0, 0, 0, 0);
    g_Ctx->IASetIndexBuffer(ib.Get(), DXGI_FORMAT_R16_UINT, 0);
    g_Ctx->DrawIndexedInstancedIndirect(args.Get(), 16);
    Image<UINT> i, j;
    if (!Read(t.tex.Get(), 0, i) || !Read(v.tex.Get(), 0, j)) return;
    PIXEL(i, 0, 0, Rgba(255, 0, 0, 255)); PIXEL(i, 1, 0, Rgba(255, 255, 0, 255)); PIXEL(i, 2, 0, 0u);
    PIXEL(j, 0, 0, Rgba(255, 0, 0, 255)); PIXEL(j, 1, 0, 0u);
}

// ---- Tests: queries ----

template <typename T> static T Result(ID3D11Asynchronous* q)
{
    T v = {};
    HRESULT hr;
    const ULONGLONG t0 = GetTickCount64();
    while ((hr = g_Ctx->GetData(q, &v, sizeof(v), 0)) == S_FALSE && GetTickCount64() - t0 < 5000) {}
    if (hr != S_OK) Fail("GetData: 0x%08lX", (unsigned long)hr);
    return v;
}

static void TestQueries()
{
    Shaders s;
    if (!Load(s, c_OnePixel)) return;
    Target t;
    if (!MakeTarget(t, 16, 16)) return;
    const auto make = [](D3D11_QUERY type) { ComPtr<ID3D11Query> q; const D3D11_QUERY_DESC d = { type, 0 }; if (FAILED(g_Dev->CreateQuery(&d, &q))) Fail("query %d", (int)type); return q; };
    ComPtr<ID3D11Query> all = make(D3D11_QUERY_OCCLUSION), part = make(D3D11_QUERY_OCCLUSION), over = make(D3D11_QUERY_OCCLUSION), stats = make(D3D11_QUERY_PIPELINE_STATISTICS),
                        t0 = make(D3D11_QUERY_TIMESTAMP), t1 = make(D3D11_QUERY_TIMESTAMP), dis = make(D3D11_QUERY_TIMESTAMP_DISJOINT), ev = make(D3D11_QUERY_EVENT);
    if (g_Errors) return;
    SetTarget(t);
    Clear(t, 0, 0, 0, 0);
    Bind(s, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
    const auto quad = [&](float w, float h) { SetConstants({ 1, 1, 1, 1, 0, 0, 16 / w, 16 / h }); g_Ctx->Draw(4, 0); };
    g_Ctx->Begin(dis.Get());
    g_Ctx->End(t0.Get());
    g_Ctx->Begin(stats.Get());
    g_Ctx->Begin(all.Get());
    quad(4, 4);                       // 16
    g_Ctx->Begin(part.Get());
    quad(16, 2);                      // 32
    g_Ctx->Begin(over.Get());
    quad(3, 1);                       // 3
    g_Ctx->End(part.Get());
    g_Ctx->Flush();
    quad(5, 1);                       // 5
    g_Ctx->End(over.Get());
    g_Ctx->End(all.Get());
    g_Ctx->End(stats.Get());
    g_Ctx->End(t1.Get());
    g_Ctx->End(dis.Get());
    g_Ctx->End(ev.Get());
    const UINT64 a = Result<UINT64>(all.Get()), b = Result<UINT64>(part.Get()), c = Result<UINT64>(over.Get());
    EXPECT(a == 56 && b == 35 && c == 8, "occlusion %llu %llu %llu, not 56 35 8", a, b, c);
    const auto st = Result<D3D11_QUERY_DATA_PIPELINE_STATISTICS>(stats.Get());
    EXPECT(st.IAVertices == 16 && st.IAPrimitives == 8 && st.PSInvocations >= 56 && st.VSInvocations >= 16, "statistics %llu %llu %llu %llu", st.IAVertices, st.IAPrimitives, st.VSInvocations, st.PSInvocations);
    const auto d = Result<D3D11_QUERY_DATA_TIMESTAMP_DISJOINT>(dis.Get());
    const UINT64 x = Result<UINT64>(t0.Get()), y = Result<UINT64>(t1.Get());
    EXPECT(!d.Disjoint && d.Frequency >= 1000000 && y > x && (y - x) < d.Frequency * 5, "timestamps %llu .. %llu at %llu Hz", x, y, d.Frequency);
    EXPECT(Result<BOOL>(ev.Get()) == TRUE, "event");
}

static void TestPredication()
{
    Shaders s;
    if (!Load(s, c_OnePixel)) return;
    Target t;
    if (!MakeTarget(t, 4, 1)) return;
    SetTarget(t);
    Clear(t, 0, 0, 0, 0);
    Bind(s, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
    const auto px = [&](float x, float g) { SetConstants({ 1, g, 0, 1, x, 0, 4, 1 }); g_Ctx->Draw(4, 0); };
    ComPtr<ID3D11Predicate> hit, miss;
    const D3D11_QUERY_DESC d = { D3D11_QUERY_OCCLUSION_PREDICATE, 0 };
    HR(g_Dev->CreatePredicate(&d, &hit));
    HR(g_Dev->CreatePredicate(&d, &miss));
    g_Ctx->Begin(hit.Get()); px(0, 0); g_Ctx->End(hit.Get());
    g_Ctx->Begin(miss.Get()); px(100, 0); g_Ctx->End(miss.Get());
    g_Ctx->SetPredication(hit.Get(), FALSE); px(1, 0);        // drawn: the result is TRUE
    g_Ctx->SetPredication(miss.Get(), FALSE); px(2, 0);       // skipped
    g_Ctx->SetPredication(hit.Get(), TRUE); px(2, 0);         // skipped
    g_Ctx->SetPredication(miss.Get(), TRUE); px(3, 1);        // drawn
    g_Ctx->SetPredication(nullptr, FALSE);
    Image<UINT> i;
    if (!Read(t.tex.Get(), 0, i)) return;
    PIXEL(i, 0, 0, Rgba(255, 0, 0, 255)); PIXEL(i, 1, 0, Rgba(255, 0, 0, 255)); PIXEL(i, 2, 0, 0u); PIXEL(i, 3, 0, Rgba(255, 255, 0, 255));
}

// ---- Tests: sharing ----

static HRESULT NewDevice(ComPtr<ID3D11Device>& dev, ComPtr<ID3D11DeviceContext>& ctx);

static void TestShared()
{
    // Two devices draw into one texture by turns; each has to see what the other has drawn.
    ComPtr<ID3D11Device> dev2;
    ComPtr<ID3D11DeviceContext> ctx2;
    HR(NewDevice(dev2, ctx2));
    for (int keyed = 0; keyed < 2; ++keyed) {
        Target t;
        if (!MakeTarget(t, 37, 21, DXGI_FORMAT_B8G8R8A8_UNORM, 1, 1, 1, keyed ? D3D11_RESOURCE_MISC_SHARED_KEYEDMUTEX : D3D11_RESOURCE_MISC_SHARED)) return;
        ComPtr<IDXGIResource> dx;
        HANDLE h = nullptr;
        HR(t.tex.As(&dx));
        HR(dx->GetSharedHandle(&h));
        ComPtr<ID3D11Texture2D> t2;
        ComPtr<ID3D11RenderTargetView> r2;
        HR(dev2->OpenSharedResource(h, IID_PPV_ARGS(&t2)));
        HR(dev2->CreateRenderTargetView(t2.Get(), nullptr, &r2));
        ComPtr<IDXGIKeyedMutex> m1, m2;
        if (keyed) { HR(t.tex.As(&m1)); HR(t2.As(&m2)); }
        ComPtr<ID3D11DeviceContext1> c1, c2;
        HR(g_Ctx.As(&c1));
        HR(ctx2.As(&c2));
        for (UINT n = 0; n < 6; ++n) {
            const float c[4] = { 0, 0, (n + 1) * 0.1f, 1 };
            const D3D11_RECT rc = { (LONG)n * 2, 0, (LONG)n * 2 + 2, 21 };
            if (n & 1) {
                if (keyed) HR(m2->AcquireSync(0, 2000));
                c2->ClearView(r2.Get(), c, &rc, 1);
                ctx2->Flush();
                if (keyed) HR(m2->ReleaseSync(0));
            } else {
                if (keyed) HR(m1->AcquireSync(0, 2000));
                c1->ClearView(t.rtv.Get(), c, &rc, 1);
                g_Ctx->Flush();
                if (keyed) HR(m1->ReleaseSync(0));
            }
            if (keyed) HR(m1->AcquireSync(0, 2000));
            Image<UINT> i;
            const bool ok = Read(t.tex.Get(), 0, i);
            if (keyed) HR(m1->ReleaseSync(0));
            if (!ok) return;
            for (UINT k = 0; k <= n; ++k)
                EXPECT(Near(i.at(k * 2 + 1, 20), 0xFF000000u | (UINT)((k + 1) * 25.5f + 0.5f)), "%s: after turn %u, stripe %u is %08X", keyed ? "keyed mutex" : "shared", n, k, i.at(k * 2 + 1, 20));
        }
    }
}

// ---- Tests: capabilities ----

static void TestCaps()
{
    printf("    feature level %X.%X\n", (UINT)g_Level >> 12, ((UINT)g_Level >> 8) & 15);
    // What ANGLE needs to give Chromium a GLES 3 context with multisampled RGBA8 (bug 2)
    const struct { DXGI_FORMAT f; UINT need; const char* name; } c[] = {
        { DXGI_FORMAT_R8G8B8A8_UNORM, D3D11_FORMAT_SUPPORT_TEXTURE2D | D3D11_FORMAT_SUPPORT_SHADER_SAMPLE | D3D11_FORMAT_SUPPORT_RENDER_TARGET | D3D11_FORMAT_SUPPORT_BLENDABLE | D3D11_FORMAT_SUPPORT_MULTISAMPLE_RENDERTARGET | D3D11_FORMAT_SUPPORT_MULTISAMPLE_RESOLVE | D3D11_FORMAT_SUPPORT_TYPED_UNORDERED_ACCESS_VIEW, "RGBA8" },
        { DXGI_FORMAT_B8G8R8A8_UNORM, D3D11_FORMAT_SUPPORT_RENDER_TARGET | D3D11_FORMAT_SUPPORT_MULTISAMPLE_RENDERTARGET | D3D11_FORMAT_SUPPORT_DISPLAY, "BGRA8" },
        { DXGI_FORMAT_R16G16B16A16_FLOAT, D3D11_FORMAT_SUPPORT_RENDER_TARGET | D3D11_FORMAT_SUPPORT_MULTISAMPLE_RENDERTARGET, "RGBA16F" },
        { DXGI_FORMAT_R8_UNORM, D3D11_FORMAT_SUPPORT_RENDER_TARGET | D3D11_FORMAT_SUPPORT_SHADER_SAMPLE, "R8" },
        { DXGI_FORMAT_D24_UNORM_S8_UINT, D3D11_FORMAT_SUPPORT_DEPTH_STENCIL | D3D11_FORMAT_SUPPORT_MULTISAMPLE_RENDERTARGET, "D24S8" },
        { DXGI_FORMAT_R32G32B32A32_FLOAT, D3D11_FORMAT_SUPPORT_IA_VERTEX_BUFFER | D3D11_FORMAT_SUPPORT_RENDER_TARGET | D3D11_FORMAT_SUPPORT_BUFFER, "RGBA32F" },
        { DXGI_FORMAT_R32G32B32_FLOAT, D3D11_FORMAT_SUPPORT_IA_VERTEX_BUFFER, "RGB32F" },
        { DXGI_FORMAT_R16_UINT, D3D11_FORMAT_SUPPORT_IA_INDEX_BUFFER | D3D11_FORMAT_SUPPORT_RENDER_TARGET, "R16UI" },
        { DXGI_FORMAT_BC1_UNORM, D3D11_FORMAT_SUPPORT_TEXTURE2D | D3D11_FORMAT_SUPPORT_SHADER_SAMPLE, "BC1" },
        { DXGI_FORMAT_BC7_UNORM, D3D11_FORMAT_SUPPORT_TEXTURE2D | D3D11_FORMAT_SUPPORT_SHADER_SAMPLE, "BC7" },
        { DXGI_FORMAT_R11G11B10_FLOAT, D3D11_FORMAT_SUPPORT_RENDER_TARGET, "R11G11B10F" }, { DXGI_FORMAT_R10G10B10A2_UNORM, D3D11_FORMAT_SUPPORT_RENDER_TARGET, "RGB10A2" } };
    for (const auto& k : c) {
        UINT s = 0, q2 = 0, q4 = 0, q8 = 0;
        (void)g_Dev->CheckFormatSupport(k.f, &s);
        (void)g_Dev->CheckMultisampleQualityLevels(k.f, 2, &q2);
        (void)g_Dev->CheckMultisampleQualityLevels(k.f, 4, &q4);
        (void)g_Dev->CheckMultisampleQualityLevels(k.f, 8, &q8);
        printf("    %-11s 0x%08X MSAA 2x:%u 4x:%u 8x:%u\n", k.name, s, q2, q4, q8);
        if ((s & k.need) != k.need) Fail("%s misses 0x%X", k.name, k.need & ~s);
        if ((k.need & D3D11_FORMAT_SUPPORT_MULTISAMPLE_RENDERTARGET) && !q4) Fail("%s has no 4x multisampling", k.name);
    }
    D3D11_FEATURE_DATA_D3D11_OPTIONS o = {};
    if (SUCCEEDED(g_Dev->CheckFeatureSupport(D3D11_FEATURE_D3D11_OPTIONS, &o, sizeof(o))))
        printf("    logicop %d uavonly %d discard %d cbpartial %d cboffset %d mapcb %d mapsrv %d fssample %d clearview %d\n", o.OutputMergerLogicOp, o.UAVOnlyRenderingForcedSampleCount, o.DiscardAPIsSeenByDriver,
               o.ConstantBufferPartialUpdate, o.ConstantBufferOffsetting, o.MapNoOverwriteOnDynamicConstantBuffer, o.MapNoOverwriteOnDynamicBufferSRV, o.MultisampleRTVWithForcedSampleCountOne, o.ClearView);
    D3D11_FEATURE_DATA_D3D11_OPTIONS1 o1 = {};
    if (SUCCEEDED(g_Dev->CheckFeatureSupport(D3D11_FEATURE_D3D11_OPTIONS1, &o1, sizeof(o1))))
        printf("    opts1: tiled %d minmax %d cleardepth %d mapdef %d\n", (int)o1.TiledResourcesTier, o1.MinMaxFiltering, o1.ClearViewAlsoSupportsDepthOnlyFormats, o1.MapOnDefaultBuffers);
}

static void TestManyObjects()
{
    // Create, use and destroy objects without a flush in between.
    Shaders s;
    if (!Load(s, c_Sample, "vs", "load")) return;
    Target t;
    if (!MakeTarget(t, 32, 32)) return;
    SetTarget(t);
    Bind(s);
    for (UINT n = 0; n < 400; ++n) {
        std::vector<UINT> px(32 * 32, 0xFF000000u | n);
        const D3D11_TEXTURE2D_DESC d = { 32, 32, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, { 1, 0 }, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE, 0, 0 };
        const D3D11_SUBRESOURCE_DATA sd = { px.data(), 128, 0 };
        ComPtr<ID3D11Texture2D> x;
        ComPtr<ID3D11ShaderResourceView> v;
        HR(g_Dev->CreateTexture2D(&d, &sd, &x));
        HR(g_Dev->CreateShaderResourceView(x.Get(), nullptr, &v));
        g_Ctx->PSSetShaderResources(0, 1, v.GetAddressOf());
        const D3D11_VIEWPORT vp = { (float)(n % 32), (float)(n / 32), 1, 1, 0, 1 };
        g_Ctx->RSSetViewports(1, &vp);
        g_Ctx->Draw(3, 0);
        ID3D11ShaderResourceView* none = nullptr;
        g_Ctx->PSSetShaderResources(0, 1, &none);
    }
    Image<UINT> i;
    if (!Read(t.tex.Get(), 0, i)) return;
    for (UINT n = 0; n < 400; ++n) if (g_Check && i.at(n % 32, n / 32) != (0xFF000000u | n)) { Fail("texture %u gave %08X", n, i.at(n % 32, n / 32)); return; }
}

// ---- Tests: windows (only in an interactive session, with --window) ----

struct Window {
    HWND h = nullptr;
    ~Window() { if (h) DestroyWindow(h); }
};

static void Pump()
{
    MSG m;
    while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) { TranslateMessage(&m); DispatchMessageW(&m); }
}

static bool OpenWindow(Window& w, UINT width, UINT height)
{
    WNDCLASSW wc = {};
    wc.lpfnWndProc = DefWindowProcW;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"epid3dtest";
    RegisterClassW(&wc);
    RECT r = { 0, 0, (LONG)width, (LONG)height };
    AdjustWindowRectEx(&r, WS_OVERLAPPEDWINDOW, FALSE, WS_EX_TOPMOST);
    w.h = CreateWindowExW(WS_EX_TOPMOST | WS_EX_NOACTIVATE, wc.lpszClassName, L"epid3dtest", WS_OVERLAPPEDWINDOW, 120, 160, r.right - r.left, r.bottom - r.top, nullptr, nullptr, wc.hInstance, nullptr);
    if (!w.h) { Fail("no window: %lu", GetLastError()); return false; }
    const DWM_WINDOW_CORNER_PREFERENCE square = DWMWCP_DONOTROUND;     // round corners would hide pixels
    DwmSetWindowAttribute(w.h, DWMWA_WINDOW_CORNER_PREFERENCE, &square, sizeof(square));
    ShowWindow(w.h, SW_SHOWNOACTIVATE);
    UpdateWindow(w.h);
    Pump();
    return true;
}

static bool MakeSwapChain(ComPtr<IDXGISwapChain1>& sc, HWND h, DXGI_FORMAT f, DXGI_SWAP_EFFECT e, UINT buffers)
{
    ComPtr<IDXGIDevice> dx;
    ComPtr<IDXGIAdapter> ad;
    ComPtr<IDXGIFactory2> fac;
    DXGI_SWAP_CHAIN_DESC1 d = {};
    d.Format = f;
    d.SampleDesc.Count = 1;
    d.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    d.BufferCount = buffers;
    d.SwapEffect = e;
    HRESULT hr = g_Dev.As(&dx);
    if (SUCCEEDED(hr)) hr = dx->GetAdapter(&ad);
    if (SUCCEEDED(hr)) hr = ad->GetParent(IID_PPV_ARGS(&fac));
    if (SUCCEEDED(hr)) hr = fac->CreateSwapChainForHwnd(g_Dev.Get(), h, &d, nullptr, nullptr, &sc);
    if (FAILED(hr)) Fail("swap chain format %d effect %d: 0x%08lX", (int)f, (int)e, (unsigned long)hr);
    return SUCCEEDED(hr);
}

// The client area of a window as it is on the screen
static bool Capture(HWND h, Image<UINT>& out)
{
    RECT r;
    GetClientRect(h, &r);
    POINT p = { 0, 0 };
    ClientToScreen(h, &p);
    out.w = (UINT)r.right; out.h = (UINT)r.bottom; out.d = 1;
    out.px.assign((size_t)out.w * out.h, 0);
    BITMAPINFO bi = {};
    bi.bmiHeader = { sizeof(BITMAPINFOHEADER), (LONG)out.w, -(LONG)out.h, 1, 32, BI_RGB };
    HDC screen = GetDC(nullptr), mem = CreateCompatibleDC(screen);
    void* bits = nullptr;
    HBITMAP bmp = CreateDIBSection(screen, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    HGDIOBJ old = SelectObject(mem, bmp);
    const bool ok = bits && BitBlt(mem, 0, 0, (int)out.w, (int)out.h, screen, p.x, p.y, SRCCOPY);
    GdiFlush();
    if (ok) memcpy(out.px.data(), bits, out.px.size() * 4);
    for (UINT& v : out.px) v &= 0xFFFFFFu;
    SelectObject(mem, old);
    DeleteObject(bmp);
    DeleteDC(mem);
    ReleaseDC(nullptr, screen);
    return ok;
}

static void TestPresent()
{
    const struct { const char* name; DXGI_FORMAT f; DXGI_SWAP_EFFECT e; UINT buffers, w, h; } c[] = {
        { "blt BGRA8", DXGI_FORMAT_B8G8R8A8_UNORM, DXGI_SWAP_EFFECT_DISCARD, 1, 317, 201 }, { "blt RGBA8", DXGI_FORMAT_R8G8B8A8_UNORM, DXGI_SWAP_EFFECT_DISCARD, 2, 320, 240 },
        { "blt sequential", DXGI_FORMAT_B8G8R8A8_UNORM, DXGI_SWAP_EFFECT_SEQUENTIAL, 1, 256, 128 }, { "blt RGBA16F", DXGI_FORMAT_R16G16B16A16_FLOAT, DXGI_SWAP_EFFECT_DISCARD, 1, 256, 128 },
        { "flip BGRA8", DXGI_FORMAT_B8G8R8A8_UNORM, DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL, 2, 317, 201 }, { "flip RGBA8", DXGI_FORMAT_R8G8B8A8_UNORM, DXGI_SWAP_EFFECT_FLIP_DISCARD, 3, 320, 240 } };
    for (const auto& k : c) {
        Window w;
        ComPtr<IDXGISwapChain1> sc;
        if (!OpenWindow(w, k.w, k.h) || !MakeSwapChain(sc, w.h, k.f, k.e, k.buffers)) continue;
        ComPtr<ID3D11DeviceContext1> c1;
        HR(g_Ctx.As(&c1));
        for (UINT n = 0; n < 12; ++n) {
            ComPtr<ID3D11Texture2D> back;
            ComPtr<ID3D11RenderTargetView> rtv;
            HR(sc->GetBuffer(0, IID_PPV_ARGS(&back)));
            HR(g_Dev->CreateRenderTargetView(back.Get(), nullptr, &rtv));
            // Four colours that move by one quadrant per frame
            const float col[4][4] = { { 1, 0, 0, 1 }, { 0, 1, 0, 1 }, { 0, 0, 1, 1 }, { 1, 1, 1, 1 } };
            const LONG mx = (LONG)k.w / 2, my = (LONG)k.h / 2;
            const D3D11_RECT q[4] = { { 0, 0, mx, my }, { mx, 0, (LONG)k.w, my }, { 0, my, mx, (LONG)k.h }, { mx, my, (LONG)k.w, (LONG)k.h } };
            for (UINT i = 0; i < 4; ++i) c1->ClearView(rtv.Get(), col[(i + n + 1) & 3], &q[i], 1);
            HR(sc->Present(1, 0));
            Pump();
        }
        Sleep(250);
        Image<UINT> i;
        if (!Capture(w.h, i)) { Fail("%s: no capture", k.name); continue; }
        const UINT want[4] = { 0xFF0000u, 0x00FF00u, 0x0000FFu, 0xFFFFFFu };   // frame 11 shows them in order
        const UINT xs[4] = { 1, k.w / 2 - 2, k.w / 2 + 1, k.w - 2 }, ys[4] = { 1, k.h / 2 - 2, k.h / 2 + 1, k.h - 2 };
        for (UINT y = 0; y < 4; ++y) for (UINT x = 0; x < 4; ++x)
            EXPECT(Near(i.at(xs[x], ys[y]), want[(y / 2) * 2 + x / 2], 2), "%s: screen pixel (%u,%u) is %06X, not %06X", k.name, xs[x], ys[y], i.at(xs[x], ys[y]), want[(y / 2) * 2 + x / 2]);
    }
}

// Whole windows of one colour per frame. A capture with two colours shows parts of two frames.
static void TearingRun(const char* name, DXGI_SWAP_EFFECT effect, UINT buffers, int allowedPercent)
{
    Window w;
    ComPtr<IDXGISwapChain1> sc;
    const UINT width = 640, height = 640;
    if (!OpenWindow(w, width, height) || !MakeSwapChain(sc, w.h, DXGI_FORMAT_B8G8R8A8_UNORM, effect, buffers)) return;
    struct Shared { HWND h; volatile LONG stop, captures, torn, changes; } sh = { w.h, 0, 0, 0, 0 };
    HANDLE th = CreateThread(nullptr, 0, [](void* p) -> DWORD {
        Shared& s = *static_cast<Shared*>(p);
        UINT last = 0;
        Sleep(300);
        while (!s.stop) {
            Image<UINT> i;
            if (!Capture(s.h, i) || i.px.empty()) continue;
            ++s.captures;
            const UINT first = i.px[0];
            s.changes += first != last;
            last = first;
            UINT y = 0;
            while (y < i.h && i.at(0, y) == first && i.at(i.w - 1, y) == first && i.at(i.w / 2, y) == first) ++y;
            if (y < i.h) { if (++s.torn <= 3) printf("    capture %ld: %06X above row %u, there %06X %06X %06X\n", s.captures, first, y, i.at(0, y), i.at(i.w / 2, y), i.at(i.w - 1, y)); }
        }
        return 0;
    }, &sh, 0, nullptr);
    UINT frames = 0;
    const ULONGLONG t0 = GetTickCount64();
    while (GetTickCount64() - t0 < 5000) {
        const float c[4] = { (frames & 1) ? 1.0f : 0.0f, (frames & 2) ? 1.0f : 0.0f, (frames & 4) ? 1.0f : 0.0f, 1 };
        ComPtr<ID3D11Texture2D> back;
        ComPtr<ID3D11RenderTargetView> rtv;
        if (FAILED(sc->GetBuffer(0, IID_PPV_ARGS(&back))) || FAILED(g_Dev->CreateRenderTargetView(back.Get(), nullptr, &rtv))) { Fail("back buffer"); break; }
        g_Ctx->ClearRenderTargetView(rtv.Get(), c);
        if (FAILED(sc->Present(0, 0))) { Fail("Present"); break; }
        ++frames;
        Pump();
    }
    sh.stop = 1;
    WaitForSingleObject(th, 5000);
    CloseHandle(th);
    printf("    %s: %u frames, %ld captures, %ld colour changes, %ld torn\n", name, frames, sh.captures, sh.changes, sh.torn);
    EXPECT(sh.captures > 20 && sh.changes > 5, "%s: the window does not change", name);
    EXPECT(sh.torn * 100 <= sh.captures * allowedPercent, "%s: torn frames on the screen", name);
}

static void TestTearing()
{
    // DWM never reads a flip model buffer that is being drawn, so this shows how often the captures themselves tear (up
    // to 1 in 100). Then bug 4: without flip model, DWM reads the surface of the window while it may be written.
    TearingRun("flip", DXGI_SWAP_EFFECT_FLIP_DISCARD, 3, 3);
    TearingRun("blt", DXGI_SWAP_EFFECT_DISCARD, 1, 3);
}

// ---- Tests: D3D11 Feature Level 11_1 ----

static void TestFl111Caps()
{
    EXPECT(g_Level == D3D_FEATURE_LEVEL_11_1, "feature level is 0x%X, not 11_1 (0x%X)", (UINT)g_Level, (UINT)D3D_FEATURE_LEVEL_11_1);
    D3D11_FEATURE_DATA_D3D11_OPTIONS o = {};
    HR(g_Dev->CheckFeatureSupport(D3D11_FEATURE_D3D11_OPTIONS, &o, sizeof(o)));
    EXPECT(o.ConstantBufferOffsetting != FALSE, "ConstantBufferOffsetting is FALSE");
    EXPECT(o.ConstantBufferPartialUpdate != FALSE, "ConstantBufferPartialUpdate is FALSE");
    EXPECT(o.OutputMergerLogicOp != FALSE, "OutputMergerLogicOp is FALSE");
    EXPECT(o.ClearView != FALSE, "ClearView is FALSE");
    EXPECT(o.UAVOnlyRenderingForcedSampleCount != FALSE, "UAVOnlyRenderingForcedSampleCount is FALSE");
    EXPECT(o.SAD4ShaderInstructions != FALSE, "SAD4ShaderInstructions is FALSE");

    const struct { DXGI_FORMAT fmt; bool wantLogicOp; const char* name; } fmts[] = {
        { DXGI_FORMAT_R8G8B8A8_UINT, true, "RGBA8_UINT" },
        { DXGI_FORMAT_R16G16B16A16_FLOAT, false, "RGBA16_FLOAT" },
        { DXGI_FORMAT_R8G8B8A8_UNORM_SRGB, false, "RGBA8_SRGB" },
    };
    for (const auto& f : fmts) {
        D3D11_FEATURE_DATA_FORMAT_SUPPORT2 s2 = { f.fmt, 0 };
        HR(g_Dev->CheckFeatureSupport(D3D11_FEATURE_FORMAT_SUPPORT2, &s2, sizeof(s2)));
        const bool has = (s2.OutFormatSupport2 & D3D11_FORMAT_SUPPORT2_OUTPUT_MERGER_LOGIC_OP) != 0;
        EXPECT(has == f.wantLogicOp, "%s LogicOp support is %d, expected %d", f.name, (int)has, (int)f.wantLogicOp);
    }
}

static void TestFl111CbOffset()
{
    ComPtr<ID3D11DeviceContext1> c1;
    HR(g_Ctx.As(&c1));

    Shaders s;
    if (!Load(s, "cbuffer VsCb : register(b0) { float4 rect; };\n"
                 "cbuffer PsCb : register(b0) { float4 col0; float4 col1; };\n"
                 "float4 vs(uint id : SV_VertexID) : SV_Position {\n"
                 "  float2 q = float2(id & 1, id >> 1);\n"
                 "  float2 p = lerp(rect.xy, rect.zw, q);\n"
                 "  return float4(p.x * 2 - 1, 1 - p.y * 2, 0, 1);\n"
                 "}\n"
                 "float4 ps() : SV_Target { return col0 + col1; }")) return;

    struct Slice { float v[16][4]; }; // 16 float4 constants = 256 bytes
    static_assert(sizeof(Slice) == 256, "16 constants");
    std::vector<Slice> init(6);
    memset(init.data(), 0, init.size() * sizeof(Slice));
    // Slice 0 (offset 0): rect [0, 0.25) x [0, 1]
    init[0].v[0][0] = 0.0f; init[0].v[0][1] = 0.0f; init[0].v[0][2] = 0.25f; init[0].v[0][3] = 1.0f;
    // Slice 1 (offset 16 constants): PS color for draw 0 = (1, 0, 0, 1)
    init[1].v[0][0] = 1.0f; init[1].v[0][3] = 1.0f;
    // Slice 2 (offset 32 constants): rect [0.25, 0.5) x [0, 1]
    init[2].v[0][0] = 0.25f; init[2].v[0][1] = 0.0f; init[2].v[0][2] = 0.5f; init[2].v[0][3] = 1.0f;
    // Slice 3 (offset 48 constants): PS color for draw 1 = (0, 0.5, 0.25, 1)
    init[3].v[0][1] = 0.5f; init[3].v[1][2] = 0.25f; init[3].v[0][3] = 1.0f;
    // Slice 5 (offset 80 constants): pre-populate col0 = (0, 0.5, 0, 1); col1 will be partially patched
    init[5].v[0][1] = 0.5f; init[5].v[0][3] = 1.0f;

    ComPtr<ID3D11Buffer> cb = Buffer(init, D3D11_BIND_CONSTANT_BUFFER);
    Target t;
    if (!MakeTarget(t, 16, 4)) return;
    SetTarget(t);
    Clear(t, 0, 0, 0, 0);
    Bind(s, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);

    ID3D11Buffer* b = cb.Get();
    UINT vsFirst = 0, vsNum = 16, psFirst = 16, psNum = 16;
    c1->VSSetConstantBuffers1(0, 1, &b, &vsFirst, &vsNum);
    c1->PSSetConstantBuffers1(0, 1, &b, &psFirst, &psNum);
    g_Ctx->Draw(4, 0); // x in [0, 4): red (255, 0, 0, 255)

    // Non-zero offsets for both VS and PS
    vsFirst = 32; psFirst = 48;
    c1->VSSetConstantBuffers1(0, 1, &b, &vsFirst, &vsNum);
    c1->PSSetConstantBuffers1(0, 1, &b, &psFirst, &psNum);
    g_Ctx->Draw(4, 0); // x in [4, 8): (0, 128, 64, 255)

    // Partial 16-byte UpdateSubresource1 (COPY_NO_OVERWRITE) into unused slices 4 & 5, preserving col0 in slice 5
    const float newRect4[4] = { 0.5f, 0.0f, 0.75f, 1.0f };
    const float newCol1[4] = { 0.25f, 0.0f, 0.75f, 0.0f };
    const D3D11_BOX boxRect4 = { 1024, 0, 0, 1040, 1, 1 };
    const D3D11_BOX boxCol1 = { 1280 + 16, 0, 0, 1280 + 32, 1, 1 };
    c1->UpdateSubresource1(cb.Get(), 0, &boxRect4, newRect4, 0, 0, D3D11_COPY_NO_OVERWRITE);
    c1->UpdateSubresource1(cb.Get(), 0, &boxCol1, newCol1, 0, 0, D3D11_COPY_NO_OVERWRITE);
    vsFirst = 64; psFirst = 80;
    c1->VSSetConstantBuffers1(0, 1, &b, &vsFirst, &vsNum);
    c1->PSSetConstantBuffers1(0, 1, &b, &psFirst, &psNum);
    g_Ctx->Draw(4, 0); // x in [8, 12): col0=(0,0.5,0,1) + col1=(0.25,0,0.75,0) = (64, 128, 191, 255)

    // UpdateSubresource1 with COPY_DISCARD (slice 0) followed by COPY_NO_OVERWRITE (slice 1)
    Slice s0 = {}, s1 = {};
    s0.v[0][0] = 0.75f; s0.v[0][1] = 0.0f; s0.v[0][2] = 1.0f; s0.v[0][3] = 1.0f;
    s1.v[0][0] = 0.0f; s1.v[0][1] = 0.25f; s1.v[0][2] = 1.0f; s1.v[0][3] = 1.0f;
    const D3D11_BOX box0 = { 0, 0, 0, 256, 1, 1 };
    const D3D11_BOX box1 = { 256, 0, 0, 512, 1, 1 };
    c1->UpdateSubresource1(cb.Get(), 0, &box0, &s0, 0, 0, D3D11_COPY_DISCARD);
    c1->UpdateSubresource1(cb.Get(), 0, &box1, &s1, 0, 0, D3D11_COPY_NO_OVERWRITE);
    vsFirst = 0; psFirst = 16;
    c1->VSSetConstantBuffers1(0, 1, &b, &vsFirst, &vsNum);
    c1->PSSetConstantBuffers1(0, 1, &b, &psFirst, &psNum);
    g_Ctx->Draw(4, 0); // x in [12, 16): (0, 64, 255, 255)

    Image<UINT> img;
    if (!Read(t.tex.Get(), 0, img)) return;
    PIXEL(img, 1, 1, Rgba(255, 0, 0, 255));
    PIXEL(img, 5, 1, Rgba(0, 128, 64, 255));
    PIXEL(img, 9, 1, Rgba(64, 128, 191, 255));
    PIXEL(img, 13, 1, Rgba(0, 64, 255, 255));

    // Also verify sub-256-byte partial UpdateSubresource1 on a structured buffer
    ComPtr<ID3D11Buffer> sb = Buffer(std::vector<UINT>({ 10, 20, 30, 40 }), D3D11_BIND_SHADER_RESOURCE, D3D11_USAGE_DEFAULT, D3D11_RESOURCE_MISC_BUFFER_STRUCTURED, 4);
    const UINT patch[2] = { 77, 88 };
    const D3D11_BOX sbBox = { 4, 0, 0, 12, 1, 1 };
    c1->UpdateSubresource1(sb.Get(), 0, &sbBox, patch, 0, 0, 0);
    Image<UINT> iSb;
    if (!Read(sb.Get(), 0, iSb)) return;
    EXPECT(iSb.at(0, 0) == 10u && iSb.at(1, 0) == 77u && iSb.at(2, 0) == 88u && iSb.at(3, 0) == 40u,
           "structured buffer partial UpdateSubresource1: got %u %u %u %u", iSb.at(0, 0), iSb.at(1, 0), iSb.at(2, 0), iSb.at(3, 0));
}

static void TestFl111LogicOp()
{
    ComPtr<ID3D11Device1> d1;
    HR(g_Dev.As(&d1));

    Shaders sUnorm, sUint;
    const std::string srcUnorm = std::string(c_Fullscreen) +
                                 "cbuffer C : register(b0) { float4 c; };\nfloat4 ps() : SV_Target { return c; }";
    const std::string srcUint = std::string(c_Fullscreen) +
                                "cbuffer C : register(b0) { uint4 c; };\nuint4 ps() : SV_Target { return c; }";
    if (!Load(sUnorm, srcUnorm.c_str()) || !Load(sUint, srcUint.c_str())) return;

    const struct { D3D11_LOGIC_OP op; const char* name; UINT (*fn)(UINT, UINT); } ops[] = {
        { D3D11_LOGIC_OP_XOR, "XOR", [](UINT s, UINT d) { return s ^ d; } },
        { D3D11_LOGIC_OP_AND, "AND", [](UINT s, UINT d) { return s & d; } },
        { D3D11_LOGIC_OP_OR,  "OR",  [](UINT s, UINT d) { return s | d; } },
    };

    const UINT dstBytes[4] = { 0xAA, 0x55, 0xF0, 0x0F };
    const UINT srcBytes[4] = { 0x33, 0xCC, 0x5A, 0xF0 };
    const float dstF[4] = { dstBytes[0] / 255.0f, dstBytes[1] / 255.0f, dstBytes[2] / 255.0f, dstBytes[3] / 255.0f };
    const float srcF[4] = { srcBytes[0] / 255.0f, srcBytes[1] / 255.0f, srcBytes[2] / 255.0f, srcBytes[3] / 255.0f };
    ComPtr<ID3D11Buffer> cbF = Buffer(std::vector<float>(srcF, srcF + 4), D3D11_BIND_CONSTANT_BUFFER);
    ComPtr<ID3D11Buffer> cbU = Buffer(std::vector<UINT>(srcBytes, srcBytes + 4), D3D11_BIND_CONSTANT_BUFFER);

    for (const auto& o : ops) {
        D3D11_BLEND_DESC1 bd = {};
        bd.RenderTarget[0].BlendEnable = FALSE;
        bd.RenderTarget[0].LogicOpEnable = TRUE;
        bd.RenderTarget[0].LogicOp = o.op;
        bd.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
        ComPtr<ID3D11BlendState1> bs;
        HR(d1->CreateBlendState1(&bd, &bs));

        const UINT want = Rgba(o.fn(srcBytes[0], dstBytes[0]), o.fn(srcBytes[1], dstBytes[1]),
                               o.fn(srcBytes[2], dstBytes[2]), o.fn(srcBytes[3], dstBytes[3]));

        // R8G8B8A8_UNORM (hardware ROP supports UNORM logic ops; WARP leaves UNORM logic ops undefined/copy)
        Target tUnorm;
        if (!MakeTarget(tUnorm, 8, 8, DXGI_FORMAT_R8G8B8A8_UNORM)) return;
        SetTarget(tUnorm);
        Clear(tUnorm, dstF[0], dstF[1], dstF[2], dstF[3]);
        Bind(sUnorm);
        g_Ctx->PSSetConstantBuffers(0, 1, cbF.GetAddressOf());
        g_Ctx->OMSetBlendState(bs.Get(), nullptr, 0xFFFFFFFFu);
        g_Ctx->Draw(3, 0);
        Image<UINT> iUnorm;
        if (!Read(tUnorm.tex.Get(), 0, iUnorm)) return;
        if (!g_Warp) EXPECT(iUnorm.at(3, 3) == want, "UNORM %s: got %08X, want %08X", o.name, iUnorm.at(3, 3), want);

        // R8G8B8A8_UINT
        Target tUint;
        if (!MakeTarget(tUint, 8, 8, DXGI_FORMAT_R8G8B8A8_UINT)) return;
        SetTarget(tUint);
        const float dstUintF[4] = { (float)dstBytes[0], (float)dstBytes[1], (float)dstBytes[2], (float)dstBytes[3] };
        g_Ctx->ClearRenderTargetView(tUint.rtv.Get(), dstUintF);
        Bind(sUint);
        g_Ctx->PSSetConstantBuffers(0, 1, cbU.GetAddressOf());
        g_Ctx->OMSetBlendState(bs.Get(), nullptr, 0xFFFFFFFFu);
        g_Ctx->Draw(3, 0);
        Image<UINT> iUint;
        if (!Read(tUint.tex.Get(), 0, iUint)) return;
        EXPECT(iUint.at(3, 3) == want, "UINT %s: got %08X, want %08X", o.name, iUint.at(3, 3), want);
    }
}

static void TestFl111Uav64Keep()
{
    Shaders s;
    if (!Load(s, "cbuffer C : register(b0) { uint passIdx; float3 color; };\n"
                 "RWStructuredBuffer<uint> vsUav : register(u15);\n"
                 "RWStructuredBuffer<uint> psUav : register(u16);\n"
                 "float4 vs(uint id : SV_VertexID) : SV_Position {\n"
                 "  vsUav[passIdx * 4 + id] = 0x1000u + passIdx * 0x100u + id;\n"
                 "  return float4(id == 1 ? 3 : -1, id == 2 ? -3 : 1, 0, 1);\n"
                 "}\n"
                 "float4 ps(float4 p : SV_Position) : SV_Target {\n"
                 "  if ((uint)p.x == 0 && (uint)p.y == 0) psUav[passIdx] = 0x2000u + passIdx * 0x10u;\n"
                 "  return float4(color, 1);\n"
                 "}")) return;

    struct Params { UINT passIdx; float r, g, b; };
    ComPtr<ID3D11Buffer> cb = Buffer(std::vector<Params>(1), D3D11_BIND_CONSTANT_BUFFER);
    ComPtr<ID3D11Buffer> bufVs = Buffer(std::vector<UINT>(8, 0u), D3D11_BIND_UNORDERED_ACCESS, D3D11_USAGE_DEFAULT, D3D11_RESOURCE_MISC_BUFFER_STRUCTURED, 4);
    ComPtr<ID3D11Buffer> bufPs = Buffer(std::vector<UINT>(4, 0u), D3D11_BIND_UNORDERED_ACCESS, D3D11_USAGE_DEFAULT, D3D11_RESOURCE_MISC_BUFFER_STRUCTURED, 4);
    ComPtr<ID3D11UnorderedAccessView> uavVs, uavPs;
    const CD3D11_UNORDERED_ACCESS_VIEW_DESC udVs(D3D11_UAV_DIMENSION_BUFFER, DXGI_FORMAT_UNKNOWN, 0, 8);
    const CD3D11_UNORDERED_ACCESS_VIEW_DESC udPs(D3D11_UAV_DIMENSION_BUFFER, DXGI_FORMAT_UNKNOWN, 0, 4);
    HR(g_Dev->CreateUnorderedAccessView(bufVs.Get(), &udVs, &uavVs));
    HR(g_Dev->CreateUnorderedAccessView(bufPs.Get(), &udPs, &uavPs));

    Target rtvA, rtvB;
    if (!MakeTarget(rtvA, 8, 8) || !MakeTarget(rtvB, 8, 8)) return;
    Clear(rtvA, 0, 0, 0, 0);
    Clear(rtvB, 0, 0, 0, 0);

    const D3D11_VIEWPORT vp = { 0, 0, 8, 8, 0, 1 };
    g_Ctx->RSSetViewports(1, &vp);
    Bind(s);
    g_Ctx->VSSetConstantBuffers(0, 1, cb.GetAddressOf());
    g_Ctx->PSSetConstantBuffers(0, 1, cb.GetAddressOf());

    // Bind rtvA + UAVs at slots 15 and 16
    ID3D11UnorderedAccessView* uavs[2] = { uavVs.Get(), uavPs.Get() };
    g_Ctx->OMSetRenderTargetsAndUnorderedAccessViews(1, rtvA.rtv.GetAddressOf(), nullptr, 15, 2, uavs, nullptr);
    const Params p0 = { 0, 1, 0, 0 };
    g_Ctx->UpdateSubresource(cb.Get(), 0, nullptr, &p0, 0, 0);
    g_Ctx->Draw(3, 0);

    // Swap RTV to rtvB while preserving UAVs at slots 15 & 16 via D3D11_KEEP_UNORDERED_ACCESS_VIEWS
    g_Ctx->OMSetRenderTargetsAndUnorderedAccessViews(1, rtvB.rtv.GetAddressOf(), nullptr, 0, D3D11_KEEP_UNORDERED_ACCESS_VIEWS, nullptr, nullptr);
    const Params p1 = { 1, 0, 1, 0 };
    g_Ctx->UpdateSubresource(cb.Get(), 0, nullptr, &p1, 0, 0);
    g_Ctx->Draw(3, 0);

    Image<UINT> iA, iB, iVs, iPs;
    if (!Read(rtvA.tex.Get(), 0, iA) || !Read(rtvB.tex.Get(), 0, iB) ||
        !Read(bufVs.Get(), 0, iVs) || !Read(bufPs.Get(), 0, iPs)) return;
    PIXEL(iA, 2, 2, Rgba(255, 0, 0, 255));
    PIXEL(iB, 2, 2, Rgba(0, 255, 0, 255));
    for (UINT id = 0; id < 3; ++id) {
        EXPECT(iVs.at(id, 0) == (0x1000u + id), "VS UAV pass 0 vert %u is 0x%X", id, iVs.at(id, 0));
        EXPECT(iVs.at(4 + id, 0) == (0x1100u + id), "VS UAV pass 1 (after KEEP_UAVS) vert %u is 0x%X", id, iVs.at(4 + id, 0));
    }
    EXPECT(iPs.at(0, 0) == 0x2000u, "PS UAV pass 0 is 0x%X", iPs.at(0, 0));
    EXPECT(iPs.at(1, 0) == 0x2010u, "PS UAV pass 1 (after KEEP_UAVS) is 0x%X", iPs.at(1, 0));
}

static void TestFl111ClearView()
{
    ComPtr<ID3D11DeviceContext1> c1;
    HR(g_Ctx.As(&c1));

    // 1. RTV partial rects + empty rect no-op
    Target rtv;
    if (!MakeTarget(rtv, 16, 16)) return;
    const float red[4] = { 1, 0, 0, 1 }, green[4] = { 0, 1, 0, 1 }, blue[4] = { 0, 0, 1, 1 };
    c1->ClearView(rtv.rtv.Get(), red, nullptr, 0);
    const D3D11_RECT rtvRects[2] = { { 2, 2, 6, 6 }, { 10, 10, 14, 14 } };
    c1->ClearView(rtv.rtv.Get(), green, rtvRects, 2);
    const D3D11_RECT emptyRect = { 4, 4, 4, 8 };
    c1->ClearView(rtv.rtv.Get(), blue, &emptyRect, 1);
    Image<UINT> iRtv;
    if (!Read(rtv.tex.Get(), 0, iRtv)) return;
    PIXEL(iRtv, 0, 0, Rgba(255, 0, 0, 255));
    PIXEL(iRtv, 4, 4, Rgba(0, 255, 0, 255));
    PIXEL(iRtv, 12, 12, Rgba(0, 255, 0, 255));
    PIXEL(iRtv, 8, 8, Rgba(255, 0, 0, 255));

    // 2. D32_FLOAT DSV ClearView with partial rect (optional D3D11.2 cap gated by ClearViewAlsoSupportsDepthOnlyFormats;
    //    d3d11.dll only dispatches DSV ClearView to the UMD when TiledResourcesTier >= 1)
    D3D11_FEATURE_DATA_D3D11_OPTIONS1 o1 = {};
    if (SUCCEEDED(g_Dev->CheckFeatureSupport(D3D11_FEATURE_D3D11_OPTIONS1, &o1, sizeof(o1))) &&
        o1.ClearViewAlsoSupportsDepthOnlyFormats) {
        const D3D11_TEXTURE2D_DESC dsvTd = { 8, 8, 1, 1, DXGI_FORMAT_D32_FLOAT, { 1, 0 }, D3D11_USAGE_DEFAULT, D3D11_BIND_DEPTH_STENCIL, 0, 0 };
        ComPtr<ID3D11Texture2D> dsvTex;
        ComPtr<ID3D11DepthStencilView> dsv;
        HR(g_Dev->CreateTexture2D(&dsvTd, nullptr, &dsvTex));
        HR(g_Dev->CreateDepthStencilView(dsvTex.Get(), nullptr, &dsv));
        const float dFull[4] = { 0.75f, 0, 0, 0 }, dPart[4] = { 0.25f, 0, 0, 0 };
        c1->ClearView(dsv.Get(), dFull, nullptr, 0);
        const D3D11_RECT dRect = { 2, 2, 6, 6 };
        c1->ClearView(dsv.Get(), dPart, &dRect, 1);
        Image<float> iDsv;
        if (!Read(dsvTex.Get(), 0, iDsv)) return;
        EXPECT(fabsf(iDsv.at(0, 0) - 0.75f) < 1e-4f, "DSV outside rect is %g, not 0.75", iDsv.at(0, 0));
        EXPECT(fabsf(iDsv.at(4, 4) - 0.25f) < 1e-4f, "DSV inside rect is %g, not 0.25", iDsv.at(4, 4));
    }

    // 3. 2D Texture UAV ClearView (R8G8B8A8_UNORM + R32_UINT) full & partial rect
    const D3D11_TEXTURE2D_DESC uavTd = { 16, 16, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, { 1, 0 }, D3D11_USAGE_DEFAULT, D3D11_BIND_UNORDERED_ACCESS, 0, 0 };
    ComPtr<ID3D11Texture2D> uavTex;
    ComPtr<ID3D11UnorderedAccessView> uavTexView;
    HR(g_Dev->CreateTexture2D(&uavTd, nullptr, &uavTex));
    HR(g_Dev->CreateUnorderedAccessView(uavTex.Get(), nullptr, &uavTexView));
    c1->ClearView(uavTexView.Get(), blue, nullptr, 0);
    const D3D11_RECT texRect = { 4, 4, 12, 12 };
    c1->ClearView(uavTexView.Get(), red, &texRect, 1);
    Image<UINT> iUavTex;
    if (!Read(uavTex.Get(), 0, iUavTex)) return;
    PIXEL(iUavTex, 1, 1, Rgba(0, 0, 255, 255));
    PIXEL(iUavTex, 8, 8, Rgba(255, 0, 0, 255));

    // 4. Typed Buffer UAV ClearView (R32_UINT & R8G8B8A8_UNORM) with full, partial 1D rects & out-of-row no-op
    ComPtr<ID3D11Buffer> bufU = Buffer(std::vector<UINT>(16, 0u), D3D11_BIND_UNORDERED_ACCESS);
    ComPtr<ID3D11UnorderedAccessView> uavBufU;
    const CD3D11_UNORDERED_ACCESS_VIEW_DESC bdU(D3D11_UAV_DIMENSION_BUFFER, DXGI_FORMAT_R32_UINT, 0, 16);
    HR(g_Dev->CreateUnorderedAccessView(bufU.Get(), &bdU, &uavBufU));
    const float uBase[4] = { 42.0f, 0, 0, 0 }, uPart[4] = { 1234.0f, 0, 0, 0 }, uNoop[4] = { 9999.0f, 0, 0, 0 };
    c1->ClearView(uavBufU.Get(), uBase, nullptr, 0);
    const D3D11_RECT bufRects[2] = { { 2, 0, 5, 1 }, { 10, 0, 14, 1 } };
    c1->ClearView(uavBufU.Get(), uPart, bufRects, 2);
    const D3D11_RECT emptyBufRect = { 6, 0, 6, 1 };
    c1->ClearView(uavBufU.Get(), uNoop, &emptyBufRect, 1);
    Image<UINT> iBufU;
    if (!Read(bufU.Get(), 0, iBufU)) return;
    for (UINT x = 0; x < 16; ++x) {
        const UINT want = ((x >= 2 && x < 5) || (x >= 10 && x < 14)) ? 1234u : 42u;
        EXPECT(iBufU.at(x, 0) == want, "R32_UINT buffer UAV[%u] is %u, not %u", x, iBufU.at(x, 0), want);
    }

    ComPtr<ID3D11Buffer> bufN = Buffer(std::vector<UINT>(16, 0u), D3D11_BIND_UNORDERED_ACCESS);
    ComPtr<ID3D11UnorderedAccessView> uavBufN;
    const CD3D11_UNORDERED_ACCESS_VIEW_DESC bdN(D3D11_UAV_DIMENSION_BUFFER, DXGI_FORMAT_R8G8B8A8_UNORM, 0, 16);
    HR(g_Dev->CreateUnorderedAccessView(bufN.Get(), &bdN, &uavBufN));
    c1->ClearView(uavBufN.Get(), red, nullptr, 0);
    const D3D11_RECT nRect = { 4, 0, 12, 1 };
    c1->ClearView(uavBufN.Get(), green, &nRect, 1);
    Image<UINT> iBufN;
    if (!Read(bufN.Get(), 0, iBufN)) return;
    PIXEL(iBufN, 0, 0, Rgba(255, 0, 0, 255));
    PIXEL(iBufN, 6, 0, Rgba(0, 255, 0, 255));
    PIXEL(iBufN, 15, 0, Rgba(255, 0, 0, 255));
}

static void TestFl111TirForcedSamples()
{
    ComPtr<ID3D11Device1> d1;
    HR(g_Dev.As(&d1));

    const auto makeRast = [&](UINT forcedSamples) -> ComPtr<ID3D11RasterizerState1> {
        D3D11_RASTERIZER_DESC1 rd = {};
        rd.FillMode = D3D11_FILL_SOLID;
        rd.CullMode = D3D11_CULL_NONE;
        rd.DepthClipEnable = TRUE;
        rd.ForcedSampleCount = forcedSamples;
        ComPtr<ID3D11RasterizerState1> rs;
        if (FAILED(d1->CreateRasterizerState1(&rd, &rs))) Fail("CreateRasterizerState1(ForcedSampleCount=%u)", forcedSamples);
        return rs;
    };

    // Part 1 & 2: UAV-only rendering with ForcedSampleCount = 4 and ForcedSampleCount = 8 (clean clamp on 4x-max HW)
    Shaders sUav;
    if (!Load(sUav, "cbuffer C : register(b0) { float4 pxRect; };\n"
                    "RWTexture2D<uint> outCov : register(u0);\n"
                    "float4 vs(uint id : SV_VertexID) : SV_Position {\n"
                    "  float2 q = float2(id & 1, id >> 1);\n"
                    "  float2 p = lerp(pxRect.xy, pxRect.zw, q) / float2(16, 4);\n"
                    "  return float4(p.x * 2 - 1, 1 - p.y * 2, 0, 1);\n"
                    "}\n"
                    "void ps(float4 pos : SV_Position, uint cov : SV_Coverage) {\n"
                    "  outCov[uint2(pos.xy)] = countbits(cov);\n"
                    "}")) return;

    const D3D11_TEXTURE2D_DESC td = { 16, 4, 1, 1, DXGI_FORMAT_R32_UINT, { 1, 0 }, D3D11_USAGE_DEFAULT, D3D11_BIND_UNORDERED_ACCESS, 0, 0 };
    ComPtr<ID3D11Texture2D> covTex;
    ComPtr<ID3D11UnorderedAccessView> covUav;
    HR(g_Dev->CreateTexture2D(&td, nullptr, &covTex));
    HR(g_Dev->CreateUnorderedAccessView(covTex.Get(), nullptr, &covUav));
    ComPtr<ID3D11Buffer> cb = Buffer(std::vector<float>(4, 0.0f), D3D11_BIND_CONSTANT_BUFFER);

    ComPtr<ID3D11RasterizerState1> rs0 = makeRast(0);
    ComPtr<ID3D11RasterizerState1> rs4 = makeRast(4);
    ComPtr<ID3D11RasterizerState1> rs8 = makeRast(8);
    if (!rs0 || !rs4 || !rs8) return;

    const D3D11_VIEWPORT vp = { 0, 0, 16, 4, 0, 1 };
    g_Ctx->RSSetViewports(1, &vp);
    Bind(sUav, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
    g_Ctx->VSSetConstantBuffers(0, 1, cb.GetAddressOf());
    g_Ctx->OMSetRenderTargetsAndUnorderedAccessViews(0, nullptr, nullptr, 0, 1, covUav.GetAddressOf(), nullptr);

    const UINT zero4[4] = {};
    g_Ctx->ClearUnorderedAccessViewUint(covUav.Get(), zero4);
    g_Ctx->RSSetState(rs4.Get());
    // Full quad over x=[0, 4) plus a sub-pixel strip x=[8.0, 8.45) that misses pixel center (8.5) but hits 2 of 4 samples
    const float rFull[4] = { 0.0f, 0.0f, 4.0f, 4.0f };
    const float rStrip[4] = { 8.0f, 0.0f, 8.45f, 4.0f };
    g_Ctx->UpdateSubresource(cb.Get(), 0, nullptr, rFull, 0, 0);
    g_Ctx->Draw(4, 0);
    g_Ctx->UpdateSubresource(cb.Get(), 0, nullptr, rStrip, 0, 0);
    g_Ctx->Draw(4, 0);

    Image<UINT> iCov4;
    if (!Read(covTex.Get(), 0, iCov4)) return;
    EXPECT(iCov4.at(1, 1) == 4u, "UAV-only ForcedSampleCount=4 full pixel cov bits=%u, not 4", iCov4.at(1, 1));
    EXPECT(iCov4.at(8, 1) >= 1u && iCov4.at(8, 1) < 4u, "UAV-only ForcedSampleCount=4 sub-pixel strip cov bits=%u, expected 1..3", iCov4.at(8, 1));
    EXPECT(iCov4.at(12, 1) == 0u, "UAV-only ForcedSampleCount=4 uncovered pixel cov bits=%u, not 0", iCov4.at(12, 1));

    // ForcedSampleCount = 8 (UAV-only): must succeed cleanly (8 on WARP, clamped to 4 on 4x-max Adreno 642L)
    g_Ctx->ClearUnorderedAccessViewUint(covUav.Get(), zero4);
    g_Ctx->RSSetState(rs8.Get());
    g_Ctx->UpdateSubresource(cb.Get(), 0, nullptr, rFull, 0, 0);
    g_Ctx->Draw(4, 0);
    Image<UINT> iCov8;
    if (!Read(covTex.Get(), 0, iCov8)) return;
    EXPECT(iCov8.at(1, 1) == 4u || iCov8.at(1, 1) == 8u, "UAV-only ForcedSampleCount=8 full pixel cov bits=%u, expected 4 or 8", iCov8.at(1, 1));
    EXPECT(iCov8.at(12, 1) == 0u, "UAV-only ForcedSampleCount=8 uncovered pixel cov bits=%u, not 0", iCov8.at(12, 1));

    // Part 3: 1x RTV (no DSV) with ForcedSampleCount = 4 (Direct2D TIR pattern) + pass-split back to ForcedSampleCount = 0
    Shaders sRtv;
    if (!Load(sRtv, "cbuffer C : register(b0) { float4 pxRect; float4 col; };\n"
                    "float4 vs(uint id : SV_VertexID) : SV_Position {\n"
                    "  float2 q = float2(id & 1, id >> 1);\n"
                    "  float2 p = lerp(pxRect.xy, pxRect.zw, q) / float2(16, 4);\n"
                    "  return float4(p.x * 2 - 1, 1 - p.y * 2, 0, 1);\n"
                    "}\n"
                    "float4 ps(uint cov : SV_Coverage) : SV_Target {\n"
                    "  return float4(col.r * (countbits(cov) / 4.0), col.g, col.b, 1);\n"
                    "}")) return;
    Shaders sRtv1x;
    if (!Load(sRtv1x, "cbuffer C : register(b0) { float4 pxRect; float4 col; };\n"
                      "float4 vs(uint id : SV_VertexID) : SV_Position {\n"
                      "  float2 q = float2(id & 1, id >> 1);\n"
                      "  float2 p = lerp(pxRect.xy, pxRect.zw, q) / float2(16, 4);\n"
                      "  return float4(p.x * 2 - 1, 1 - p.y * 2, 0, 1);\n"
                      "}\n"
                      "float4 ps() : SV_Target { return col; }")) return;

    struct RtvCb { float rect[4]; float col[4]; };
    ComPtr<ID3D11Buffer> cbRtv = Buffer(std::vector<RtvCb>(1), D3D11_BIND_CONSTANT_BUFFER);
    Target t;
    if (!MakeTarget(t, 16, 4, DXGI_FORMAT_R8G8B8A8_UNORM)) return;
    SetTarget(t, nullptr);
    Clear(t, 0, 0, 0, 0);
    Bind(sRtv, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
    g_Ctx->VSSetConstantBuffers(0, 1, cbRtv.GetAddressOf());
    g_Ctx->PSSetConstantBuffers(0, 1, cbRtv.GetAddressOf());
    g_Ctx->RSSetState(rs4.Get());

    const RtvCb drawFull = { { 0.0f, 0.0f, 4.0f, 4.0f }, { 1, 1, 0, 1 } };
    g_Ctx->UpdateSubresource(cbRtv.Get(), 0, nullptr, &drawFull, 0, 0);
    g_Ctx->Draw(4, 0);

    const RtvCb drawStrip = { { 8.0f, 0.0f, 8.45f, 4.0f }, { 1, 0, 0, 1 } };
    g_Ctx->UpdateSubresource(cbRtv.Get(), 0, nullptr, &drawStrip, 0, 0);
    g_Ctx->Draw(4, 0);

    // Switch back to ForcedSampleCount = 0 on the same 1x RTV (verifies MSRTSS -> normal pass split)
    Bind(sRtv1x, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
    g_Ctx->RSSetState(rs0.Get());
    const RtvCb draw1x = { { 12.0f, 0.0f, 16.0f, 4.0f }, { 0, 0, 1, 1 } };
    g_Ctx->UpdateSubresource(cbRtv.Get(), 0, nullptr, &draw1x, 0, 0);
    g_Ctx->Draw(4, 0);

    Image<UINT> iRtv;
    if (!Read(t.tex.Get(), 0, iRtv)) return;
    PIXEL(iRtv, 1, 1, Rgba(255, 255, 0, 255));
    EXPECT((iRtv.at(8, 1) & 0xFFu) > 0u, "TIR 1x RTV ForcedSampleCount=4 sub-pixel strip not rasterized (pixel=%08X)", iRtv.at(8, 1));
    PIXEL(iRtv, 5, 1, 0u);
    PIXEL(iRtv, 13, 1, Rgba(0, 0, 255, 255));
}

static void TestFl112TiledResources()
{
    D3D11_FEATURE_DATA_D3D11_OPTIONS1 o1 = {};
    if (FAILED(g_Dev->CheckFeatureSupport(D3D11_FEATURE_D3D11_OPTIONS1, &o1, sizeof(o1))) ||
        o1.TiledResourcesTier == D3D11_TILED_RESOURCES_NOT_SUPPORTED) {
        printf("    skip (tier 0)\n");
        return;
    }

    ComPtr<ID3D11Device2> d2;
    ComPtr<ID3D11DeviceContext2> c2;
    HR(g_Dev.As(&d2));
    HR(g_Ctx.As(&c2));

    constexpr UINT kTileBytes = 65536u;
    constexpr UINT kTileDwords = kTileBytes / sizeof(UINT);

    // 1. Create a 256 KiB (4-tile) tile pool and exercise ResizeTilePool (shrink -> grow).
    const D3D11_BUFFER_DESC poolDesc = { 4u * kTileBytes, D3D11_USAGE_DEFAULT, 0, 0, D3D11_RESOURCE_MISC_TILE_POOL, 0 };
    ComPtr<ID3D11Buffer> pool;
    HR(g_Dev->CreateBuffer(&poolDesc, nullptr, &pool));
    HR(c2->ResizeTilePool(pool.Get(), 2u * kTileBytes));
    HR(c2->ResizeTilePool(pool.Get(), 4u * kTileBytes));

    // 2. Tiled Buffer (256 KiB = 4 tiles): tile 0 -> NULL, tile 1 -> pool[0]; UpdateTiles + CopyTiles + CopyTileMappings.
    const D3D11_BUFFER_DESC tbDesc = {
        4u * kTileBytes, D3D11_USAGE_DEFAULT,
        D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS,
        0, D3D11_RESOURCE_MISC_TILED | D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS, 0
    };
    ComPtr<ID3D11Buffer> tiledBuf;
    HR(g_Dev->CreateBuffer(&tbDesc, nullptr, &tiledBuf));

    const D3D11_TILED_RESOURCE_COORDINATE bufCoord0 = { 0, 0, 0, 0 };
    const D3D11_TILE_REGION_SIZE bufReg2 = { 2, FALSE, 0, 0, 0 };
    const UINT bufRangeFlags[2] = { D3D11_TILE_RANGE_NULL, 0u };
    const UINT bufPoolOffs[2] = { 0u, 0u };
    const UINT bufRangeCounts[2] = { 1u, 1u };
    HR(c2->UpdateTileMappings(tiledBuf.Get(), 1, &bufCoord0, &bufReg2, pool.Get(), 2, bufRangeFlags, bufPoolOffs, bufRangeCounts, 0));

    const UINT kBufPat = 0x13572468u;
    std::vector<UINT> tileData(kTileDwords, kBufPat);
    const D3D11_TILED_RESOURCE_COORDINATE bufCoord1 = { 1, 0, 0, 0 };
    const D3D11_TILE_REGION_SIZE bufReg1 = { 1, FALSE, 0, 0, 0 };
    c2->UpdateTiles(tiledBuf.Get(), &bufCoord1, &bufReg1, tileData.data(), 0);
    c2->TiledResourceBarrier(nullptr, tiledBuf.Get());

    ComPtr<ID3D11Buffer> linBuf = Buffer(std::vector<UINT>(2u * kTileDwords, 0xDEADBEEFu), D3D11_BIND_SHADER_RESOURCE);
    c2->CopyTiles(tiledBuf.Get(), &bufCoord0, &bufReg2, linBuf.Get(), 0, D3D11_TILE_COPY_SWIZZLED_TILED_RESOURCE_TO_LINEAR_BUFFER);

    Image<UINT> iBuf;
    if (!Read(linBuf.Get(), 0, iBuf)) return;
    UINT badNull = 0, badMap = 0;
    for (UINT i = 0; i < kTileDwords; ++i) {
        if (iBuf.at(i, 0) != 0u) ++badNull;
        if (iBuf.at(kTileDwords + i, 0) != kBufPat) ++badMap;
    }
    EXPECT(badNull == 0u, "tiled buffer NULL tile0 readback had %u non-zero dwords (first=0x%08X)", badNull, iBuf.at(0, 0));
    EXPECT(badMap == 0u, "tiled buffer mapped tile1 readback had %u mismatches (first=0x%08X, exp=0x%08X)", badMap, iBuf.at(kTileDwords, 0), kBufPat);

    // CopyTileMappings: alias tile 1 -> tile 2, copy tile 2 back and verify kBufPat.
    const D3D11_TILED_RESOURCE_COORDINATE bufCoord2 = { 2, 0, 0, 0 };
    HR(c2->CopyTileMappings(tiledBuf.Get(), &bufCoord2, tiledBuf.Get(), &bufCoord1, &bufReg1, 0));
    c2->TiledResourceBarrier(tiledBuf.Get(), tiledBuf.Get());
    c2->CopyTiles(tiledBuf.Get(), &bufCoord2, &bufReg1, linBuf.Get(), 0, D3D11_TILE_COPY_SWIZZLED_TILED_RESOURCE_TO_LINEAR_BUFFER);
    Image<UINT> iBufAlias;
    if (!Read(linBuf.Get(), 0, iBufAlias)) return;
    EXPECT(iBufAlias.at(0, 0) == kBufPat && iBufAlias.at(kTileDwords - 1u, 0) == kBufPat,
           "CopyTileMappings tile2 readback = 0x%08X..0x%08X, exp 0x%08X",
           iBufAlias.at(0, 0), iBufAlias.at(kTileDwords - 1u, 0), kBufPat);

    // 3. Tiled Texture2D (256x256 RGBA8 = 2x2 tiles of 128x128): tile (0,0) -> NULL, tile (1,0) -> pool[1].
    const D3D11_TEXTURE2D_DESC td = {
        256, 256, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, { 1, 0 },
        D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE, 0, D3D11_RESOURCE_MISC_TILED
    };
    ComPtr<ID3D11Texture2D> tiledTex;
    HR(g_Dev->CreateTexture2D(&td, nullptr, &tiledTex));

    UINT numTilesTotal = 0, numSubTilings = 1;
    D3D11_PACKED_MIP_DESC packed = {};
    D3D11_TILE_SHAPE shape = {};
    D3D11_SUBRESOURCE_TILING subTiling = {};
    d2->GetResourceTiling(tiledTex.Get(), &numTilesTotal, &packed, &shape, &numSubTilings, 0, &subTiling);
    EXPECT(numTilesTotal == 4u && shape.WidthInTexels == 128u && shape.HeightInTexels == 128u,
           "GetResourceTiling unexpected: total=%u shape=%ux%u", numTilesTotal, shape.WidthInTexels, shape.HeightInTexels);

    const D3D11_TILED_RESOURCE_COORDINATE texCoords[2] = { { 0, 0, 0, 0 }, { 1, 0, 0, 0 } };
    const D3D11_TILE_REGION_SIZE texRegs[2] = { { 1, TRUE, 1, 1, 1 }, { 1, TRUE, 1, 1, 1 } };
    const UINT texRangeFlags[2] = { D3D11_TILE_RANGE_NULL, 0u };
    const UINT texPoolOffs[2] = { 0u, 1u };
    const UINT texRangeCounts[2] = { 1u, 1u };
    HR(c2->UpdateTileMappings(tiledTex.Get(), 2, texCoords, texRegs, pool.Get(), 2, texRangeFlags, texPoolOffs, texRangeCounts, 0));

    const UINT kRed = Rgba(255, 0, 0, 255);
    std::vector<UINT> redTile(128u * 128u, kRed);
    c2->UpdateTiles(tiledTex.Get(), &texCoords[1], &texRegs[1], redTile.data(), 0);
    c2->TiledResourceBarrier(nullptr, tiledTex.Get());

    // CopyTiles (tiled texture -> linear buffer) for tile (0,0) [NULL] and tile (1,0) [mapped red].
    c2->CopyTiles(tiledTex.Get(), &texCoords[0], &texRegs[0], linBuf.Get(), 0, D3D11_TILE_COPY_SWIZZLED_TILED_RESOURCE_TO_LINEAR_BUFFER);
    c2->CopyTiles(tiledTex.Get(), &texCoords[1], &texRegs[1], linBuf.Get(), kTileBytes, D3D11_TILE_COPY_SWIZZLED_TILED_RESOURCE_TO_LINEAR_BUFFER);
    Image<UINT> iTexCopy;
    if (!Read(linBuf.Get(), 0, iTexCopy)) return;
    EXPECT(iTexCopy.at(0, 0) == 0u && iTexCopy.at(128u * 10u + 10u, 0) == 0u,
           "tiled Texture2D NULL tile(0,0) CopyTiles = 0x%08X, exp 0x00000000", iTexCopy.at(0, 0));
    EXPECT(iTexCopy.at(kTileDwords, 0) == kRed && iTexCopy.at(kTileDwords + 128u * 10u + 10u, 0) == kRed,
           "tiled Texture2D mapped tile(1,0) CopyTiles = 0x%08X, exp 0x%08X", iTexCopy.at(kTileDwords, 0), kRed);

    // Whole-texture readback via CopySubresourceRegion: verify NULL tile(0,0) reads 0 and mapped tile(1,0) reads red.
    Image<UINT> iTex;
    if (!Read(tiledTex.Get(), 0, iTex)) return;
    PIXEL(iTex, 10, 10, 0u);
    PIXEL(iTex, 138, 10, kRed);
}

// ---- Main ----

static const struct { const char* name; void (*run)(); bool window = false; } c_Tests[] = {
    { "caps", TestCaps }, { "clear", TestClear }, { "triangle", TestTriangle }, { "vertex_formats", TestVertexFormats }, { "instancing", TestInstancing }, { "indexed", TestIndexed },
    { "dynamic_constants", TestDynamicConstants }, { "no_overwrite", TestNoOverwrite }, { "partial_update", TestPartialUpdate }, { "sampling", TestSampling },
    { "texture3d_pitch", TestTexture3DPitch }, { "block_compressed", TestBlockCompressed }, { "typed_buffer_glyphs", TestTypedBufferGlyphs }, { "copies", TestCopies },
    { "dynamic_texture", TestDynamicTexture }, { "mips", TestMips }, { "cube", TestCube }, { "target_formats", TestTargetFormats }, { "blend", TestBlend }, { "dual_source", TestDualSource },
    { "mrt", TestMrt }, { "depth_stencil", TestDepthStencil }, { "depth_copy", TestDepthCopy }, { "multisample", TestMultisample }, { "scissor_viewport", TestScissorViewport },
    { "render_to_texture", TestRenderToTexture }, { "geometry", TestGeometryShader }, { "tessellation", TestTessellation }, { "stream_output", TestStreamOutput }, { "compute", TestCompute },
    { "append_consume", TestAppendConsume }, { "pixel_uav", TestPixelUav }, { "clear_uav", TestClearUav }, { "indirect", TestIndirect }, { "queries", TestQueries },
    { "predication", TestPredication }, { "shared", TestShared }, { "many_objects", TestManyObjects },
    { "fl11_1_caps", TestFl111Caps }, { "fl11_1_cb_offset", TestFl111CbOffset }, { "fl11_1_logic_op", TestFl111LogicOp },
    { "fl11_1_uav_64_keep", TestFl111Uav64Keep }, { "fl11_1_clear_view", TestFl111ClearView }, { "fl11_1_tir_forced_samples", TestFl111TirForcedSamples },
    { "fl11_2_tiled_resources", TestFl112TiledResources },
    { "present", TestPresent, true }, { "tearing", TestTearing, true } };

static HRESULT NewDevice(ComPtr<ID3D11Device>& dev, ComPtr<ID3D11DeviceContext>& ctx)
{
    const D3D_FEATURE_LEVEL want[] = { D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0 };
    return D3D11CreateDevice(nullptr, g_Warp ? D3D_DRIVER_TYPE_WARP : D3D_DRIVER_TYPE_HARDWARE, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, want, 2, D3D11_SDK_VERSION, &dev, &g_Level, &ctx);
}

int wmain(int argc, wchar_t** argv)
{
    setvbuf(stdout, nullptr, _IONBF, 0);
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);   // window pixels are screen pixels
    std::vector<std::string> names;
    int loops = 1;
    bool window = false;
    for (int i = 1; i < argc; ++i) {
        const std::wstring a = argv[i];
        if (a == L"--warp") g_Warp = true;
        else if (a == L"--no-check") g_Check = false;
        else if (a == L"--window") window = true;
        else if (a == L"--loop" && i + 1 < argc) loops = _wtoi(argv[++i]);
        else if (a == L"--list") { for (const auto& t : c_Tests) printf("%s\n", t.name); return 0; }
        else names.push_back(std::string(a.begin(), a.end()));
    }
    HRESULT hr = NewDevice(g_Dev, g_Ctx);
    if (FAILED(hr)) { printf("D3D11CreateDevice 0x%08lX\n", (unsigned long)hr); return 2; }
    ComPtr<IDXGIDevice> dx;
    ComPtr<IDXGIAdapter> ad;
    DXGI_ADAPTER_DESC desc = {};
    if (SUCCEEDED(g_Dev.As(&dx)) && SUCCEEDED(dx->GetAdapter(&ad))) (void)ad->GetDesc(&desc);
    printf("adapter: %ls%s%s\n", desc.Description, GetModuleHandleW(L"vulkan_freedreno.dll") ? " (Turnip)" : "", GetModuleHandleW(L"d3d10warp.dll") ? " (WARP)" : "");
    int passed = 0, failed = 0;
    for (int l = 0; l < loops; ++l) {
        for (const auto& t : c_Tests) {
            const bool named = std::find(names.begin(), names.end(), t.name) != names.end();
            if (!names.empty() ? !named : t.window && !window) continue;
            g_Errors = 0;
            g_Ctx->ClearState();
            const ULONGLONG t0 = GetTickCount64();
            t.run();
            const HRESULT gone = g_Dev->GetDeviceRemovedReason();
            if (FAILED(gone)) Fail("device removed: 0x%08lX", (unsigned long)gone);
            if (g_Errors || loops == 1) printf("%-20s %s  (%llu ms)\n", t.name, g_Errors ? "FAIL" : "ok", GetTickCount64() - t0);
            ++(g_Errors ? failed : passed);
            if (FAILED(gone)) { printf("%d passed, %d failed, device lost\n", passed, failed); return 1; }
        }
    }
    printf("%d passed, %d failed\n", passed, failed);
    g_Ctx->ClearState();
    g_Ctx->Flush();
    g_Ctx.Reset();
    g_Dev.Reset();
    printf("device released\n");
    return failed ? 1 : 0;
}
