// SPDX-License-Identifier: MIT
// Standalone ARM64 D3D11 Video & NV12 verification test for epiumd_vk.dll (Phase 1 + Phase 2a/2b/2c).
//
// Usage: epivideotest.exe [--warp] [--vp9 <file.ivf>] [--h264 <file.h264>] [--hevc <file.h265>] [--max-frames N]
#include <windows.h>
#include <d3d11_1.h>
#include <d3dcompiler.h>
#include <dxgi1_2.h>
#include <math.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vector>
#include <wrl/client.h>

#include "../../src/epinephrine/umd_vk/epiumd_vk_h264_dxva.h"
#include "../../src/epinephrine/umd_vk/epiumd_vk_hevc_dxva.h"

using Microsoft::WRL::ComPtr;

static int g_Pass = 0;
static int g_Fail = 0;
static bool g_UseWarp = false;

static void Step(const char* fmt, ...)
{
    printf("[STEP] ");
    va_list ap;
    va_start(ap, fmt);
    vprintf(fmt, ap);
    va_end(ap);
    printf("\n");
    fflush(stdout);
}

static void LogFail(const char* test, const char* fmt, ...)
{
    ++g_Fail;
    printf("[FAIL] %s: ", test);
    va_list ap;
    va_start(ap, fmt);
    vprintf(fmt, ap);
    va_end(ap);
    printf("\n");
    fflush(stdout);
}

static void LogPass(const char* test, const char* fmt, ...)
{
    ++g_Pass;
    printf("[PASS] %s: ", test);
    va_list ap;
    va_start(ap, fmt);
    vprintf(fmt, ap);
    va_end(ap);
    printf("\n");
    fflush(stdout);
}

static bool NearByte(int got, int exp, int tol = 3)
{
    return abs(got - exp) <= tol;
}

static uint64_t Fnv1aNv12(const uint8_t* y, UINT yPitch, const uint8_t* uv, UINT uvPitch, UINT w, UINT h)
{
    uint64_t hash = 14695981039346656037ULL;
    for (UINT row = 0; row < h; ++row) {
        const uint8_t* p = y + (size_t)row * yPitch;
        for (UINT x = 0; x < w; ++x) { hash ^= p[x]; hash *= 1099511628211ULL; }
    }
    for (UINT row = 0; row < h / 2u; ++row) {
        const uint8_t* p = uv + (size_t)row * uvPitch;
        for (UINT x = 0; x < w; ++x) { hash ^= p[x]; hash *= 1099511628211ULL; }
    }
    return hash;
}

static void FillSolidNv12(std::vector<uint8_t>& buf, UINT w, UINT h, UINT pitch, uint8_t yVal, uint8_t uVal, uint8_t vVal)
{
    buf.assign((size_t)pitch * (h + h / 2u), 0);
    for (UINT y = 0; y < h; ++y) memset(buf.data() + (size_t)y * pitch, yVal, w);
    uint8_t* uv = buf.data() + (size_t)pitch * h;
    for (UINT y = 0; y < h / 2u; ++y) {
        uint8_t* row = uv + (size_t)y * pitch;
        for (UINT x = 0; x < w / 2u; ++x) {
            row[x * 2u + 0u] = uVal;
            row[x * 2u + 1u] = vVal;
        }
    }
}

static void FillQuadrantNv12(std::vector<uint8_t>& buf, UINT w, UINT h, UINT pitch, const uint8_t yuv[4][3])
{
    buf.assign((size_t)pitch * (h + h / 2u), 0);
    for (UINT y = 0; y < h; ++y) {
        uint8_t* row = buf.data() + (size_t)y * pitch;
        for (UINT x = 0; x < w; ++x) {
            const UINT q = (y >= h / 2u ? 2u : 0u) + (x >= w / 2u ? 1u : 0u);
            row[x] = yuv[q][0];
        }
    }
    uint8_t* uv = buf.data() + (size_t)pitch * h;
    for (UINT y = 0; y < h / 2u; ++y) {
        uint8_t* row = uv + (size_t)y * pitch;
        for (UINT x = 0; x < w / 2u; ++x) {
            const UINT q = (y >= h / 4u ? 2u : 0u) + (x >= w / 4u ? 1u : 0u);
            row[x * 2u + 0u] = yuv[q][1];
            row[x * 2u + 1u] = yuv[q][2];
        }
    }
}

static HRESULT CreateDevice(ComPtr<ID3D11Device>& dev, ComPtr<ID3D11DeviceContext>& ctx)
{
    const D3D_DRIVER_TYPE dt = g_UseWarp ? D3D_DRIVER_TYPE_WARP : D3D_DRIVER_TYPE_HARDWARE;
    const D3D_FEATURE_LEVEL fls[] = { D3D_FEATURE_LEVEL_12_0, D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0 };
    UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT | D3D11_CREATE_DEVICE_VIDEO_SUPPORT;
    HRESULT hr = D3D11CreateDevice(nullptr, dt, nullptr, flags, fls, 3, D3D11_SDK_VERSION, &dev, nullptr, &ctx);
    if (FAILED(hr)) {
        printf("  note: D3D11CreateDevice(VIDEO_SUPPORT) hr=0x%08lX; retrying without flag\n", (unsigned long)hr);
        hr = D3D11CreateDevice(nullptr, dt, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, fls, 3, D3D11_SDK_VERSION, &dev, nullptr, &ctx);
    }
    return hr;
}

static bool ReadbackRgba(ID3D11Device* dev, ID3D11DeviceContext* ctx, ID3D11Texture2D* tex,
                         UINT& outW, UINT& outH, UINT& outPitch, std::vector<uint8_t>& outPx)
{
    if (!dev || !ctx || !tex) return false;
    D3D11_TEXTURE2D_DESC d = {};
    tex->GetDesc(&d);
    d.Usage = D3D11_USAGE_STAGING;
    d.BindFlags = 0;
    d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    d.MiscFlags = 0;
    d.ArraySize = 1;
    ComPtr<ID3D11Texture2D> st;
    if (FAILED(dev->CreateTexture2D(&d, nullptr, &st)) || !st) return false;
    ctx->CopySubresourceRegion(st.Get(), 0, 0, 0, 0, tex, 0, nullptr);
    D3D11_MAPPED_SUBRESOURCE m = {};
    if (FAILED(ctx->Map(st.Get(), 0, D3D11_MAP_READ, 0, &m)) || !m.pData) return false;
    outW = d.Width;
    outH = d.Height;
    outPitch = d.Width * 4u;
    outPx.resize((size_t)outPitch * outH);
    for (UINT y = 0; y < outH; ++y) {
        memcpy(outPx.data() + (size_t)y * outPitch, static_cast<const uint8_t*>(m.pData) + (size_t)y * m.RowPitch, outPitch);
    }
    ctx->Unmap(st.Get(), 0);
    return true;
}

static bool ReadFileBytes(const char* path, std::vector<uint8_t>& out)
{
    FILE* f = fopen(path, "rb");
    if (!f) return false;
    fseek(f, 0, SEEK_END);
    const long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (sz <= 0) { fclose(f); return false; }
    out.resize((size_t)sz);
    const size_t n = fread(out.data(), 1, (size_t)sz, f);
    fclose(f);
    return n == (size_t)sz;
}

static void TestFormatCaps(ID3D11Device* dev)
{
    Step("TestFormatCaps");
    UINT sup = 0;
    HRESULT hr = dev->CheckFormatSupport(DXGI_FORMAT_NV12, &sup);
    if (FAILED(hr)) { LogFail("FormatCaps", "CheckFormatSupport(NV12) hr=0x%08lX", (unsigned long)hr); return; }
    const UINT want = D3D11_FORMAT_SUPPORT_TEXTURE2D |
                      D3D11_FORMAT_SUPPORT_SHADER_SAMPLE |
                      D3D11_FORMAT_SUPPORT_DECODER_OUTPUT |
                      D3D11_FORMAT_SUPPORT_VIDEO_PROCESSOR_INPUT;
    if ((sup & want) != want) {
        LogFail("FormatCaps", "NV12 support=0x%08X missing bits from want=0x%08X", sup, want);
        return;
    }
    UINT q1 = 0, q4 = 0;
    HRESULT h1 = dev->CheckMultisampleQualityLevels(DXGI_FORMAT_NV12, 1, &q1);
    HRESULT h4 = dev->CheckMultisampleQualityLevels(DXGI_FORMAT_NV12, 4, &q4);
    if (FAILED(h1) || q1 == 0 || (SUCCEEDED(h4) && q4 != 0)) {
        LogFail("FormatCaps", "MSAA levels NV12 1x=%u(0x%08lX) 4x=%u(0x%08lX)", q1, (unsigned long)h1, q4, (unsigned long)h4);
        return;
    }
    LogPass("FormatCaps", "NV12 support=0x%08X (RT=%d DEC=%d VP_IN=%d SRV=%d)",
            sup, (int)((sup & D3D11_FORMAT_SUPPORT_RENDER_TARGET) != 0),
            (int)((sup & D3D11_FORMAT_SUPPORT_DECODER_OUTPUT) != 0),
            (int)((sup & D3D11_FORMAT_SUPPORT_VIDEO_PROCESSOR_INPUT) != 0),
            (int)((sup & D3D11_FORMAT_SUPPORT_SHADER_SAMPLE) != 0));

    // Diagnostic probe of NV12 bind/misc combinations accepted by this d3d11.dll runtime + driver.
    const struct { const char* name; UINT bind; UINT misc; UINT arr; } kMatrix[] = {
        { "SRV",                    D3D11_BIND_SHADER_RESOURCE, 0, 1 },
        { "DEC",                    D3D11_BIND_DECODER, 0, 4 },
        { "DEC|SRV",                D3D11_BIND_DECODER | D3D11_BIND_SHADER_RESOURCE, 0, 4 },
        { "RT|SRV",                 D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE, 0, 1 },
        { "DEC|RT|SRV",             D3D11_BIND_DECODER | D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE, 0, 4 },
        { "DEC|SRV+SHARED",         D3D11_BIND_DECODER | D3D11_BIND_SHADER_RESOURCE, D3D11_RESOURCE_MISC_SHARED, 1 },
        { "DEC|SRV+NT_KEYEDMUTEX",  D3D11_BIND_DECODER | D3D11_BIND_SHADER_RESOURCE, D3D11_RESOURCE_MISC_SHARED_NTHANDLE | D3D11_RESOURCE_MISC_SHARED_KEYEDMUTEX, 1 },
        { "DEC|SRV+NT_SHARED_ARR4", D3D11_BIND_DECODER | D3D11_BIND_SHADER_RESOURCE, D3D11_RESOURCE_MISC_SHARED_NTHANDLE | D3D11_RESOURCE_MISC_SHARED, 4 },
    };
    for (const auto& c : kMatrix) {
        D3D11_TEXTURE2D_DESC md = {};
        md.Width = 64; md.Height = 64; md.MipLevels = 1; md.ArraySize = c.arr;
        md.Format = DXGI_FORMAT_NV12; md.SampleDesc.Count = 1;
        md.Usage = D3D11_USAGE_DEFAULT; md.BindFlags = c.bind; md.MiscFlags = c.misc;
        ComPtr<ID3D11Texture2D> tmp;
        const HRESULT mhr = dev->CreateTexture2D(&md, nullptr, &tmp);
        printf("  probe NV12 %-24s -> hr=0x%08lX\n", c.name, (unsigned long)mhr);
    }
}

static void TestNv12CopyRoundtrip(ID3D11Device* dev, ID3D11DeviceContext* ctx)
{
    Step("TestNv12CopyRoundtrip");
    const UINT W = 64, H = 48, ARR = 4, SLICE = 2;
    D3D11_TEXTURE2D_DESC td = {};
    td.Width = W; td.Height = H; td.MipLevels = 1; td.ArraySize = ARR;
    td.Format = DXGI_FORMAT_NV12; td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_DECODER;
    ComPtr<ID3D11Texture2D> tex;
    HRESULT hr = dev->CreateTexture2D(&td, nullptr, &tex);
    if (FAILED(hr) || !tex) { LogFail("Nv12Roundtrip", "CreateTexture2D(NV12 arr=4) hr=0x%08lX", (unsigned long)hr); return; }

    std::vector<uint8_t> src((size_t)W * (H + H / 2u), 0);
    for (UINT y = 0; y < H; ++y)
        for (UINT x = 0; x < W; ++x)
            src[(size_t)y * W + x] = (uint8_t)((x * 3 + y * 5 + 17) & 0xFF);
    for (UINT y = 0; y < H / 2u; ++y) {
        for (UINT x = 0; x < W / 2u; ++x) {
            src[(size_t)(H + y) * W + x * 2u + 0u] = (uint8_t)((x * 7 + y * 2 + 40) & 0xFF);
            src[(size_t)(H + y) * W + x * 2u + 1u] = (uint8_t)((x * 4 + y * 9 + 110) & 0xFF);
        }
    }
    ctx->UpdateSubresource(tex.Get(), SLICE, nullptr, src.data(), W, 0);

    D3D11_TEXTURE2D_DESC sd = td;
    sd.ArraySize = 1; sd.Usage = D3D11_USAGE_STAGING; sd.BindFlags = 0; sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ComPtr<ID3D11Texture2D> st;
    hr = dev->CreateTexture2D(&sd, nullptr, &st);
    if (FAILED(hr) || !st) { LogFail("Nv12Roundtrip", "CreateTexture2D(staging) hr=0x%08lX", (unsigned long)hr); return; }

    ctx->CopySubresourceRegion(st.Get(), 0, 0, 0, 0, tex.Get(), SLICE, nullptr);
    D3D11_MAPPED_SUBRESOURCE m = {};
    hr = ctx->Map(st.Get(), 0, D3D11_MAP_READ, 0, &m);
    if (FAILED(hr) || !m.pData) { LogFail("Nv12Roundtrip", "Map(READ) hr=0x%08lX", (unsigned long)hr); return; }

    int bad = 0;
    const uint8_t* gotY = static_cast<const uint8_t*>(m.pData);
    const uint8_t* gotUv = gotY + (size_t)m.RowPitch * H;
    for (UINT y = 0; y < H && bad < 4; ++y)
        for (UINT x = 0; x < W && bad < 4; ++x)
            if (gotY[(size_t)y * m.RowPitch + x] != src[(size_t)y * W + x]) ++bad;
    for (UINT y = 0; y < H / 2u && bad < 4; ++y)
        for (UINT x = 0; x < W && bad < 4; ++x)
            if (gotUv[(size_t)y * m.RowPitch + x] != src[(size_t)(H + y) * W + x]) ++bad;
    ctx->Unmap(st.Get(), 0);
    if (bad) LogFail("Nv12Roundtrip", "slice=%u mismatch count>=%d (RowPitch=%u)", SLICE, bad, m.RowPitch);
    else LogPass("Nv12Roundtrip", "%ux%u arr=%u slice=%u Y+UV exact match (RowPitch=%u)", W, H, ARR, SLICE, m.RowPitch);
}

