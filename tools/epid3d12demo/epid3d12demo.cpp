// SPDX-License-Identifier: MIT
// epid3d12demo: Standalone ARM64 Direct3D 12 verification tool (DXIL vs_6_0 / ps_6_0 / cs_6_0).
// Drop vkd3d-proton (d3d12.dll + d3d12core.dll [+ DXVK dxgi.dll for --window]) next to this EXE
// to validate D3D12 -> Vulkan 1.3 -> Mesa Turnip on Adreno 642L.

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d12.h>
#include <dxgi1_4.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "tri_vs.h"
#include "tri_ps.h"
#include "tri_anim_vs.h"
#include "comp_cs.h"

static int fail_hr(const char *what, HRESULT hr) {
    printf("FAIL: %s -> HRESULT=0x%08X\n", what, (unsigned)hr);
    fflush(stdout);
    return 1;
}

template <typename T>
static void safe_release(T *&p) {
    if (p) {
        p->Release();
        p = nullptr;
    }
}

static const char *shader_model_name(D3D_SHADER_MODEL sm) {
    switch (sm) {
        case D3D_SHADER_MODEL_5_1: return "5.1";
        case D3D_SHADER_MODEL_6_0: return "6.0";
        case D3D_SHADER_MODEL_6_1: return "6.1";
        case D3D_SHADER_MODEL_6_2: return "6.2";
        case D3D_SHADER_MODEL_6_3: return "6.3";
        case D3D_SHADER_MODEL_6_4: return "6.4";
        case D3D_SHADER_MODEL_6_5: return "6.5";
        case D3D_SHADER_MODEL_6_6: return "6.6";
        case D3D_SHADER_MODEL_6_7: return "6.7";
        default: return "unknown";
    }
}

static const char *fl_name(D3D_FEATURE_LEVEL fl) {
    switch (fl) {
        case D3D_FEATURE_LEVEL_12_2: return "12_2";
        case D3D_FEATURE_LEVEL_12_1: return "12_1";
        case D3D_FEATURE_LEVEL_12_0: return "12_0";
        case D3D_FEATURE_LEVEL_11_1: return "11_1";
        case D3D_FEATURE_LEVEL_11_0: return "11_0";
        default: return "other";
    }
}

static HRESULT wait_for_gpu(ID3D12CommandQueue *queue, ID3D12Fence *fence,
                            HANDLE fenceEvent, UINT64 &fenceValue) {
    const UINT64 target = ++fenceValue;
    HRESULT hr = queue->Signal(fence, target);
    if (FAILED(hr)) return hr;
    if (fence->GetCompletedValue() < target) {
        hr = fence->SetEventOnCompletion(target, fenceEvent);
        if (FAILED(hr)) return hr;
        DWORD w = WaitForSingleObject(fenceEvent, 15000);
        if (w != WAIT_OBJECT_0) return HRESULT_FROM_WIN32(WAIT_TIMEOUT);
    }
    return S_OK;
}

static D3D12_RESOURCE_BARRIER make_transition(ID3D12Resource *res,
                                              D3D12_RESOURCE_STATES before,
                                              D3D12_RESOURCE_STATES after) {
    D3D12_RESOURCE_BARRIER b = {};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Flags = D3D12_RESOURCE_BARRIER_FLAG_NONE;
    b.Transition.pResource = res;
    b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    b.Transition.StateBefore = before;
    b.Transition.StateAfter = after;
    return b;
}

static D3D12_HEAP_PROPERTIES make_heap_props(D3D12_HEAP_TYPE type) {
    D3D12_HEAP_PROPERTIES p = {};
    p.Type = type;
    p.CPUPageProperty = D3D12_CPU_PAGE_PROPERTY_UNKNOWN;
    p.MemoryPoolPreference = D3D12_MEMORY_POOL_UNKNOWN;
    p.CreationNodeMask = 1;
    p.VisibleNodeMask = 1;
    return p;
}

static D3D12_RESOURCE_DESC make_buffer_desc(UINT64 bytes,
                                            D3D12_RESOURCE_FLAGS flags = D3D12_RESOURCE_FLAG_NONE) {
    D3D12_RESOURCE_DESC d = {};
    d.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    d.Alignment = 0;
    d.Width = bytes;
    d.Height = 1;
    d.DepthOrArraySize = 1;
    d.MipLevels = 1;
    d.Format = DXGI_FORMAT_UNKNOWN;
    d.SampleDesc.Count = 1;
    d.SampleDesc.Quality = 0;
    d.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    d.Flags = flags;
    return d;
}

