// SPDX-License-Identifier: MIT
// epivkprobe: Standalone Windows ARM64 Vulkan 1.3 triangle test directly loading Mesa Turnip (vulkan_freedreno.dll).
// Proves real SPIR-V -> NIR -> ir3 -> PM4 IB1 -> Adreno 642L 3D rendering on Epinephrine WDDM 2.3.

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define VK_NO_PROTOTYPES
#define VK_USE_PLATFORM_WIN32_KHR
#include <vulkan/vulkan.h>

#include "tri_vert_spv.h"
#include "tri_spin_vert_spv.h"
#include "tri_frag_spv.h"

typedef PFN_vkVoidFunction (VKAPI_PTR *PFN_vk_icdGetInstanceProcAddr)(VkInstance, const char *);
typedef VkResult (VKAPI_PTR *PFN_vk_icdNegotiateLoaderICDInterfaceVersion)(uint32_t *);

static int fail_vk(const char *what, VkResult r)
{
    printf("FAIL: %s -> VkResult=%d\n", what, (int)r);
    fflush(stdout);
    return 1;
}

static uint32_t find_mem_type(const VkPhysicalDeviceMemoryProperties *mp,
                              uint32_t typeBits, VkMemoryPropertyFlags req)
{
    for (uint32_t i = 0; i < mp->memoryTypeCount; ++i) {
        if ((typeBits & (1u << i)) && (mp->memoryTypes[i].propertyFlags & req) == req)
            return i;
    }
    return UINT32_MAX;
}

static void save_ppm(const char *path, const uint32_t *bgra, int w, int h)
{
    FILE *f = fopen(path, "wb");
    if (!f) return;
    fprintf(f, "P6\n%d %d\n255\n", w, h);
    for (int i = 0; i < w * h; ++i) {
        uint32_t p = bgra[i];
        uint8_t rgb[3] = {
            (uint8_t)((p >> 16) & 0xFFu),
            (uint8_t)((p >> 8) & 0xFFu),
            (uint8_t)(p & 0xFFu),
        };
        fwrite(rgb, 1, 3, f);
    }
    fclose(f);
}

static int verify_triangle(const uint32_t *px, int w, int h, int round)
{
    const float x0 = 128.0f, y0 = 64.0f;   // Red
    const float x1 = 192.0f, y1 = 192.0f;  // Green
    const float x2 = 64.0f,  y2 = 192.0f;  // Blue
    const float area = (x1 - x0) * (y2 - y0) - (y1 - y0) * (x2 - x0); // positive (+16384)

    const uint32_t expected_bg = 0xFF102040u; // BGRA8: B=0x40, G=0x20, R=0x10, A=0xFF
    uint32_t sentinel_left = 0;
    uint32_t bg_ok = 0, bg_bad = 0;
    uint32_t in_ok = 0, in_bad = 0;
    int max_err_b = 0, max_err_g = 0, max_err_r = 0;
    uint32_t first_bad_x = 0, first_bad_y = 0, first_bad_got = 0, first_bad_exp = 0;

    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            uint32_t got = px[y * w + x];
            if (got == 0xDEADBEEFu) {
                ++sentinel_left;
            }
            float cx = (float)x + 0.5f;
            float cy = (float)y + 0.5f;
            float w0 = ((x1 - cx) * (y2 - cy) - (y1 - cy) * (x2 - cx)) / area;
            float w1 = ((x2 - cx) * (y0 - cy) - (y2 - cy) * (x0 - cx)) / area;
            float w2 = 1.0f - w0 - w1;

            // Core interior (away from 1.5px raster edge)
            if (w0 > 0.02f && w1 > 0.02f && w2 > 0.02f) {
                int exp_r = (int)lroundf(w0 * 255.0f);
                int exp_g = (int)lroundf(w1 * 255.0f);
                int exp_b = (int)lroundf(w2 * 255.0f);
                int got_b = (int)(got & 0xFFu);
                int got_g = (int)((got >> 8) & 0xFFu);
                int got_r = (int)((got >> 16) & 0xFFu);
                int got_a = (int)((got >> 24) & 0xFFu);
                int eb = abs(got_b - exp_b);
                int eg = abs(got_g - exp_g);
                int er = abs(got_r - exp_r);
                if (eb > max_err_b) max_err_b = eb;
                if (eg > max_err_g) max_err_g = eg;
                if (er > max_err_r) max_err_r = er;
                if (eb <= 2 && eg <= 2 && er <= 2 && got_a == 255) {
                    ++in_ok;
                } else {
                    if (in_bad == 0) {
                        first_bad_x = x; first_bad_y = y; first_bad_got = got;
                        first_bad_exp = 0xFF000000u | ((uint32_t)exp_r << 16) | ((uint32_t)exp_g << 8) | (uint32_t)exp_b;
                    }
                    ++in_bad;
                }
            } else if (w0 < -0.02f || w1 < -0.02f || w2 < -0.02f) {
                if (got == expected_bg) {
                    ++bg_ok;
                } else {
                    if (bg_bad == 0 && in_bad == 0) {
                        first_bad_x = x; first_bad_y = y; first_bad_got = got; first_bad_exp = expected_bg;
                    }
                    ++bg_bad;
                }
            }
        }
    }

    printf("round %d: bg_ok=%u bg_bad=%u in_ok=%u in_bad=%u sentinel=%u maxErr(B,G,R)=(%d,%d,%d)\n",
           round, bg_ok, bg_bad, in_ok, in_bad, sentinel_left, max_err_b, max_err_g, max_err_r);
    printf("  samples: corner(4,4)=0x%08X top(128,74)=0x%08X br(182,184)=0x%08X bl(74,184)=0x%08X center(128,149)=0x%08X\n",
           px[4 * w + 4], px[74 * w + 128], px[184 * w + 182], px[184 * w + 74], px[149 * w + 128]);
    if (in_bad > 0 || bg_bad > 0) {
        printf("  first_bad=(%u,%u) got=0x%08X exp=0x%08X\n",
               first_bad_x, first_bad_y, first_bad_got, first_bad_exp);
    }
    fflush(stdout);
    return (sentinel_left == 0 && bg_bad == 0 && in_bad == 0 && in_ok > 6000) ? 0 : 1;
}

static LRESULT CALLBACK wsi_wndproc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    if (msg == WM_DESTROY) {
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcA(hwnd, msg, wp, lp);
}