static void TestNv12PlaneSrvs(ID3D11Device* dev, ID3D11DeviceContext* ctx)
{
    Step("TestNv12PlaneSrvs");
    const UINT W = 32, H = 32, ARR = 4, SLICE = 2;
    D3D11_TEXTURE2D_DESC td = {};
    td.Width = W; td.Height = H; td.MipLevels = 1; td.ArraySize = ARR;
    td.Format = DXGI_FORMAT_NV12; td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_DECODER;
    ComPtr<ID3D11Texture2D> nv12;
    HRESULT hr = dev->CreateTexture2D(&td, nullptr, &nv12);
    if (FAILED(hr) || !nv12) { LogFail("PlaneSrvs", "CreateTexture2D(NV12) hr=0x%08lX", (unsigned long)hr); return; }

    std::vector<uint8_t> data;
    FillSolidNv12(data, W, H, W, 180, 90, 210);
    ctx->UpdateSubresource(nv12.Get(), SLICE, nullptr, data.data(), W, 0);

    D3D11_SHADER_RESOURCE_VIEW_DESC yDesc = {};
    yDesc.Format = DXGI_FORMAT_R8_UNORM;
    yDesc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2DARRAY;
    yDesc.Texture2DArray.MipLevels = 1;
    yDesc.Texture2DArray.FirstArraySlice = SLICE;
    yDesc.Texture2DArray.ArraySize = 1;
    ComPtr<ID3D11ShaderResourceView> ySrv, uvSrv;
    hr = dev->CreateShaderResourceView(nv12.Get(), &yDesc, &ySrv);
    if (FAILED(hr) || !ySrv) { LogFail("PlaneSrvs", "CreateSRV(R8_UNORM) hr=0x%08lX", (unsigned long)hr); return; }

    D3D11_SHADER_RESOURCE_VIEW_DESC uvDesc = yDesc;
    uvDesc.Format = DXGI_FORMAT_R8G8_UNORM;
    hr = dev->CreateShaderResourceView(nv12.Get(), &uvDesc, &uvSrv);
    if (FAILED(hr) || !uvSrv) { LogFail("PlaneSrvs", "CreateSRV(R8G8_UNORM) hr=0x%08lX", (unsigned long)hr); return; }

    static const char* kHlsl =
        "Texture2D<float4> tY : register(t0);\n"
        "Texture2D<float4> tUV : register(t1);\n"
        "SamplerState s0 : register(s0);\n"
        "struct V { float4 p : SV_Position; float2 uv : TEXCOORD0; };\n"
        "V vs(uint id : SV_VertexID) {\n"
        "  V o; o.uv = float2((id << 1) & 2, id & 2);\n"
        "  o.p = float4(o.uv * float2(2, -2) + float2(-1, 1), 0, 1); return o;\n"
        "}\n"
        "float4 ps(V i) : SV_Target {\n"
        "  float y = tY.Sample(s0, i.uv).r;\n"
        "  float2 uv = tUV.Sample(s0, i.uv).rg;\n"
        "  return float4(y, uv.x, uv.y, 1.0);\n"
        "}\n";
    ComPtr<ID3DBlob> vsB, psB, errB;
    if (FAILED(D3DCompile(kHlsl, strlen(kHlsl), nullptr, nullptr, nullptr, "vs", "vs_5_0", 0, 0, &vsB, &errB)) ||
        FAILED(D3DCompile(kHlsl, strlen(kHlsl), nullptr, nullptr, nullptr, "ps", "ps_5_0", 0, 0, &psB, &errB))) {
        LogFail("PlaneSrvs", "D3DCompile failed"); return;
    }
    ComPtr<ID3D11VertexShader> vs;
    ComPtr<ID3D11PixelShader> ps;
    if (FAILED(dev->CreateVertexShader(vsB->GetBufferPointer(), vsB->GetBufferSize(), nullptr, &vs)) ||
        FAILED(dev->CreatePixelShader(psB->GetBufferPointer(), psB->GetBufferSize(), nullptr, &ps))) {
        LogFail("PlaneSrvs", "CreateShader failed"); return;
    }

    D3D11_TEXTURE2D_DESC rtDesc = {};
    rtDesc.Width = W; rtDesc.Height = H; rtDesc.MipLevels = 1; rtDesc.ArraySize = 1;
    rtDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM; rtDesc.SampleDesc.Count = 1;
    rtDesc.Usage = D3D11_USAGE_DEFAULT; rtDesc.BindFlags = D3D11_BIND_RENDER_TARGET;
    ComPtr<ID3D11Texture2D> rt;
    ComPtr<ID3D11RenderTargetView> rtv;
    if (FAILED(dev->CreateTexture2D(&rtDesc, nullptr, &rt)) ||
        FAILED(dev->CreateRenderTargetView(rt.Get(), nullptr, &rtv))) {
        LogFail("PlaneSrvs", "CreateRT failed"); return;
    }

    D3D11_SAMPLER_DESC sd = {};
    sd.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
    sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    ComPtr<ID3D11SamplerState> smp;
    if (FAILED(dev->CreateSamplerState(&sd, &smp)) || !smp) { LogFail("PlaneSrvs", "CreateSampler failed"); return; }

    const float clr[4] = { 0, 0, 0, 1 };
    ctx->ClearRenderTargetView(rtv.Get(), clr);
    ctx->OMSetRenderTargets(1, rtv.GetAddressOf(), nullptr);
    D3D11_VIEWPORT vp = { 0, 0, (float)W, (float)H, 0, 1 };
    ctx->RSSetViewports(1, &vp);
    ctx->IASetInputLayout(nullptr);
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ctx->VSSetShader(vs.Get(), nullptr, 0);
    ctx->PSSetShader(ps.Get(), nullptr, 0);
    ID3D11ShaderResourceView* srvs[2] = { ySrv.Get(), uvSrv.Get() };
    ctx->PSSetShaderResources(0, 2, srvs);
    ctx->PSSetSamplers(0, 1, smp.GetAddressOf());
    ctx->Draw(3, 0);

    UINT rw = 0, rh = 0, rp = 0;
    std::vector<uint8_t> px;
    if (!ReadbackRgba(dev, ctx, rt.Get(), rw, rh, rp, px)) { LogFail("PlaneSrvs", "Readback failed"); return; }
    const uint8_t* p = px.data() + (size_t)(rh / 2u) * rp + (rw / 2u) * 4u;
    if (!NearByte(p[0], 180, 1) || !NearByte(p[1], 90, 1) || !NearByte(p[2], 210, 1) || p[3] != 255) {
        LogFail("PlaneSrvs", "slice=%u got=(%u,%u,%u,%u) exp=(180,90,210,255)", SLICE, p[0], p[1], p[2], p[3]);
        return;
    }
    LogPass("PlaneSrvs", "slice=%u Y/UV SRV sampled=(%u,%u,%u,%u)", SLICE, p[0], p[1], p[2], p[3]);
}

static bool TestVpSolidCase(ID3D11VideoDevice* vdev, ID3D11VideoContext* vctx,
                            ID3D11Device* dev, ID3D11DeviceContext* ctx,
                            ID3D11VideoProcessorEnumerator* vpe, ID3D11VideoProcessor* vp,
                            DXGI_FORMAT outFmt, const char* label,
                            uint8_t yVal, uint8_t uVal, uint8_t vVal,
                            UINT ycbcrMatrix, UINT nominalRange,
                            uint8_t expR, uint8_t expG, uint8_t expB)
{
    const UINT W = 32, H = 32;
    D3D11_TEXTURE2D_DESC nd = {};
    nd.Width = W; nd.Height = H; nd.MipLevels = 1; nd.ArraySize = 1;
    nd.Format = DXGI_FORMAT_NV12; nd.SampleDesc.Count = 1;
    // D3D11 CreateVideoProcessorInputView requires DECODER, VIDEO_ENCODER, RENDER_TARGET, UAV, or 0 (SRV alone is invalid).
    nd.Usage = D3D11_USAGE_DEFAULT; nd.BindFlags = D3D11_BIND_DECODER | D3D11_BIND_SHADER_RESOURCE;
    ComPtr<ID3D11Texture2D> inTex;
    HRESULT hr = dev->CreateTexture2D(&nd, nullptr, &inTex);
    if (FAILED(hr) || !inTex) { LogFail(label, "create NV12 failed hr=0x%08lX", (unsigned long)hr); return false; }

    std::vector<uint8_t> nv12;
    FillSolidNv12(nv12, W, H, W, yVal, uVal, vVal);
    ctx->UpdateSubresource(inTex.Get(), 0, nullptr, nv12.data(), W, 0);

    D3D11_TEXTURE2D_DESC od = nd;
    od.Format = outFmt; od.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    ComPtr<ID3D11Texture2D> outTex;
    hr = dev->CreateTexture2D(&od, nullptr, &outTex);
    if (FAILED(hr) || !outTex) { LogFail(label, "create output failed hr=0x%08lX", (unsigned long)hr); return false; }

    D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC ivd = {};
    ivd.ViewDimension = D3D11_VPIV_DIMENSION_TEXTURE2D;
    ComPtr<ID3D11VideoProcessorInputView> piv;
    hr = vdev->CreateVideoProcessorInputView(inTex.Get(), vpe, &ivd, &piv);
    if (FAILED(hr) || !piv) {
        LogFail(label, "CreateVideoProcessorInputView hr=0x%08lX", (unsigned long)hr); return false;
    }
    D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC ovd = {};
    ovd.ViewDimension = D3D11_VPOV_DIMENSION_TEXTURE2D;
    ComPtr<ID3D11VideoProcessorOutputView> pov;
    hr = vdev->CreateVideoProcessorOutputView(outTex.Get(), vpe, &ovd, &pov);
    if (FAILED(hr) || !pov) {
        LogFail(label, "CreateVideoProcessorOutputView hr=0x%08lX", (unsigned long)hr); return false;
    }

    D3D11_VIDEO_PROCESSOR_COLOR_SPACE cs = {};
    cs.YCbCr_Matrix = ycbcrMatrix;
    cs.Nominal_Range = nominalRange;
    vctx->VideoProcessorSetStreamColorSpace(vp, 0, &cs);
    vctx->VideoProcessorSetStreamSourceRect(vp, 0, FALSE, nullptr);
    vctx->VideoProcessorSetStreamDestRect(vp, 0, FALSE, nullptr);
    vctx->VideoProcessorSetOutputTargetRect(vp, FALSE, nullptr);
    vctx->VideoProcessorSetStreamRotation(vp, 0, FALSE, D3D11_VIDEO_PROCESSOR_ROTATION_IDENTITY);
    ComPtr<ID3D11VideoContext1> vctx1;
    if (SUCCEEDED(vctx->QueryInterface(IID_PPV_ARGS(&vctx1))) && vctx1) {
        vctx1->VideoProcessorSetStreamMirror(vp, 0, FALSE, FALSE, FALSE);
    }

    D3D11_VIDEO_PROCESSOR_STREAM st = {};
    st.Enable = TRUE;
    st.pInputSurface = piv.Get();
    hr = vctx->VideoProcessorBlt(vp, pov.Get(), 0, 1, &st);
    if (FAILED(hr)) { LogFail(label, "VideoProcessorBlt hr=0x%08lX", (unsigned long)hr); return false; }

    UINT rw = 0, rh = 0, rp = 0;
    std::vector<uint8_t> px;
    if (!ReadbackRgba(dev, ctx, outTex.Get(), rw, rh, rp, px)) { LogFail(label, "Readback failed"); return false; }
    const uint8_t* p = px.data() + (size_t)(rh / 2u) * rp + (rw / 2u) * 4u;
    const bool bgr = (outFmt == DXGI_FORMAT_B8G8R8A8_UNORM || outFmt == DXGI_FORMAT_B8G8R8X8_UNORM);
    const int r = bgr ? p[2] : p[0], g = p[1], b = bgr ? p[0] : p[2], a = p[3];
    if (!NearByte(r, expR, 3) || !NearByte(g, expG, 3) || !NearByte(b, expB, 3) || a != 255) {
        LogFail(label, "got RGB=(%d,%d,%d,%d) exp=(%u,%u,%u,255)", r, g, b, a, expR, expG, expB);
        return false;
    }
    return true;
}