// ============================================================================
// Test 2: Offscreen 256x256 R8G8B8A8_UNORM clear + RGB triangle (vs_6_0/ps_6_0)
// ============================================================================
static int run_test_clear_and_triangle(ID3D12Device *dev, ID3D12CommandQueue *queue,
                                       ID3D12CommandAllocator *alloc,
                                       ID3D12GraphicsCommandList *cmd,
                                       ID3D12Fence *fence, HANDLE fenceEvent,
                                       UINT64 &fenceValue) {
    printf("\n[Test 2: clear_and_triangle]\n");
    const UINT W = 256, H = 256;

    ID3D12RootSignature *rs = nullptr;
    ID3D12PipelineState *pso = nullptr;
    ID3D12DescriptorHeap *rtvHeap = nullptr;
    ID3D12Resource *rtTex = nullptr;
    ID3D12Resource *readback = nullptr;
    ID3DBlob *rsBlob = nullptr;
    ID3DBlob *errBlob = nullptr;
    int rc = 1;

    do {
        D3D12_ROOT_SIGNATURE_DESC rsDesc = {};
        rsDesc.NumParameters = 0;
        rsDesc.NumStaticSamplers = 0;
        rsDesc.Flags = D3D12_ROOT_SIGNATURE_FLAG_NONE;
        HRESULT hr = D3D12SerializeRootSignature(&rsDesc, D3D_ROOT_SIGNATURE_VERSION_1,
                                                 &rsBlob, &errBlob);
        if (FAILED(hr)) {
            if (errBlob) printf("  RS error: %.*s\n", (int)errBlob->GetBufferSize(),
                                (const char *)errBlob->GetBufferPointer());
            fail_hr("D3D12SerializeRootSignature(tri)", hr);
            break;
        }
        hr = dev->CreateRootSignature(0, rsBlob->GetBufferPointer(), rsBlob->GetBufferSize(),
                                      IID_PPV_ARGS(&rs));
        if (FAILED(hr)) { fail_hr("CreateRootSignature(tri)", hr); break; }

        D3D12_GRAPHICS_PIPELINE_STATE_DESC psoDesc = {};
        psoDesc.pRootSignature = rs;
        psoDesc.VS.pShaderBytecode = g_TriVs;
        psoDesc.VS.BytecodeLength = sizeof(g_TriVs);
        psoDesc.PS.pShaderBytecode = g_TriPs;
        psoDesc.PS.BytecodeLength = sizeof(g_TriPs);
        psoDesc.BlendState.AlphaToCoverageEnable = FALSE;
        psoDesc.BlendState.IndependentBlendEnable = FALSE;
        psoDesc.BlendState.RenderTarget[0].BlendEnable = FALSE;
        psoDesc.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
        psoDesc.SampleMask = UINT_MAX;
        psoDesc.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
        psoDesc.RasterizerState.CullMode = D3D12_CULL_MODE_BACK;
        psoDesc.RasterizerState.FrontCounterClockwise = FALSE;
        psoDesc.RasterizerState.DepthClipEnable = TRUE;
        psoDesc.DepthStencilState.DepthEnable = FALSE;
        psoDesc.DepthStencilState.StencilEnable = FALSE;
        psoDesc.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
        psoDesc.NumRenderTargets = 1;
        psoDesc.RTVFormats[0] = DXGI_FORMAT_R8G8B8A8_UNORM;
        psoDesc.SampleDesc.Count = 1;

        hr = dev->CreateGraphicsPipelineState(&psoDesc, IID_PPV_ARGS(&pso));
        if (FAILED(hr)) { fail_hr("CreateGraphicsPipelineState(tri)", hr); break; }

        D3D12_DESCRIPTOR_HEAP_DESC rtvHeapDesc = {};
        rtvHeapDesc.NumDescriptors = 1;
        rtvHeapDesc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
        hr = dev->CreateDescriptorHeap(&rtvHeapDesc, IID_PPV_ARGS(&rtvHeap));
        if (FAILED(hr)) { fail_hr("CreateDescriptorHeap(RTV)", hr); break; }

        D3D12_RESOURCE_DESC rtDesc = {};
        rtDesc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        rtDesc.Width = W;
        rtDesc.Height = H;
        rtDesc.DepthOrArraySize = 1;
        rtDesc.MipLevels = 1;
        rtDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        rtDesc.SampleDesc.Count = 1;
        rtDesc.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
        rtDesc.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;

        const float clearColor[4] = {
            (float)0x10 / 255.0f,
            (float)0x20 / 255.0f,
            (float)0x30 / 255.0f,
            1.0f
        };
        D3D12_CLEAR_VALUE clearVal = {};
        clearVal.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        memcpy(clearVal.Color, clearColor, sizeof(clearColor));

        D3D12_HEAP_PROPERTIES defHeap = make_heap_props(D3D12_HEAP_TYPE_DEFAULT);
        hr = dev->CreateCommittedResource(&defHeap, D3D12_HEAP_FLAG_NONE, &rtDesc,
                                          D3D12_RESOURCE_STATE_RENDER_TARGET,
                                          &clearVal, IID_PPV_ARGS(&rtTex));
        if (FAILED(hr)) { fail_hr("CreateCommittedResource(RT)", hr); break; }

        D3D12_CPU_DESCRIPTOR_HANDLE rtvHandle = rtvHeap->GetCPUDescriptorHandleForHeapStart();
        dev->CreateRenderTargetView(rtTex, nullptr, rtvHandle);

        D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint = {};
        UINT numRows = 0;
        UINT64 rowSizeInBytes = 0;
        UINT64 totalBytes = 0;
        dev->GetCopyableFootprints(&rtDesc, 0, 1, 0, &footprint, &numRows, &rowSizeInBytes, &totalBytes);

        D3D12_HEAP_PROPERTIES rbHeap = make_heap_props(D3D12_HEAP_TYPE_READBACK);
        D3D12_RESOURCE_DESC rbDesc = make_buffer_desc(totalBytes);
        hr = dev->CreateCommittedResource(&rbHeap, D3D12_HEAP_FLAG_NONE, &rbDesc,
                                          D3D12_RESOURCE_STATE_COPY_DEST,
                                          nullptr, IID_PPV_ARGS(&readback));
        if (FAILED(hr)) { fail_hr("CreateCommittedResource(RT readback)", hr); break; }

        hr = alloc->Reset();
        if (FAILED(hr)) { fail_hr("CommandAllocator::Reset(tri)", hr); break; }
        hr = cmd->Reset(alloc, pso);
        if (FAILED(hr)) { fail_hr("CommandList::Reset(tri)", hr); break; }

        D3D12_VIEWPORT vp = { 0.0f, 0.0f, (float)W, (float)H, 0.0f, 1.0f };
        D3D12_RECT scRect = { 0, 0, (LONG)W, (LONG)H };
        cmd->RSSetViewports(1, &vp);
        cmd->RSSetScissorRects(1, &scRect);
        cmd->OMSetRenderTargets(1, &rtvHandle, FALSE, nullptr);
        cmd->ClearRenderTargetView(rtvHandle, clearColor, 0, nullptr);
        cmd->SetGraphicsRootSignature(rs);
        cmd->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        cmd->DrawInstanced(3, 1, 0, 0);

        D3D12_RESOURCE_BARRIER b = make_transition(rtTex,
                                                   D3D12_RESOURCE_STATE_RENDER_TARGET,
                                                   D3D12_RESOURCE_STATE_COPY_SOURCE);
        cmd->ResourceBarrier(1, &b);

        D3D12_TEXTURE_COPY_LOCATION dstLoc = {};
        dstLoc.pResource = readback;
        dstLoc.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        dstLoc.PlacedFootprint = footprint;

        D3D12_TEXTURE_COPY_LOCATION srcLoc = {};
        srcLoc.pResource = rtTex;
        srcLoc.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        srcLoc.SubresourceIndex = 0;

        cmd->CopyTextureRegion(&dstLoc, 0, 0, 0, &srcLoc, nullptr);

        hr = cmd->Close();
        if (FAILED(hr)) { fail_hr("CommandList::Close(tri)", hr); break; }

        ID3D12CommandList *lists[] = { cmd };
        queue->ExecuteCommandLists(1, lists);
        hr = wait_for_gpu(queue, fence, fenceEvent, fenceValue);
        if (FAILED(hr)) { fail_hr("wait_for_gpu(tri)", hr); break; }

        const uint8_t *mapped = nullptr;
        D3D12_RANGE readRange = { 0, (SIZE_T)totalBytes };
        hr = readback->Map(0, &readRange, (void **)&mapped);
        if (FAILED(hr)) { fail_hr("Map(RT readback)", hr); break; }

        struct CheckPx {
            const char *label;
            UINT x, y;
            uint8_t exp[4];
        };
        const CheckPx checks[] = {
            { "bg_tl",     0,   0, { 0x10, 0x20, 0x30, 0xFF } },
            { "bg_tr",   255,   0, { 0x10, 0x20, 0x30, 0xFF } },
            { "bg_bl",     0, 255, { 0x10, 0x20, 0x30, 0xFF } },
            { "bg_br",   255, 255, { 0x10, 0x20, 0x30, 0xFF } },
            { "center",  128, 128, { 0x55, 0x55, 0x55, 0xFF } },
            { "near_R",  128,  74, { 0xBB, 0x22, 0x22, 0xFF } },
            { "near_G",  182, 155, { 0x22, 0xBB, 0x22, 0xFF } },
            { "near_B",   74, 155, { 0x22, 0x22, 0xBB, 0xFF } },
        };

        int maxErr[4] = { 0, 0, 0, 0 };
        int mismatches = 0;
        const UINT pitch = footprint.Footprint.RowPitch;
        for (size_t i = 0; i < sizeof(checks) / sizeof(checks[0]); ++i) {
            const CheckPx &c = checks[i];
            const uint8_t *px = mapped + footprint.Offset + (size_t)c.y * pitch + (size_t)c.x * 4;
            int e[4];
            bool ok = true;
            for (int k = 0; k < 4; ++k) {
                e[k] = abs((int)px[k] - (int)c.exp[k]);
                if (e[k] > maxErr[k]) maxErr[k] = e[k];
                if (e[k] != 0) ok = false;
            }
            printf("  %-7s (%3u,%3u): got=(0x%02X,0x%02X,0x%02X,0x%02X) exp=(0x%02X,0x%02X,0x%02X,0x%02X) %s\n",
                   c.label, c.x, c.y,
                   px[0], px[1], px[2], px[3],
                   c.exp[0], c.exp[1], c.exp[2], c.exp[3],
                   ok ? "OK" : "MISMATCH");
            if (!ok) ++mismatches;
        }

        // Also check full top row (y=0, all 256 pixels) and bottom row (y=255) are exact background.
        int bgRowMismatches = 0;
        const UINT bgRows[2] = { 0u, 255u };
        for (UINT ri = 0; ri < 2; ++ri) {
            const UINT y = bgRows[ri];
            for (UINT x = 0; x < W; ++x) {
                const uint8_t *px = mapped + footprint.Offset + (size_t)y * pitch + (size_t)x * 4;
                if (px[0] != 0x10 || px[1] != 0x20 || px[2] != 0x30 || px[3] != 0xFF)
                    ++bgRowMismatches;
            }
        }

        D3D12_RANGE writeRange = { 0, 0 };
        readback->Unmap(0, &writeRange);

        if (mismatches == 0 && bgRowMismatches == 0) {
            printf("PASS: clear_and_triangle bit-exact! maxErr=(%d,%d,%d) alphaErr=%d bgRows=512/512\n",
                   maxErr[0], maxErr[1], maxErr[2], maxErr[3]);
            rc = 0;
        } else {
            printf("FAIL: clear_and_triangle mismatches=%d bgRowMismatches=%d maxErr=(%d,%d,%d,%d)\n",
                   mismatches, bgRowMismatches, maxErr[0], maxErr[1], maxErr[2], maxErr[3]);
        }
    } while (false);

    safe_release(readback);
    safe_release(rtTex);
    safe_release(rtvHeap);
    safe_release(pso);
    safe_release(rs);
    safe_release(rsBlob);
    safe_release(errBlob);
    return rc;
}