static int run_wsi_window(PFN_vk_icdGetInstanceProcAddr icd_gipa,
                          VkInstance inst, VkPhysicalDevice pdev, uint32_t gfxQf,
                          int frames, uint32_t winW, uint32_t winH)
{
#define LOAD_I(fn) auto p##fn = (PFN_vk##fn)icd_gipa(inst, "vk" #fn); if (!p##fn) { printf("FAIL: missing vk%s\n", #fn); return 1; }
    LOAD_I(CreateWin32SurfaceKHR)
    LOAD_I(DestroySurfaceKHR)
    LOAD_I(GetPhysicalDeviceSurfaceSupportKHR)
    LOAD_I(GetPhysicalDeviceSurfaceCapabilitiesKHR)
    LOAD_I(GetPhysicalDeviceSurfaceFormatsKHR)
    LOAD_I(CreateDevice)
    LOAD_I(GetDeviceProcAddr)
#undef LOAD_I

    HINSTANCE hInst = GetModuleHandleA(NULL);
    WNDCLASSA wc = {};
    wc.lpfnWndProc = wsi_wndproc;
    wc.hInstance = hInst;
    wc.lpszClassName = "EpiTurnipWsiClass";
    RegisterClassA(&wc);

    RECT rc = { 0, 0, (LONG)winW, (LONG)winH };
    AdjustWindowRect(&rc, WS_OVERLAPPEDWINDOW, FALSE);
    int sw = GetSystemMetrics(SM_CXSCREEN);
    int sh = GetSystemMetrics(SM_CYSCREEN);
    int wx = sw > (int)winW ? (sw - (int)winW) / 2 : 40;
    int wy = sh > (int)winH ? (sh - (int)winH) / 2 : 40;
    HWND hwnd = CreateWindowExA(WS_EX_TOPMOST, wc.lpszClassName,
                                "Akatsuki Mesa Turnip Vulkan 1.3 (Adreno 642L)",
                                WS_OVERLAPPEDWINDOW | WS_VISIBLE,
                                wx, wy, rc.right - rc.left, rc.bottom - rc.top,
                                NULL, NULL, hInst, NULL);
    if (!hwnd) { printf("FAIL: CreateWindowExA err=%lu\n", GetLastError()); return 1; }
    ShowWindow(hwnd, SW_SHOW);
    SetForegroundWindow(hwnd);
    UpdateWindow(hwnd);

    VkWin32SurfaceCreateInfoKHR sci = {};
    sci.sType = VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR;
    sci.hinstance = hInst;
    sci.hwnd = hwnd;
    VkSurfaceKHR surf = VK_NULL_HANDLE;
    VkResult r = pCreateWin32SurfaceKHR(inst, &sci, NULL, &surf);
    if (r != VK_SUCCESS) return fail_vk("vkCreateWin32SurfaceKHR", r);

    VkBool32 supported = VK_FALSE;
    r = pGetPhysicalDeviceSurfaceSupportKHR(pdev, gfxQf, surf, &supported);
    if (r != VK_SUCCESS || !supported) {
        printf("FAIL: surface support res=%d supported=%u\n", (int)r, (unsigned)supported);
        return 1;
    }
    VkSurfaceCapabilitiesKHR caps = {};
    r = pGetPhysicalDeviceSurfaceCapabilitiesKHR(pdev, surf, &caps);
    if (r != VK_SUCCESS) return fail_vk("vkGetPhysicalDeviceSurfaceCapabilitiesKHR", r);
    uint32_t fmtCount = 0;
    pGetPhysicalDeviceSurfaceFormatsKHR(pdev, surf, &fmtCount, NULL);
    VkSurfaceFormatKHR fmts[16] = {};
    if (fmtCount > 16) fmtCount = 16;
    pGetPhysicalDeviceSurfaceFormatsKHR(pdev, surf, &fmtCount, fmts);
    VkFormat scFmt = fmtCount ? fmts[0].format : VK_FORMAT_B8G8R8A8_UNORM;
    VkColorSpaceKHR scCs = fmtCount ? fmts[0].colorSpace : VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
    for (uint32_t i = 0; i < fmtCount; ++i) {
        if (fmts[i].format == VK_FORMAT_B8G8R8A8_UNORM) { scFmt = fmts[i].format; scCs = fmts[i].colorSpace; break; }
    }
    VkExtent2D ext = (caps.currentExtent.width != UINT32_MAX && caps.currentExtent.width > 0)
        ? caps.currentExtent : VkExtent2D{ winW, winH };
    printf("WSI surface OK: %ux%u fmt=%d (count=%u) minImages=%u\n",
           ext.width, ext.height, (int)scFmt, fmtCount, caps.minImageCount);

    float qprio = 1.0f;
    VkDeviceQueueCreateInfo qci = {};
    qci.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
    qci.queueFamilyIndex = gfxQf;
    qci.queueCount = 1;
    qci.pQueuePriorities = &qprio;
    const char *devExts[] = { VK_KHR_SWAPCHAIN_EXTENSION_NAME };
    VkDeviceCreateInfo dci = {};
    dci.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
    dci.queueCreateInfoCount = 1;
    dci.pQueueCreateInfos = &qci;
    dci.enabledExtensionCount = 1;
    dci.ppEnabledExtensionNames = devExts;
    VkDevice dev = VK_NULL_HANDLE;
    r = pCreateDevice(pdev, &dci, NULL, &dev);
    if (r != VK_SUCCESS) return fail_vk("vkCreateDevice(WSI)", r);

#define LOAD_D(fn) auto p##fn = (PFN_vk##fn)pGetDeviceProcAddr(dev, "vk" #fn); if (!p##fn) { printf("FAIL: missing dev vk%s\n", #fn); return 1; }
    LOAD_D(DestroyDevice)
    LOAD_D(GetDeviceQueue)
    LOAD_D(DeviceWaitIdle)
    LOAD_D(CreateSwapchainKHR)
    LOAD_D(DestroySwapchainKHR)
    LOAD_D(GetSwapchainImagesKHR)
    LOAD_D(AcquireNextImageKHR)
    LOAD_D(QueuePresentKHR)
    LOAD_D(CreateImageView)
    LOAD_D(DestroyImageView)
    LOAD_D(CreateRenderPass)
    LOAD_D(DestroyRenderPass)
    LOAD_D(CreateFramebuffer)
    LOAD_D(DestroyFramebuffer)
    LOAD_D(CreateShaderModule)
    LOAD_D(DestroyShaderModule)
    LOAD_D(CreatePipelineLayout)
    LOAD_D(DestroyPipelineLayout)
    LOAD_D(CreateGraphicsPipelines)
    LOAD_D(DestroyPipeline)
    LOAD_D(CreateCommandPool)
    LOAD_D(DestroyCommandPool)
    LOAD_D(AllocateCommandBuffers)
    LOAD_D(ResetCommandBuffer)
    LOAD_D(BeginCommandBuffer)
    LOAD_D(EndCommandBuffer)
    LOAD_D(CmdBeginRenderPass)
    LOAD_D(CmdEndRenderPass)
    LOAD_D(CmdBindPipeline)
    LOAD_D(CmdPushConstants)
    LOAD_D(CmdDraw)
    LOAD_D(CreateFence)
    LOAD_D(DestroyFence)
    LOAD_D(ResetFences)
    LOAD_D(WaitForFences)
    LOAD_D(CreateSemaphore)
    LOAD_D(DestroySemaphore)
    LOAD_D(QueueSubmit)
#undef LOAD_D

    VkQueue queue = VK_NULL_HANDLE;
    pGetDeviceQueue(dev, gfxQf, 0, &queue);

    uint32_t imgCount = caps.minImageCount < 2 ? 2 : caps.minImageCount;
    if (caps.maxImageCount > 0 && imgCount > caps.maxImageCount) imgCount = caps.maxImageCount;

    VkSwapchainCreateInfoKHR scci = {};
    scci.sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR;
    scci.surface = surf;
    scci.minImageCount = imgCount;
    scci.imageFormat = scFmt;
    scci.imageColorSpace = scCs;
    scci.imageExtent = ext;
    scci.imageArrayLayers = 1;
    scci.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    scci.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
    scci.preTransform = caps.currentTransform;
    scci.compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    scci.presentMode = VK_PRESENT_MODE_FIFO_KHR;
    scci.clipped = VK_TRUE;

    VkSwapchainKHR sc = VK_NULL_HANDLE;
    r = pCreateSwapchainKHR(dev, &scci, NULL, &sc);
    if (r != VK_SUCCESS) return fail_vk("vkCreateSwapchainKHR", r);

    uint32_t scImgCount = 0;
    pGetSwapchainImagesKHR(dev, sc, &scImgCount, NULL);
    VkImage scImgs[8] = {};
    if (scImgCount > 8) scImgCount = 8;
    pGetSwapchainImagesKHR(dev, sc, &scImgCount, scImgs);
    printf("vkCreateSwapchainKHR: OK (images=%u)\n", scImgCount);

    VkAttachmentDescription att = {};
    att.format = scFmt;
    att.samples = VK_SAMPLE_COUNT_1_BIT;
    att.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    att.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    att.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    att.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    att.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    att.finalLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
    VkAttachmentReference colRef = { 0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL };
    VkSubpassDescription subp = {};
    subp.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    subp.colorAttachmentCount = 1;
    subp.pColorAttachments = &colRef;
    VkRenderPassCreateInfo rpci = {};
    rpci.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
    rpci.attachmentCount = 1;
    rpci.pAttachments = &att;
    rpci.subpassCount = 1;
    rpci.pSubpasses = &subp;
    VkRenderPass rp = VK_NULL_HANDLE;
    r = pCreateRenderPass(dev, &rpci, NULL, &rp);
    if (r != VK_SUCCESS) return fail_vk("vkCreateRenderPass(WSI)", r);

    VkImageView views[8] = {};
    VkFramebuffer fbs[8] = {};
    for (uint32_t i = 0; i < scImgCount; ++i) {
        VkImageViewCreateInfo iv = {};
        iv.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
        iv.image = scImgs[i];
        iv.viewType = VK_IMAGE_VIEW_TYPE_2D;
        iv.format = scFmt;
        iv.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
        r = pCreateImageView(dev, &iv, NULL, &views[i]);
        if (r != VK_SUCCESS) return fail_vk("vkCreateImageView(WSI)", r);
        VkFramebufferCreateInfo fb = {};
        fb.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
        fb.renderPass = rp;
        fb.attachmentCount = 1;
        fb.pAttachments = &views[i];
        fb.width = ext.width;
        fb.height = ext.height;
        fb.layers = 1;
        r = pCreateFramebuffer(dev, &fb, NULL, &fbs[i]);
        if (r != VK_SUCCESS) return fail_vk("vkCreateFramebuffer(WSI)", r);
    }

    VkShaderModuleCreateInfo vsmci = { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0, sizeof(tri_spin_vert_spv), tri_spin_vert_spv };
    VkShaderModuleCreateInfo fsmci = { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0, sizeof(tri_frag_spv), tri_frag_spv };
    VkShaderModule vsMod = VK_NULL_HANDLE, fsMod = VK_NULL_HANDLE;
    r = pCreateShaderModule(dev, &vsmci, NULL, &vsMod);
    if (r != VK_SUCCESS) return fail_vk("vkCreateShaderModule(spinVS)", r);
    r = pCreateShaderModule(dev, &fsmci, NULL, &fsMod);
    if (r != VK_SUCCESS) return fail_vk("vkCreateShaderModule(spinFS)", r);

    VkPushConstantRange pcr = { VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof(float) };
    VkPipelineLayoutCreateInfo plci = {};
    plci.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    plci.pushConstantRangeCount = 1;
    plci.pPushConstantRanges = &pcr;
    VkPipelineLayout pipeLayout = VK_NULL_HANDLE;
    r = pCreatePipelineLayout(dev, &plci, NULL, &pipeLayout);
    if (r != VK_SUCCESS) return fail_vk("vkCreatePipelineLayout(WSI)", r);

    VkPipelineShaderStageCreateInfo stages[2] = {};
    stages[0] = { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, NULL, 0, VK_SHADER_STAGE_VERTEX_BIT, vsMod, "main", NULL };
    stages[1] = { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, NULL, 0, VK_SHADER_STAGE_FRAGMENT_BIT, fsMod, "main", NULL };
    VkPipelineVertexInputStateCreateInfo vi = { VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO };
    VkPipelineInputAssemblyStateCreateInfo ia = { VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO, NULL, 0, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, VK_FALSE };
    VkViewport vp = { 0.0f, 0.0f, (float)ext.width, (float)ext.height, 0.0f, 1.0f };
    VkRect2D scRect = { { 0, 0 }, ext };
    VkPipelineViewportStateCreateInfo vps = { VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, NULL, 0, 1, &vp, 1, &scRect };
    VkPipelineRasterizationStateCreateInfo ras = {};
    ras.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
    ras.polygonMode = VK_POLYGON_MODE_FILL;
    ras.cullMode = VK_CULL_MODE_NONE;
    ras.frontFace = VK_FRONT_FACE_CLOCKWISE;
    ras.lineWidth = 1.0f;
    VkPipelineMultisampleStateCreateInfo ms = { VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO, NULL, 0, VK_SAMPLE_COUNT_1_BIT };
    VkPipelineColorBlendAttachmentState cba = {};
    cba.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
    VkPipelineColorBlendStateCreateInfo cb = { VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO, NULL, 0, VK_FALSE, VK_LOGIC_OP_COPY, 1, &cba };
    VkGraphicsPipelineCreateInfo gpci = {};
    gpci.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
    gpci.stageCount = 2;
    gpci.pStages = stages;
    gpci.pVertexInputState = &vi;
    gpci.pInputAssemblyState = &ia;
    gpci.pViewportState = &vps;
    gpci.pRasterizationState = &ras;
    gpci.pMultisampleState = &ms;
    gpci.pColorBlendState = &cb;
    gpci.layout = pipeLayout;
    gpci.renderPass = rp;
    VkPipeline pipeline = VK_NULL_HANDLE;
    r = pCreateGraphicsPipelines(dev, VK_NULL_HANDLE, 1, &gpci, NULL, &pipeline);
    if (r != VK_SUCCESS) return fail_vk("vkCreateGraphicsPipelines(WSI)", r);

    VkCommandPoolCreateInfo cpci = { VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, NULL, VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, gfxQf };
    VkCommandPool pool = VK_NULL_HANDLE;
    r = pCreateCommandPool(dev, &cpci, NULL, &pool);
    if (r != VK_SUCCESS) return fail_vk("vkCreateCommandPool(WSI)", r);
    VkCommandBufferAllocateInfo cbai = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, NULL, pool, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1 };
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    r = pAllocateCommandBuffers(dev, &cbai, &cmd);
    if (r != VK_SUCCESS) return fail_vk("vkAllocateCommandBuffers(WSI)", r);

    VkFenceCreateInfo fci = { VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
    VkFence fence = VK_NULL_HANDLE;
    pCreateFence(dev, &fci, NULL, &fence);
    VkSemaphoreCreateInfo smci = { VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO };
    VkSemaphore imgAvail = VK_NULL_HANDLE, renderDone = VK_NULL_HANDLE;
    pCreateSemaphore(dev, &smci, NULL, &imgAvail);
    pCreateSemaphore(dev, &smci, NULL, &renderDone);

    LARGE_INTEGER tStart = {}, tEnd = {}, freq = {};
    QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&tStart);

    int presented = 0;
    for (int f = 0; f < frames; ++f) {
        MSG msg = {};
        while (PeekMessageA(&msg, NULL, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageA(&msg);
        }
        uint32_t idx = 0;
        r = pAcquireNextImageKHR(dev, sc, 5000000000ull, imgAvail, VK_NULL_HANDLE, &idx);
        if (r != VK_SUCCESS && r != VK_SUBOPTIMAL_KHR) return fail_vk("vkAcquireNextImageKHR", r);

        pResetCommandBuffer(cmd, 0);
        pResetFences(dev, 1, &fence);
        VkCommandBufferBeginInfo bi = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, NULL, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT };
        pBeginCommandBuffer(cmd, &bi);

        VkClearValue clearVal = {};
        clearVal.color.float32[0] = 0.05f;
        clearVal.color.float32[1] = 0.08f;
        clearVal.color.float32[2] = 0.16f;
        clearVal.color.float32[3] = 1.0f;
        VkRenderPassBeginInfo rpbi = { VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO, NULL, rp, fbs[idx], { { 0, 0 }, ext }, 1, &clearVal };
        pCmdBeginRenderPass(cmd, &rpbi, VK_SUBPASS_CONTENTS_INLINE);
        pCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
        float angle = (float)f * 0.03f;
        pCmdPushConstants(cmd, pipeLayout, VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof(float), &angle);
        pCmdDraw(cmd, 3, 1, 0, 0);
        pCmdEndRenderPass(cmd);
        pEndCommandBuffer(cmd);

        VkPipelineStageFlags waitStage = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
        VkSubmitInfo si = {};
        si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
        si.waitSemaphoreCount = 1;
        si.pWaitSemaphores = &imgAvail;
        si.pWaitDstStageMask = &waitStage;
        si.commandBufferCount = 1;
        si.pCommandBuffers = &cmd;
        si.signalSemaphoreCount = 1;
        si.pSignalSemaphores = &renderDone;
        r = pQueueSubmit(queue, 1, &si, fence);
        if (r != VK_SUCCESS) return fail_vk("vkQueueSubmit(WSI)", r);

        VkPresentInfoKHR pi = {};
        pi.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR;
        pi.waitSemaphoreCount = 1;
        pi.pWaitSemaphores = &renderDone;
        pi.swapchainCount = 1;
        pi.pSwapchains = &sc;
        pi.pImageIndices = &idx;
        r = pQueuePresentKHR(queue, &pi);
        if (r != VK_SUCCESS && r != VK_SUBOPTIMAL_KHR) return fail_vk("vkQueuePresentKHR", r);

        r = pWaitForFences(dev, 1, &fence, VK_TRUE, 5000000000ull);
        if (r != VK_SUCCESS) return fail_vk("vkWaitForFences(WSI)", r);
        ++presented;
    }
    QueryPerformanceCounter(&tEnd);
    double sec = freq.QuadPart ? (double)(tEnd.QuadPart - tStart.QuadPart) / (double)freq.QuadPart : 1.0;
    printf("PASS: WSI Win32 Swapchain presented %d/%d frames in %.2f s (%.1f FPS)\n",
           presented, frames, sec, sec > 0.0 ? (double)presented / sec : 0.0);

    pDeviceWaitIdle(dev);
    pDestroySemaphore(dev, renderDone, NULL);
    pDestroySemaphore(dev, imgAvail, NULL);
    pDestroyFence(dev, fence, NULL);
    pDestroyCommandPool(dev, pool, NULL);
    pDestroyPipeline(dev, pipeline, NULL);
    pDestroyPipelineLayout(dev, pipeLayout, NULL);
    pDestroyShaderModule(dev, fsMod, NULL);
    pDestroyShaderModule(dev, vsMod, NULL);
    for (uint32_t i = 0; i < scImgCount; ++i) {
        pDestroyFramebuffer(dev, fbs[i], NULL);
        pDestroyImageView(dev, views[i], NULL);
    }
    pDestroyRenderPass(dev, rp, NULL);
    pDestroySwapchainKHR(dev, sc, NULL);
    pDestroyDevice(dev, NULL);
    pDestroySurfaceKHR(inst, surf, NULL);
    DestroyWindow(hwnd);
    return 0;
}