static void TestVideoDeviceAndProcessor(ID3D11Device* dev, ID3D11DeviceContext* ctx)
{
    Step("TestVideoDeviceAndProcessor: QI(ID3D11VideoDevice)");
    ComPtr<ID3D11VideoDevice> vdev;
    ComPtr<ID3D11VideoContext> vctx;
    HRESULT hr = dev->QueryInterface(IID_PPV_ARGS(&vdev));
    if (FAILED(hr) || !vdev) { LogFail("VideoDevice", "QI(ID3D11VideoDevice) hr=0x%08lX", (unsigned long)hr); return; }
    Step("TestVideoDeviceAndProcessor: QI(ID3D11VideoContext)");
    hr = ctx->QueryInterface(IID_PPV_ARGS(&vctx));
    if (FAILED(hr) || !vctx) { LogFail("VideoDevice", "QI(ID3D11VideoContext) hr=0x%08lX", (unsigned long)hr); return; }

    Step("TestVideoDeviceAndProcessor: GetVideoDecoderProfileCount");
    const UINT profCount = vdev->GetVideoDecoderProfileCount();
    LogPass("VideoDevice", "QI OK, decoderProfileCount=%u", profCount);
    for (UINT i = 0; i < profCount; ++i) {
        GUID g = {};
        if (SUCCEEDED(vdev->GetVideoDecoderProfile(i, &g))) {
            printf("  profile[%u]: {%08lX-%04X-%04X-%02X%02X-%02X%02X%02X%02X%02X%02X}\n",
                   i, (unsigned long)g.Data1, g.Data2, g.Data3,
                   g.Data4[0], g.Data4[1], g.Data4[2], g.Data4[3], g.Data4[4], g.Data4[5], g.Data4[6], g.Data4[7]);
        }
    }

    Step("TestVideoDeviceAndProcessor: CreateVideoProcessorEnumerator");
    D3D11_VIDEO_PROCESSOR_CONTENT_DESC cd = {};
    cd.InputFrameFormat = D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE;
    cd.InputFrameRate = { 60, 1 }; cd.InputWidth = 64; cd.InputHeight = 64;
    cd.OutputFrameRate = { 60, 1 }; cd.OutputWidth = 64; cd.OutputHeight = 64;
    cd.Usage = D3D11_VIDEO_USAGE_PLAYBACK_NORMAL;
    ComPtr<ID3D11VideoProcessorEnumerator> vpe;
    hr = vdev->CreateVideoProcessorEnumerator(&cd, &vpe);
    if (FAILED(hr) || !vpe) { LogFail("VideoProcessor", "CreateVideoProcessorEnumerator hr=0x%08lX", (unsigned long)hr); return; }

    UINT nv12Flags = 0, bgraFlags = 0;
    vpe->CheckVideoProcessorFormat(DXGI_FORMAT_NV12, &nv12Flags);
    vpe->CheckVideoProcessorFormat(DXGI_FORMAT_B8G8R8A8_UNORM, &bgraFlags);
    if (!(nv12Flags & D3D11_VIDEO_PROCESSOR_FORMAT_SUPPORT_INPUT) ||
        !(bgraFlags & D3D11_VIDEO_PROCESSOR_FORMAT_SUPPORT_OUTPUT)) {
        LogFail("VideoProcessor", "CheckFormat NV12=0x%X BGRA8=0x%X", nv12Flags, bgraFlags);
        return;
    }

    Step("TestVideoDeviceAndProcessor: CreateVideoProcessor");
    D3D11_VIDEO_PROCESSOR_CAPS caps = {};
    vpe->GetVideoProcessorCaps(&caps);
    ComPtr<ID3D11VideoProcessor> vp;
    hr = vdev->CreateVideoProcessor(vpe.Get(), 0, &vp);
    if (FAILED(hr) || !vp) { LogFail("VideoProcessor", "CreateVideoProcessor hr=0x%08lX", (unsigned long)hr); return; }

    Step("TestVideoDeviceAndProcessor: ColorMatrix Blts");
    bool ok = true;
    ok &= TestVpSolidCase(vdev.Get(), vctx.Get(), dev, ctx, vpe.Get(), vp.Get(), DXGI_FORMAT_B8G8R8A8_UNORM,
                          "VP_BT709S_Black", 16, 128, 128, 1, D3D11_VIDEO_PROCESSOR_NOMINAL_RANGE_16_235, 0, 0, 0);
    ok &= TestVpSolidCase(vdev.Get(), vctx.Get(), dev, ctx, vpe.Get(), vp.Get(), DXGI_FORMAT_B8G8R8A8_UNORM,
                          "VP_BT709S_White", 235, 128, 128, 1, D3D11_VIDEO_PROCESSOR_NOMINAL_RANGE_16_235, 255, 255, 255);
    ok &= TestVpSolidCase(vdev.Get(), vctx.Get(), dev, ctx, vpe.Get(), vp.Get(), DXGI_FORMAT_B8G8R8A8_UNORM,
                          "VP_BT709S_Red", 63, 102, 240, 1, D3D11_VIDEO_PROCESSOR_NOMINAL_RANGE_16_235, 255, 0, 0);
    ok &= TestVpSolidCase(vdev.Get(), vctx.Get(), dev, ctx, vpe.Get(), vp.Get(), DXGI_FORMAT_R8G8B8A8_UNORM,
                          "VP_BT709S_Green_RGBA", 173, 42, 26, 1, D3D11_VIDEO_PROCESSOR_NOMINAL_RANGE_16_235, 0, 255, 0);
    ok &= TestVpSolidCase(vdev.Get(), vctx.Get(), dev, ctx, vpe.Get(), vp.Get(), DXGI_FORMAT_B8G8R8A8_UNORM,
                          "VP_BT709S_Blue", 32, 240, 118, 1, D3D11_VIDEO_PROCESSOR_NOMINAL_RANGE_16_235, 0, 0, 255);
    ok &= TestVpSolidCase(vdev.Get(), vctx.Get(), dev, ctx, vpe.Get(), vp.Get(), DXGI_FORMAT_B8G8R8A8_UNORM,
                          "VP_BT601S_Red", 81, 90, 240, 0, D3D11_VIDEO_PROCESSOR_NOMINAL_RANGE_16_235, 255, 0, 0);
    ok &= TestVpSolidCase(vdev.Get(), vctx.Get(), dev, ctx, vpe.Get(), vp.Get(), DXGI_FORMAT_B8G8R8A8_UNORM,
                          "VP_BT709F_Red", 54, 99, 255, 1, D3D11_VIDEO_PROCESSOR_NOMINAL_RANGE_0_255, 255, 0, 0);
    if (ok) LogPass("VideoProcessorColor", "BT.709 studio/full + BT.601 studio NV12->BGRA/RGBA all accurate");

    Step("TestVideoDeviceAndProcessor: Rot90 Transform Blt");
    const UINT W = 32, H = 32;
    D3D11_TEXTURE2D_DESC nd = {};
    nd.Width = W; nd.Height = H; nd.MipLevels = 1; nd.ArraySize = 1;
    nd.Format = DXGI_FORMAT_NV12; nd.SampleDesc.Count = 1;
    nd.Usage = D3D11_USAGE_DEFAULT; nd.BindFlags = D3D11_BIND_DECODER | D3D11_BIND_SHADER_RESOURCE;
    ComPtr<ID3D11Texture2D> qIn, qOut;
    hr = dev->CreateTexture2D(&nd, nullptr, &qIn);
    if (FAILED(hr) || !qIn) { LogFail("VideoProcessorTransform", "create qIn hr=0x%08lX", (unsigned long)hr); return; }
    D3D11_TEXTURE2D_DESC od = nd;
    od.Width = 64; od.Height = 64; od.Format = DXGI_FORMAT_B8G8R8A8_UNORM; od.BindFlags = D3D11_BIND_RENDER_TARGET;
    hr = dev->CreateTexture2D(&od, nullptr, &qOut);
    if (FAILED(hr) || !qOut) { LogFail("VideoProcessorTransform", "create qOut hr=0x%08lX", (unsigned long)hr); return; }

    const uint8_t quads[4][3] = {
        { 63, 102, 240 }, { 173, 42, 26 },
        { 32, 240, 118 }, { 235, 128, 128 }
    };
    std::vector<uint8_t> nv12;
    FillQuadrantNv12(nv12, W, H, W, quads);
    ctx->UpdateSubresource(qIn.Get(), 0, nullptr, nv12.data(), W, 0);

    D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC ivd = {};
    ivd.ViewDimension = D3D11_VPIV_DIMENSION_TEXTURE2D;
    ComPtr<ID3D11VideoProcessorInputView> piv;
    D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC ovd = {};
    ovd.ViewDimension = D3D11_VPOV_DIMENSION_TEXTURE2D;
    ComPtr<ID3D11VideoProcessorOutputView> pov;
    HRESULT hrIn = vdev->CreateVideoProcessorInputView(qIn.Get(), vpe.Get(), &ivd, &piv);
    HRESULT hrOut = vdev->CreateVideoProcessorOutputView(qOut.Get(), vpe.Get(), &ovd, &pov);
    if (FAILED(hrIn) || !piv || FAILED(hrOut) || !pov) {
        LogFail("VideoProcessorTransform", "create VP views in=0x%08lX out=0x%08lX", (unsigned long)hrIn, (unsigned long)hrOut); return;
    }

    D3D11_VIDEO_PROCESSOR_COLOR_SPACE cs = {};
    cs.YCbCr_Matrix = 1;
    cs.Nominal_Range = D3D11_VIDEO_PROCESSOR_NOMINAL_RANGE_16_235;
    D3D11_VIDEO_COLOR bg = {};
    bg.RGBA = { 0.0f, 0.0f, 0.0f, 1.0f };
    RECT dstR = { 16, 16, 48, 48 };
    vctx->VideoProcessorSetStreamColorSpace(vp.Get(), 0, &cs);
    vctx->VideoProcessorSetOutputBackgroundColor(vp.Get(), FALSE, &bg);
    vctx->VideoProcessorSetStreamDestRect(vp.Get(), 0, TRUE, &dstR);
    vctx->VideoProcessorSetStreamRotation(vp.Get(), 0, TRUE, D3D11_VIDEO_PROCESSOR_ROTATION_90);

    D3D11_VIDEO_PROCESSOR_STREAM st = {};
    st.Enable = TRUE;
    st.pInputSurface = piv.Get();
    hr = vctx->VideoProcessorBlt(vp.Get(), pov.Get(), 0, 1, &st);
    UINT rw = 0, rh = 0, rp = 0;
    std::vector<uint8_t> px;
    if (SUCCEEDED(hr) && ReadbackRgba(dev, ctx, qOut.Get(), rw, rh, rp, px)) {
        auto at = [&](UINT x, UINT y) { return px.data() + (size_t)y * rp + x * 4u; };
        const uint8_t* corner = at(4, 4);
        const uint8_t* tr = at(40, 24);
        if (corner[0] == 0 && corner[1] == 0 && corner[2] == 0 &&
            NearByte(tr[2], 255, 5) && NearByte(tr[1], 0, 5) && NearByte(tr[0], 0, 5)) {
            LogPass("VideoProcessorTransform", "rot90 + dstRect + bg clear OK");
        } else {
            LogFail("VideoProcessorTransform", "corner=(%u,%u,%u) trRGB=(%u,%u,%u)",
                    corner[2], corner[1], corner[0], tr[2], tr[1], tr[0]);
        }
    } else {
        LogFail("VideoProcessorTransform", "VideoProcessorBlt hr=0x%08lX", (unsigned long)hr);
    }
}