// ============================================================================
// Test 3: Compute shader cs_6_0 -> 1024-dword RWStructuredBuffer UAV readback
// ============================================================================
static int run_test_compute_cs6(ID3D12Device *dev, ID3D12CommandQueue *queue,
                                ID3D12CommandAllocator *alloc,
                                ID3D12GraphicsCommandList *cmd,
                                ID3D12Fence *fence, HANDLE fenceEvent,
                                UINT64 &fenceValue) {
    printf("\n[Test 3: compute_cs6]\n");
    const UINT kCount = 1024;
    const UINT64 kBytes = (UINT64)kCount * sizeof(uint32_t);

    ID3D12RootSignature *rs = nullptr;
    ID3D12PipelineState *pso = nullptr;
    ID3D12DescriptorHeap *uavHeap = nullptr;
    ID3D12Resource *uavBuf = nullptr;
    ID3D12Resource *readback = nullptr;
    ID3DBlob *rsBlob = nullptr;
    ID3DBlob *errBlob = nullptr;
    int rc = 1;

    do {
        D3D12_DESCRIPTOR_RANGE range = {};
        range.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV;
        range.NumDescriptors = 1;
        range.BaseShaderRegister = 0;
        range.RegisterSpace = 0;
        range.OffsetInDescriptorsFromTableStart = 0;

        D3D12_ROOT_PARAMETER param = {};
        param.ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        param.DescriptorTable.NumDescriptorRanges = 1;
        param.DescriptorTable.pDescriptorRanges = &range;
        param.ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

        D3D12_ROOT_SIGNATURE_DESC rsDesc = {};
        rsDesc.NumParameters = 1;
        rsDesc.pParameters = &param;
        rsDesc.Flags = D3D12_ROOT_SIGNATURE_FLAG_NONE;

        HRESULT hr = D3D12SerializeRootSignature(&rsDesc, D3D_ROOT_SIGNATURE_VERSION_1,
                                                 &rsBlob, &errBlob);
        if (FAILED(hr)) {
            if (errBlob) printf("  CS RS error: %.*s\n", (int)errBlob->GetBufferSize(),
                                (const char *)errBlob->GetBufferPointer());
            fail_hr("D3D12SerializeRootSignature(cs)", hr);
            break;
        }
        hr = dev->CreateRootSignature(0, rsBlob->GetBufferPointer(), rsBlob->GetBufferSize(),
                                      IID_PPV_ARGS(&rs));
        if (FAILED(hr)) { fail_hr("CreateRootSignature(cs)", hr); break; }

        D3D12_COMPUTE_PIPELINE_STATE_DESC psoDesc = {};
        psoDesc.pRootSignature = rs;
        psoDesc.CS.pShaderBytecode = g_CompCs;
        psoDesc.CS.BytecodeLength = sizeof(g_CompCs);
        hr = dev->CreateComputePipelineState(&psoDesc, IID_PPV_ARGS(&pso));
        if (FAILED(hr)) { fail_hr("CreateComputePipelineState(cs)", hr); break; }

        D3D12_DESCRIPTOR_HEAP_DESC heapDesc = {};
        heapDesc.NumDescriptors = 1;
        heapDesc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
        heapDesc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
        hr = dev->CreateDescriptorHeap(&heapDesc, IID_PPV_ARGS(&uavHeap));
        if (FAILED(hr)) { fail_hr("CreateDescriptorHeap(UAV)", hr); break; }

        D3D12_HEAP_PROPERTIES defHeap = make_heap_props(D3D12_HEAP_TYPE_DEFAULT);
        D3D12_RESOURCE_DESC uavResDesc = make_buffer_desc(kBytes, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
        hr = dev->CreateCommittedResource(&defHeap, D3D12_HEAP_FLAG_NONE, &uavResDesc,
                                          D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                                          nullptr, IID_PPV_ARGS(&uavBuf));
        if (FAILED(hr)) { fail_hr("CreateCommittedResource(UAV)", hr); break; }

        D3D12_UNORDERED_ACCESS_VIEW_DESC uavDesc = {};
        uavDesc.Format = DXGI_FORMAT_UNKNOWN;
        uavDesc.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
        uavDesc.Buffer.FirstElement = 0;
        uavDesc.Buffer.NumElements = kCount;
        uavDesc.Buffer.StructureByteStride = sizeof(uint32_t);
        uavDesc.Buffer.Flags = D3D12_BUFFER_UAV_FLAG_NONE;
        dev->CreateUnorderedAccessView(uavBuf, nullptr, &uavDesc,
                                       uavHeap->GetCPUDescriptorHandleForHeapStart());

        D3D12_HEAP_PROPERTIES rbHeap = make_heap_props(D3D12_HEAP_TYPE_READBACK);
        D3D12_RESOURCE_DESC rbDesc = make_buffer_desc(kBytes);
        hr = dev->CreateCommittedResource(&rbHeap, D3D12_HEAP_FLAG_NONE, &rbDesc,
                                          D3D12_RESOURCE_STATE_COPY_DEST,
                                          nullptr, IID_PPV_ARGS(&readback));
        if (FAILED(hr)) { fail_hr("CreateCommittedResource(CS readback)", hr); break; }

        hr = alloc->Reset();
        if (FAILED(hr)) { fail_hr("CommandAllocator::Reset(cs)", hr); break; }
        hr = cmd->Reset(alloc, pso);
        if (FAILED(hr)) { fail_hr("CommandList::Reset(cs)", hr); break; }

        ID3D12DescriptorHeap *heaps[] = { uavHeap };
        cmd->SetDescriptorHeaps(1, heaps);
        cmd->SetComputeRootSignature(rs);
        cmd->SetComputeRootDescriptorTable(0, uavHeap->GetGPUDescriptorHandleForHeapStart());
        cmd->Dispatch(kCount / 64, 1, 1);

        D3D12_RESOURCE_BARRIER b = make_transition(uavBuf,
                                                   D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                                                   D3D12_RESOURCE_STATE_COPY_SOURCE);
        cmd->ResourceBarrier(1, &b);
        cmd->CopyResource(readback, uavBuf);

        hr = cmd->Close();
        if (FAILED(hr)) { fail_hr("CommandList::Close(cs)", hr); break; }

        ID3D12CommandList *lists[] = { cmd };
        queue->ExecuteCommandLists(1, lists);
        hr = wait_for_gpu(queue, fence, fenceEvent, fenceValue);
        if (FAILED(hr)) { fail_hr("wait_for_gpu(cs)", hr); break; }

        const uint32_t *mapped = nullptr;
        D3D12_RANGE readRange = { 0, (SIZE_T)kBytes };
        hr = readback->Map(0, &readRange, (void **)&mapped);
        if (FAILED(hr)) { fail_hr("Map(CS readback)", hr); break; }

        UINT okCount = 0;
        UINT firstBad = kCount;
        uint32_t badGot = 0, badExp = 0;
        for (UINT i = 0; i < kCount; ++i) {
            const uint32_t exp = (i * 0x01010101u) ^ 0xA55A1234u;
            if (mapped[i] == exp) {
                ++okCount;
            } else if (firstBad == kCount) {
                firstBad = i;
                badGot = mapped[i];
                badExp = exp;
            }
        }

        D3D12_RANGE writeRange = { 0, 0 };
        readback->Unmap(0, &writeRange);

        if (okCount == kCount) {
            printf("PASS: compute_cs6 verified %u/%u dwords exact! ([0]=0x%08X [1023]=0x%08X)\n",
                   okCount, kCount,
                   (0u * 0x01010101u) ^ 0xA55A1234u,
                   (1023u * 0x01010101u) ^ 0xA55A1234u);
            rc = 0;
        } else {
            printf("FAIL: compute_cs6 matched %u/%u (first mismatch at [%u]: got=0x%08X exp=0x%08X)\n",
                   okCount, kCount, firstBad, badGot, badExp);
        }
    } while (false);

    safe_release(readback);
    safe_release(uavBuf);
    safe_release(uavHeap);
    safe_release(pso);
    safe_release(rs);
    safe_release(rsBlob);
    safe_release(errBlob);
    return rc;
}

// ============================================================================
// Test 4 (--window): HWND + DXGI FLIP_DISCARD swapchain, 60 animated frames
// ============================================================================
static LRESULT CALLBACK demo_wndproc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == WM_DESTROY) { PostQuitMessage(0); return 0; }
    return DefWindowProcA(h, m, w, l);
}

