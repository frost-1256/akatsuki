// SPDX-License-Identifier: MIT
// epid3d11demo: Standard Direct3D 11 3D spinning RGB cube (real HLSL DXBC + VB + CB + Depth + SwapChain).
// Drop DXVK ARM64 (d3d11.dll + dxgi.dll) next to this EXE to run standard D3D11 on Mesa Turnip + Adreno 642L!

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d11.h>
#include <dxgi.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cube_vs.h"
#include "cube_ps.h"

struct Vertex { float x, y, z, r, g, b; };

struct Mat4 { float m[4][4]; };

static Mat4 mul4(const Mat4 &a, const Mat4 &b) {
    Mat4 r = {};
    for (int i = 0; i < 4; ++i)
        for (int j = 0; j < 4; ++j)
            for (int k = 0; k < 4; ++k)
                r.m[i][j] += a.m[i][k] * b.m[k][j];
    return r;
}

static Mat4 rot_y(float a) {
    float c = cosf(a), s = sinf(a);
    Mat4 r = {};
    r.m[0][0] = c;  r.m[0][2] = -s;
    r.m[1][1] = 1;
    r.m[2][0] = s;  r.m[2][2] = c;
    r.m[3][3] = 1;
    return r;
}

static Mat4 rot_x(float a) {
    float c = cosf(a), s = sinf(a);
    Mat4 r = {};
    r.m[0][0] = 1;
    r.m[1][1] = c;  r.m[1][2] = s;
    r.m[2][1] = -s; r.m[2][2] = c;
    r.m[3][3] = 1;
    return r;
}

static Mat4 translate(float x, float y, float z) {
    Mat4 r = {};
    r.m[0][0] = 1; r.m[1][1] = 1; r.m[2][2] = 1; r.m[3][3] = 1;
    r.m[3][0] = x; r.m[3][1] = y; r.m[3][2] = z;
    return r;
}

static Mat4 persp_lh(float fovY, float aspect, float zn, float zf) {
    float ys = 1.0f / tanf(fovY * 0.5f);
    float xs = ys / aspect;
    Mat4 r = {};
    r.m[0][0] = xs;
    r.m[1][1] = ys;
    r.m[2][2] = zf / (zf - zn);
    r.m[2][3] = 1.0f;
    r.m[3][2] = (-zn * zf) / (zf - zn);
    return r;
}

static LRESULT CALLBACK wndproc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == WM_DESTROY) { PostQuitMessage(0); return 0; }
    return DefWindowProcA(h, m, w, l);
}

static int fail_hr(const char *what, HRESULT hr) {
    printf("FAIL: %s -> HRESULT=0x%08X\n", what, (unsigned)hr);
    fflush(stdout);
    return 1;
}