static void TestSharedNv12(ID3D11Device* dev1, ID3D11DeviceContext* ctx1)
{
    Step("TestSharedNv12: CreateDevice #2");
    ComPtr<ID3D11Device> dev2;
    ComPtr<ID3D11DeviceContext> ctx2;
    HRESULT hr = CreateDevice(dev2, ctx2);
    if (FAILED(hr) || !dev2 || !ctx2) { LogFail("SharedNv12", "CreateDevice #2 hr=0x%08lX", (unsigned long)hr); return; }

    {
        Step("TestSharedNv12: Legacy MISC_SHARED");
        const UINT W = 64, H = 64;
        D3D11_TEXTURE2D_DESC td = {};
        td.Width = W; td.Height = H; td.MipLevels = 1; td.ArraySize = 1;
        td.Format = DXGI_FORMAT_NV12; td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_DEFAULT;
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_DECODER;
        td.MiscFlags = D3D11_RESOURCE_MISC_SHARED;
        ComPtr<ID3D11Texture2D> t1;
        hr = dev1->CreateTexture2D(&td, nullptr, &t1);
        if (FAILED(hr) || !t1) { LogFail("SharedNv12Legacy", "CreateTexture2D hr=0x%08lX", (unsigned long)hr); }
        else {
            std::vector<uint8_t> data;
            FillSolidNv12(data, W, H, W, 144, 77, 199);
            ctx1->UpdateSubresource(t1.Get(), 0, nullptr, data.data(), W, 0);
            ctx1->Flush();
            ComPtr<IDXGIResource> xr;
            HANDLE h = nullptr;
            if (SUCCEEDED(t1.As(&xr)) && xr && SUCCEEDED(xr->GetSharedHandle(&h)) && h) {
                ComPtr<ID3D11Texture2D> t2;
                hr = dev2->OpenSharedResource(h, IID_PPV_ARGS(&t2));
                if (FAILED(hr) || !t2) { LogFail("SharedNv12Legacy", "OpenSharedResource hr=0x%08lX", (unsigned long)hr); }
                else {
                    D3D11_TEXTURE2D_DESC sd = td;
                    sd.Usage = D3D11_USAGE_STAGING; sd.BindFlags = 0; sd.MiscFlags = 0; sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
                    ComPtr<ID3D11Texture2D> st;
                    hr = dev2->CreateTexture2D(&sd, nullptr, &st);
                    if (FAILED(hr) || !st) { LogFail("SharedNv12Legacy", "CreateTexture2D(staging) hr=0x%08lX", (unsigned long)hr); }
                    else {
                        ctx2->CopyResource(st.Get(), t2.Get());
                        D3D11_MAPPED_SUBRESOURCE m = {};
                        if (SUCCEEDED(ctx2->Map(st.Get(), 0, D3D11_MAP_READ, 0, &m)) && m.pData) {
                            const uint8_t* y = static_cast<const uint8_t*>(m.pData);
                            const uint8_t* uv = y + (size_t)m.RowPitch * H;
                            if (y[0] == 144 && uv[0] == 77 && uv[1] == 199) LogPass("SharedNv12Legacy", "dev1->dev2 Y=144 UV=(77,199)");
                            else LogFail("SharedNv12Legacy", "got Y=%u UV=(%u,%u)", y[0], uv[0], uv[1]);
                            ctx2->Unmap(st.Get(), 0);
                        } else LogFail("SharedNv12Legacy", "Map failed");
                    }
                }
            } else LogFail("SharedNv12Legacy", "GetSharedHandle failed");
        }
    }

    {
        Step("TestSharedNv12: SHARED_NTHANDLE | SHARED_KEYEDMUTEX");
        const UINT W = 64, H = 64;
        D3D11_TEXTURE2D_DESC td = {};
        td.Width = W; td.Height = H; td.MipLevels = 1; td.ArraySize = 1;
        td.Format = DXGI_FORMAT_NV12; td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_DEFAULT;
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_DECODER;
        td.MiscFlags = D3D11_RESOURCE_MISC_SHARED_NTHANDLE | D3D11_RESOURCE_MISC_SHARED_KEYEDMUTEX;
        ComPtr<ID3D11Texture2D> t1;
        hr = dev1->CreateTexture2D(&td, nullptr, &t1);
        if (FAILED(hr) || !t1) { LogFail("SharedNv12Nt", "CreateTexture2D hr=0x%08lX", (unsigned long)hr); return; }

        ComPtr<IDXGIKeyedMutex> km1;
        if (FAILED(t1.As(&km1)) || !km1) { LogFail("SharedNv12Nt", "QI(IDXGIKeyedMutex #1) failed"); return; }
        ComPtr<IDXGIResource1> xr1;
        HANDLE hNt = nullptr;
        hr = t1.As(&xr1);
        if (SUCCEEDED(hr) && xr1) hr = xr1->CreateSharedHandle(nullptr, DXGI_SHARED_RESOURCE_READ | DXGI_SHARED_RESOURCE_WRITE, nullptr, &hNt);
        if (FAILED(hr) || !hNt) { LogFail("SharedNv12Nt", "CreateSharedHandle hr=0x%08lX", (unsigned long)hr); return; }

        std::vector<uint8_t> data;
        FillSolidNv12(data, W, H, W, 200, 64, 222);
        km1->AcquireSync(0, INFINITE);
        ctx1->UpdateSubresource(t1.Get(), 0, nullptr, data.data(), W, 0);
        km1->ReleaseSync(1);

        ComPtr<ID3D11Device1> d2_1;
        ComPtr<ID3D11Texture2D> t2;
        hr = dev2.As(&d2_1);
        if (SUCCEEDED(hr) && d2_1) hr = d2_1->OpenSharedResource1(hNt, IID_PPV_ARGS(&t2));
        CloseHandle(hNt);
        if (FAILED(hr) || !t2) { LogFail("SharedNv12Nt", "OpenSharedResource1 hr=0x%08lX", (unsigned long)hr); return; }

        ComPtr<IDXGIKeyedMutex> km2;
        if (FAILED(t2.As(&km2)) || !km2) { LogFail("SharedNv12Nt", "QI(IDXGIKeyedMutex #2) failed"); return; }
        km2->AcquireSync(1, INFINITE);
        D3D11_TEXTURE2D_DESC sd = td;
        sd.Usage = D3D11_USAGE_STAGING; sd.BindFlags = 0; sd.MiscFlags = 0; sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        ComPtr<ID3D11Texture2D> st;
        hr = dev2->CreateTexture2D(&sd, nullptr, &st);
        if (FAILED(hr) || !st) { LogFail("SharedNv12Nt", "CreateTexture2D(staging) hr=0x%08lX", (unsigned long)hr); }
        else {
            ctx2->CopyResource(st.Get(), t2.Get());
            D3D11_MAPPED_SUBRESOURCE m = {};
            if (SUCCEEDED(ctx2->Map(st.Get(), 0, D3D11_MAP_READ, 0, &m)) && m.pData) {
                const uint8_t* y = static_cast<const uint8_t*>(m.pData);
                const uint8_t* uv = y + (size_t)m.RowPitch * H;
                if (y[0] == 200 && uv[0] == 64 && uv[1] == 222) LogPass("SharedNv12Nt", "NT+KeyedMutex dev1->dev2 Y=200 UV=(64,222)");
                else LogFail("SharedNv12Nt", "got Y=%u UV=(%u,%u)", y[0], uv[0], uv[1]);
                ctx2->Unmap(st.Get(), 0);
            } else LogFail("SharedNv12Nt", "Map failed");
        }
        km2->ReleaseSync(0);
    }
}

static void VerifyVpBlitFrame(ID3D11Device* dev, ID3D11DeviceContext* ctx,
                              ID3D11VideoDevice* vdev, ID3D11VideoContext* vctx,
                              ID3D11Texture2D* nv12Pool, UINT slice, UINT w, UINT h,
                              const char* label)
{
    D3D11_VIDEO_PROCESSOR_CONTENT_DESC cd = {};
    cd.InputFrameFormat = D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE;
    cd.InputFrameRate = { 30, 1 }; cd.InputWidth = w; cd.InputHeight = h;
    cd.OutputFrameRate = { 30, 1 }; cd.OutputWidth = w; cd.OutputHeight = h;
    cd.Usage = D3D11_VIDEO_USAGE_PLAYBACK_NORMAL;
    ComPtr<ID3D11VideoProcessorEnumerator> vpe;
    ComPtr<ID3D11VideoProcessor> vp;
    HRESULT hr = vdev->CreateVideoProcessorEnumerator(&cd, &vpe);
    if (FAILED(hr) || !vpe) { LogFail(label, "VP blit enum hr=0x%08lX", (unsigned long)hr); return; }
    hr = vdev->CreateVideoProcessor(vpe.Get(), 0, &vp);
    if (FAILED(hr) || !vp) { LogFail(label, "VP blit create hr=0x%08lX", (unsigned long)hr); return; }

    D3D11_TEXTURE2D_DESC od = {};
    od.Width = w; od.Height = h; od.MipLevels = 1; od.ArraySize = 1;
    od.Format = DXGI_FORMAT_B8G8R8A8_UNORM; od.SampleDesc.Count = 1;
    od.Usage = D3D11_USAGE_DEFAULT; od.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    ComPtr<ID3D11Texture2D> outTex;
    if (FAILED(dev->CreateTexture2D(&od, nullptr, &outTex)) || !outTex) {
        LogFail(label, "VP blit output alloc failed"); return;
    }

    D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC ivd = {};
    ivd.ViewDimension = D3D11_VPIV_DIMENSION_TEXTURE2D;
    ivd.Texture2D.MipSlice = 0;
    ivd.Texture2D.ArraySlice = slice;
    ComPtr<ID3D11VideoProcessorInputView> piv;
    D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC ovd = {};
    ovd.ViewDimension = D3D11_VPOV_DIMENSION_TEXTURE2D;
    ComPtr<ID3D11VideoProcessorOutputView> pov;
    HRESULT hrIn = vdev->CreateVideoProcessorInputView(nv12Pool, vpe.Get(), &ivd, &piv);
    HRESULT hrOut = vdev->CreateVideoProcessorOutputView(outTex.Get(), vpe.Get(), &ovd, &pov);
    if (FAILED(hrIn) || !piv || FAILED(hrOut) || !pov) {
        LogFail(label, "VP blit view creation failed in=0x%08lX out=0x%08lX", (unsigned long)hrIn, (unsigned long)hrOut); return;
    }

    D3D11_VIDEO_PROCESSOR_COLOR_SPACE cs = {};
    cs.YCbCr_Matrix = 1;
    cs.Nominal_Range = D3D11_VIDEO_PROCESSOR_NOMINAL_RANGE_16_235;
    vctx->VideoProcessorSetStreamColorSpace(vp.Get(), 0, &cs);
    vctx->VideoProcessorSetStreamSourceRect(vp.Get(), 0, FALSE, nullptr);
    vctx->VideoProcessorSetStreamDestRect(vp.Get(), 0, FALSE, nullptr);
    vctx->VideoProcessorSetOutputTargetRect(vp.Get(), FALSE, nullptr);

    D3D11_VIDEO_PROCESSOR_STREAM st = {};
    st.Enable = TRUE;
    st.pInputSurface = piv.Get();
    hr = vctx->VideoProcessorBlt(vp.Get(), pov.Get(), 0, 1, &st);
    if (FAILED(hr)) { LogFail(label, "VP blit hr=0x%08lX", (unsigned long)hr); return; }

    UINT rw = 0, rh = 0, rp = 0;
    std::vector<uint8_t> px;
    if (!ReadbackRgba(dev, ctx, outTex.Get(), rw, rh, rp, px)) {
        LogFail(label, "VP blit readback failed"); return;
    }
    const uint8_t* c = px.data() + (size_t)(rh / 2u) * rp + (rw / 2u) * 4u;
    LogPass(label, "VP blit frame0 %ux%u slice=%u centerRGB=(%u,%u,%u,%u)", rw, rh, slice, c[2], c[1], c[0], c[3]);
}

// ---- Phase 2a: VP9 IVF D3D11VA CLI Test ----
static void TestDecodeVp9Ivf(ID3D11Device* dev, ID3D11DeviceContext* ctx, const char* path, UINT maxFrames)
{
    Step("TestDecodeVp9Ivf: %s", path);
    std::vector<uint8_t> file;
    if (!ReadFileBytes(path, file) || file.size() < 32u || memcmp(file.data(), "DKIF", 4) != 0) {
        LogFail("DecodeVP9", "failed to read valid IVF file %s", path); return;
    }
    UINT w = 0, h = 0;
    memcpy(&w, file.data() + 12, 2);
    memcpy(&h, file.data() + 14, 2);
    if (!w || !h) { LogFail("DecodeVP9", "invalid IVF dimensions %ux%u", w, h); return; }

    ComPtr<ID3D11VideoDevice> vdev;
    ComPtr<ID3D11VideoContext> vctx;
    if (FAILED(dev->QueryInterface(IID_PPV_ARGS(&vdev))) || FAILED(ctx->QueryInterface(IID_PPV_ARGS(&vctx)))) {
        LogFail("DecodeVP9", "QI VideoDevice/VideoContext failed"); return;
    }

    D3D11_VIDEO_DECODER_DESC desc = {};
    desc.Guid = { 0x463707f8u, 0xa1d0u, 0x4585u, { 0x87, 0x6d, 0x83, 0xaa, 0x6d, 0x60, 0xb8, 0x9e } };
    desc.SampleWidth = w; desc.SampleHeight = h; desc.OutputFormat = DXGI_FORMAT_NV12;
    UINT cfgCount = 0;
    if (FAILED(vdev->GetVideoDecoderConfigCount(&desc, &cfgCount)) || cfgCount == 0) {
        LogFail("DecodeVP9", "GetVideoDecoderConfigCount=%u (check umd.cfg [umd] VideoDecode=1)", cfgCount); return;
    }
    D3D11_VIDEO_DECODER_CONFIG cfg = {};
    if (FAILED(vdev->GetVideoDecoderConfig(&desc, 0, &cfg))) { LogFail("DecodeVP9", "GetVideoDecoderConfig failed"); return; }

    ComPtr<ID3D11VideoDecoder> dec;
    HRESULT hrDec = vdev->CreateVideoDecoder(&desc, &cfg, &dec);
    if (FAILED(hrDec) || !dec) {
        LogFail("DecodeVP9", "CreateVideoDecoder(%ux%u raw=%u minRT=%u) hr=0x%08lX",
                desc.SampleWidth, desc.SampleHeight, cfg.ConfigBitstreamRaw, cfg.ConfigMinRenderTargetBuffCount,
                (unsigned long)hrDec);
        return;
    }

    D3D11_TEXTURE2D_DESC td = {};
    td.Width = w; td.Height = h; td.MipLevels = 1; td.ArraySize = 4;
    td.Format = DXGI_FORMAT_NV12; td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT; td.BindFlags = D3D11_BIND_DECODER | D3D11_BIND_SHADER_RESOURCE;
    ComPtr<ID3D11Texture2D> pool;
    if (FAILED(dev->CreateTexture2D(&td, nullptr, &pool)) || !pool) { LogFail("DecodeVP9", "create NV12 pool failed"); return; }

    D3D11_TEXTURE2D_DESC sd = td;
    sd.ArraySize = 1; sd.Usage = D3D11_USAGE_STAGING; sd.BindFlags = 0; sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ComPtr<ID3D11Texture2D> st;
    if (FAILED(dev->CreateTexture2D(&sd, nullptr, &st)) || !st) { LogFail("DecodeVP9", "create staging failed"); return; }

    ComPtr<ID3D11VideoDecoderOutputView> ovs[4];
    for (UINT i = 0; i < 4; ++i) {
        D3D11_VIDEO_DECODER_OUTPUT_VIEW_DESC ovd = {};
        ovd.DecodeProfile = desc.Guid;
        ovd.ViewDimension = D3D11_VDOV_DIMENSION_TEXTURE2D;
        ovd.Texture2D.ArraySlice = i;
        if (FAILED(vdev->CreateVideoDecoderOutputView(pool.Get(), &ovd, &ovs[i]))) {
            LogFail("DecodeVP9", "CreateVideoDecoderOutputView[%u] failed", i); return;
        }
    }

    size_t pos = 32u;
    UINT frames = 0;
    while (pos + 12u <= file.size() && (maxFrames == 0 || frames < maxFrames)) {
        uint32_t fsz = 0;
        memcpy(&fsz, file.data() + pos, 4);
        pos += 12u;
        if (pos + fsz > file.size()) break;
        const uint8_t* fdata = file.data() + pos;
        pos += fsz;

        const UINT slice = frames % 4u;
        if (FAILED(vctx->DecoderBeginFrame(dec.Get(), ovs[slice].Get(), 0, nullptr))) {
            LogFail("DecodeVP9", "DecoderBeginFrame[%u] failed", frames); return;
        }

        UINT ppSize = 0, bsSize = 0;
        void* ppPtr = nullptr;
        void* bsPtr = nullptr;
        if (FAILED(vctx->GetDecoderBuffer(dec.Get(), D3D11_VIDEO_DECODER_BUFFER_PICTURE_PARAMETERS, &ppSize, &ppPtr)) ||
            FAILED(vctx->GetDecoderBuffer(dec.Get(), D3D11_VIDEO_DECODER_BUFFER_BITSTREAM, &bsSize, &bsPtr))) {
            LogFail("DecodeVP9", "GetDecoderBuffer[%u] failed", frames); return;
        }
        if (ppSize >= sizeof(EpiDxvaPicParamsVP9)) {
            EpiDxvaPicParamsVP9 vp9 = {};
            vp9.width = w; vp9.height = h; vp9.show_frame = 1;
            memcpy(ppPtr, &vp9, sizeof(vp9));
        }
        const UINT copySz = (fsz <= bsSize) ? fsz : bsSize;
        memcpy(bsPtr, fdata, copySz);
        vctx->ReleaseDecoderBuffer(dec.Get(), D3D11_VIDEO_DECODER_BUFFER_PICTURE_PARAMETERS);
        vctx->ReleaseDecoderBuffer(dec.Get(), D3D11_VIDEO_DECODER_BUFFER_BITSTREAM);

        D3D11_VIDEO_DECODER_BUFFER_DESC bds[2] = {};
        bds[0].BufferType = D3D11_VIDEO_DECODER_BUFFER_PICTURE_PARAMETERS; bds[0].DataSize = sizeof(EpiDxvaPicParamsVP9);
        bds[1].BufferType = D3D11_VIDEO_DECODER_BUFFER_BITSTREAM; bds[1].DataSize = copySz;
        if (FAILED(vctx->SubmitDecoderBuffers(dec.Get(), 2, bds))) {
            LogFail("DecodeVP9", "SubmitDecoderBuffers[%u] failed", frames); return;
        }
        if (FAILED(vctx->DecoderEndFrame(dec.Get()))) {
            LogFail("DecodeVP9", "DecoderEndFrame[%u] failed", frames); return;
        }

        ctx->CopySubresourceRegion(st.Get(), 0, 0, 0, 0, pool.Get(), slice, nullptr);
        D3D11_MAPPED_SUBRESOURCE m = {};
        if (SUCCEEDED(ctx->Map(st.Get(), 0, D3D11_MAP_READ, 0, &m)) && m.pData) {
            const uint8_t* y = static_cast<const uint8_t*>(m.pData);
            const uint8_t* uv = y + (size_t)m.RowPitch * h;
            const uint64_t h64 = Fnv1aNv12(y, m.RowPitch, uv, m.RowPitch, w, h);
            printf("  VP9 frame[%u] slice=%u %ux%u bytes=%u fnv1a=0x%016llX Y0=%u\n",
                   frames, slice, w, h, fsz, (unsigned long long)h64, y[0]);
            ctx->Unmap(st.Get(), 0);
        }
        if (frames == 0) {
            VerifyVpBlitFrame(dev, ctx, vdev.Get(), vctx.Get(), pool.Get(), slice, w, h, "DecodeVP9_VpBlt");
        }
        ++frames;
    }
    if (frames > 0) LogPass("DecodeVP9", "decoded %u frames (%ux%u)", frames, w, h);
    else LogFail("DecodeVP9", "no frames decoded");
}