static int run_test_window(IDXGIFactory4 *factory, ID3D12Device *dev,
                           ID3D12CommandQueue *queue,
                           ID3D12CommandAllocator *alloc,
                           ID3D12GraphicsCommandList *cmd,
                           ID3D12Fence *fence, HANDLE fenceEvent,
                           UINT64 &fenceValue, int frames, int winSize) {
    printf("\n[Test 4: window_swapchain (%dx%d, frames=%d)]\n", winSize, winSize, frames);

    HINSTANCE hInst = GetModuleHandleA(nullptr);
    WNDCLASSA wc = {};
    wc.lpfnWndProc = demo_wndproc;
    wc.hInstance = hInst;
    wc.lpszClassName = "EpiD3D12DemoClass";
    RegisterClassA(&wc);

    RECT wr = { 0, 0, winSize, winSize };
    AdjustWindowRect(&wr, WS_OVERLAPPEDWINDOW, FALSE);
    int sw = GetSystemMetrics(SM_CXSCREEN);
    int sh = GetSystemMetrics(SM_CYSCREEN);
    int wx = sw > winSize ? (sw - winSize) / 2 : 30;
    int wy = sh > winSize ? (sh - winSize) / 2 : 30;

    HWND hwnd = CreateWindowExA(WS_EX_TOPMOST, wc.lpszClassName,
                                "Akatsuki D3D12 -> vkd3d-proton -> Mesa Turnip (Adreno 642L)",
                                WS_OVERLAPPEDWINDOW | WS_VISIBLE,
                                wx, wy, wr.right - wr.left, wr.bottom - wr.top,
                                nullptr, nullptr, hInst, nullptr);
    if (!hwnd) {
        printf("FAIL: CreateWindowExA err=%lu\n", GetLastError());
        return 1;
    }
    ShowWindow(hwnd, SW_SHOW);
    SetForegroundWindow(hwnd);
    UpdateWindow(hwnd);

    RECT cr = {};
    GetClientRect(hwnd, &cr);
    UINT W = (UINT)(cr.right - cr.left);
    UINT H = (UINT)(cr.bottom - cr.top);
    if (W == 0) W = (UINT)winSize;
    if (H == 0) H = (UINT)winSize;

    IDXGISwapChain1 *sc1 = nullptr;
    IDXGISwapChain3 *sc3 = nullptr;
    ID3D12DescriptorHeap *rtvHeap = nullptr;
    ID3D12Resource *backBuffers[2] = { nullptr, nullptr };
    ID3D12RootSignature *rs = nullptr;
    ID3D12PipelineState *pso = nullptr;
    ID3DBlob *rsBlob = nullptr;
    ID3DBlob *errBlob = nullptr;
    int rc = 1;

    do {
        DXGI_SWAP_CHAIN_DESC1 scd = {};
        scd.Width = W;
        scd.Height = H;
        scd.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        scd.SampleDesc.Count = 1;
        scd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        scd.BufferCount = 2;
        scd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
        scd.Scaling = DXGI_SCALING_STRETCH;
        scd.AlphaMode = DXGI_ALPHA_MODE_UNSPECIFIED;

        HRESULT hr = factory->CreateSwapChainForHwnd(queue, hwnd, &scd, nullptr, nullptr, &sc1);
        if (FAILED(hr)) { fail_hr("CreateSwapChainForHwnd", hr); break; }
        hr = sc1->QueryInterface(IID_PPV_ARGS(&sc3));
        if (FAILED(hr)) { fail_hr("QueryInterface(IDXGISwapChain3)", hr); break; }

        D3D12_DESCRIPTOR_HEAP_DESC heapDesc = {};
        heapDesc.NumDescriptors = 2;
        heapDesc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
        hr = dev->CreateDescriptorHeap(&heapDesc, IID_PPV_ARGS(&rtvHeap));
        if (FAILED(hr)) { fail_hr("CreateDescriptorHeap(SwapChain RTV)", hr); break; }

        UINT rtvInc = dev->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
        D3D12_CPU_DESCRIPTOR_HANDLE rtvStart = rtvHeap->GetCPUDescriptorHandleForHeapStart();
        for (UINT i = 0; i < 2; ++i) {
            hr = sc3->GetBuffer(i, IID_PPV_ARGS(&backBuffers[i]));
            if (FAILED(hr)) { fail_hr("SwapChain::GetBuffer", hr); break; }
            D3D12_CPU_DESCRIPTOR_HANDLE h = rtvStart;
            h.ptr += (SIZE_T)i * rtvInc;
            dev->CreateRenderTargetView(backBuffers[i], nullptr, h);
        }
        if (FAILED(hr)) break;

        D3D12_ROOT_PARAMETER rp = {};
        rp.ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
        rp.Constants.ShaderRegister = 0;
        rp.Constants.RegisterSpace = 0;
        rp.Constants.Num32BitValues = 4;
        rp.ShaderVisibility = D3D12_SHADER_VISIBILITY_VERTEX;

        D3D12_ROOT_SIGNATURE_DESC rsDesc = {};
        rsDesc.NumParameters = 1;
        rsDesc.pParameters = &rp;
        hr = D3D12SerializeRootSignature(&rsDesc, D3D_ROOT_SIGNATURE_VERSION_1, &rsBlob, &errBlob);
        if (FAILED(hr)) { fail_hr("D3D12SerializeRootSignature(anim)", hr); break; }
        hr = dev->CreateRootSignature(0, rsBlob->GetBufferPointer(), rsBlob->GetBufferSize(),
                                      IID_PPV_ARGS(&rs));
        if (FAILED(hr)) { fail_hr("CreateRootSignature(anim)", hr); break; }

        D3D12_GRAPHICS_PIPELINE_STATE_DESC psoDesc = {};
        psoDesc.pRootSignature = rs;
        psoDesc.VS.pShaderBytecode = g_TriAnimVs;
        psoDesc.VS.BytecodeLength = sizeof(g_TriAnimVs);
        psoDesc.PS.pShaderBytecode = g_TriPs;
        psoDesc.PS.BytecodeLength = sizeof(g_TriPs);
        psoDesc.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
        psoDesc.SampleMask = UINT_MAX;
        psoDesc.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
        psoDesc.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
        psoDesc.RasterizerState.DepthClipEnable = TRUE;
        psoDesc.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
        psoDesc.NumRenderTargets = 1;
        psoDesc.RTVFormats[0] = DXGI_FORMAT_R8G8B8A8_UNORM;
        psoDesc.SampleDesc.Count = 1;

        hr = dev->CreateGraphicsPipelineState(&psoDesc, IID_PPV_ARGS(&pso));
        if (FAILED(hr)) { fail_hr("CreateGraphicsPipelineState(anim)", hr); break; }

        LARGE_INTEGER t0 = {}, t1 = {}, freq = {};
        QueryPerformanceFrequency(&freq);
        QueryPerformanceCounter(&t0);

        bool frameFailed = false;
        for (int f = 0; f < frames; ++f) {
            MSG msg = {};
            while (PeekMessageA(&msg, nullptr, 0, 0, PM_REMOVE)) {
                TranslateMessage(&msg);
                DispatchMessageA(&msg);
            }

            UINT idx = sc3->GetCurrentBackBufferIndex();
            D3D12_CPU_DESCRIPTOR_HANDLE rtv = rtvStart;
            rtv.ptr += (SIZE_T)idx * rtvInc;

            hr = alloc->Reset();
            if (FAILED(hr)) { fail_hr("Reset(alloc, frame)", hr); frameFailed = true; break; }
            hr = cmd->Reset(alloc, pso);
            if (FAILED(hr)) { fail_hr("Reset(cmd, frame)", hr); frameFailed = true; break; }

            D3D12_RESOURCE_BARRIER toRT = make_transition(backBuffers[idx],
                                                          D3D12_RESOURCE_STATE_PRESENT,
                                                          D3D12_RESOURCE_STATE_RENDER_TARGET);
            cmd->ResourceBarrier(1, &toRT);

            float t = (float)f * 0.08f;
            float clear[4] = {
                0.06f + 0.04f * sinf(t),
                0.08f + 0.04f * cosf(t * 0.7f),
                0.15f + 0.05f * sinf(t * 0.5f),
                1.0f
            };
            D3D12_VIEWPORT vp = { 0.0f, 0.0f, (float)W, (float)H, 0.0f, 1.0f };
            D3D12_RECT scRect = { 0, 0, (LONG)W, (LONG)H };
            cmd->RSSetViewports(1, &vp);
            cmd->RSSetScissorRects(1, &scRect);
            cmd->OMSetRenderTargets(1, &rtv, FALSE, nullptr);
            cmd->ClearRenderTargetView(rtv, clear, 0, nullptr);

            float animConsts[4] = {
                t,
                0.85f + 0.15f * sinf(t * 1.5f),
                0.5f + 0.5f * cosf(t * 2.0f),
                0.0f
            };
            cmd->SetGraphicsRootSignature(rs);
            cmd->SetGraphicsRoot32BitConstants(0, 4, animConsts, 0);
            cmd->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            cmd->DrawInstanced(3, 1, 0, 0);

            D3D12_RESOURCE_BARRIER toPresent = make_transition(backBuffers[idx],
                                                               D3D12_RESOURCE_STATE_RENDER_TARGET,
                                                               D3D12_RESOURCE_STATE_PRESENT);
            cmd->ResourceBarrier(1, &toPresent);

            hr = cmd->Close();
            if (FAILED(hr)) { fail_hr("Close(cmd, frame)", hr); frameFailed = true; break; }

            ID3D12CommandList *lists[] = { cmd };
            queue->ExecuteCommandLists(1, lists);

            hr = sc3->Present(0, 0);
            if (FAILED(hr)) { fail_hr("SwapChain::Present", hr); frameFailed = true; break; }

            hr = wait_for_gpu(queue, fence, fenceEvent, fenceValue);
            if (FAILED(hr)) { fail_hr("wait_for_gpu(frame)", hr); frameFailed = true; break; }
        }
        if (frameFailed) break;

        QueryPerformanceCounter(&t1);
        double sec = freq.QuadPart ? (double)(t1.QuadPart - t0.QuadPart) / (double)freq.QuadPart : 1.0;
        printf("PASS: window_swapchain rendered %d/%d frames in %.2f s (%.1f FPS)\n",
               frames, frames, sec, sec > 0.0 ? (double)frames / sec : 0.0);
        rc = 0;
    } while (false);

    safe_release(pso);
    safe_release(rs);
    safe_release(rsBlob);
    safe_release(errBlob);
    safe_release(backBuffers[0]);
    safe_release(backBuffers[1]);
    safe_release(rtvHeap);
    safe_release(sc3);
    safe_release(sc1);
    DestroyWindow(hwnd);
    return rc;
}