int main(int argc, char **argv)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    setvbuf(stderr, NULL, _IONBF, 0);
    int rounds = 2;
    int window_frames = 0;
    uint32_t win_size = 720;
    const char *ppm_out = NULL;
    const char *dll_name = "vulkan_freedreno.dll";
    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--rounds") == 0 && i + 1 < argc) {
            rounds = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--window") == 0 && i + 1 < argc) {
            window_frames = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--size") == 0 && i + 1 < argc) {
            win_size = (uint32_t)atoi(argv[++i]);
        } else if (strcmp(argv[i], "--ppm") == 0 && i + 1 < argc) {
            ppm_out = argv[++i];
        } else if (strcmp(argv[i], "--dll") == 0 && i + 1 < argc) {
            dll_name = argv[++i];
        }
    }

    printf("epivkprobe: loading %s (rounds=%d, TU_DEBUG=%s)\n",
           dll_name, rounds, getenv("TU_DEBUG") ? getenv("TU_DEBUG") : "<unset>");
    fflush(stdout);

    HMODULE mod = LoadLibraryA(dll_name);
    if (!mod) {
        printf("FAIL: LoadLibraryA(%s) err=%lu\n", dll_name, GetLastError());
        return 1;
    }

    auto icd_neg = (PFN_vk_icdNegotiateLoaderICDInterfaceVersion)
        GetProcAddress(mod, "vk_icdNegotiateLoaderICDInterfaceVersion");
    auto icd_gipa = (PFN_vk_icdGetInstanceProcAddr)
        GetProcAddress(mod, "vk_icdGetInstanceProcAddr");
    if (!icd_gipa) {
        printf("FAIL: vk_icdGetInstanceProcAddr not found\n");
        return 1;
    }
    if (icd_neg) {
        uint32_t ver = 5;
        VkResult nr = icd_neg(&ver);
        printf("ICD negotiate: res=%d ver=%u\n", (int)nr, ver);
    }

    auto pCreateInstance = (PFN_vkCreateInstance)icd_gipa(VK_NULL_HANDLE, "vkCreateInstance");
    if (!pCreateInstance) {
        printf("FAIL: vkCreateInstance not found\n");
        return 1;
    }

    VkApplicationInfo app = {};
    app.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    app.pApplicationName = "epivkprobe";
    app.applicationVersion = VK_MAKE_VERSION(1, 0, 0);
    app.pEngineName = "Akatsuki";
    app.engineVersion = VK_MAKE_VERSION(1, 0, 0);
    app.apiVersion = VK_API_VERSION_1_3;

    const char *wsiExts[] = { VK_KHR_SURFACE_EXTENSION_NAME, VK_KHR_WIN32_SURFACE_EXTENSION_NAME };
    VkInstanceCreateInfo ici = {};
    ici.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    ici.pApplicationInfo = &app;
    if (window_frames > 0) {
        ici.enabledExtensionCount = 2;
        ici.ppEnabledExtensionNames = wsiExts;
    }

    VkInstance inst = VK_NULL_HANDLE;
    VkResult r = pCreateInstance(&ici, NULL, &inst);
    if (r != VK_SUCCESS) return fail_vk("vkCreateInstance", r);