// ---- Phase 2b: H.264 Annex-B D3D11VA CLI Test ----
struct NaluSpan { size_t off, len; uint8_t type; };

static std::vector<NaluSpan> SplitAnnexB(const std::vector<uint8_t>& buf)
{
    std::vector<NaluSpan> out;
    size_t i = 0;
    size_t curStart = SIZE_MAX;
    while (i + 3u <= buf.size()) {
        size_t sc = 0;
        if (i + 4u <= buf.size() && buf[i] == 0 && buf[i + 1] == 0 && buf[i + 2] == 0 && buf[i + 3] == 1) sc = 4;
        else if (buf[i] == 0 && buf[i + 1] == 0 && buf[i + 2] == 1) sc = 3;
        if (sc) {
            if (curStart != SIZE_MAX && i > curStart) {
                out.push_back({ curStart, i - curStart, (uint8_t)(buf[curStart] & 0x1Fu) });
            }
            i += sc;
            curStart = i;
            continue;
        }
        ++i;
    }
    if (curStart != SIZE_MAX && buf.size() > curStart) {
        out.push_back({ curStart, buf.size() - curStart, (uint8_t)(buf[curStart] & 0x1Fu) });
    }
    return out;
}

static void ParseBasicH264Sps(const uint8_t* nalu, size_t len, EpiDxvaPicParamsH264& pp, UINT& outW, UINT& outH)
{
    if (len < 4u) return;
    EpiH264BitReader br(nalu + 1u, len - 1u);
    const uint32_t profile = br.ReadBits(8);
    (void)br.ReadBits(8); // constraints
    (void)br.ReadBits(8); // level
    (void)br.ReadUe();    // sps_id
    pp.chroma_format_idc = 1;
    if (profile == 100 || profile == 110 || profile == 122 || profile == 244 || profile == 44) {
        pp.chroma_format_idc = (uint16_t)br.ReadUe();
        if (pp.chroma_format_idc == 3) (void)br.ReadBit();
        pp.bit_depth_luma_minus8 = (uint8_t)br.ReadUe();
        pp.bit_depth_chroma_minus8 = (uint8_t)br.ReadUe();
        (void)br.ReadBit();
        if (br.ReadBit()) {
            const int cnt = (pp.chroma_format_idc != 3) ? 8 : 12;
            for (int i = 0; i < cnt; ++i) {
                if (br.ReadBit()) {
                    const int sz = (i < 6) ? 16 : 64;
                    int last = 8, next = 8;
                    for (int j = 0; j < sz; ++j) {
                        if (next != 0) next = (last + br.ReadSe() + 256) & 0xFF;
                        last = next ? next : last;
                    }
                }
            }
        }
    }
    pp.log2_max_frame_num_minus4 = (uint8_t)br.ReadUe();
    pp.pic_order_cnt_type = (uint8_t)br.ReadUe();
    if (pp.pic_order_cnt_type == 0) pp.log2_max_pic_order_cnt_lsb_minus4 = (uint8_t)br.ReadUe();
    else if (pp.pic_order_cnt_type == 1) {
        pp.delta_pic_order_always_zero_flag = (uint8_t)br.ReadBit();
        (void)br.ReadSe(); (void)br.ReadSe();
        const uint32_t n = br.ReadUe();
        for (uint32_t i = 0; i < n && i < 256u; ++i) (void)br.ReadSe();
    }
    pp.num_ref_frames = (uint8_t)br.ReadUe();
    (void)br.ReadBit();
    pp.wFrameWidthInMbsMinus1 = (uint16_t)br.ReadUe();
    pp.wFrameHeightInMbsMinus1 = (uint16_t)br.ReadUe();
    pp.frame_mbs_only_flag = (uint16_t)br.ReadBit();
    if (!pp.frame_mbs_only_flag) pp.MbaffFrameFlag = (uint16_t)br.ReadBit();
    pp.direct_8x8_inference_flag = (uint8_t)br.ReadBit();
    UINT cw = ((UINT)pp.wFrameWidthInMbsMinus1 + 1u) * 16u;
    UINT ch = (2u - pp.frame_mbs_only_flag) * ((UINT)pp.wFrameHeightInMbsMinus1 + 1u) * 16u;
    if (br.ReadBit()) {
        const uint32_t cl = br.ReadUe(), cr = br.ReadUe(), ct = br.ReadUe(), cb = br.ReadUe();
        const UINT ux = 2u, uy = 2u * (2u - pp.frame_mbs_only_flag);
        cw -= (cl + cr) * ux;
        ch -= (ct + cb) * uy;
    }
    outW = cw; outH = ch;
}

static void ParseBasicH264Pps(const uint8_t* nalu, size_t len, EpiDxvaPicParamsH264& pp)
{
    if (len < 2u) return;
    EpiH264BitReader br(nalu + 1u, len - 1u);
    (void)br.ReadUe(); // pps_id
    (void)br.ReadUe(); // sps_id
    pp.entropy_coding_mode_flag = (uint8_t)br.ReadBit();
    pp.pic_order_present_flag = (uint8_t)br.ReadBit();
    (void)br.ReadUe(); // slice groups
    pp.num_ref_idx_l0_active_minus1 = (uint8_t)br.ReadUe();
    pp.num_ref_idx_l1_active_minus1 = (uint8_t)br.ReadUe();
    pp.weighted_pred_flag = (uint16_t)br.ReadBit();
    pp.weighted_bipred_idc = (uint16_t)br.ReadBits(2);
    pp.pic_init_qp_minus26 = (int8_t)br.ReadSe();
    pp.pic_init_qs_minus26 = (int8_t)br.ReadSe();
    pp.chroma_qp_index_offset = (int8_t)br.ReadSe();
    pp.deblocking_filter_control_present_flag = (uint8_t)br.ReadBit();
    pp.constrained_intra_pred_flag = (uint16_t)br.ReadBit();
    pp.redundant_pic_cnt_present_flag = (uint8_t)br.ReadBit();
    pp.second_chroma_qp_index_offset = pp.chroma_qp_index_offset;
    if (!br.eof && br.bytePos < br.size) {
        pp.transform_8x8_mode_flag = (uint16_t)br.ReadBit();
        const uint32_t scalePresent = br.ReadBit();
        if (scalePresent) {
            const int cnt = pp.transform_8x8_mode_flag ? 8 : 6;
            for (int i = 0; i < cnt; ++i) {
                if (br.ReadBit()) {
                    const int sz = (i < 6) ? 16 : 64;
                    int last = 8, next = 8;
                    for (int j = 0; j < sz; ++j) {
                        if (next != 0) next = (last + br.ReadSe() + 256) & 0xFF;
                        last = next ? next : last;
                    }
                }
            }
        }
        pp.second_chroma_qp_index_offset = (int8_t)br.ReadSe();
    }
}