static int run_test_indirect_and_queries(ID3D12Device *dev, ID3D12CommandQueue *queue,
                                         ID3D12CommandAllocator *alloc,
                                         ID3D12GraphicsCommandList *cmd,
                                         ID3D12Fence *fence, HANDLE fenceEvent,
                                         UINT64 &fenceValue, bool doIndirect, bool doQueries) {
    int rc = 1;
    ID3D12RootSignature *rs = nullptr;
    ID3DBlob *rsBlob = nullptr, *errBlob = nullptr;
    ID3D12PipelineState *pso = nullptr;
    ID3D12DescriptorHeap *rtvHeap = nullptr;
    ID3D12Resource *rt = nullptr, *rb = nullptr, *argBuf = nullptr, *qBuf = nullptr;
    ID3D12CommandSignature *drawSig = nullptr;
    ID3D12QueryHeap *tsHeap = nullptr, *occHeap = nullptr;

    do {
        printf("\n[Test 5: M5.4 indirect=%d queries=%d]\n", (int)doIndirect, (int)doQueries);
        const UINT W = 128, H = 128, pitch = 512;

        D3D12_ROOT_SIGNATURE_DESC rsDesc = {};
        rsDesc.Flags = D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT;
        HRESULT hr = D3D12SerializeRootSignature(&rsDesc, D3D_ROOT_SIGNATURE_VERSION_1, &rsBlob, &errBlob);
        if (FAILED(hr)) { fail_hr("SerializeRS(m54)", hr); break; }
        hr = dev->CreateRootSignature(0, rsBlob->GetBufferPointer(), rsBlob->GetBufferSize(), IID_PPV_ARGS(&rs));
        if (FAILED(hr)) { fail_hr("CreateRS(m54)", hr); break; }

        D3D12_GRAPHICS_PIPELINE_STATE_DESC pd = {};
        pd.pRootSignature = rs;
        pd.VS = { g_TriVs, sizeof(g_TriVs) };
        pd.PS = { g_TriPs, sizeof(g_TriPs) };
        pd.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
        pd.SampleMask = UINT_MAX;
        pd.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
        pd.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
        pd.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
        pd.NumRenderTargets = 1;
        pd.RTVFormats[0] = DXGI_FORMAT_R8G8B8A8_UNORM;
        pd.SampleDesc.Count = 1;
        hr = dev->CreateGraphicsPipelineState(&pd, IID_PPV_ARGS(&pso));
        if (FAILED(hr)) { fail_hr("CreatePSO(m54)", hr); break; }

        D3D12_DESCRIPTOR_HEAP_DESC hd = {};
        hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
        hd.NumDescriptors = 1;
        hr = dev->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&rtvHeap));
        if (FAILED(hr)) { fail_hr("CreateRTVHeap(m54)", hr); break; }

        D3D12_HEAP_PROPERTIES defHp = make_heap_props(D3D12_HEAP_TYPE_DEFAULT);
        D3D12_HEAP_PROPERTIES upHp = make_heap_props(D3D12_HEAP_TYPE_UPLOAD);
        D3D12_HEAP_PROPERTIES rbHp = make_heap_props(D3D12_HEAP_TYPE_READBACK);

        D3D12_RESOURCE_DESC rtd = {};
        rtd.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        rtd.Width = W; rtd.Height = H; rtd.DepthOrArraySize = 1; rtd.MipLevels = 1;
        rtd.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        rtd.SampleDesc.Count = 1;
        rtd.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
        hr = dev->CreateCommittedResource(&defHp, D3D12_HEAP_FLAG_NONE, &rtd,
                                          D3D12_RESOURCE_STATE_RENDER_TARGET, nullptr, IID_PPV_ARGS(&rt));
        if (FAILED(hr)) { fail_hr("CreateRT(m54)", hr); break; }
        dev->CreateRenderTargetView(rt, nullptr, rtvHeap->GetCPUDescriptorHandleForHeapStart());

        D3D12_RESOURCE_DESC rbd = make_buffer_desc((UINT64)pitch * H);
        hr = dev->CreateCommittedResource(&rbHp, D3D12_HEAP_FLAG_NONE, &rbd,
                                          D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&rb));
        if (FAILED(hr)) { fail_hr("CreateRB(m54)", hr); break; }

        if (doIndirect) {
            D3D12_INDIRECT_ARGUMENT_DESC arg = {};
            arg.Type = D3D12_INDIRECT_ARGUMENT_TYPE_DRAW;
            D3D12_COMMAND_SIGNATURE_DESC csd = {};
            csd.ByteStride = sizeof(D3D12_DRAW_ARGUMENTS);
            csd.NumArgumentDescs = 1;
            csd.pArgumentDescs = &arg;
            hr = dev->CreateCommandSignature(&csd, nullptr, IID_PPV_ARGS(&drawSig));
            if (FAILED(hr)) { fail_hr("CreateCommandSignature(draw)", hr); break; }

            D3D12_RESOURCE_DESC ad = make_buffer_desc(64);
            hr = dev->CreateCommittedResource(&upHp, D3D12_HEAP_FLAG_NONE, &ad,
                                              D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&argBuf));
            if (FAILED(hr)) { fail_hr("CreateArgBuf(m54)", hr); break; }
            void *pMap = nullptr;
            D3D12_RANGE none = { 0, 0 };
            hr = argBuf->Map(0, &none, &pMap);
            if (FAILED(hr)) { fail_hr("Map(argBuf)", hr); break; }
            D3D12_DRAW_ARGUMENTS da = { 3, 1, 0, 0 };
            memcpy(pMap, &da, sizeof(da));
            argBuf->Unmap(0, nullptr);
        }

        if (doQueries) {
            D3D12_QUERY_HEAP_DESC qd = {};
            qd.Type = D3D12_QUERY_HEAP_TYPE_TIMESTAMP; qd.Count = 2;
            hr = dev->CreateQueryHeap(&qd, IID_PPV_ARGS(&tsHeap));
            if (FAILED(hr)) { fail_hr("CreateQueryHeap(TIMESTAMP)", hr); break; }
            qd.Type = D3D12_QUERY_HEAP_TYPE_OCCLUSION; qd.Count = 1;
            hr = dev->CreateQueryHeap(&qd, IID_PPV_ARGS(&occHeap));
            if (FAILED(hr)) { fail_hr("CreateQueryHeap(OCCLUSION)", hr); break; }
            D3D12_RESOURCE_DESC qbd = make_buffer_desc(64);
            hr = dev->CreateCommittedResource(&rbHp, D3D12_HEAP_FLAG_NONE, &qbd,
                                              D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&qBuf));
            if (FAILED(hr)) { fail_hr("CreateQueryRB", hr); break; }
        }

        hr = alloc->Reset();
        if (FAILED(hr)) { fail_hr("Reset(alloc,m54)", hr); break; }
        hr = cmd->Reset(alloc, pso);
        if (FAILED(hr)) { fail_hr("Reset(cmd,m54)", hr); break; }

        if (doQueries) cmd->EndQuery(tsHeap, D3D12_QUERY_TYPE_TIMESTAMP, 0);
        D3D12_CPU_DESCRIPTOR_HANDLE rtv = rtvHeap->GetCPUDescriptorHandleForHeapStart();
        const float bg[4] = { 0.0f, 0.0f, 0.0f, 1.0f };
        cmd->ClearRenderTargetView(rtv, bg, 0, nullptr);
        cmd->OMSetRenderTargets(1, &rtv, FALSE, nullptr);
        D3D12_VIEWPORT vp = { 0.0f, 0.0f, (float)W, (float)H, 0.0f, 1.0f };
        D3D12_RECT sc = { 0, 0, (LONG)W, (LONG)H };
        cmd->RSSetViewports(1, &vp);
        cmd->RSSetScissorRects(1, &sc);
        cmd->SetGraphicsRootSignature(rs);
        cmd->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);

        if (doQueries) cmd->BeginQuery(occHeap, D3D12_QUERY_TYPE_OCCLUSION, 0);
        if (doIndirect) cmd->ExecuteIndirect(drawSig, 1, argBuf, 0, nullptr, 0);
        else cmd->DrawInstanced(3, 1, 0, 0);
        if (doQueries) {
            cmd->EndQuery(occHeap, D3D12_QUERY_TYPE_OCCLUSION, 0);
            cmd->EndQuery(tsHeap, D3D12_QUERY_TYPE_TIMESTAMP, 1);
            cmd->ResolveQueryData(tsHeap, D3D12_QUERY_TYPE_TIMESTAMP, 0, 2, qBuf, 0);
            cmd->ResolveQueryData(occHeap, D3D12_QUERY_TYPE_OCCLUSION, 0, 1, qBuf, 16);
        }

        D3D12_RESOURCE_BARRIER toCopy = make_transition(rt, D3D12_RESOURCE_STATE_RENDER_TARGET,
                                                        D3D12_RESOURCE_STATE_COPY_SOURCE);
        cmd->ResourceBarrier(1, &toCopy);
        D3D12_TEXTURE_COPY_LOCATION srcLoc = {}, dstLoc = {};
        srcLoc.pResource = rt; srcLoc.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        dstLoc.pResource = rb; dstLoc.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        dstLoc.PlacedFootprint.Footprint = { DXGI_FORMAT_R8G8B8A8_UNORM, W, H, 1, pitch };
        cmd->CopyTextureRegion(&dstLoc, 0, 0, 0, &srcLoc, nullptr);

        hr = cmd->Close();
        if (FAILED(hr)) { fail_hr("Close(cmd,m54)", hr); break; }
        ID3D12CommandList *lists[] = { cmd };
        queue->ExecuteCommandLists(1, lists);
        hr = wait_for_gpu(queue, fence, fenceEvent, fenceValue);
        if (FAILED(hr)) { fail_hr("wait_for_gpu(m54)", hr); break; }

        void *px = nullptr;
        D3D12_RANGE rdRange = { 0, (SIZE_T)pitch * H };
        hr = rb->Map(0, &rdRange, &px);
        if (FAILED(hr)) { fail_hr("Map(rb,m54)", hr); break; }
        const uint8_t *center = (const uint8_t *)px + (H / 2) * pitch + (W / 2) * 4;
        const bool centerLit = (center[0] > 40 || center[1] > 40 || center[2] > 40);
        printf("  M5.4 center pixel=(%u,%u,%u,%u) lit=%d\n", center[0], center[1], center[2], center[3], (int)centerLit);
        D3D12_RANGE zeroWr = { 0, 0 };
        rb->Unmap(0, &zeroWr);
        if (!centerLit) { printf("FAIL: M5.4 indirect draw produced black center\n"); break; }

        if (doQueries) {
            void *qp = nullptr;
            D3D12_RANGE qRange = { 0, 24 };
            hr = qBuf->Map(0, &qRange, &qp);
            if (FAILED(hr)) { fail_hr("Map(qBuf)", hr); break; }
            const UINT64 *qv = (const UINT64 *)qp;
            printf("  M5.4 queries: ts0=%llu ts1=%llu dt=%llu occ=%llu\n",
                   (unsigned long long)qv[0], (unsigned long long)qv[1],
                   (unsigned long long)(qv[1] >= qv[0] ? qv[1] - qv[0] : 0ULL),
                   (unsigned long long)qv[2]);
            const bool qOk = (qv[1] >= qv[0]) && (qv[2] > 0ULL);
            qBuf->Unmap(0, &zeroWr);
            if (!qOk) { printf("FAIL: M5.4 query values invalid\n"); break; }
        }
        printf("PASS: m54_indirect_queries\n");
        rc = 0;
    } while (false);

    safe_release(qBuf);
    safe_release(occHeap);
    safe_release(tsHeap);
    safe_release(argBuf);
    safe_release(drawSig);
    safe_release(rb);
    safe_release(rt);
    safe_release(rtvHeap);
    safe_release(pso);
    safe_release(rs);
    safe_release(rsBlob);
    safe_release(errBlob);
    return rc;
}