int main(int argc, char **argv) {
    setvbuf(stdout, NULL, _IONBF, 0);
    setvbuf(stderr, NULL, _IONBF, 0);
    int frames = 600;
    int winSize = 640;
    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--frames") == 0 && i + 1 < argc) frames = atoi(argv[++i]);
        else if (strcmp(argv[i], "--size") == 0 && i + 1 < argc) winSize = atoi(argv[++i]);
    }

    HINSTANCE hInst = GetModuleHandleA(NULL);
    WNDCLASSA wc = {};
    wc.lpfnWndProc = wndproc;
    wc.hInstance = hInst;
    wc.lpszClassName = "EpiD3D11CubeClass";
    RegisterClassA(&wc);

    RECT rc = { 0, 0, winSize, winSize };
    AdjustWindowRect(&rc, WS_OVERLAPPEDWINDOW, FALSE);
    int sw = GetSystemMetrics(SM_CXSCREEN);
    int sh = GetSystemMetrics(SM_CYSCREEN);
    int wx = sw > winSize ? (sw - winSize) / 2 : 30;
    int wy = sh > winSize ? (sh - winSize) / 2 : 30;
    HWND hwnd = CreateWindowExA(WS_EX_TOPMOST, wc.lpszClassName,
                                "Akatsuki D3D11 -> DXVK -> Mesa Turnip (Adreno 642L)",
                                WS_OVERLAPPEDWINDOW | WS_VISIBLE,
                                wx, wy, rc.right - rc.left, rc.bottom - rc.top,
                                NULL, NULL, hInst, NULL);
    if (!hwnd) { printf("FAIL: CreateWindowExA err=%lu\n", GetLastError()); return 1; }
    ShowWindow(hwnd, SW_SHOW);
    SetForegroundWindow(hwnd);
    UpdateWindow(hwnd);

    RECT cr = {};
    GetClientRect(hwnd, &cr);
    UINT W = (UINT)(cr.right - cr.left);
    UINT H = (UINT)(cr.bottom - cr.top);
    if (W == 0) W = (UINT)winSize;
    if (H == 0) H = (UINT)winSize;

    DXGI_SWAP_CHAIN_DESC scd = {};
    scd.BufferCount = 2;
    scd.BufferDesc.Width = W;
    scd.BufferDesc.Height = H;
    scd.BufferDesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    scd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    scd.OutputWindow = hwnd;
    scd.SampleDesc.Count = 1;
    scd.Windowed = TRUE;
    scd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;

    ID3D11Device *dev = NULL;
    ID3D11DeviceContext *ctx = NULL;
    IDXGISwapChain *sc = NULL;
    D3D_FEATURE_LEVEL fl = D3D_FEATURE_LEVEL_11_0;
    D3D_FEATURE_LEVEL req[] = { D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0 };

    printf("epid3d11demo: calling D3D11CreateDeviceAndSwapChain (%ux%u, frames=%d)...\n", W, H, frames);
    HRESULT hr = D3D11CreateDeviceAndSwapChain(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, 0,
                                               req, 2, D3D11_SDK_VERSION,
                                               &scd, &sc, &dev, &fl, &ctx);
    if (FAILED(hr)) return fail_hr("D3D11CreateDeviceAndSwapChain", hr);

    IDXGIDevice *dxgiDev = NULL;
    if (SUCCEEDED(dev->QueryInterface(__uuidof(IDXGIDevice), (void **)&dxgiDev))) {
        IDXGIAdapter *adp = NULL;
        if (SUCCEEDED(dxgiDev->GetAdapter(&adp))) {
            DXGI_ADAPTER_DESC desc = {};
            adp->GetDesc(&desc);
            printf("D3D11 Adapter: '%ls' FL=0x%X vid=0x%04X did=0x%04X vram=%llu MiB\n",
                   desc.Description, (unsigned)fl, desc.VendorId, desc.DeviceId,
                   (unsigned long long)(desc.DedicatedVideoMemory / (1024 * 1024)));
            adp->Release();
        }
        dxgiDev->Release();
    }

    ID3D11Texture2D *bb = NULL;
    hr = sc->GetBuffer(0, __uuidof(ID3D11Texture2D), (void **)&bb);
    if (FAILED(hr)) return fail_hr("GetBuffer", hr);
    ID3D11RenderTargetView *rtv = NULL;
    hr = dev->CreateRenderTargetView(bb, NULL, &rtv);
    bb->Release();
    if (FAILED(hr)) return fail_hr("CreateRenderTargetView", hr);

    D3D11_TEXTURE2D_DESC dsd = {};
    dsd.Width = W; dsd.Height = H; dsd.MipLevels = 1; dsd.ArraySize = 1;
    dsd.Format = DXGI_FORMAT_D24_UNORM_S8_UINT;
    dsd.SampleDesc.Count = 1;
    dsd.Usage = D3D11_USAGE_DEFAULT;
    dsd.BindFlags = D3D11_BIND_DEPTH_STENCIL;
    ID3D11Texture2D *dsTex = NULL;
    ID3D11DepthStencilView *dsv = NULL;
    hr = dev->CreateTexture2D(&dsd, NULL, &dsTex);
    if (FAILED(hr)) return fail_hr("CreateTexture2D(DS)", hr);
    hr = dev->CreateDepthStencilView(dsTex, NULL, &dsv);
    dsTex->Release();
    if (FAILED(hr)) return fail_hr("CreateDepthStencilView", hr);

    ID3D11VertexShader *vs = NULL;
    ID3D11PixelShader *ps = NULL;
    hr = dev->CreateVertexShader(g_CubeVs, sizeof(g_CubeVs), NULL, &vs);
    if (FAILED(hr)) return fail_hr("CreateVertexShader", hr);
    hr = dev->CreatePixelShader(g_CubePs, sizeof(g_CubePs), NULL, &ps);
    if (FAILED(hr)) return fail_hr("CreatePixelShader", hr);

    D3D11_INPUT_ELEMENT_DESC ied[] = {
        { "POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0,  D3D11_INPUT_PER_VERTEX_DATA, 0 },
        { "COLOR",    0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 12, D3D11_INPUT_PER_VERTEX_DATA, 0 },
    };
    ID3D11InputLayout *il = NULL;
    hr = dev->CreateInputLayout(ied, 2, g_CubeVs, sizeof(g_CubeVs), &il);
    if (FAILED(hr)) return fail_hr("CreateInputLayout", hr);

    // 3D Cube (36 vertices, 6 vividly colored faces)
    static const Vertex kCube[36] = {
        // Front (Red/Orange)
        {-1,-1,-1, 1.0f,0.2f,0.2f}, {-1, 1,-1, 1.0f,0.5f,0.1f}, { 1, 1,-1, 1.0f,0.8f,0.2f},
        {-1,-1,-1, 1.0f,0.2f,0.2f}, { 1, 1,-1, 1.0f,0.8f,0.2f}, { 1,-1,-1, 1.0f,0.3f,0.1f},
        // Back (Cyan/Blue)
        { 1,-1, 1, 0.1f,0.7f,1.0f}, { 1, 1, 1, 0.2f,0.9f,1.0f}, {-1, 1, 1, 0.1f,0.4f,1.0f},
        { 1,-1, 1, 0.1f,0.7f,1.0f}, {-1, 1, 1, 0.1f,0.4f,1.0f}, {-1,-1, 1, 0.2f,0.2f,0.9f},
        // Top (Green/Lime)
        {-1, 1,-1, 0.2f,1.0f,0.3f}, {-1, 1, 1, 0.5f,1.0f,0.2f}, { 1, 1, 1, 0.8f,1.0f,0.3f},
        {-1, 1,-1, 0.2f,1.0f,0.3f}, { 1, 1, 1, 0.8f,1.0f,0.3f}, { 1, 1,-1, 0.1f,0.8f,0.4f},
        // Bottom (Magenta/Purple)
        {-1,-1, 1, 0.9f,0.2f,0.9f}, {-1,-1,-1, 0.7f,0.1f,0.9f}, { 1,-1,-1, 1.0f,0.3f,0.7f},
        {-1,-1, 1, 0.9f,0.2f,0.9f}, { 1,-1,-1, 1.0f,0.3f,0.7f}, { 1,-1, 1, 0.6f,0.1f,0.8f},
        // Left (Yellow)
        {-1,-1, 1, 1.0f,0.9f,0.1f}, {-1, 1, 1, 1.0f,1.0f,0.4f}, {-1, 1,-1, 0.9f,0.8f,0.1f},
        {-1,-1, 1, 1.0f,0.9f,0.1f}, {-1, 1,-1, 0.9f,0.8f,0.1f}, {-1,-1,-1, 0.8f,0.6f,0.1f},
        // Right (Teal/Emerald)
        { 1,-1,-1, 0.1f,0.9f,0.7f}, { 1, 1,-1, 0.2f,1.0f,0.8f}, { 1, 1, 1, 0.1f,0.7f,0.9f},
        { 1,-1,-1, 0.1f,0.9f,0.7f}, { 1, 1, 1, 0.1f,0.7f,0.9f}, { 1,-1, 1, 0.1f,0.6f,0.6f},
    };
    D3D11_BUFFER_DESC vbd = {};
    vbd.ByteWidth = sizeof(kCube);
    vbd.Usage = D3D11_USAGE_IMMUTABLE;
    vbd.BindFlags = D3D11_BIND_VERTEX_BUFFER;
    D3D11_SUBRESOURCE_DATA vbs = { kCube, 0, 0 };
    ID3D11Buffer *vb = NULL;
    hr = dev->CreateBuffer(&vbd, &vbs, &vb);
    if (FAILED(hr)) return fail_hr("CreateBuffer(VB)", hr);

    D3D11_BUFFER_DESC cbd = {};
    cbd.ByteWidth = sizeof(Mat4);
    cbd.Usage = D3D11_USAGE_DYNAMIC;
    cbd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    cbd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    ID3D11Buffer *cb = NULL;
    hr = dev->CreateBuffer(&cbd, NULL, &cb);
    if (FAILED(hr)) return fail_hr("CreateBuffer(CB)", hr);

    D3D11_VIEWPORT vp = { 0.0f, 0.0f, (float)W, (float)H, 0.0f, 1.0f };
    Mat4 proj = persp_lh(0.9f, (float)W / (float)H, 0.1f, 100.0f);
    Mat4 view = translate(0.0f, 0.0f, 4.2f);

    LARGE_INTEGER t0 = {}, t1 = {}, freq = {};
    QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&t0);

    for (int f = 0; f < frames; ++f) {
        MSG msg = {};
        while (PeekMessageA(&msg, NULL, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageA(&msg);
        }
        Mat4 model = mul4(rot_y((float)f * 0.025f), rot_x((float)f * 0.017f));
        Mat4 mvp = mul4(mul4(model, view), proj);
        // Transpose for HLSL column-major mul(v, m) -> actually row-vector mul(float4, mvp) uses row-major!
        // HLSL cbuffer matrices are column-major by default, so transpose when uploading:
        Mat4 mvpT = {};
        for (int r = 0; r < 4; ++r)
            for (int c = 0; c < 4; ++c)
                mvpT.m[r][c] = mvp.m[c][r];

        D3D11_MAPPED_SUBRESOURCE mapped = {};
        hr = ctx->Map(cb, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped);
        if (FAILED(hr)) return fail_hr("Map(CB)", hr);
        memcpy(mapped.pData, &mvpT, sizeof(mvpT));
        ctx->Unmap(cb, 0);

        const float clear[4] = { 0.06f, 0.08f, 0.14f, 1.0f };
        ctx->OMSetRenderTargets(1, &rtv, dsv);
        ctx->RSSetViewports(1, &vp);
        ctx->ClearRenderTargetView(rtv, clear);
        ctx->ClearDepthStencilView(dsv, D3D11_CLEAR_DEPTH, 1.0f, 0);

        UINT stride = sizeof(Vertex), offset = 0;
        ctx->IASetInputLayout(il);
        ctx->IASetVertexBuffers(0, 1, &vb, &stride, &offset);
        ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ctx->VSSetShader(vs, NULL, 0);
        ctx->VSSetConstantBuffers(0, 1, &cb);
        ctx->PSSetShader(ps, NULL, 0);
        ctx->Draw(36, 0);

        hr = sc->Present(0, 0);
        if (FAILED(hr)) return fail_hr("Present", hr);
    }

    QueryPerformanceCounter(&t1);
    double sec = freq.QuadPart ? (double)(t1.QuadPart - t0.QuadPart) / (double)freq.QuadPart : 1.0;
    printf("PASS: D3D11 -> DXVK -> Turnip 3D Cube rendered %d/%d frames in %.2f s (%.1f FPS)\n",
           frames, frames, sec, sec > 0.0 ? (double)frames / sec : 0.0);

    cb->Release(); vb->Release(); il->Release(); ps->Release(); vs->Release();
    dsv->Release(); rtv->Release(); sc->Release(); ctx->Release(); dev->Release();
    DestroyWindow(hwnd);
    return 0;
}