static void TestDecodeH264AnnexB(ID3D11Device* dev, ID3D11DeviceContext* ctx, const char* path, UINT maxFrames)
{
    Step("TestDecodeH264AnnexB: %s", path);
    std::vector<uint8_t> file;
    if (!ReadFileBytes(path, file)) { LogFail("DecodeH264", "failed to read %s", path); return; }
    const auto nalus = SplitAnnexB(file);
    EpiDxvaPicParamsH264 pp = {};
    UINT w = 0, h = 0;
    for (const auto& n : nalus) {
        if (n.type == 7u && w == 0) ParseBasicH264Sps(file.data() + n.off, n.len, pp, w, h);
        else if (n.type == 8u) ParseBasicH264Pps(file.data() + n.off, n.len, pp);
    }
    if (!w || !h) { LogFail("DecodeH264", "no SPS found in %s", path); return; }

    ComPtr<ID3D11VideoDevice> vdev;
    ComPtr<ID3D11VideoContext> vctx;
    if (FAILED(dev->QueryInterface(IID_PPV_ARGS(&vdev))) || FAILED(ctx->QueryInterface(IID_PPV_ARGS(&vctx)))) {
        LogFail("DecodeH264", "QI VideoDevice/VideoContext failed"); return;
    }

    D3D11_VIDEO_DECODER_DESC desc = {};
    desc.Guid = { 0x1b81be68u, 0xa0c7u, 0x11d3u, { 0xb9, 0x84, 0x00, 0xc0, 0x4f, 0x2e, 0x73, 0xc5 } };
    desc.SampleWidth = w; desc.SampleHeight = h; desc.OutputFormat = DXGI_FORMAT_NV12;
    UINT cfgCount = 0;
    if (FAILED(vdev->GetVideoDecoderConfigCount(&desc, &cfgCount)) || cfgCount == 0) {
        LogFail("DecodeH264", "GetVideoDecoderConfigCount=%u (check umd.cfg [umd] VideoDecode=1)", cfgCount); return;
    }
    D3D11_VIDEO_DECODER_CONFIG cfg = {};
    if (FAILED(vdev->GetVideoDecoderConfig(&desc, 0, &cfg))) { LogFail("DecodeH264", "GetVideoDecoderConfig failed"); return; }
    ComPtr<ID3D11VideoDecoder> dec;
    HRESULT hrDec = vdev->CreateVideoDecoder(&desc, &cfg, &dec);
    if (FAILED(hrDec) || !dec) {
        LogFail("DecodeH264", "CreateVideoDecoder(%ux%u raw=%u minRT=%u) hr=0x%08lX",
                desc.SampleWidth, desc.SampleHeight, cfg.ConfigBitstreamRaw, cfg.ConfigMinRenderTargetBuffCount,
                (unsigned long)hrDec);
        return;
    }

    D3D11_TEXTURE2D_DESC td = {};
    td.Width = w; td.Height = h; td.MipLevels = 1; td.ArraySize = 4;
    td.Format = DXGI_FORMAT_NV12; td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT; td.BindFlags = D3D11_BIND_DECODER | D3D11_BIND_SHADER_RESOURCE;
    ComPtr<ID3D11Texture2D> pool;
    if (FAILED(dev->CreateTexture2D(&td, nullptr, &pool)) || !pool) { LogFail("DecodeH264", "create NV12 pool failed"); return; }

    D3D11_TEXTURE2D_DESC sd = td;
    sd.ArraySize = 1; sd.Usage = D3D11_USAGE_STAGING; sd.BindFlags = 0; sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ComPtr<ID3D11Texture2D> st;
    if (FAILED(dev->CreateTexture2D(&sd, nullptr, &st)) || !st) { LogFail("DecodeH264", "create staging failed"); return; }

    ComPtr<ID3D11VideoDecoderOutputView> ovs[4];
    for (UINT i = 0; i < 4; ++i) {
        D3D11_VIDEO_DECODER_OUTPUT_VIEW_DESC ovd = {};
        ovd.DecodeProfile = desc.Guid;
        ovd.ViewDimension = D3D11_VDOV_DIMENSION_TEXTURE2D;
        ovd.Texture2D.ArraySlice = i;
        if (FAILED(vdev->CreateVideoDecoderOutputView(pool.Get(), &ovd, &ovs[i]))) {
            LogFail("DecodeH264", "CreateVideoDecoderOutputView[%u] failed", i); return;
        }
    }

    UINT frames = 0;
    for (const auto& n : nalus) {
        if (maxFrames > 0 && frames >= maxFrames) break;
        if (n.type == 7u) { ParseBasicH264Sps(file.data() + n.off, n.len, pp, w, h); continue; }
        if (n.type == 8u) { ParseBasicH264Pps(file.data() + n.off, n.len, pp); continue; }
        if (n.type != 1u && n.type != 5u) continue;

        const UINT slice = frames % 4u;
        pp.IntraPicFlag = (n.type == 5u) ? 1u : 0u;
        if (FAILED(vctx->DecoderBeginFrame(dec.Get(), ovs[slice].Get(), 0, nullptr))) {
            LogFail("DecodeH264", "DecoderBeginFrame[%u] failed", frames); return;
        }
        UINT ppSz = 0, scSz = 0, bsSz = 0;
        void *ppPtr = nullptr, *scPtr = nullptr, *bsPtr = nullptr;
        if (FAILED(vctx->GetDecoderBuffer(dec.Get(), D3D11_VIDEO_DECODER_BUFFER_PICTURE_PARAMETERS, &ppSz, &ppPtr)) ||
            FAILED(vctx->GetDecoderBuffer(dec.Get(), D3D11_VIDEO_DECODER_BUFFER_SLICE_CONTROL, &scSz, &scPtr)) ||
            FAILED(vctx->GetDecoderBuffer(dec.Get(), D3D11_VIDEO_DECODER_BUFFER_BITSTREAM, &bsSz, &bsPtr))) {
            LogFail("DecodeH264", "GetDecoderBuffer[%u] failed", frames); return;
        }
        memcpy(ppPtr, &pp, sizeof(pp));
        std::vector<uint8_t> oneSlice = { 0, 0, 0, 1 };
        oneSlice.insert(oneSlice.end(), file.data() + n.off, file.data() + n.off + n.len);
        const UINT copySz = (oneSlice.size() <= bsSz) ? (UINT)oneSlice.size() : bsSz;
        memcpy(bsPtr, oneSlice.data(), copySz);
        EpiDxvaSliceH264Short sl = { 0u, copySz, 0u };
        memcpy(scPtr, &sl, sizeof(sl));

        vctx->ReleaseDecoderBuffer(dec.Get(), D3D11_VIDEO_DECODER_BUFFER_PICTURE_PARAMETERS);
        vctx->ReleaseDecoderBuffer(dec.Get(), D3D11_VIDEO_DECODER_BUFFER_SLICE_CONTROL);
        vctx->ReleaseDecoderBuffer(dec.Get(), D3D11_VIDEO_DECODER_BUFFER_BITSTREAM);

        D3D11_VIDEO_DECODER_BUFFER_DESC bds[3] = {};
        bds[0].BufferType = D3D11_VIDEO_DECODER_BUFFER_PICTURE_PARAMETERS; bds[0].DataSize = sizeof(pp);
        bds[1].BufferType = D3D11_VIDEO_DECODER_BUFFER_SLICE_CONTROL; bds[1].DataSize = sizeof(sl);
        bds[2].BufferType = D3D11_VIDEO_DECODER_BUFFER_BITSTREAM; bds[2].DataSize = copySz;
        if (FAILED(vctx->SubmitDecoderBuffers(dec.Get(), 3, bds))) {
            LogFail("DecodeH264", "SubmitDecoderBuffers[%u] failed", frames); return;
        }
        if (FAILED(vctx->DecoderEndFrame(dec.Get()))) {
            LogFail("DecodeH264", "DecoderEndFrame[%u] failed", frames); return;
        }

        ctx->CopySubresourceRegion(st.Get(), 0, 0, 0, 0, pool.Get(), slice, nullptr);
        D3D11_MAPPED_SUBRESOURCE m = {};
        if (SUCCEEDED(ctx->Map(st.Get(), 0, D3D11_MAP_READ, 0, &m)) && m.pData) {
            const uint8_t* y = static_cast<const uint8_t*>(m.pData);
            const uint8_t* uv = y + (size_t)m.RowPitch * h;
            const uint64_t h64 = Fnv1aNv12(y, m.RowPitch, uv, m.RowPitch, w, h);
            printf("  H264 frame[%u] type=%u slice=%u %ux%u bytes=%u fnv1a=0x%016llX Y0=%u\n",
                   frames, (UINT)n.type, slice, w, h, copySz, (unsigned long long)h64, y[0]);
            ctx->Unmap(st.Get(), 0);
        }
        if (frames == 0) {
            VerifyVpBlitFrame(dev, ctx, vdev.Get(), vctx.Get(), pool.Get(), slice, w, h, "DecodeH264_VpBlt");
        }
        ++frames;
    }
    if (frames > 0) LogPass("DecodeH264", "decoded %u frames (%ux%u)", frames, w, h);
    else LogFail("DecodeH264", "no frames decoded");
}

// ---- Phase 2c: HEVC (H.265) Annex-B D3D11VA CLI Test ----
static std::vector<NaluSpan> SplitAnnexBHevc(const std::vector<uint8_t>& buf)
{
    std::vector<NaluSpan> out;
    size_t i = 0;
    size_t curStart = SIZE_MAX;
    while (i + 3u <= buf.size()) {
        size_t sc = 0;
        if (i + 4u <= buf.size() && buf[i] == 0 && buf[i + 1] == 0 && buf[i + 2] == 0 && buf[i + 3] == 1) sc = 4;
        else if (buf[i] == 0 && buf[i + 1] == 0 && buf[i + 2] == 1) sc = 3;
        if (sc) {
            if (curStart != SIZE_MAX && i > curStart) {
                out.push_back({ curStart, i - curStart, (uint8_t)((buf[curStart] >> 1) & 0x3Fu) });
            }
            i += sc;
            curStart = i;
            continue;
        }
        ++i;
    }
    if (curStart != SIZE_MAX && buf.size() > curStart) {
        out.push_back({ curStart, buf.size() - curStart, (uint8_t)((buf[curStart] >> 1) & 0x3Fu) });
    }
    return out;
}

struct HevcParsedStRps {
    std::vector<int32_t> neg;
    std::vector<uint8_t> negUsed;
    std::vector<int32_t> pos;
    std::vector<uint8_t> posUsed;
};