int main(int argc, char **argv) {
    setvbuf(stdout, nullptr, _IONBF, 0);
    setvbuf(stderr, nullptr, _IONBF, 0);

    bool runWindow = false;
    bool runIndirect = false;
    bool runQueries = false;
    int frames = 60;
    int winSize = 640;
    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--window") == 0) runWindow = true;
        else if (strcmp(argv[i], "--indirect") == 0) runIndirect = true;
        else if (strcmp(argv[i], "--queries") == 0) runQueries = true;
        else if (strcmp(argv[i], "--all") == 0) { runIndirect = true; runQueries = true; }
        else if (strcmp(argv[i], "--frames") == 0 && i + 1 < argc) frames = atoi(argv[++i]);
        else if (strcmp(argv[i], "--size") == 0 && i + 1 < argc) winSize = atoi(argv[++i]);
    }

    printf("epid3d12demo: Direct3D 12 (DXIL SM 6.0) verification tool\n");
    printf("[Test 1: device]\n");

    IDXGIFactory4 *factory = nullptr;
    IDXGIAdapter1 *adapter = nullptr;
    ID3D12Device *dev = nullptr;
    ID3D12CommandQueue *queue = nullptr;
    ID3D12CommandAllocator *alloc = nullptr;
    ID3D12GraphicsCommandList *cmd = nullptr;
    ID3D12Fence *fence = nullptr;
    HANDLE fenceEvent = nullptr;
    UINT64 fenceValue = 0;
    int rc = 1;

    do {
        HRESULT hr = CreateDXGIFactory1(IID_PPV_ARGS(&factory));
        if (FAILED(hr)) { fail_hr("CreateDXGIFactory1", hr); break; }

        for (UINT idx = 0; ; ++idx) {
            IDXGIAdapter1 *cand = nullptr;
            if (factory->EnumAdapters1(idx, &cand) == DXGI_ERROR_NOT_FOUND) break;
            DXGI_ADAPTER_DESC1 desc = {};
            cand->GetDesc1(&desc);
            printf("  Adapter[%u]: '%ls' vid=0x%04X did=0x%04X LUID=%08lX:%08lX vram=%llu MiB flags=0x%X\n",
                   idx, desc.Description, desc.VendorId, desc.DeviceId,
                   (unsigned long)desc.AdapterLuid.HighPart,
                   (unsigned long)desc.AdapterLuid.LowPart,
                   (unsigned long long)(desc.DedicatedVideoMemory / (1024 * 1024)),
                   desc.Flags);
            if (!adapter && !(desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE)) {
                adapter = cand;
            } else {
                cand->Release();
            }
        }

        D3D_FEATURE_LEVEL chosenFL = D3D_FEATURE_LEVEL_12_0;
        hr = D3D12CreateDevice(adapter, D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&dev));
        if (FAILED(hr)) {
            printf("  D3D12CreateDevice(FL 12_0) returned 0x%08X, falling back to FL 11_0...\n",
                   (unsigned)hr);
            chosenFL = D3D_FEATURE_LEVEL_11_0;
            hr = D3D12CreateDevice(adapter, D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&dev));
        }
        if (FAILED(hr)) { fail_hr("D3D12CreateDevice", hr); break; }

        LUID devLuid = dev->GetAdapterLuid();
        D3D_FEATURE_LEVEL flCandidates[] = {
            D3D_FEATURE_LEVEL_11_0,
            D3D_FEATURE_LEVEL_11_1,
            D3D_FEATURE_LEVEL_12_0,
            D3D_FEATURE_LEVEL_12_1,
            D3D_FEATURE_LEVEL_12_2,
        };
        D3D12_FEATURE_DATA_FEATURE_LEVELS flData = {};
        flData.NumFeatureLevels = (UINT)(sizeof(flCandidates) / sizeof(flCandidates[0]));
        flData.pFeatureLevelsRequested = flCandidates;
        D3D_FEATURE_LEVEL maxFL = chosenFL;
        if (SUCCEEDED(dev->CheckFeatureSupport(D3D12_FEATURE_FEATURE_LEVELS, &flData, sizeof(flData))))
            maxFL = flData.MaxSupportedFeatureLevel;

        printf("  Device created: MinFL=%s MaxSupportedFL=%s DeviceLUID=%08lX:%08lX\n",
               fl_name(chosenFL), fl_name(maxFL),
               (unsigned long)devLuid.HighPart, (unsigned long)devLuid.LowPart);

        D3D12_FEATURE_DATA_D3D12_OPTIONS opts = {};
        hr = dev->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS, &opts, sizeof(opts));
        if (FAILED(hr)) { fail_hr("CheckFeatureSupport(D3D12_OPTIONS)", hr); break; }

        D3D12_FEATURE_DATA_SHADER_MODEL sm = {};
        const D3D_SHADER_MODEL smTry[] = {
            D3D_SHADER_MODEL_6_7, D3D_SHADER_MODEL_6_6, D3D_SHADER_MODEL_6_5,
            D3D_SHADER_MODEL_6_4, D3D_SHADER_MODEL_6_3, D3D_SHADER_MODEL_6_2,
            D3D_SHADER_MODEL_6_1, D3D_SHADER_MODEL_6_0, D3D_SHADER_MODEL_5_1,
        };
        HRESULT smHr = E_FAIL;
        for (D3D_SHADER_MODEL candSm : smTry) {
            sm.HighestShaderModel = candSm;
            smHr = dev->CheckFeatureSupport(D3D12_FEATURE_SHADER_MODEL, &sm, sizeof(sm));
            if (SUCCEEDED(smHr)) break;
        }
        if (FAILED(smHr)) { fail_hr("CheckFeatureSupport(SHADER_MODEL)", smHr); break; }

        printf("  D3D12_OPTIONS: ResourceBindingTier=%d ResourceHeapTier=%d TiledResourcesTier=%d "
               "ConservativeRastTier=%d TypedUAVLoad=%d\n",
               (int)opts.ResourceBindingTier, (int)opts.ResourceHeapTier,
               (int)opts.TiledResourcesTier, (int)opts.ConservativeRasterizationTier,
               (int)opts.TypedUAVLoadAdditionalFormats);
        printf("  HighestShaderModel: %s (0x%X)\n",
               shader_model_name(sm.HighestShaderModel), (unsigned)sm.HighestShaderModel);

        D3D12_FEATURE_DATA_D3D12_OPTIONS1 opts1 = {};
        if (SUCCEEDED(dev->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS1, &opts1, sizeof(opts1)))) {
            printf("  D3D12_OPTIONS1: WaveOps=%d WaveLaneCount=[%u..%u] Int64ShaderOps=%d\n",
                   (int)opts1.WaveOps, opts1.WaveLaneCountMin, opts1.WaveLaneCountMax,
                   (int)opts1.Int64ShaderOps);
        }

        printf("PASS: device\n");

        D3D12_COMMAND_QUEUE_DESC qd = {};
        qd.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
        qd.Priority = D3D12_COMMAND_QUEUE_PRIORITY_NORMAL;
        qd.Flags = D3D12_COMMAND_QUEUE_FLAG_NONE;
        hr = dev->CreateCommandQueue(&qd, IID_PPV_ARGS(&queue));
        if (FAILED(hr)) { fail_hr("CreateCommandQueue", hr); break; }

        hr = dev->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&alloc));
        if (FAILED(hr)) { fail_hr("CreateCommandAllocator", hr); break; }

        hr = dev->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, alloc, nullptr, IID_PPV_ARGS(&cmd));
        if (FAILED(hr)) { fail_hr("CreateCommandList", hr); break; }
        hr = cmd->Close();
        if (FAILED(hr)) { fail_hr("CommandList::Close(init)", hr); break; }

        hr = dev->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence));
        if (FAILED(hr)) { fail_hr("CreateFence", hr); break; }

        fenceEvent = CreateEventA(nullptr, FALSE, FALSE, nullptr);
        if (!fenceEvent) { printf("FAIL: CreateEventA\n"); break; }

        if (run_test_clear_and_triangle(dev, queue, alloc, cmd, fence, fenceEvent, fenceValue) != 0)
            break;

        if (run_test_compute_cs6(dev, queue, alloc, cmd, fence, fenceEvent, fenceValue) != 0)
            break;

        if (runIndirect || runQueries) {
            if (run_test_indirect_and_queries(dev, queue, alloc, cmd, fence, fenceEvent, fenceValue,
                                              runIndirect, runQueries) != 0)
                break;
        }

        if (runWindow) {
            if (run_test_window(factory, dev, queue, alloc, cmd, fence, fenceEvent, fenceValue,
                                frames, winSize) != 0)
                break;
        }

        printf("\nALL REQUESTED D3D12 TESTS PASSED!\n");
        rc = 0;
    } while (false);

    if (fenceEvent) CloseHandle(fenceEvent);
    safe_release(fence);
    safe_release(cmd);
    safe_release(alloc);
    safe_release(queue);
    safe_release(dev);
    safe_release(adapter);
    safe_release(factory);
    return rc;
}