#define LOAD_INST(fn) auto p##fn = (PFN_vk##fn)icd_gipa(inst, "vk" #fn); if (!p##fn) { printf("FAIL: missing vk%s\n", #fn); return 1; }
    LOAD_INST(DestroyInstance)
    LOAD_INST(EnumeratePhysicalDevices)
    LOAD_INST(GetPhysicalDeviceProperties)
    LOAD_INST(GetPhysicalDeviceMemoryProperties)
    LOAD_INST(GetPhysicalDeviceQueueFamilyProperties)
    LOAD_INST(CreateDevice)
    LOAD_INST(GetDeviceProcAddr)
#undef LOAD_INST

    uint32_t pdev_count = 0;
    r = pEnumeratePhysicalDevices(inst, &pdev_count, NULL);
    if (r != VK_SUCCESS || pdev_count == 0) {
        printf("FAIL: vkEnumeratePhysicalDevices res=%d count=%u\n", (int)r, pdev_count);
        return 1;
    }
    VkPhysicalDevice pdev = VK_NULL_HANDLE;
    uint32_t one = 1;
    r = pEnumeratePhysicalDevices(inst, &one, &pdev);
    if (r != VK_SUCCESS && r != VK_INCOMPLETE) return fail_vk("vkEnumeratePhysicalDevices(fetch)", r);

    VkPhysicalDeviceProperties props = {};
    pGetPhysicalDeviceProperties(pdev, &props);
    printf("GPU: '%s' api=%u.%u.%u driver=0x%X vendor=0x%04X device=0x%04X type=%u\n",
           props.deviceName,
           VK_API_VERSION_MAJOR(props.apiVersion),
           VK_API_VERSION_MINOR(props.apiVersion),
           VK_API_VERSION_PATCH(props.apiVersion),
           props.driverVersion, props.vendorID, props.deviceID, (unsigned)props.deviceType);

    VkPhysicalDeviceMemoryProperties memProps = {};
    pGetPhysicalDeviceMemoryProperties(pdev, &memProps);
    printf("Memory: heaps=%u types=%u (heap0=%llu MiB)\n",
           memProps.memoryHeapCount, memProps.memoryTypeCount,
           memProps.memoryHeapCount ? (unsigned long long)(memProps.memoryHeaps[0].size / (1024 * 1024)) : 0ull);

    uint32_t qfCount = 0;
    pGetPhysicalDeviceQueueFamilyProperties(pdev, &qfCount, NULL);
    VkQueueFamilyProperties qfProps[8] = {};
    if (qfCount > 8) qfCount = 8;
    pGetPhysicalDeviceQueueFamilyProperties(pdev, &qfCount, qfProps);
    uint32_t gfxQf = UINT32_MAX;
    for (uint32_t i = 0; i < qfCount; ++i) {
        if (qfProps[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) { gfxQf = i; break; }
    }
    if (gfxQf == UINT32_MAX) { printf("FAIL: no graphics queue family\n"); return 1; }
    printf("QueueFamily: gfx=%u count=%u flags=0x%X\n", gfxQf, qfProps[gfxQf].queueCount, qfProps[gfxQf].queueFlags);
    fflush(stdout);

    if (window_frames > 0) {
        int wr = run_wsi_window(icd_gipa, inst, pdev, gfxQf, window_frames, win_size, win_size);
        pDestroyInstance(inst, NULL);
        FreeLibrary(mod);
        return wr;
    }

    float qprio = 1.0f;
    VkDeviceQueueCreateInfo qci = {};
    qci.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
    qci.queueFamilyIndex = gfxQf;
    qci.queueCount = 1;
    qci.pQueuePriorities = &qprio;

    VkDeviceCreateInfo dci = {};
    dci.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
    dci.queueCreateInfoCount = 1;
    dci.pQueueCreateInfos = &qci;

    VkDevice dev = VK_NULL_HANDLE;
    r = pCreateDevice(pdev, &dci, NULL, &dev);
    if (r != VK_SUCCESS) return fail_vk("vkCreateDevice", r);
    printf("vkCreateDevice: OK\n");
    fflush(stdout);

#define LOAD_DEV(fn) auto p##fn = (PFN_vk##fn)pGetDeviceProcAddr(dev, "vk" #fn); if (!p##fn) { printf("FAIL: missing dev vk%s\n", #fn); return 1; }
    LOAD_DEV(DestroyDevice)
    LOAD_DEV(GetDeviceQueue)
    LOAD_DEV(DeviceWaitIdle)
    LOAD_DEV(CreateImage)
    LOAD_DEV(DestroyImage)
    LOAD_DEV(GetImageMemoryRequirements)
    LOAD_DEV(BindImageMemory)
    LOAD_DEV(CreateImageView)
    LOAD_DEV(DestroyImageView)
    LOAD_DEV(CreateBuffer)
    LOAD_DEV(DestroyBuffer)
    LOAD_DEV(GetBufferMemoryRequirements)
    LOAD_DEV(BindBufferMemory)
    LOAD_DEV(AllocateMemory)
    LOAD_DEV(FreeMemory)
    LOAD_DEV(MapMemory)
    LOAD_DEV(UnmapMemory)
    LOAD_DEV(CreateRenderPass)
    LOAD_DEV(DestroyRenderPass)
    LOAD_DEV(CreateFramebuffer)
    LOAD_DEV(DestroyFramebuffer)
    LOAD_DEV(CreateShaderModule)
    LOAD_DEV(DestroyShaderModule)
    LOAD_DEV(CreatePipelineLayout)
    LOAD_DEV(DestroyPipelineLayout)
    LOAD_DEV(CreateGraphicsPipelines)
    LOAD_DEV(DestroyPipeline)
    LOAD_DEV(CreateCommandPool)
    LOAD_DEV(DestroyCommandPool)
    LOAD_DEV(AllocateCommandBuffers)
    LOAD_DEV(ResetCommandBuffer)
    LOAD_DEV(BeginCommandBuffer)
    LOAD_DEV(EndCommandBuffer)
    LOAD_DEV(CmdBeginRenderPass)
    LOAD_DEV(CmdEndRenderPass)
    LOAD_DEV(CmdBindPipeline)
    LOAD_DEV(CmdDraw)
    LOAD_DEV(CmdCopyImageToBuffer)
    LOAD_DEV(CreateFence)
    LOAD_DEV(DestroyFence)
    LOAD_DEV(ResetFences)
    LOAD_DEV(WaitForFences)
    LOAD_DEV(QueueSubmit)
#undef LOAD_DEV

    VkQueue queue = VK_NULL_HANDLE;
    pGetDeviceQueue(dev, gfxQf, 0, &queue);

    const uint32_t W = 256, H = 256;
    const VkDeviceSize readbackBytes = (VkDeviceSize)W * H * 4;

    // 1. Color target image
    VkImageCreateInfo imci = {};
    imci.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    imci.imageType = VK_IMAGE_TYPE_2D;
    imci.format = VK_FORMAT_B8G8R8A8_UNORM;
    imci.extent = { W, H, 1 };
    imci.mipLevels = 1;
    imci.arrayLayers = 1;
    imci.samples = VK_SAMPLE_COUNT_1_BIT;
    imci.tiling = VK_IMAGE_TILING_OPTIMAL;
    imci.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    imci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    imci.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;

    VkImage img = VK_NULL_HANDLE;
    r = pCreateImage(dev, &imci, NULL, &img);
    if (r != VK_SUCCESS) return fail_vk("vkCreateImage", r);

    VkMemoryRequirements imgReq = {};
    pGetImageMemoryRequirements(dev, img, &imgReq);
    uint32_t imgMemType = find_mem_type(&memProps, imgReq.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (imgMemType == UINT32_MAX) { printf("FAIL: no image mem type\n"); return 1; }

    VkMemoryAllocateInfo imgAi = {};
    imgAi.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    imgAi.allocationSize = imgReq.size;
    imgAi.memoryTypeIndex = imgMemType;
    VkDeviceMemory imgMem = VK_NULL_HANDLE;
    r = pAllocateMemory(dev, &imgAi, NULL, &imgMem);
    if (r != VK_SUCCESS) return fail_vk("vkAllocateMemory(image)", r);
    r = pBindImageMemory(dev, img, imgMem, 0);
    if (r != VK_SUCCESS) return fail_vk("vkBindImageMemory", r);

    VkImageViewCreateInfo ivci = {};
    ivci.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    ivci.image = img;
    ivci.viewType = VK_IMAGE_VIEW_TYPE_2D;
    ivci.format = VK_FORMAT_B8G8R8A8_UNORM;
    ivci.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
    VkImageView imgView = VK_NULL_HANDLE;
    r = pCreateImageView(dev, &ivci, NULL, &imgView);
    if (r != VK_SUCCESS) return fail_vk("vkCreateImageView", r);

    // 2. Host-visible readback buffer
    VkBufferCreateInfo bci = {};
    bci.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    bci.size = readbackBytes;
    bci.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    bci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    VkBuffer rbBuf = VK_NULL_HANDLE;
    r = pCreateBuffer(dev, &bci, NULL, &rbBuf);
    if (r != VK_SUCCESS) return fail_vk("vkCreateBuffer", r);

    VkMemoryRequirements bufReq = {};
    pGetBufferMemoryRequirements(dev, rbBuf, &bufReq);
    uint32_t bufMemType = find_mem_type(&memProps, bufReq.memoryTypeBits,
                                        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    if (bufMemType == UINT32_MAX)
        bufMemType = find_mem_type(&memProps, bufReq.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT);
    if (bufMemType == UINT32_MAX) { printf("FAIL: no host-visible mem type\n"); return 1; }

    VkMemoryAllocateInfo bufAi = {};
    bufAi.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    bufAi.allocationSize = bufReq.size;
    bufAi.memoryTypeIndex = bufMemType;
    VkDeviceMemory rbMem = VK_NULL_HANDLE;
    r = pAllocateMemory(dev, &bufAi, NULL, &rbMem);
    if (r != VK_SUCCESS) return fail_vk("vkAllocateMemory(buffer)", r);
    r = pBindBufferMemory(dev, rbBuf, rbMem, 0);
    if (r != VK_SUCCESS) return fail_vk("vkBindBufferMemory", r);

    void *rbMap = NULL;
    r = pMapMemory(dev, rbMem, 0, readbackBytes, 0, &rbMap);
    if (r != VK_SUCCESS || !rbMap) return fail_vk("vkMapMemory", r);

    // 3. Render pass & framebuffer
    VkAttachmentDescription att = {};
    att.format = VK_FORMAT_B8G8R8A8_UNORM;
    att.samples = VK_SAMPLE_COUNT_1_BIT;
    att.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    att.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    att.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    att.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    att.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    att.finalLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;

    VkAttachmentReference colorRef = { 0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL };
    VkSubpassDescription subpass = {};
    subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    subpass.colorAttachmentCount = 1;
    subpass.pColorAttachments = &colorRef;

    VkSubpassDependency dep = {};
    dep.srcSubpass = 0;
    dep.dstSubpass = VK_SUBPASS_EXTERNAL;
    dep.srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    dep.dstStageMask = VK_PIPELINE_STAGE_TRANSFER_BIT;
    dep.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    dep.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;

    VkRenderPassCreateInfo rpci = {};
    rpci.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
    rpci.attachmentCount = 1;
    rpci.pAttachments = &att;
    rpci.subpassCount = 1;
    rpci.pSubpasses = &subpass;
    rpci.dependencyCount = 1;
    rpci.pDependencies = &dep;
    VkRenderPass rp = VK_NULL_HANDLE;
    r = pCreateRenderPass(dev, &rpci, NULL, &rp);
    if (r != VK_SUCCESS) return fail_vk("vkCreateRenderPass", r);

    VkFramebufferCreateInfo fbci = {};
    fbci.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
    fbci.renderPass = rp;
    fbci.attachmentCount = 1;
    fbci.pAttachments = &imgView;
    fbci.width = W;
    fbci.height = H;
    fbci.layers = 1;
    VkFramebuffer fb = VK_NULL_HANDLE;
    r = pCreateFramebuffer(dev, &fbci, NULL, &fb);
    if (r != VK_SUCCESS) return fail_vk("vkCreateFramebuffer", r);

    // 4. SPIR-V shaders -> Turnip NIR -> ir3!
    VkShaderModuleCreateInfo vsmci = {};
    vsmci.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
    vsmci.codeSize = sizeof(tri_vert_spv);
    vsmci.pCode = tri_vert_spv;
    VkShaderModule vsMod = VK_NULL_HANDLE;
    r = pCreateShaderModule(dev, &vsmci, NULL, &vsMod);
    if (r != VK_SUCCESS) return fail_vk("vkCreateShaderModule(VS)", r);

    VkShaderModuleCreateInfo fsmci = {};
    fsmci.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
    fsmci.codeSize = sizeof(tri_frag_spv);
    fsmci.pCode = tri_frag_spv;
    VkShaderModule fsMod = VK_NULL_HANDLE;
    r = pCreateShaderModule(dev, &fsmci, NULL, &fsMod);
    if (r != VK_SUCCESS) return fail_vk("vkCreateShaderModule(FS)", r);

    VkPipelineLayoutCreateInfo plci = {};
    plci.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    VkPipelineLayout pipeLayout = VK_NULL_HANDLE;
    r = pCreatePipelineLayout(dev, &plci, NULL, &pipeLayout);
    if (r != VK_SUCCESS) return fail_vk("vkCreatePipelineLayout", r);

    VkPipelineShaderStageCreateInfo stages[2] = {};
    stages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
    stages[0].module = vsMod;
    stages[0].pName = "main";
    stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
    stages[1].module = fsMod;
    stages[1].pName = "main";

    VkPipelineVertexInputStateCreateInfo vi = {};
    vi.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;

    VkPipelineInputAssemblyStateCreateInfo ia = {};
    ia.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
    ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;

    VkViewport vp = { 0.0f, 0.0f, (float)W, (float)H, 0.0f, 1.0f };
    VkRect2D sc = { { 0, 0 }, { W, H } };
    VkPipelineViewportStateCreateInfo vps = {};
    vps.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
    vps.viewportCount = 1;
    vps.pViewports = &vp;
    vps.scissorCount = 1;
    vps.pScissors = &sc;

    VkPipelineRasterizationStateCreateInfo ras = {};
    ras.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
    ras.polygonMode = VK_POLYGON_MODE_FILL;
    ras.cullMode = VK_CULL_MODE_NONE;
    ras.frontFace = VK_FRONT_FACE_CLOCKWISE;
    ras.lineWidth = 1.0f;

    VkPipelineMultisampleStateCreateInfo ms = {};
    ms.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
    ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;

    VkPipelineColorBlendAttachmentState cba = {};
    cba.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                         VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
    VkPipelineColorBlendStateCreateInfo cb = {};
    cb.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
    cb.attachmentCount = 1;
    cb.pAttachments = &cba;

    VkGraphicsPipelineCreateInfo gpci = {};
    gpci.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
    gpci.stageCount = 2;
    gpci.pStages = stages;
    gpci.pVertexInputState = &vi;
    gpci.pInputAssemblyState = &ia;
    gpci.pViewportState = &vps;
    gpci.pRasterizationState = &ras;
    gpci.pMultisampleState = &ms;
    gpci.pColorBlendState = &cb;
    gpci.layout = pipeLayout;
    gpci.renderPass = rp;
    gpci.subpass = 0;

    printf("Compiling SPIR-V -> NIR -> ir3 graphics pipeline...\n");
    fflush(stdout);
    VkPipeline pipeline = VK_NULL_HANDLE;
    r = pCreateGraphicsPipelines(dev, VK_NULL_HANDLE, 1, &gpci, NULL, &pipeline);
    if (r != VK_SUCCESS) return fail_vk("vkCreateGraphicsPipelines", r);
    printf("vkCreateGraphicsPipelines: OK!\n");
    fflush(stdout);

    // 5. Command pool, buffer, fence
    VkCommandPoolCreateInfo cpci = {};
    cpci.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    cpci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    cpci.queueFamilyIndex = gfxQf;
    VkCommandPool cmdPool = VK_NULL_HANDLE;
    r = pCreateCommandPool(dev, &cpci, NULL, &cmdPool);
    if (r != VK_SUCCESS) return fail_vk("vkCreateCommandPool", r);

    VkCommandBufferAllocateInfo cbai = {};
    cbai.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    cbai.commandPool = cmdPool;
    cbai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    cbai.commandBufferCount = 1;
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    r = pAllocateCommandBuffers(dev, &cbai, &cmd);
    if (r != VK_SUCCESS) return fail_vk("vkAllocateCommandBuffers", r);

    VkFenceCreateInfo fci = {};
    fci.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
    VkFence fence = VK_NULL_HANDLE;
    r = pCreateFence(dev, &fci, NULL, &fence);
    if (r != VK_SUCCESS) return fail_vk("vkCreateFence", r);

    int total_fail = 0;
    for (int round = 0; round < rounds; ++round) {
        // Fill readback buffer with sentinel 0xDEADBEEF
        uint32_t *px = (uint32_t *)rbMap;
        for (uint32_t i = 0; i < W * H; ++i) px[i] = 0xDEADBEEFu;

        r = pResetCommandBuffer(cmd, 0);
        if (r != VK_SUCCESS) return fail_vk("vkResetCommandBuffer", r);
        r = pResetFences(dev, 1, &fence);
        if (r != VK_SUCCESS) return fail_vk("vkResetFences", r);

        VkCommandBufferBeginInfo bi = {};
        bi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
        bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        r = pBeginCommandBuffer(cmd, &bi);
        if (r != VK_SUCCESS) return fail_vk("vkBeginCommandBuffer", r);

        VkClearValue clearVal = {};
        clearVal.color.float32[0] = 16.0f / 255.0f; // R=0x10
        clearVal.color.float32[1] = 32.0f / 255.0f; // G=0x20
        clearVal.color.float32[2] = 64.0f / 255.0f; // B=0x40
        clearVal.color.float32[3] = 1.0f;           // A=0xFF

        VkRenderPassBeginInfo rpbi = {};
        rpbi.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
        rpbi.renderPass = rp;
        rpbi.framebuffer = fb;
        rpbi.renderArea = { { 0, 0 }, { W, H } };
        rpbi.clearValueCount = 1;
        rpbi.pClearValues = &clearVal;

        pCmdBeginRenderPass(cmd, &rpbi, VK_SUBPASS_CONTENTS_INLINE);
        pCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
        pCmdDraw(cmd, 3, 1, 0, 0);
        pCmdEndRenderPass(cmd);

        VkBufferImageCopy copy = {};
        copy.bufferOffset = 0;
        copy.bufferRowLength = 0;
        copy.bufferImageHeight = 0;
        copy.imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
        copy.imageOffset = { 0, 0, 0 };
        copy.imageExtent = { W, H, 1 };
        pCmdCopyImageToBuffer(cmd, img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, rbBuf, 1, &copy);

        r = pEndCommandBuffer(cmd);
        if (r != VK_SUCCESS) return fail_vk("vkEndCommandBuffer", r);

        VkSubmitInfo si = {};
        si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
        si.commandBufferCount = 1;
        si.pCommandBuffers = &cmd;

        LARGE_INTEGER t0 = {}, t1 = {}, freq = {};
        QueryPerformanceFrequency(&freq);
        QueryPerformanceCounter(&t0);

        r = pQueueSubmit(queue, 1, &si, fence);
        if (r != VK_SUCCESS) return fail_vk("vkQueueSubmit", r);

        r = pWaitForFences(dev, 1, &fence, VK_TRUE, 5000000000ull);
        QueryPerformanceCounter(&t1);
        if (r != VK_SUCCESS) return fail_vk("vkWaitForFences", r);

        double ms = freq.QuadPart ? (double)(t1.QuadPart - t0.QuadPart) * 1000.0 / (double)freq.QuadPart : 0.0;
        printf("round %d: submit+wait OK (%.2f ms)\n", round, ms);

        if (round == 0 && ppm_out) {
            save_ppm(ppm_out, px, (int)W, (int)H);
            printf("  saved %s\n", ppm_out);
        }
        if (verify_triangle(px, (int)W, (int)H, round) != 0) {
            ++total_fail;
        }
    }

    pDeviceWaitIdle(dev);
    pUnmapMemory(dev, rbMem);
    pDestroyFence(dev, fence, NULL);
    pDestroyCommandPool(dev, cmdPool, NULL);
    pDestroyPipeline(dev, pipeline, NULL);
    pDestroyPipelineLayout(dev, pipeLayout, NULL);
    pDestroyShaderModule(dev, fsMod, NULL);
    pDestroyShaderModule(dev, vsMod, NULL);
    pDestroyFramebuffer(dev, fb, NULL);
    pDestroyRenderPass(dev, rp, NULL);
    pDestroyBuffer(dev, rbBuf, NULL);
    pFreeMemory(dev, rbMem, NULL);
    pDestroyImageView(dev, imgView, NULL);
    pDestroyImage(dev, img, NULL);
    pFreeMemory(dev, imgMem, NULL);
    pDestroyDevice(dev, NULL);
    pDestroyInstance(inst, NULL);
    FreeLibrary(mod);

    if (total_fail == 0) {
        printf("PASS: Mesa Turnip Vulkan 1.3 SPIR-V -> NIR -> ir3 -> Adreno 642L (%d/%d rounds)\n", rounds, rounds);
        return 0;
    }
    printf("FAIL: %d/%d rounds failed verification\n", total_fail, rounds);
    return 1;
}