static bool ParseHevcStRpsSet(EpiHevcRawBitReader& br, uint32_t stRpsIdx, uint32_t numSpsSets,
                              std::vector<HevcParsedStRps>& sets, HevcParsedStRps& out)
{
    out = {};
    uint32_t interPred = (stRpsIdx != 0u) ? br.ReadBit() : 0u;
    if (interPred) {
        const uint32_t deltaIdxM1 = (stRpsIdx == numSpsSets) ? br.ReadUe() : 0u;
        const uint32_t deltaRpsSign = br.ReadBit();
        const uint32_t absDeltaRpsM1 = br.ReadUe();
        if (deltaIdxM1 + 1u > stRpsIdx) return false;
        const uint32_t refIdx = stRpsIdx - (deltaIdxM1 + 1u);
        if (refIdx >= sets.size()) return false;
        const HevcParsedStRps& ref = sets[refIdx];
        const int32_t deltaRps = (1 - 2 * (int32_t)deltaRpsSign) * (int32_t)(absDeltaRpsM1 + 1u);
        const size_t nNeg = ref.neg.size();
        const size_t nPos = ref.pos.size();
        std::vector<uint8_t> used(nNeg + nPos + 1u, 0u), useDelta(nNeg + nPos + 1u, 1u);
        for (size_t j = 0; j <= nNeg + nPos; ++j) {
            used[j] = (uint8_t)br.ReadBit();
            if (!used[j]) useDelta[j] = (uint8_t)br.ReadBit();
        }
        std::vector<std::pair<int32_t, uint8_t>> negs, poss;
        for (size_t j = 0; j < nNeg; ++j) {
            if (!used[j] && !useDelta[j]) continue;
            const int32_t dPoc = ref.neg[j] + deltaRps;
            if (dPoc < 0) negs.push_back({ dPoc, used[j] });
            else if (dPoc > 0) poss.push_back({ dPoc, used[j] });
        }
        for (size_t j = 0; j < nPos; ++j) {
            const size_t k = nNeg + j;
            if (!used[k] && !useDelta[k]) continue;
            const int32_t dPoc = ref.pos[j] + deltaRps;
            if (dPoc < 0) negs.push_back({ dPoc, used[k] });
            else if (dPoc > 0) poss.push_back({ dPoc, used[k] });
        }
        const size_t k0 = nNeg + nPos;
        if (used[k0] || useDelta[k0]) {
            if (deltaRps < 0) negs.push_back({ deltaRps, used[k0] });
            else if (deltaRps > 0) poss.push_back({ deltaRps, used[k0] });
        }
        std::sort(negs.begin(), negs.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
        std::sort(poss.begin(), poss.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
        for (const auto& e : negs) { out.neg.push_back(e.first); out.negUsed.push_back(e.second); }
        for (const auto& e : poss) { out.pos.push_back(e.first); out.posUsed.push_back(e.second); }
    } else {
        const uint32_t nNeg = br.ReadUe();
        const uint32_t nPos = br.ReadUe();
        if (nNeg > 16u || nPos > 16u || br.eof) return false;
        int32_t prev = 0;
        for (uint32_t i = 0; i < nNeg; ++i) {
            prev -= (int32_t)(br.ReadUe() + 1u);
            out.neg.push_back(prev);
            out.negUsed.push_back((uint8_t)br.ReadBit());
        }
        prev = 0;
        for (uint32_t i = 0; i < nPos; ++i) {
            prev += (int32_t)(br.ReadUe() + 1u);
            out.pos.push_back(prev);
            out.posUsed.push_back((uint8_t)br.ReadBit());
        }
    }
    return !br.eof;
}

static void SkipHevcProfileTierLevel(EpiHevcRawBitReader& br, uint32_t maxSubLayersM1)
{
    (void)br.ReadBits(2);
    (void)br.ReadBit();
    (void)br.ReadBits(5);
    (void)br.ReadBits(32);
    (void)br.ReadBits(4);
    (void)br.ReadBits(12);
    (void)br.ReadBits(32);
    (void)br.ReadBits(8);
    uint8_t subProf[8] = {}, subLvl[8] = {};
    for (uint32_t i = 0; i < maxSubLayersM1 && i < 8u; ++i) {
        subProf[i] = (uint8_t)br.ReadBit();
        subLvl[i] = (uint8_t)br.ReadBit();
    }
    if (maxSubLayersM1 > 0u) {
        for (uint32_t i = maxSubLayersM1; i < 8u; ++i) (void)br.ReadBits(2);
    }
    for (uint32_t i = 0; i < maxSubLayersM1 && i < 8u; ++i) {
        if (subProf[i]) {
            (void)br.ReadBits(2); (void)br.ReadBit(); (void)br.ReadBits(5);
            (void)br.ReadBits(32); (void)br.ReadBits(4); (void)br.ReadBits(12); (void)br.ReadBits(32);
        }
        if (subLvl[i]) (void)br.ReadBits(8);
    }
}

static bool ParseHevcScalingListData(EpiHevcRawBitReader& br, EpiDxvaQmatrixHEVC& qm)
{
    for (int sizeId = 0; sizeId < 4; ++sizeId) {
        const int step = (sizeId == 3) ? 3 : 1;
        const int coefNum = (sizeId == 0) ? 16 : 64;
        for (int matrixId = 0; matrixId < 6; matrixId += step) {
            const uint32_t predMode = br.ReadBit();
            uint8_t* dst = (sizeId == 0) ? qm.ucScalingLists0[matrixId]
                         : (sizeId == 1) ? qm.ucScalingLists1[matrixId]
                         : (sizeId == 2) ? qm.ucScalingLists2[matrixId]
                                         : qm.ucScalingLists3[matrixId / 3];
            if (!predMode) {
                const uint32_t refDelta = br.ReadUe();
                const int refId = matrixId - (int)refDelta * step;
                if (refId >= 0 && refId < matrixId) {
                    const uint8_t* src = (sizeId == 0) ? qm.ucScalingLists0[refId]
                                       : (sizeId == 1) ? qm.ucScalingLists1[refId]
                                       : (sizeId == 2) ? qm.ucScalingLists2[refId]
                                                       : qm.ucScalingLists3[refId / 3];
                    memcpy(dst, src, (size_t)coefNum);
                    if (sizeId == 2) qm.ucScalingListDCCoefSizeID2[matrixId] = qm.ucScalingListDCCoefSizeID2[refId];
                    if (sizeId == 3) qm.ucScalingListDCCoefSizeID3[matrixId / 3] = qm.ucScalingListDCCoefSizeID3[refId / 3];
                } else {
                    memset(dst, 16, (size_t)coefNum);
                    if (sizeId == 2) qm.ucScalingListDCCoefSizeID2[matrixId] = 16u;
                    if (sizeId == 3) qm.ucScalingListDCCoefSizeID3[matrixId / 3] = 16u;
                }
            } else {
                int nextCoef = 8;
                if (sizeId >= 2) {
                    const int dc = br.ReadSe() + 8;
                    if (sizeId == 2) qm.ucScalingListDCCoefSizeID2[matrixId] = (uint8_t)dc;
                    else qm.ucScalingListDCCoefSizeID3[matrixId / 3] = (uint8_t)dc;
                    nextCoef = dc;
                }
                for (int i = 0; i < coefNum; ++i) {
                    nextCoef = (nextCoef + br.ReadSe() + 256) & 0xFF;
                    dst[i] = (uint8_t)nextCoef;
                }
            }
        }
    }
    return !br.eof;
}

static bool ParseHevcSps(const uint8_t* nalu, size_t len, EpiDxvaPicParamsHEVC& pp,
                         EpiDxvaQmatrixHEVC& qm, bool& hasQm,
                         std::vector<HevcParsedStRps>& stRpsSets, UINT& outW, UINT& outH)
{
    if (len < 6u) return false;
    EpiHevcRawBitReader br(nalu + 2u, len - 2u);
    (void)br.ReadBits(4); // vps_id
    const uint32_t maxSubM1 = br.ReadBits(3);
    (void)br.ReadBit();   // temporal_id_nesting
    SkipHevcProfileTierLevel(br, maxSubM1);
    (void)br.ReadUe();    // sps_id
    pp.chroma_format_idc = (uint16_t)br.ReadUe();
    if (pp.chroma_format_idc == 3u) pp.separate_colour_plane_flag = (uint16_t)br.ReadBit();
    const uint32_t codedW = br.ReadUe();
    const uint32_t codedH = br.ReadUe();
    uint32_t cl = 0, cr = 0, ct = 0, cb = 0;
    if (br.ReadBit()) {
        cl = br.ReadUe(); cr = br.ReadUe(); ct = br.ReadUe(); cb = br.ReadUe();
    }
    pp.bit_depth_luma_minus8 = (uint16_t)br.ReadUe();
    pp.bit_depth_chroma_minus8 = (uint16_t)br.ReadUe();
    pp.log2_max_pic_order_cnt_lsb_minus4 = (uint16_t)br.ReadUe();
    const uint32_t subOrderInfo = br.ReadBit();
    const uint32_t startSub = subOrderInfo ? 0u : maxSubM1;
    uint32_t maxReorder = 0u;
    for (uint32_t i = startSub; i <= maxSubM1; ++i) {
        pp.sps_max_dec_pic_buffering_minus1 = (uint8_t)br.ReadUe();
        maxReorder = br.ReadUe();
        (void)br.ReadUe();
    }
    pp.NoPicReorderingFlag = (maxReorder == 0u) ? 1u : 0u;
    pp.log2_min_luma_coding_block_size_minus3 = (uint8_t)br.ReadUe();
    pp.log2_diff_max_min_luma_coding_block_size = (uint8_t)br.ReadUe();
    pp.log2_min_transform_block_size_minus2 = (uint8_t)br.ReadUe();
    pp.log2_diff_max_min_transform_block_size = (uint8_t)br.ReadUe();
    pp.max_transform_hierarchy_depth_inter = (uint8_t)br.ReadUe();
    pp.max_transform_hierarchy_depth_intra = (uint8_t)br.ReadUe();

    const uint32_t log2MinCb = (uint32_t)pp.log2_min_luma_coding_block_size_minus3 + 3u;
    pp.PicWidthInMinCbsY = (uint16_t)(codedW >> log2MinCb);
    pp.PicHeightInMinCbsY = (uint16_t)(codedH >> log2MinCb);
    const UINT subW = (pp.chroma_format_idc == 1u || pp.chroma_format_idc == 2u) ? 2u : 1u;
    const UINT subH = (pp.chroma_format_idc == 1u) ? 2u : 1u;
    outW = codedW - (cl + cr) * subW;
    outH = codedH - (ct + cb) * subH;

    pp.scaling_list_enabled_flag = br.ReadBit();
    hasQm = false;
    if (pp.scaling_list_enabled_flag && br.ReadBit()) {
        hasQm = ParseHevcScalingListData(br, qm);
    }
    pp.amp_enabled_flag = br.ReadBit();
    pp.sample_adaptive_offset_enabled_flag = br.ReadBit();
    pp.pcm_enabled_flag = br.ReadBit();
    if (pp.pcm_enabled_flag) {
        pp.pcm_sample_bit_depth_luma_minus1 = br.ReadBits(4);
        pp.pcm_sample_bit_depth_chroma_minus1 = br.ReadBits(4);
        pp.log2_min_pcm_luma_coding_block_size_minus3 = br.ReadUe();
        pp.log2_diff_max_min_pcm_luma_coding_block_size = br.ReadUe();
        pp.pcm_loop_filter_disabled_flag = br.ReadBit();
    }

    const uint32_t numSt = br.ReadUe();
    pp.num_short_term_ref_pic_sets = (uint8_t)numSt;
    stRpsSets.clear();
    for (uint32_t i = 0; i < numSt; ++i) {
        HevcParsedStRps set;
        if (!ParseHevcStRpsSet(br, i, numSt, stRpsSets, set)) return false;
        stRpsSets.push_back(std::move(set));
    }
    pp.long_term_ref_pics_present_flag = br.ReadBit();
    pp.num_long_term_ref_pics_sps = 0u;
    if (pp.long_term_ref_pics_present_flag) {
        pp.num_long_term_ref_pics_sps = (uint8_t)br.ReadUe();
        const int pocBits = (int)pp.log2_max_pic_order_cnt_lsb_minus4 + 4;
        for (uint32_t i = 0; i < pp.num_long_term_ref_pics_sps; ++i) {
            (void)br.ReadBits(pocBits);
            (void)br.ReadBit();
        }
    }
    pp.sps_temporal_mvp_enabled_flag = br.ReadBit();
    pp.strong_intra_smoothing_enabled_flag = br.ReadBit();
    return outW > 0u && outH > 0u && !br.eof;
}

static bool ParseHevcPps(const uint8_t* nalu, size_t len, EpiDxvaPicParamsHEVC& pp)
{
    if (len < 4u) return false;
    EpiHevcRawBitReader br(nalu + 2u, len - 2u);
    (void)br.ReadUe(); // pps_id
    (void)br.ReadUe(); // sps_id
    pp.dependent_slice_segments_enabled_flag = br.ReadBit();
    pp.output_flag_present_flag = br.ReadBit();
    pp.num_extra_slice_header_bits = br.ReadBits(3);
    pp.sign_data_hiding_enabled_flag = br.ReadBit();
    pp.cabac_init_present_flag = br.ReadBit();
    pp.num_ref_idx_l0_default_active_minus1 = (uint8_t)br.ReadUe();
    pp.num_ref_idx_l1_default_active_minus1 = (uint8_t)br.ReadUe();
    pp.init_qp_minus26 = (int8_t)br.ReadSe();
    pp.constrained_intra_pred_flag = br.ReadBit();
    pp.transform_skip_enabled_flag = br.ReadBit();
    pp.cu_qp_delta_enabled_flag = br.ReadBit();
    pp.diff_cu_qp_delta_depth = pp.cu_qp_delta_enabled_flag ? (uint8_t)br.ReadUe() : 0u;
    pp.pps_cb_qp_offset = (int8_t)br.ReadSe();
    pp.pps_cr_qp_offset = (int8_t)br.ReadSe();
    pp.pps_slice_chroma_qp_offsets_present_flag = br.ReadBit();
    pp.weighted_pred_flag = br.ReadBit();
    pp.weighted_bipred_flag = br.ReadBit();
    pp.transquant_bypass_enabled_flag = br.ReadBit();
    pp.tiles_enabled_flag = br.ReadBit();
    pp.entropy_coding_sync_enabled_flag = br.ReadBit();
    if (pp.tiles_enabled_flag) {
        pp.num_tile_columns_minus1 = (uint8_t)br.ReadUe();
        pp.num_tile_rows_minus1 = (uint8_t)br.ReadUe();
        pp.uniform_spacing_flag = br.ReadBit();
        if (!pp.uniform_spacing_flag) {
            for (uint32_t i = 0; i < pp.num_tile_columns_minus1 && i < 19u; ++i)
                pp.column_width_minus1[i] = (uint16_t)br.ReadUe();
            for (uint32_t i = 0; i < pp.num_tile_rows_minus1 && i < 21u; ++i)
                pp.row_height_minus1[i] = (uint16_t)br.ReadUe();
        }
        pp.loop_filter_across_tiles_enabled_flag = br.ReadBit();
    }
    pp.pps_loop_filter_across_slices_enabled_flag = br.ReadBit();
    pp.deblocking_filter_override_enabled_flag = 0u;
    pp.pps_deblocking_filter_disabled_flag = 0u;
    pp.pps_beta_offset_div2 = 0;
    pp.pps_tc_offset_div2 = 0;
    if (br.ReadBit()) { // deblocking_filter_control_present_flag
        pp.deblocking_filter_override_enabled_flag = br.ReadBit();
        pp.pps_deblocking_filter_disabled_flag = br.ReadBit();
        if (!pp.pps_deblocking_filter_disabled_flag) {
            pp.pps_beta_offset_div2 = (int8_t)br.ReadSe();
            pp.pps_tc_offset_div2 = (int8_t)br.ReadSe();
        }
    }
    if (br.ReadBit()) { // pps_scaling_list_data_present_flag
        EpiDxvaQmatrixHEVC tmp = {};
        (void)ParseHevcScalingListData(br, tmp);
    }
    pp.lists_modification_present_flag = br.ReadBit();
    pp.log2_parallel_merge_level_minus2 = (uint8_t)br.ReadUe();
    pp.slice_segment_header_extension_present_flag = br.ReadBit();
    return !br.eof;
}

static void TestDecodeHevcAnnexB(ID3D11Device* dev, ID3D11DeviceContext* ctx, const char* path, UINT maxFrames)
{
    Step("TestDecodeHevcAnnexB: %s", path);
    std::vector<uint8_t> file;
    if (!ReadFileBytes(path, file)) { LogFail("DecodeHEVC", "failed to read %s", path); return; }
    const auto nalus = SplitAnnexBHevc(file);

    EpiDxvaPicParamsHEVC pp = {};
    EpiDxvaQmatrixHEVC qm = {};
    bool hasQm = false;
    std::vector<HevcParsedStRps> stRpsSets;
    UINT w = 0, h = 0;
    for (const auto& n : nalus) {
        if (n.type == 33u && w == 0u) ParseHevcSps(file.data() + n.off, n.len, pp, qm, hasQm, stRpsSets, w, h);
        else if (n.type == 34u) ParseHevcPps(file.data() + n.off, n.len, pp);
    }
    if (!w || !h) { LogFail("DecodeHEVC", "no valid HEVC SPS found in %s", path); return; }

    ComPtr<ID3D11VideoDevice> vdev;
    ComPtr<ID3D11VideoContext> vctx;
    if (FAILED(dev->QueryInterface(IID_PPV_ARGS(&vdev))) || FAILED(ctx->QueryInterface(IID_PPV_ARGS(&vctx)))) {
        LogFail("DecodeHEVC", "QI VideoDevice/VideoContext failed"); return;
    }

    D3D11_VIDEO_DECODER_DESC desc = {};
    desc.Guid = { 0x5b11d51bu, 0x2f4cu, 0x4452u, { 0xbc, 0xc3, 0x09, 0xf2, 0xa1, 0x16, 0x0c, 0xc0 } };
    desc.SampleWidth = w; desc.SampleHeight = h; desc.OutputFormat = DXGI_FORMAT_NV12;
    UINT cfgCount = 0;
    if (FAILED(vdev->GetVideoDecoderConfigCount(&desc, &cfgCount)) || cfgCount == 0) {
        LogFail("DecodeHEVC", "GetVideoDecoderConfigCount=%u (check umd.cfg [umd] VideoDecode=1)", cfgCount); return;
    }
    D3D11_VIDEO_DECODER_CONFIG cfg = {};
    if (FAILED(vdev->GetVideoDecoderConfig(&desc, 0, &cfg))) { LogFail("DecodeHEVC", "GetVideoDecoderConfig failed"); return; }
    ComPtr<ID3D11VideoDecoder> dec;
    HRESULT hrDec = vdev->CreateVideoDecoder(&desc, &cfg, &dec);
    if (FAILED(hrDec) || !dec) {
        LogFail("DecodeHEVC", "CreateVideoDecoder(%ux%u raw=%u minRT=%u) hr=0x%08lX",
                desc.SampleWidth, desc.SampleHeight, cfg.ConfigBitstreamRaw, cfg.ConfigMinRenderTargetBuffCount,
                (unsigned long)hrDec);
        return;
    }

    const UINT poolSize = 8u;
    D3D11_TEXTURE2D_DESC td = {};
    td.Width = w; td.Height = h; td.MipLevels = 1; td.ArraySize = poolSize;
    td.Format = DXGI_FORMAT_NV12; td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT; td.BindFlags = D3D11_BIND_DECODER | D3D11_BIND_SHADER_RESOURCE;
    ComPtr<ID3D11Texture2D> pool;
    if (FAILED(dev->CreateTexture2D(&td, nullptr, &pool)) || !pool) { LogFail("DecodeHEVC", "create NV12 pool failed"); return; }

    D3D11_TEXTURE2D_DESC sd = td;
    sd.ArraySize = 1; sd.Usage = D3D11_USAGE_STAGING; sd.BindFlags = 0; sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ComPtr<ID3D11Texture2D> st;
    if (FAILED(dev->CreateTexture2D(&sd, nullptr, &st)) || !st) { LogFail("DecodeHEVC", "create staging failed"); return; }

    ComPtr<ID3D11VideoDecoderOutputView> ovs[poolSize];
    for (UINT i = 0; i < poolSize; ++i) {
        D3D11_VIDEO_DECODER_OUTPUT_VIEW_DESC ovd = {};
        ovd.DecodeProfile = desc.Guid;
        ovd.ViewDimension = D3D11_VDOV_DIMENSION_TEXTURE2D;
        ovd.Texture2D.ArraySlice = i;
        if (FAILED(vdev->CreateVideoDecoderOutputView(pool.Get(), &ovd, &ovs[i]))) {
            LogFail("DecodeHEVC", "CreateVideoDecoderOutputView[%u] failed", i); return;
        }
    }

    int32_t prevPocLsb = 0, prevPocMsb = 0;
    UINT frames = 0;
    UINT spsRpsCount = 0;

    for (const auto& n : nalus) {
        if (maxFrames > 0 && frames >= maxFrames) break;
        if (n.type == 33u) { ParseHevcSps(file.data() + n.off, n.len, pp, qm, hasQm, stRpsSets, w, h); continue; }
        if (n.type == 34u) { ParseHevcPps(file.data() + n.off, n.len, pp); continue; }
        if (n.type > 31u || n.len < 4u) continue;

        EpiHevcRawBitReader br(file.data() + n.off + 2u, n.len - 2u);
        const uint32_t firstSlice = br.ReadBit();
        if (!firstSlice) continue; // submit single-slice frames only in this harness
        const bool isIrap = (n.type >= 16u && n.type <= 23u);
        const bool isIdr = (n.type == 19u || n.type == 20u);
        if (isIrap) (void)br.ReadBit(); // no_output_of_prior_pics_flag
        (void)br.ReadUe();              // pps_id
        for (uint32_t i = 0; i < pp.num_extra_slice_header_bits; ++i) (void)br.ReadBit();
        const uint32_t sliceType = br.ReadUe();
        if (pp.output_flag_present_flag) (void)br.ReadBit();
        if (pp.separate_colour_plane_flag) (void)br.ReadBits(2);

        int32_t poc = 0;
        uint32_t spsRpsFlag = 0u;
        HevcParsedStRps curRps;
        if (!isIdr) {
            const int pocBits = (int)pp.log2_max_pic_order_cnt_lsb_minus4 + 4;
            const int32_t maxPocLsb = 1 << pocBits;
            const int32_t pocLsb = (int32_t)br.ReadBits(pocBits);
            int32_t pocMsb = prevPocMsb;
            if ((pocLsb < prevPocLsb) && ((prevPocLsb - pocLsb) >= (maxPocLsb / 2))) pocMsb = prevPocMsb + maxPocLsb;
            else if ((pocLsb > prevPocLsb) && ((pocLsb - prevPocLsb) > (maxPocLsb / 2))) pocMsb = prevPocMsb - maxPocLsb;
            poc = pocMsb + pocLsb;
            if (n.type != 0u && n.type != 2u && n.type != 4u && n.type != 6u) { // reference picture heuristic
                prevPocLsb = pocLsb;
                prevPocMsb = pocMsb;
            }
            spsRpsFlag = br.ReadBit();
            if (spsRpsFlag) {
                ++spsRpsCount;
                const int idxBits = EpiHevcCeilLog2(pp.num_short_term_ref_pic_sets);
                const uint32_t idx = (idxBits > 0) ? br.ReadBits(idxBits) : 0u;
                if (idx < stRpsSets.size()) curRps = stRpsSets[idx];
            } else {
                ParseHevcStRpsSet(br, pp.num_short_term_ref_pic_sets, pp.num_short_term_ref_pic_sets, stRpsSets, curRps);
            }
        } else {
            prevPocLsb = 0;
            prevPocMsb = 0;
        }

        // Populate DXVA_PicParams_HEVC DPB lists from active parsed RPS + retained POCs.
        pp.IrapPicFlag = isIrap ? 1u : 0u;
        pp.IdrPicFlag = isIdr ? 1u : 0u;
        pp.IntraPicFlag = (isIrap || sliceType == 2u) ? 1u : 0u;
        pp.CurrPicOrderCntVal = poc;
        const UINT slice = frames % poolSize;
        pp.CurrPic.Index7Bits = (uint8_t)slice;
        pp.CurrPic.AssociatedFlag = 0u;
        memset(pp.RefPicList, 0xFF, sizeof(pp.RefPicList));
        memset(pp.PicOrderCntValList, 0, sizeof(pp.PicOrderCntValList));
        memset(pp.RefPicSetStCurrBefore, 0xFF, sizeof(pp.RefPicSetStCurrBefore));
        memset(pp.RefPicSetStCurrAfter, 0xFF, sizeof(pp.RefPicSetStCurrAfter));
        memset(pp.RefPicSetLtCurr, 0xFF, sizeof(pp.RefPicSetLtCurr));

        uint8_t rplCount = 0u, beforeCount = 0u, afterCount = 0u;
        auto addDpbRef = [&](int32_t refPoc, bool isBefore, bool used) {
            if (rplCount >= 15u) return;
            const uint8_t slot = rplCount++;
            pp.RefPicList[slot].Index7Bits = slot;
            pp.RefPicList[slot].AssociatedFlag = 0u;
            pp.PicOrderCntValList[slot] = refPoc;
            if (used && isBefore && beforeCount < 8u) pp.RefPicSetStCurrBefore[beforeCount++] = slot;
            if (used && !isBefore && afterCount < 8u) pp.RefPicSetStCurrAfter[afterCount++] = slot;
        };
        for (size_t i = 0; i < curRps.neg.size(); ++i) addDpbRef(poc + curRps.neg[i], true, curRps.negUsed[i] != 0u);
        for (size_t i = 0; i < curRps.pos.size(); ++i) addDpbRef(poc + curRps.pos[i], false, curRps.posUsed[i] != 0u);

        if (FAILED(vctx->DecoderBeginFrame(dec.Get(), ovs[slice].Get(), 0, nullptr))) {
            LogFail("DecodeHEVC", "DecoderBeginFrame[%u] failed", frames); return;
        }
        UINT ppSz = 0, qmSz = 0, scSz = 0, bsSz = 0;
        void *ppPtr = nullptr, *qmPtr = nullptr, *scPtr = nullptr, *bsPtr = nullptr;
        if (FAILED(vctx->GetDecoderBuffer(dec.Get(), D3D11_VIDEO_DECODER_BUFFER_PICTURE_PARAMETERS, &ppSz, &ppPtr)) ||
            FAILED(vctx->GetDecoderBuffer(dec.Get(), D3D11_VIDEO_DECODER_BUFFER_SLICE_CONTROL, &scSz, &scPtr)) ||
            FAILED(vctx->GetDecoderBuffer(dec.Get(), D3D11_VIDEO_DECODER_BUFFER_BITSTREAM, &bsSz, &bsPtr))) {
            LogFail("DecodeHEVC", "GetDecoderBuffer[%u] failed", frames); return;
        }
        memcpy(ppPtr, &pp, sizeof(pp));
        std::vector<uint8_t> oneSlice = { 0, 0, 0, 1 };
        oneSlice.insert(oneSlice.end(), file.data() + n.off, file.data() + n.off + n.len);
        const UINT copySz = (oneSlice.size() <= bsSz) ? (UINT)oneSlice.size() : bsSz;
        memcpy(bsPtr, oneSlice.data(), copySz);
        EpiDxvaSliceShort sl = { 0u, copySz, 0u };
        memcpy(scPtr, &sl, sizeof(sl));
        vctx->ReleaseDecoderBuffer(dec.Get(), D3D11_VIDEO_DECODER_BUFFER_PICTURE_PARAMETERS);
        vctx->ReleaseDecoderBuffer(dec.Get(), D3D11_VIDEO_DECODER_BUFFER_SLICE_CONTROL);
        vctx->ReleaseDecoderBuffer(dec.Get(), D3D11_VIDEO_DECODER_BUFFER_BITSTREAM);

        UINT bufCount = 3u;
        D3D11_VIDEO_DECODER_BUFFER_DESC bds[4] = {};
        bds[0].BufferType = D3D11_VIDEO_DECODER_BUFFER_PICTURE_PARAMETERS; bds[0].DataSize = sizeof(pp);
        bds[1].BufferType = D3D11_VIDEO_DECODER_BUFFER_SLICE_CONTROL; bds[1].DataSize = sizeof(sl);
        bds[2].BufferType = D3D11_VIDEO_DECODER_BUFFER_BITSTREAM; bds[2].DataSize = copySz;
        if (hasQm && SUCCEEDED(vctx->GetDecoderBuffer(dec.Get(), D3D11_VIDEO_DECODER_BUFFER_INVERSE_QUANTIZATION_MATRIX, &qmSz, &qmPtr)) &&
            qmSz >= sizeof(qm)) {
            memcpy(qmPtr, &qm, sizeof(qm));
            vctx->ReleaseDecoderBuffer(dec.Get(), D3D11_VIDEO_DECODER_BUFFER_INVERSE_QUANTIZATION_MATRIX);
            bds[3].BufferType = D3D11_VIDEO_DECODER_BUFFER_INVERSE_QUANTIZATION_MATRIX;
            bds[3].DataSize = sizeof(qm);
            bufCount = 4u;
        }
        if (FAILED(vctx->SubmitDecoderBuffers(dec.Get(), bufCount, bds))) {
            LogFail("DecodeHEVC", "SubmitDecoderBuffers[%u] failed", frames); return;
        }
        if (FAILED(vctx->DecoderEndFrame(dec.Get()))) {
            LogFail("DecodeHEVC", "DecoderEndFrame[%u] failed", frames); return;
        }

        ctx->CopySubresourceRegion(st.Get(), 0, 0, 0, 0, pool.Get(), slice, nullptr);
        D3D11_MAPPED_SUBRESOURCE m = {};
        if (SUCCEEDED(ctx->Map(st.Get(), 0, D3D11_MAP_READ, 0, &m)) && m.pData) {
            const uint8_t* y = static_cast<const uint8_t*>(m.pData);
            const uint8_t* uv = y + (size_t)m.RowPitch * h;
            const uint64_t h64 = Fnv1aNv12(y, m.RowPitch, uv, m.RowPitch, w, h);
            printf("  HEVC frame[%u] type=%u poc=%d spsRps=%u slice=%u %ux%u bytes=%u fnv1a=0x%016llX Y0=%u\n",
                   frames, (UINT)n.type, poc, spsRpsFlag, slice, w, h, copySz, (unsigned long long)h64, y[0]);
            ctx->Unmap(st.Get(), 0);
        }
        if (frames == 0) {
            VerifyVpBlitFrame(dev, ctx, vdev.Get(), vctx.Get(), pool.Get(), slice, w, h, "DecodeHEVC_VpBlt");
        }
        ++frames;
    }
    if (frames > 0) LogPass("DecodeHEVC", "decoded %u frames (%ux%u, spsRpsInlined=%u)", frames, w, h, spsRpsCount);
    else LogFail("DecodeHEVC", "no frames decoded");
}

int main(int argc, char** argv)
{
    setvbuf(stdout, nullptr, _IONBF, 0);
    const char* vp9Path = nullptr;
    const char* h264Path = nullptr;
    const char* hevcPath = nullptr;
    UINT maxFrames = 8u;

    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--warp") == 0) g_UseWarp = true;
        else if (strcmp(argv[i], "--vp9") == 0 && i + 1 < argc) vp9Path = argv[++i];
        else if (strcmp(argv[i], "--h264") == 0 && i + 1 < argc) h264Path = argv[++i];
        else if (strcmp(argv[i], "--hevc") == 0 && i + 1 < argc) hevcPath = argv[++i];
        else if (strcmp(argv[i], "--max-frames") == 0 && i + 1 < argc) maxFrames = (UINT)strtoul(argv[++i], nullptr, 0);
    }
    printf("epivideotest (%s)\n", g_UseWarp ? "WARP" : "HARDWARE");

    Step("CreateDevice #1");
    ComPtr<ID3D11Device> dev;
    ComPtr<ID3D11DeviceContext> ctx;
    HRESULT hr = CreateDevice(dev, ctx);
    if (FAILED(hr) || !dev || !ctx) {
        printf("FATAL: D3D11CreateDevice failed hr=0x%08lX\n", (unsigned long)hr);
        return 2;
    }

    TestFormatCaps(dev.Get());
    TestNv12CopyRoundtrip(dev.Get(), ctx.Get());
    TestNv12PlaneSrvs(dev.Get(), ctx.Get());
    TestVideoDeviceAndProcessor(dev.Get(), ctx.Get());
    TestSharedNv12(dev.Get(), ctx.Get());

    if (vp9Path)  TestDecodeVp9Ivf(dev.Get(), ctx.Get(), vp9Path, maxFrames);
    if (h264Path) TestDecodeH264AnnexB(dev.Get(), ctx.Get(), h264Path, maxFrames);
    if (hevcPath) TestDecodeHevcAnnexB(dev.Get(), ctx.Get(), hevcPath, maxFrames);

    Step("Teardown");
    printf("RESULT: %d passed, %d failed\n", g_Pass, g_Fail);
    return g_Fail ? 1 : 0;
}
