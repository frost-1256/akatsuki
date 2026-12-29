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

static const char *vk_format_name(VkFormat f)
{
    switch (f) {
    case VK_FORMAT_B8G8R8A8_UNORM: return "B8G8R8A8_UNORM";
    case VK_FORMAT_R8G8B8A8_UNORM: return "R8G8B8A8_UNORM";
    case VK_FORMAT_B8G8R8A8_SRGB:  return "B8G8R8A8_SRGB";
    case VK_FORMAT_R8G8B8A8_SRGB:  return "R8G8B8A8_SRGB";
    default: return "OTHER";
    }
}

static const char *vk_present_mode_name(VkPresentModeKHR m)
{
    switch (m) {
    case VK_PRESENT_MODE_IMMEDIATE_KHR:    return "IMMEDIATE";
    case VK_PRESENT_MODE_MAILBOX_KHR:      return "MAILBOX";
    case VK_PRESENT_MODE_FIFO_KHR:         return "FIFO";
    case VK_PRESENT_MODE_FIFO_RELAXED_KHR: return "FIFO_RELAXED";
    default: return "OTHER";
    }
}

static void pump_messages(void)
{
    MSG msg = {};
    while (PeekMessageA(&msg, NULL, 0, 0, PM_REMOVE)) {
        TranslateMessage(&msg);
        DispatchMessageA(&msg);
    }
}

static int resize_client_window(HWND hwnd, uint32_t clientW, uint32_t clientH)
{
    RECT rc = { 0, 0, (LONG)clientW, (LONG)clientH };
    DWORD style = (DWORD)GetWindowLongA(hwnd, GWL_STYLE);
    DWORD exStyle = (DWORD)GetWindowLongA(hwnd, GWL_EXSTYLE);
    AdjustWindowRectEx(&rc, style, FALSE, exStyle);
    if (!SetWindowPos(hwnd, NULL, 0, 0, rc.right - rc.left, rc.bottom - rc.top,
                      SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE)) {
        printf("FAIL: SetWindowPos(%ux%u) err=%lu\n", clientW, clientH, GetLastError());
        return 1;
    }
    pump_messages();
    return 0;
}

static int run_wsi_test(PFN_vk_icdGetInstanceProcAddr gipa,
                        VkInstance inst, VkPhysicalDevice pdev, uint32_t gfxQf)
{
#define LOAD_I(fn) auto p##fn = (PFN_vk##fn)gipa(inst, "vk" #fn); if (!p##fn) { printf("FAIL: missing vk%s\n", #fn); return 1; }
    LOAD_I(GetPhysicalDeviceProperties2)
    LOAD_I(CreateWin32SurfaceKHR)
    LOAD_I(DestroySurfaceKHR)
    LOAD_I(GetPhysicalDeviceSurfaceSupportKHR)
    LOAD_I(GetPhysicalDeviceSurfaceCapabilitiesKHR)
    LOAD_I(GetPhysicalDeviceSurfaceFormatsKHR)
    LOAD_I(GetPhysicalDeviceSurfacePresentModesKHR)
    LOAD_I(CreateDevice)
    LOAD_I(GetDeviceProcAddr)
#undef LOAD_I

    /* 1. Verify VkPhysicalDeviceIDProperties (deviceLUIDValid + non-zero deviceLUID) */
    VkPhysicalDeviceIDProperties idProps = {};
    idProps.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES;
    VkPhysicalDeviceProperties2 props2 = {};
    props2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
    props2.pNext = &idProps;
    pGetPhysicalDeviceProperties2(pdev, &props2);

    bool luid_nonzero = false;
    for (uint32_t i = 0; i < VK_LUID_SIZE; ++i) {
        if (idProps.deviceLUID[i] != 0) luid_nonzero = true;
    }
    LUID luidVal = {};
    memcpy(&luidVal, idProps.deviceLUID, sizeof(luidVal));
    printf("[WSI-TEST 1/4] deviceLUIDValid=%u deviceNodeMask=0x%X LUID=%08lX:%08lX bytes=%02X%02X%02X%02X%02X%02X%02X%02X\n",
           (unsigned)idProps.deviceLUIDValid, idProps.deviceNodeMask,
           (unsigned long)luidVal.HighPart, (unsigned long)luidVal.LowPart,
           idProps.deviceLUID[0], idProps.deviceLUID[1], idProps.deviceLUID[2], idProps.deviceLUID[3],
           idProps.deviceLUID[4], idProps.deviceLUID[5], idProps.deviceLUID[6], idProps.deviceLUID[7]);
    if (idProps.deviceLUIDValid != VK_TRUE || !luid_nonzero || idProps.deviceNodeMask == 0) {
        printf("FAIL: invalid or zero deviceLUID (valid=%u nonzero=%d nodeMask=0x%X)\n",
               (unsigned)idProps.deviceLUIDValid, (int)luid_nonzero, idProps.deviceNodeMask);
        return 1;
    }

    /* Create real Win32 HWND + VkSurfaceKHR */
    HINSTANCE hInst = GetModuleHandleA(NULL);
    const char *clsName = "EpiTurnipWsiTestClass";
    WNDCLASSA wc = {};
    wc.lpfnWndProc = wsi_wndproc;
    wc.hInstance = hInst;
    wc.lpszClassName = clsName;
    RegisterClassA(&wc);

    const uint32_t initW = 640, initH = 480;
    RECT rc = { 0, 0, (LONG)initW, (LONG)initH };
    AdjustWindowRect(&rc, WS_OVERLAPPEDWINDOW, FALSE);
    HWND hwnd = CreateWindowExA(WS_EX_TOPMOST, clsName,
                                "Akatsuki Turnip WSI Verification",
                                WS_OVERLAPPEDWINDOW | WS_VISIBLE,
                                40, 40, rc.right - rc.left, rc.bottom - rc.top,
                                NULL, NULL, hInst, NULL);
    if (!hwnd) {
        printf("FAIL: CreateWindowExA err=%lu\n", GetLastError());
        UnregisterClassA(clsName, hInst);
        return 1;
    }
    ShowWindow(hwnd, SW_SHOW);
    SetForegroundWindow(hwnd);
    UpdateWindow(hwnd);
    pump_messages();

    VkWin32SurfaceCreateInfoKHR sci = {};
    sci.sType = VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR;
    sci.hinstance = hInst;
    sci.hwnd = hwnd;
    VkSurfaceKHR surf = VK_NULL_HANDLE;
    VkResult r = pCreateWin32SurfaceKHR(inst, &sci, NULL, &surf);
    if (r != VK_SUCCESS) {
        DestroyWindow(hwnd);
        UnregisterClassA(clsName, hInst);
        return fail_vk("vkCreateWin32SurfaceKHR", r);
    }

    VkBool32 supported = VK_FALSE;
    r = pGetPhysicalDeviceSurfaceSupportKHR(pdev, gfxQf, surf, &supported);
    if (r != VK_SUCCESS || !supported) {
        printf("FAIL: surface support res=%d supported=%u\n", (int)r, (unsigned)supported);
        pDestroySurfaceKHR(inst, surf, NULL);
        DestroyWindow(hwnd);
        UnregisterClassA(clsName, hInst);
        return 1;
    }

    /* 2. Verify surface formats */
    uint32_t fmtCount = 0;
    r = pGetPhysicalDeviceSurfaceFormatsKHR(pdev, surf, &fmtCount, NULL);
    if (r != VK_SUCCESS || fmtCount == 0) {
        pDestroySurfaceKHR(inst, surf, NULL);
        DestroyWindow(hwnd);
        UnregisterClassA(clsName, hInst);
        return fail_vk("vkGetPhysicalDeviceSurfaceFormatsKHR(count)", r);
    }
    VkSurfaceFormatKHR fmts[64] = {};
    if (fmtCount > 64) fmtCount = 64;
    r = pGetPhysicalDeviceSurfaceFormatsKHR(pdev, surf, &fmtCount, fmts);
    if (r != VK_SUCCESS && r != VK_INCOMPLETE) {
        pDestroySurfaceKHR(inst, surf, NULL);
        DestroyWindow(hwnd);
        UnregisterClassA(clsName, hInst);
        return fail_vk("vkGetPhysicalDeviceSurfaceFormatsKHR", r);
    }

    bool has_bgra_unorm = false, has_rgba_unorm = false;
    bool has_bgra_srgb = false, has_rgba_srgb = false;
    printf("[WSI-TEST 2/4] Surface formats (%u):", fmtCount);
    for (uint32_t i = 0; i < fmtCount; ++i) {
        printf(" %s(%d)", vk_format_name(fmts[i].format), (int)fmts[i].format);
        if (fmts[i].format == VK_FORMAT_B8G8R8A8_UNORM) has_bgra_unorm = true;
        if (fmts[i].format == VK_FORMAT_R8G8B8A8_UNORM) has_rgba_unorm = true;
        if (fmts[i].format == VK_FORMAT_B8G8R8A8_SRGB)  has_bgra_srgb = true;
        if (fmts[i].format == VK_FORMAT_R8G8B8A8_SRGB)  has_rgba_srgb = true;
    }
    printf("\n");
    if (!has_bgra_unorm || !has_rgba_unorm || !has_bgra_srgb || !has_rgba_srgb) {
        printf("FAIL: missing required surface format (BGRA8=%d RGBA8=%d BGRA8_SRGB=%d RGBA8_SRGB=%d)\n",
               (int)has_bgra_unorm, (int)has_rgba_unorm, (int)has_bgra_srgb, (int)has_rgba_srgb);
        pDestroySurfaceKHR(inst, surf, NULL);
        DestroyWindow(hwnd);
        UnregisterClassA(clsName, hInst);
        return 1;
    }

    /* 3. Verify present modes */
    uint32_t pmCount = 0;
    r = pGetPhysicalDeviceSurfacePresentModesKHR(pdev, surf, &pmCount, NULL);
    if (r != VK_SUCCESS || pmCount == 0) {
        pDestroySurfaceKHR(inst, surf, NULL);
        DestroyWindow(hwnd);
        UnregisterClassA(clsName, hInst);
        return fail_vk("vkGetPhysicalDeviceSurfacePresentModesKHR(count)", r);
    }
    VkPresentModeKHR pms[16] = {};
    if (pmCount > 16) pmCount = 16;
    r = pGetPhysicalDeviceSurfacePresentModesKHR(pdev, surf, &pmCount, pms);
    if (r != VK_SUCCESS && r != VK_INCOMPLETE) {
        pDestroySurfaceKHR(inst, surf, NULL);
        DestroyWindow(hwnd);
        UnregisterClassA(clsName, hInst);
        return fail_vk("vkGetPhysicalDeviceSurfacePresentModesKHR", r);
    }

    bool has_fifo = false, has_mailbox = false, has_immediate = false;
    printf("[WSI-TEST 3/4] Present modes (%u):", pmCount);
    for (uint32_t i = 0; i < pmCount; ++i) {
        printf(" %s(%d)", vk_present_mode_name(pms[i]), (int)pms[i]);
        if (pms[i] == VK_PRESENT_MODE_FIFO_KHR)      has_fifo = true;
        if (pms[i] == VK_PRESENT_MODE_MAILBOX_KHR)   has_mailbox = true;
        if (pms[i] == VK_PRESENT_MODE_IMMEDIATE_KHR) has_immediate = true;
    }
    printf("\n");
    if (!has_fifo || !has_mailbox || !has_immediate) {
        printf("FAIL: missing required present mode (FIFO=%d MAILBOX=%d IMMEDIATE=%d)\n",
               (int)has_fifo, (int)has_mailbox, (int)has_immediate);
        pDestroySurfaceKHR(inst, surf, NULL);
        DestroyWindow(hwnd);
        UnregisterClassA(clsName, hInst);
        return 1;
    }

    /* 4. Create logical device & shared rendering resources */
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
    if (r != VK_SUCCESS) {
        pDestroySurfaceKHR(inst, surf, NULL);
        DestroyWindow(hwnd);
        UnregisterClassA(clsName, hInst);
        return fail_vk("vkCreateDevice(WSI-TEST)", r);
    }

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
    LOAD_D(CmdSetViewport)
    LOAD_D(CmdSetScissor)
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

    VkShaderModuleCreateInfo vsmci = { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0, sizeof(tri_spin_vert_spv), tri_spin_vert_spv };
    VkShaderModuleCreateInfo fsmci = { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0, sizeof(tri_frag_spv), tri_frag_spv };
    VkShaderModule vsMod = VK_NULL_HANDLE, fsMod = VK_NULL_HANDLE;
    r = pCreateShaderModule(dev, &vsmci, NULL, &vsMod);
    if (r != VK_SUCCESS) return fail_vk("vkCreateShaderModule(VS)", r);
    r = pCreateShaderModule(dev, &fsmci, NULL, &fsMod);
    if (r != VK_SUCCESS) return fail_vk("vkCreateShaderModule(FS)", r);

    VkPushConstantRange pcr = { VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof(float) };
    VkPipelineLayoutCreateInfo plci = {};
    plci.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    plci.pushConstantRangeCount = 1;
    plci.pPushConstantRanges = &pcr;
    VkPipelineLayout pipeLayout = VK_NULL_HANDLE;
    r = pCreatePipelineLayout(dev, &plci, NULL, &pipeLayout);
    if (r != VK_SUCCESS) return fail_vk("vkCreatePipelineLayout", r);

    VkCommandPoolCreateInfo cpci = { VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, NULL, VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, gfxQf };
    VkCommandPool pool = VK_NULL_HANDLE;
    r = pCreateCommandPool(dev, &cpci, NULL, &pool);
    if (r != VK_SUCCESS) return fail_vk("vkCreateCommandPool", r);
    VkCommandBufferAllocateInfo cbai = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, NULL, pool, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1 };
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    r = pAllocateCommandBuffers(dev, &cbai, &cmd);
    if (r != VK_SUCCESS) return fail_vk("vkAllocateCommandBuffers", r);

    VkFenceCreateInfo fci = { VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
    VkFence fence = VK_NULL_HANDLE;
    r = pCreateFence(dev, &fci, NULL, &fence);
    if (r != VK_SUCCESS) return fail_vk("vkCreateFence", r);
    VkSemaphoreCreateInfo smci = { VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO };
    VkSemaphore imgAvail = VK_NULL_HANDLE, renderDone = VK_NULL_HANDLE;
    r = pCreateSemaphore(dev, &smci, NULL, &imgAvail);
    if (r != VK_SUCCESS) return fail_vk("vkCreateSemaphore(imgAvail)", r);
    r = pCreateSemaphore(dev, &smci, NULL, &renderDone);
    if (r != VK_SUCCESS) return fail_vk("vkCreateSemaphore(renderDone)", r);

    struct SwapState {
        VkSwapchainKHR sc;
        VkRenderPass rp;
        VkPipeline pipe;
        VkImageView views[8];
        VkFramebuffer fbs[8];
        uint32_t imgCount;
        VkExtent2D ext;
        VkFormat fmt;
        VkPresentModeKHR mode;
    };

    auto destroy_swap = [&](SwapState &st) {
        pDeviceWaitIdle(dev);
        for (uint32_t i = 0; i < st.imgCount; ++i) {
            if (st.fbs[i]) pDestroyFramebuffer(dev, st.fbs[i], NULL);
            if (st.views[i]) pDestroyImageView(dev, st.views[i], NULL);
        }
        if (st.pipe) pDestroyPipeline(dev, st.pipe, NULL);
        if (st.rp) pDestroyRenderPass(dev, st.rp, NULL);
        if (st.sc) pDestroySwapchainKHR(dev, st.sc, NULL);
        memset(&st, 0, sizeof(st));
    };

    auto create_swap = [&](SwapState &st, VkFormat fmt, VkPresentModeKHR mode) -> VkResult {
        memset(&st, 0, sizeof(st));
        VkSurfaceCapabilitiesKHR caps = {};
        VkResult cr = pGetPhysicalDeviceSurfaceCapabilitiesKHR(pdev, surf, &caps);
        if (cr != VK_SUCCESS) return cr;
        if (caps.currentExtent.width == 0 || caps.currentExtent.height == 0)
            return VK_ERROR_OUT_OF_DATE_KHR;

        uint32_t imgCount = caps.minImageCount < 2 ? 2 : caps.minImageCount;
        if (caps.maxImageCount > 0 && imgCount > caps.maxImageCount) imgCount = caps.maxImageCount;

        VkSwapchainCreateInfoKHR scci = {};
        scci.sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR;
        scci.surface = surf;
        scci.minImageCount = imgCount;
        scci.imageFormat = fmt;
        scci.imageColorSpace = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
        scci.imageExtent = caps.currentExtent;
        scci.imageArrayLayers = 1;
        scci.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
        scci.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
        scci.preTransform = caps.currentTransform;
        scci.compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
        scci.presentMode = mode;
        scci.clipped = VK_TRUE;

        cr = pCreateSwapchainKHR(dev, &scci, NULL, &st.sc);
        if (cr != VK_SUCCESS) return cr;

        st.ext = caps.currentExtent;
        st.fmt = fmt;
        st.mode = mode;

        uint32_t scImgCount = 0;
        pGetSwapchainImagesKHR(dev, st.sc, &scImgCount, NULL);
        VkImage scImgs[8] = {};
        if (scImgCount > 8) scImgCount = 8;
        pGetSwapchainImagesKHR(dev, st.sc, &scImgCount, scImgs);
        st.imgCount = scImgCount;

        VkAttachmentDescription att = {};
        att.format = fmt;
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
        cr = pCreateRenderPass(dev, &rpci, NULL, &st.rp);
        if (cr != VK_SUCCESS) { destroy_swap(st); return cr; }

        VkPipelineShaderStageCreateInfo stages[2] = {};
        stages[0] = { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, NULL, 0, VK_SHADER_STAGE_VERTEX_BIT, vsMod, "main", NULL };
        stages[1] = { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, NULL, 0, VK_SHADER_STAGE_FRAGMENT_BIT, fsMod, "main", NULL };
        VkPipelineVertexInputStateCreateInfo vi = { VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO };
        VkPipelineInputAssemblyStateCreateInfo ia = { VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO, NULL, 0, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, VK_FALSE };
        VkPipelineViewportStateCreateInfo vps = { VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, NULL, 0, 1, NULL, 1, NULL };
        VkDynamicState dynStates[2] = { VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR };
        VkPipelineDynamicStateCreateInfo dyn = { VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO, NULL, 0, 2, dynStates };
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
        gpci.pDynamicState = &dyn;
        gpci.layout = pipeLayout;
        gpci.renderPass = st.rp;
        cr = pCreateGraphicsPipelines(dev, VK_NULL_HANDLE, 1, &gpci, NULL, &st.pipe);
        if (cr != VK_SUCCESS) { destroy_swap(st); return cr; }

        for (uint32_t i = 0; i < scImgCount; ++i) {
            VkImageViewCreateInfo iv = {};
            iv.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
            iv.image = scImgs[i];
            iv.viewType = VK_IMAGE_VIEW_TYPE_2D;
            iv.format = fmt;
            iv.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
            cr = pCreateImageView(dev, &iv, NULL, &st.views[i]);
            if (cr != VK_SUCCESS) { destroy_swap(st); return cr; }
            VkFramebufferCreateInfo fb = {};
            fb.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
            fb.renderPass = st.rp;
            fb.attachmentCount = 1;
            fb.pAttachments = &st.views[i];
            fb.width = st.ext.width;
            fb.height = st.ext.height;
            fb.layers = 1;
            cr = pCreateFramebuffer(dev, &fb, NULL, &st.fbs[i]);
            if (cr != VK_SUCCESS) { destroy_swap(st); return cr; }
        }
        return VK_SUCCESS;
    };

    auto render_frame = [&](SwapState &st, float angle, uint32_t resizeBeforePresentW, uint32_t resizeBeforePresentH) -> VkResult {
        pump_messages();
        uint32_t idx = 0;
        VkResult fr = pAcquireNextImageKHR(dev, st.sc, 5000000000ull, imgAvail, VK_NULL_HANDLE, &idx);
        if (fr != VK_SUCCESS && fr != VK_SUBOPTIMAL_KHR)
            return fr;

        pResetCommandBuffer(cmd, 0);
        pResetFences(dev, 1, &fence);
        VkCommandBufferBeginInfo bi = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, NULL, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT };
        pBeginCommandBuffer(cmd, &bi);

        VkClearValue clearVal = {};
        clearVal.color.float32[0] = 0.05f;
        clearVal.color.float32[1] = 0.08f;
        clearVal.color.float32[2] = 0.16f;
        clearVal.color.float32[3] = 1.0f;
        VkRenderPassBeginInfo rpbi = { VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO, NULL, st.rp, st.fbs[idx], { { 0, 0 }, st.ext }, 1, &clearVal };
        pCmdBeginRenderPass(cmd, &rpbi, VK_SUBPASS_CONTENTS_INLINE);
        VkViewport vp = { 0.0f, 0.0f, (float)st.ext.width, (float)st.ext.height, 0.0f, 1.0f };
        VkRect2D scRect = { { 0, 0 }, st.ext };
        pCmdSetViewport(cmd, 0, 1, &vp);
        pCmdSetScissor(cmd, 0, 1, &scRect);
        pCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, st.pipe);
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
        fr = pQueueSubmit(queue, 1, &si, fence);
        if (fr != VK_SUCCESS) return fr;

        if (resizeBeforePresentW > 0 && resizeBeforePresentH > 0) {
            if (resize_client_window(hwnd, resizeBeforePresentW, resizeBeforePresentH) != 0) {
                pWaitForFences(dev, 1, &fence, VK_TRUE, 5000000000ull);
                return VK_ERROR_UNKNOWN;
            }
        }

        VkPresentInfoKHR pi = {};
        pi.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR;
        pi.waitSemaphoreCount = 1;
        pi.pWaitSemaphores = &renderDone;
        pi.swapchainCount = 1;
        pi.pSwapchains = &st.sc;
        pi.pImageIndices = &idx;
        VkResult pr = pQueuePresentKHR(queue, &pi);

        VkResult wr = pWaitForFences(dev, 1, &fence, VK_TRUE, 5000000000ull);
        if (wr != VK_SUCCESS) return wr;
        return pr;
    };

    LARGE_INTEGER freq = {};
    QueryPerformanceFrequency(&freq);
    int test_fail = 0;
    SwapState sw = {};
    int swap_cycles = 0;

    /* Warmup 1 swapchain cycle so one-time GDI/DWM initialization does not skew handle delta */
    r = create_swap(sw, VK_FORMAT_B8G8R8A8_UNORM, VK_PRESENT_MODE_IMMEDIATE_KHR);
    if (r != VK_SUCCESS) return fail_vk("warmup create_swap", r);
    r = render_frame(sw, 0.0f, 0, 0);
    if (r != VK_SUCCESS && r != VK_SUBOPTIMAL_KHR) return fail_vk("warmup render_frame", r);
    destroy_swap(sw);
    pump_messages();

    DWORD gdi_before = GetGuiResources(GetCurrentProcess(), GR_GDIOBJECTS);

    /* 4a. 30 frames in FIFO */
    {
        r = create_swap(sw, VK_FORMAT_B8G8R8A8_UNORM, VK_PRESENT_MODE_FIFO_KHR);
        if (r != VK_SUCCESS) return fail_vk("FIFO create_swap", r);
        ++swap_cycles;
        LARGE_INTEGER t0 = {}, t1 = {};
        QueryPerformanceCounter(&t0);
        for (int f = 0; f < 30; ++f) {
            r = render_frame(sw, (float)f * 0.05f, 0, 0);
            if (r != VK_SUCCESS && r != VK_SUBOPTIMAL_KHR) {
                destroy_swap(sw);
                return fail_vk("FIFO render_frame", r);
            }
        }
        QueryPerformanceCounter(&t1);
        double sec = freq.QuadPart ? (double)(t1.QuadPart - t0.QuadPart) / (double)freq.QuadPart : 1.0;
        printf("[WSI-TEST 4a] FIFO (30 frames, %ux%u B8G8R8A8_UNORM): %.2f ms/frame (%.1f FPS)\n",
               sw.ext.width, sw.ext.height, (sec * 1000.0) / 30.0, sec > 0.0 ? 30.0 / sec : 0.0);
        destroy_swap(sw);
    }

    /* 4b. 60 frames in IMMEDIATE */
    {
        r = create_swap(sw, VK_FORMAT_B8G8R8A8_UNORM, VK_PRESENT_MODE_IMMEDIATE_KHR);
        if (r != VK_SUCCESS) return fail_vk("IMMEDIATE create_swap", r);
        ++swap_cycles;
        LARGE_INTEGER t0 = {}, t1 = {};
        QueryPerformanceCounter(&t0);
        for (int f = 0; f < 60; ++f) {
            r = render_frame(sw, (float)f * 0.05f, 0, 0);
            if (r != VK_SUCCESS && r != VK_SUBOPTIMAL_KHR) {
                destroy_swap(sw);
                return fail_vk("IMMEDIATE render_frame", r);
            }
        }
        QueryPerformanceCounter(&t1);
        double sec = freq.QuadPart ? (double)(t1.QuadPart - t0.QuadPart) / (double)freq.QuadPart : 1.0;
        printf("[WSI-TEST 4b] IMMEDIATE (60 frames, %ux%u B8G8R8A8_UNORM): %.2f ms/frame (%.1f FPS)\n",
               sw.ext.width, sw.ext.height, (sec * 1000.0) / 60.0, sec > 0.0 ? 60.0 / sec : 0.0);
        destroy_swap(sw);
    }

    /* 4c. 10 frames in MAILBOX with R8G8B8A8_SRGB */
    {
        r = create_swap(sw, VK_FORMAT_R8G8B8A8_SRGB, VK_PRESENT_MODE_MAILBOX_KHR);
        if (r != VK_SUCCESS) return fail_vk("MAILBOX create_swap", r);
        ++swap_cycles;
        LARGE_INTEGER t0 = {}, t1 = {};
        QueryPerformanceCounter(&t0);
        for (int f = 0; f < 10; ++f) {
            r = render_frame(sw, (float)f * 0.1f, 0, 0);
            if (r != VK_SUCCESS && r != VK_SUBOPTIMAL_KHR) {
                destroy_swap(sw);
                return fail_vk("MAILBOX render_frame", r);
            }
        }
        QueryPerformanceCounter(&t1);
        double sec = freq.QuadPart ? (double)(t1.QuadPart - t0.QuadPart) / (double)freq.QuadPart : 1.0;
        printf("[WSI-TEST 4c] MAILBOX (10 frames, %ux%u R8G8B8A8_SRGB): %.2f ms/frame (%.1f FPS)\n",
               sw.ext.width, sw.ext.height, (sec * 1000.0) / 10.0, sec > 0.0 ? 10.0 / sec : 0.0);
        destroy_swap(sw);
    }

    /* 4d. 10x resize stress test verifying VK_ERROR_OUT_OF_DATE_KHR + recreation on BGRA8 and RGBA8 */
    static const struct {
        uint32_t w;
        uint32_t h;
        VkFormat fmt;
        bool resize_before_present;
    } kResizes[10] = {
        { 517, 389, VK_FORMAT_B8G8R8A8_UNORM, false },
        { 720, 540, VK_FORMAT_B8G8R8A8_UNORM, true  },
        { 413, 311, VK_FORMAT_B8G8R8A8_UNORM, false },
        { 800, 600, VK_FORMAT_B8G8R8A8_UNORM, false },
        { 643, 481, VK_FORMAT_B8G8R8A8_UNORM, false },
        { 531, 401, VK_FORMAT_R8G8B8A8_UNORM, false },
        { 700, 525, VK_FORMAT_R8G8B8A8_UNORM, true  },
        { 485, 365, VK_FORMAT_R8G8B8A8_UNORM, false },
        { 768, 576, VK_FORMAT_R8G8B8A8_UNORM, false },
        { 640, 480, VK_FORMAT_R8G8B8A8_UNORM, false },
    };

    r = create_swap(sw, VK_FORMAT_B8G8R8A8_UNORM, VK_PRESENT_MODE_IMMEDIATE_KHR);
    if (r != VK_SUCCESS) return fail_vk("resize initial create_swap", r);
    ++swap_cycles;
    r = render_frame(sw, 0.0f, 0, 0);
    if (r != VK_SUCCESS && r != VK_SUBOPTIMAL_KHR) {
        destroy_swap(sw);
        return fail_vk("resize initial render_frame", r);
    }

    int ood_acquire_ok = 0, ood_present_ok = 0;
    for (int i = 0; i < 10; ++i) {
        if (kResizes[i].resize_before_present) {
            r = render_frame(sw, (float)i * 0.2f, kResizes[i].w, kResizes[i].h);
            if (r != VK_ERROR_OUT_OF_DATE_KHR) {
                printf("FAIL: resize[%d] before present expected VK_ERROR_OUT_OF_DATE_KHR, got %d\n", i, (int)r);
                destroy_swap(sw);
                return 1;
            }
            ++ood_present_ok;
        } else {
            if (resize_client_window(hwnd, kResizes[i].w, kResizes[i].h) != 0) {
                destroy_swap(sw);
                return 1;
            }
            uint32_t idx = 0;
            r = pAcquireNextImageKHR(dev, sw.sc, 5000000000ull, imgAvail, VK_NULL_HANDLE, &idx);
            if (r != VK_ERROR_OUT_OF_DATE_KHR) {
                printf("FAIL: resize[%d] acquire expected VK_ERROR_OUT_OF_DATE_KHR, got %d\n", i, (int)r);
                destroy_swap(sw);
                return 1;
            }
            ++ood_acquire_ok;
        }

        destroy_swap(sw);
        r = create_swap(sw, kResizes[i].fmt, VK_PRESENT_MODE_IMMEDIATE_KHR);
        if (r != VK_SUCCESS) {
            printf("FAIL: resize[%d] recreate (%ux%u %s) -> %d\n",
                   i, kResizes[i].w, kResizes[i].h, vk_format_name(kResizes[i].fmt), (int)r);
            return 1;
        }
        ++swap_cycles;

        for (int f = 0; f < 2; ++f) {
            r = render_frame(sw, (float)(i * 2 + f) * 0.1f, 0, 0);
            if (r != VK_SUCCESS && r != VK_SUBOPTIMAL_KHR) {
                printf("FAIL: resize[%d] post-recreate frame %d (%ux%u %s) -> %d\n",
                       i, f, sw.ext.width, sw.ext.height, vk_format_name(sw.fmt), (int)r);
                destroy_swap(sw);
                return 1;
            }
        }
    }
    destroy_swap(sw);
    pump_messages();
    printf("[WSI-TEST 4d] 10x resize stress OK (OUT_OF_DATE acquire=%d present=%d, BGRA8+RGBA8 recreated cleanly)\n",
           ood_acquire_ok, ood_present_ok);

    /* 4e. Verify zero GDI handle leaks */
    DWORD gdi_after = GetGuiResources(GetCurrentProcess(), GR_GDIOBJECTS);
    int gdi_delta = (int)gdi_after - (int)gdi_before;
    printf("[WSI-TEST 4e] GDI objects: before=%lu after=%lu delta=%d (swapchain cycles=%d)\n",
           (unsigned long)gdi_before, (unsigned long)gdi_after, gdi_delta, swap_cycles);
    if (gdi_delta != 0) {
        printf("FAIL: GDI handle leak detected (delta=%d)\n", gdi_delta);
        test_fail = 1;
    }

    pDeviceWaitIdle(dev);
    pDestroySemaphore(dev, renderDone, NULL);
    pDestroySemaphore(dev, imgAvail, NULL);
    pDestroyFence(dev, fence, NULL);
    pDestroyCommandPool(dev, pool, NULL);
    pDestroyPipelineLayout(dev, pipeLayout, NULL);
    pDestroyShaderModule(dev, fsMod, NULL);
    pDestroyShaderModule(dev, vsMod, NULL);
    pDestroyDevice(dev, NULL);
    pDestroySurfaceKHR(inst, surf, NULL);
    DestroyWindow(hwnd);
    UnregisterClassA(clsName, hInst);

    if (test_fail == 0) {
        printf("PASS: WSI verification (LUID + 4 formats + 3 present modes + FIFO/IMMEDIATE/MAILBOX + 10x resize + 0 GDI leaks)\n");
    }
    return test_fail;
}

static int run_sparse_test(PFN_vk_icdGetInstanceProcAddr gipa,
                           VkInstance inst, VkPhysicalDevice pdev,
                           const VkPhysicalDeviceMemoryProperties *memProps,
                           uint32_t gfxQf, uint32_t qfCount,
                           const VkQueueFamilyProperties *qfProps)
{
#define LOAD_I(fn) auto p##fn = (PFN_vk##fn)gipa(inst, "vk" #fn); if (!p##fn) { printf("FAIL: missing vk%s\n", #fn); return 1; }
    LOAD_I(GetPhysicalDeviceFeatures)
    LOAD_I(GetPhysicalDeviceFeatures2)
    LOAD_I(CreateDevice)
    LOAD_I(GetDeviceProcAddr)
#undef LOAD_I

    /* 1. Verify sparseBinding and bufferDeviceAddressCaptureReplay features */
    VkPhysicalDeviceFeatures feats = {};
    pGetPhysicalDeviceFeatures(pdev, &feats);

    VkPhysicalDeviceVulkan12Features vk12Feats = {};
    vk12Feats.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES;
    VkPhysicalDeviceFeatures2 feats2 = {};
    feats2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
    feats2.pNext = &vk12Feats;
    pGetPhysicalDeviceFeatures2(pdev, &feats2);

    printf("[SPARSE-TEST 1/4] sparseBinding=%u sparseResidencyBuffer=%u bufferDeviceAddress=%u bufferDeviceAddressCaptureReplay=%u\n",
           (unsigned)feats.sparseBinding,
           (unsigned)feats.sparseResidencyBuffer,
           (unsigned)vk12Feats.bufferDeviceAddress,
           (unsigned)vk12Feats.bufferDeviceAddressCaptureReplay);
    if (feats.sparseBinding != VK_TRUE) {
        printf("FAIL: physical device does not report sparseBinding == VK_TRUE\n");
        return 1;
    }
    if (vk12Feats.bufferDeviceAddressCaptureReplay != VK_TRUE) {
        printf("FAIL: physical device does not report bufferDeviceAddressCaptureReplay == VK_TRUE\n");
        return 1;
    }

    uint32_t sparseQf = UINT32_MAX;
    if (qfProps[gfxQf].queueFlags & VK_QUEUE_SPARSE_BINDING_BIT) {
        sparseQf = gfxQf;
    } else {
        for (uint32_t i = 0; i < qfCount; ++i) {
            if (qfProps[i].queueFlags & VK_QUEUE_SPARSE_BINDING_BIT) {
                sparseQf = i;
                break;
            }
        }
    }
    if (sparseQf == UINT32_MAX) {
        printf("FAIL: no queue family supports VK_QUEUE_SPARSE_BINDING_BIT\n");
        return 1;
    }
    printf("  queues: gfxQf=%u sparseQf=%u\n", gfxQf, sparseQf);

    float qprio = 1.0f;
    VkDeviceQueueCreateInfo qcis[2] = {};
    uint32_t qciCount = 1;
    qcis[0].sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
    qcis[0].queueFamilyIndex = gfxQf;
    qcis[0].queueCount = 1;
    qcis[0].pQueuePriorities = &qprio;
    if (sparseQf != gfxQf) {
        qcis[1].sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
        qcis[1].queueFamilyIndex = sparseQf;
        qcis[1].queueCount = 1;
        qcis[1].pQueuePriorities = &qprio;
        qciCount = 2;
    }

    VkPhysicalDeviceVulkan12Features enableVk12 = {};
    enableVk12.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES;
    enableVk12.bufferDeviceAddress = vk12Feats.bufferDeviceAddress;
    enableVk12.bufferDeviceAddressCaptureReplay = VK_TRUE;

    VkPhysicalDeviceFeatures enableFeats = {};
    enableFeats.sparseBinding = VK_TRUE;

    VkDeviceCreateInfo dci = {};
    dci.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
    dci.pNext = &enableVk12;
    dci.queueCreateInfoCount = qciCount;
    dci.pQueueCreateInfos = qcis;
    dci.pEnabledFeatures = &enableFeats;

    VkDevice dev = VK_NULL_HANDLE;
    VkResult r = pCreateDevice(pdev, &dci, NULL, &dev);
    if (r != VK_SUCCESS) return fail_vk("vkCreateDevice(sparse)", r);

#define LOAD_D(fn) auto p##fn = (PFN_vk##fn)pGetDeviceProcAddr(dev, "vk" #fn); if (!p##fn) { printf("FAIL: missing dev vk%s\n", #fn); pDestroyDevice(dev, NULL); return 1; }
    auto pDestroyDevice = (PFN_vkDestroyDevice)pGetDeviceProcAddr(dev, "vkDestroyDevice");
    if (!pDestroyDevice) { printf("FAIL: missing dev vkDestroyDevice\n"); return 1; }
    LOAD_D(GetDeviceQueue)
    LOAD_D(DeviceWaitIdle)
    LOAD_D(CreateBuffer)
    LOAD_D(DestroyBuffer)
    LOAD_D(GetBufferMemoryRequirements)
    LOAD_D(BindBufferMemory)
    LOAD_D(AllocateMemory)
    LOAD_D(FreeMemory)
    LOAD_D(MapMemory)
    LOAD_D(UnmapMemory)
    LOAD_D(CreateCommandPool)
    LOAD_D(DestroyCommandPool)
    LOAD_D(AllocateCommandBuffers)
    LOAD_D(ResetCommandBuffer)
    LOAD_D(BeginCommandBuffer)
    LOAD_D(EndCommandBuffer)
    LOAD_D(CmdFillBuffer)
    LOAD_D(CmdCopyBuffer)
    LOAD_D(CmdPipelineBarrier)
    LOAD_D(CreateFence)
    LOAD_D(DestroyFence)
    LOAD_D(ResetFences)
    LOAD_D(WaitForFences)
    LOAD_D(QueueSubmit)
    LOAD_D(QueueBindSparse)
#undef LOAD_D

    VkQueue gfxQueue = VK_NULL_HANDLE;
    VkQueue sparseQueue = VK_NULL_HANDLE;
    pGetDeviceQueue(dev, gfxQf, 0, &gfxQueue);
    pGetDeviceQueue(dev, sparseQf, 0, &sparseQueue);

    const VkDeviceSize kBufSize  = 256u * 1024u; // 256 KiB sparse buffer
    const VkDeviceSize kTileSize =  64u * 1024u; // 64 KiB tiles
    const VkDeviceSize kTile1Off = 128u * 1024u; // 128 KiB offset
    const uint32_t kDwordsPerTile = (uint32_t)(kTileSize / sizeof(uint32_t));
    const uint32_t kPat0 = 0x11223344u;
    const uint32_t kPat1 = 0x55667788u;

    /* 2. Create 256 KiB sparse buffer + two 64 KiB backing memory tiles + readback buffer */
    VkBufferCreateInfo sbci = {};
    sbci.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    sbci.flags = VK_BUFFER_CREATE_SPARSE_BINDING_BIT;
    sbci.size = kBufSize;
    sbci.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    sbci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;

    VkBuffer sparseBuf = VK_NULL_HANDLE;
    r = pCreateBuffer(dev, &sbci, NULL, &sparseBuf);
    if (r != VK_SUCCESS) return fail_vk("vkCreateBuffer(sparse)", r);

    VkMemoryRequirements sreq = {};
    pGetBufferMemoryRequirements(dev, sparseBuf, &sreq);
    printf("[SPARSE-TEST 2/4] sparseBuffer req: size=%llu align=%llu typeBits=0x%X\n",
           (unsigned long long)sreq.size, (unsigned long long)sreq.alignment, sreq.memoryTypeBits);
    if (sreq.alignment > kTileSize) {
        printf("FAIL: sparse buffer alignment %llu exceeds 64 KiB tile size\n",
               (unsigned long long)sreq.alignment);
        return 1;
    }

    uint32_t devMemType = find_mem_type(memProps, sreq.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (devMemType == UINT32_MAX) devMemType = find_mem_type(memProps, sreq.memoryTypeBits, 0);
    if (devMemType == UINT32_MAX) { printf("FAIL: no sparse memory type\n"); return 1; }

    VkDeviceMemory tileMem[2] = { VK_NULL_HANDLE, VK_NULL_HANDLE };
    for (int t = 0; t < 2; ++t) {
        VkMemoryAllocateInfo ai = {};
        ai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
        ai.allocationSize = kTileSize;
        ai.memoryTypeIndex = devMemType;
        r = pAllocateMemory(dev, &ai, NULL, &tileMem[t]);
        if (r != VK_SUCCESS) return fail_vk("vkAllocateMemory(sparse tile)", r);
    }

    VkBufferCreateInfo rbci = {};
    rbci.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    rbci.size = kBufSize;
    rbci.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    rbci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    VkBuffer rbBuf = VK_NULL_HANDLE;
    r = pCreateBuffer(dev, &rbci, NULL, &rbBuf);
    if (r != VK_SUCCESS) return fail_vk("vkCreateBuffer(readback)", r);

    VkMemoryRequirements rbreq = {};
    pGetBufferMemoryRequirements(dev, rbBuf, &rbreq);
    uint32_t rbMemType = find_mem_type(memProps, rbreq.memoryTypeBits,
                                       VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    if (rbMemType == UINT32_MAX)
        rbMemType = find_mem_type(memProps, rbreq.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT);
    if (rbMemType == UINT32_MAX) { printf("FAIL: no host-visible readback mem type\n"); return 1; }

    VkMemoryAllocateInfo rbai = {};
    rbai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    rbai.allocationSize = rbreq.size;
    rbai.memoryTypeIndex = rbMemType;
    VkDeviceMemory rbMem = VK_NULL_HANDLE;
    r = pAllocateMemory(dev, &rbai, NULL, &rbMem);
    if (r != VK_SUCCESS) return fail_vk("vkAllocateMemory(readback)", r);
    r = pBindBufferMemory(dev, rbBuf, rbMem, 0);
    if (r != VK_SUCCESS) return fail_vk("vkBindBufferMemory(readback)", r);

    void *rbMap = NULL;
    r = pMapMemory(dev, rbMem, 0, kBufSize, 0, &rbMap);
    if (r != VK_SUCCESS || !rbMap) return fail_vk("vkMapMemory(readback)", r);

    VkCommandPoolCreateInfo cpci = {};
    cpci.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    cpci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    cpci.queueFamilyIndex = gfxQf;
    VkCommandPool cmdPool = VK_NULL_HANDLE;
    r = pCreateCommandPool(dev, &cpci, NULL, &cmdPool);
    if (r != VK_SUCCESS) return fail_vk("vkCreateCommandPool(sparse)", r);

    VkCommandBufferAllocateInfo cbai = {};
    cbai.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    cbai.commandPool = cmdPool;
    cbai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    cbai.commandBufferCount = 1;
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    r = pAllocateCommandBuffers(dev, &cbai, &cmd);
    if (r != VK_SUCCESS) return fail_vk("vkAllocateCommandBuffers(sparse)", r);

    VkFenceCreateInfo fci = {};
    fci.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
    VkFence fence = VK_NULL_HANDLE;
    r = pCreateFence(dev, &fci, NULL, &fence);
    if (r != VK_SUCCESS) return fail_vk("vkCreateFence(sparse)", r);

    /* 3. Phase 1: bind tile 0 -> offset 0, tile 1 -> offset 128 KiB, fill on GPU, copy & verify */
    {
        VkSparseMemoryBind binds[2] = {};
        binds[0].resourceOffset = 0;
        binds[0].size = kTileSize;
        binds[0].memory = tileMem[0];
        binds[0].memoryOffset = 0;
        binds[1].resourceOffset = kTile1Off;
        binds[1].size = kTileSize;
        binds[1].memory = tileMem[1];
        binds[1].memoryOffset = 0;

        VkSparseBufferMemoryBindInfo bufBind = {};
        bufBind.buffer = sparseBuf;
        bufBind.bindCount = 2;
        bufBind.pBinds = binds;

        VkBindSparseInfo bsi = {};
        bsi.sType = VK_STRUCTURE_TYPE_BIND_SPARSE_INFO;
        bsi.bufferBindCount = 1;
        bsi.pBufferBinds = &bufBind;

        r = pQueueBindSparse(sparseQueue, 1, &bsi, fence);
        if (r != VK_SUCCESS) return fail_vk("vkQueueBindSparse(phase1)", r);
        r = pWaitForFences(dev, 1, &fence, VK_TRUE, 5000000000ull);
        if (r != VK_SUCCESS) return fail_vk("vkWaitForFences(bind1)", r);
        pResetFences(dev, 1, &fence);

        uint32_t *rb = (uint32_t *)rbMap;
        for (uint32_t i = 0; i < (uint32_t)(kBufSize / sizeof(uint32_t)); ++i) rb[i] = 0xDEADBEEFu;

        pResetCommandBuffer(cmd, 0);
        VkCommandBufferBeginInfo bi = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, NULL, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT };
        r = pBeginCommandBuffer(cmd, &bi);
        if (r != VK_SUCCESS) return fail_vk("vkBeginCommandBuffer(phase1)", r);

        pCmdFillBuffer(cmd, sparseBuf, 0, kTileSize, kPat0);
        pCmdFillBuffer(cmd, sparseBuf, kTile1Off, kTileSize, kPat1);

        VkMemoryBarrier mb = {};
        mb.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
        mb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        mb.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
        pCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                            0, 1, &mb, 0, NULL, 0, NULL);

        VkBufferCopy copies[2] = {};
        copies[0] = { 0, 0, kTileSize };
        copies[1] = { kTile1Off, kTile1Off, kTileSize };
        pCmdCopyBuffer(cmd, sparseBuf, rbBuf, 2, copies);

        r = pEndCommandBuffer(cmd);
        if (r != VK_SUCCESS) return fail_vk("vkEndCommandBuffer(phase1)", r);

        VkSubmitInfo si = { VK_STRUCTURE_TYPE_SUBMIT_INFO };
        si.commandBufferCount = 1;
        si.pCommandBuffers = &cmd;
        r = pQueueSubmit(gfxQueue, 1, &si, fence);
        if (r != VK_SUCCESS) return fail_vk("vkQueueSubmit(phase1)", r);
        r = pWaitForFences(dev, 1, &fence, VK_TRUE, 5000000000ull);
        if (r != VK_SUCCESS) return fail_vk("vkWaitForFences(phase1)", r);
        pResetFences(dev, 1, &fence);

        uint32_t bad0 = 0, bad1 = 0;
        const uint32_t *rbTile0 = rb;
        const uint32_t *rbTile1 = rb + (kTile1Off / sizeof(uint32_t));
        for (uint32_t i = 0; i < kDwordsPerTile; ++i) {
            if (rbTile0[i] != kPat0) ++bad0;
            if (rbTile1[i] != kPat1) ++bad1;
        }
        printf("[SPARSE-TEST 3/4] phase1 bind+fill+copy: tile0=0x%08X (bad=%u) tile1=0x%08X (bad=%u)\n",
               rbTile0[0], bad0, rbTile1[0], bad1);
        if (bad0 != 0 || bad1 != 0) {
            printf("FAIL: phase1 mismatch (bad0=%u bad1=%u)\n", bad0, bad1);
            return 1;
        }
    }

    /* 4. Phase 2: remap tile 1 -> offset 0 and unbind offset 128 KiB, copy offset 0 and verify 0x55667788 */
    {
        VkSparseMemoryBind binds[2] = {};
        binds[0].resourceOffset = 0;
        binds[0].size = kTileSize;
        binds[0].memory = tileMem[1];
        binds[0].memoryOffset = 0;
        binds[1].resourceOffset = kTile1Off;
        binds[1].size = kTileSize;
        binds[1].memory = VK_NULL_HANDLE;
        binds[1].memoryOffset = 0;

        VkSparseBufferMemoryBindInfo bufBind = {};
        bufBind.buffer = sparseBuf;
        bufBind.bindCount = 2;
        bufBind.pBinds = binds;

        VkBindSparseInfo bsi = {};
        bsi.sType = VK_STRUCTURE_TYPE_BIND_SPARSE_INFO;
        bsi.bufferBindCount = 1;
        bsi.pBufferBinds = &bufBind;

        r = pQueueBindSparse(sparseQueue, 1, &bsi, fence);
        if (r != VK_SUCCESS) return fail_vk("vkQueueBindSparse(phase2 remap+unbind)", r);
        r = pWaitForFences(dev, 1, &fence, VK_TRUE, 5000000000ull);
        if (r != VK_SUCCESS) return fail_vk("vkWaitForFences(bind2)", r);
        pResetFences(dev, 1, &fence);

        uint32_t *rb = (uint32_t *)rbMap;
        for (uint32_t i = 0; i < kDwordsPerTile; ++i) rb[i] = 0xDEADBEEFu;

        pResetCommandBuffer(cmd, 0);
        VkCommandBufferBeginInfo bi = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, NULL, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT };
        r = pBeginCommandBuffer(cmd, &bi);
        if (r != VK_SUCCESS) return fail_vk("vkBeginCommandBuffer(phase2)", r);

        VkBufferCopy copy0 = { 0, 0, kTileSize };
        pCmdCopyBuffer(cmd, sparseBuf, rbBuf, 1, &copy0);

        r = pEndCommandBuffer(cmd);
        if (r != VK_SUCCESS) return fail_vk("vkEndCommandBuffer(phase2)", r);

        VkSubmitInfo si = { VK_STRUCTURE_TYPE_SUBMIT_INFO };
        si.commandBufferCount = 1;
        si.pCommandBuffers = &cmd;
        r = pQueueSubmit(gfxQueue, 1, &si, fence);
        if (r != VK_SUCCESS) return fail_vk("vkQueueSubmit(phase2)", r);
        r = pWaitForFences(dev, 1, &fence, VK_TRUE, 5000000000ull);
        if (r != VK_SUCCESS) return fail_vk("vkWaitForFences(phase2)", r);

        uint32_t badRemap = 0;
        for (uint32_t i = 0; i < kDwordsPerTile; ++i) {
            if (rb[i] != kPat1) ++badRemap;
        }
        printf("[SPARSE-TEST 4/4] phase2 remap(tile1->off0)+unbind(off128K): off0=0x%08X (exp=0x%08X bad=%u)\n",
               rb[0], kPat1, badRemap);
        if (badRemap != 0) {
            printf("FAIL: phase2 remap mismatch (bad=%u first=0x%08X)\n", badRemap, rb[0]);
            return 1;
        }
    }

    pDeviceWaitIdle(dev);
    pUnmapMemory(dev, rbMem);
    pDestroyFence(dev, fence, NULL);
    pDestroyCommandPool(dev, cmdPool, NULL);
    pDestroyBuffer(dev, rbBuf, NULL);
    pFreeMemory(dev, rbMem, NULL);
    pDestroyBuffer(dev, sparseBuf, NULL);
    pFreeMemory(dev, tileMem[0], NULL);
    pFreeMemory(dev, tileMem[1], NULL);
    pDestroyDevice(dev, NULL);

    printf("PASS: Sparse VMA binding + GPU fill + remap + unbind + TLB flush (256 KiB sparse buffer, 64 KiB tiles)\n");
    return 0;
}

static int run_sparse_prr_test(PFN_vk_icdGetInstanceProcAddr gipa,
                               VkInstance inst, VkPhysicalDevice pdev,
                               const VkPhysicalDeviceMemoryProperties *memProps,
                               uint32_t gfxQf, uint32_t qfCount,
                               const VkQueueFamilyProperties *qfProps)
{
#define LOAD_I(fn) auto p##fn = (PFN_vk##fn)gipa(inst, "vk" #fn); if (!p##fn) { printf("FAIL: missing vk%s\n", #fn); return 1; }
    LOAD_I(GetPhysicalDeviceFeatures)
    LOAD_I(CreateDevice)
    LOAD_I(GetDeviceProcAddr)
#undef LOAD_I

    /* 1. Check sparseResidencyBuffer (gated on KMD HW PRR) */
    VkPhysicalDeviceFeatures feats = {};
    pGetPhysicalDeviceFeatures(pdev, &feats);
    printf("[SPARSE-PRR 1/4] sparseBinding=%u sparseResidencyBuffer=%u sparseResidencyImage2D=%u sparseResidencyAliased=%u shaderResourceResidency=%u\n",
           (unsigned)feats.sparseBinding,
           (unsigned)feats.sparseResidencyBuffer,
           (unsigned)feats.sparseResidencyImage2D,
           (unsigned)feats.sparseResidencyAliased,
           (unsigned)feats.shaderResourceResidency);
    if (feats.sparseResidencyBuffer != VK_TRUE) {
        printf("SKIP: sparseResidencyBuffer=0 (HW PRR not active)\n");
        return 0;
    }
    if (feats.sparseBinding != VK_TRUE) {
        printf("FAIL: sparseResidencyBuffer=1 without sparseBinding=1\n");
        return 1;
    }

    uint32_t sparseQf = UINT32_MAX;
    if (qfProps[gfxQf].queueFlags & VK_QUEUE_SPARSE_BINDING_BIT) {
        sparseQf = gfxQf;
    } else {
        for (uint32_t i = 0; i < qfCount; ++i) {
            if (qfProps[i].queueFlags & VK_QUEUE_SPARSE_BINDING_BIT) {
                sparseQf = i;
                break;
            }
        }
    }
    if (sparseQf == UINT32_MAX) {
        printf("FAIL: no queue family supports VK_QUEUE_SPARSE_BINDING_BIT\n");
        return 1;
    }

    float qprio = 1.0f;
    VkDeviceQueueCreateInfo qcis[2] = {};
    uint32_t qciCount = 1;
    qcis[0].sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
    qcis[0].queueFamilyIndex = gfxQf;
    qcis[0].queueCount = 1;
    qcis[0].pQueuePriorities = &qprio;
    if (sparseQf != gfxQf) {
        qcis[1].sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
        qcis[1].queueFamilyIndex = sparseQf;
        qcis[1].queueCount = 1;
        qcis[1].pQueuePriorities = &qprio;
        qciCount = 2;
    }

    VkPhysicalDeviceFeatures enableFeats = {};
    enableFeats.sparseBinding = VK_TRUE;
    enableFeats.sparseResidencyBuffer = VK_TRUE;
    enableFeats.sparseResidencyAliased = feats.sparseResidencyAliased;

    VkDeviceCreateInfo dci = {};
    dci.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
    dci.queueCreateInfoCount = qciCount;
    dci.pQueueCreateInfos = qcis;
    dci.pEnabledFeatures = &enableFeats;

    VkDevice dev = VK_NULL_HANDLE;
    VkResult r = pCreateDevice(pdev, &dci, NULL, &dev);
    if (r != VK_SUCCESS) return fail_vk("vkCreateDevice(sparse-prr)", r);

#define LOAD_D(fn) auto p##fn = (PFN_vk##fn)pGetDeviceProcAddr(dev, "vk" #fn); if (!p##fn) { printf("FAIL: missing dev vk%s\n", #fn); pDestroyDevice(dev, NULL); return 1; }
    auto pDestroyDevice = (PFN_vkDestroyDevice)pGetDeviceProcAddr(dev, "vkDestroyDevice");
    if (!pDestroyDevice) { printf("FAIL: missing dev vkDestroyDevice\n"); return 1; }
    LOAD_D(GetDeviceQueue)
    LOAD_D(DeviceWaitIdle)
    LOAD_D(CreateBuffer)
    LOAD_D(DestroyBuffer)
    LOAD_D(GetBufferMemoryRequirements)
    LOAD_D(BindBufferMemory)
    LOAD_D(AllocateMemory)
    LOAD_D(FreeMemory)
    LOAD_D(MapMemory)
    LOAD_D(UnmapMemory)
    LOAD_D(CreateCommandPool)
    LOAD_D(DestroyCommandPool)
    LOAD_D(AllocateCommandBuffers)
    LOAD_D(ResetCommandBuffer)
    LOAD_D(BeginCommandBuffer)
    LOAD_D(EndCommandBuffer)
    LOAD_D(CmdFillBuffer)
    LOAD_D(CmdCopyBuffer)
    LOAD_D(CmdPipelineBarrier)
    LOAD_D(CreateFence)
    LOAD_D(DestroyFence)
    LOAD_D(ResetFences)
    LOAD_D(WaitForFences)
    LOAD_D(QueueSubmit)
    LOAD_D(QueueBindSparse)
#undef LOAD_D

    VkQueue gfxQueue = VK_NULL_HANDLE;
    VkQueue sparseQueue = VK_NULL_HANDLE;
    pGetDeviceQueue(dev, gfxQf, 0, &gfxQueue);
    pGetDeviceQueue(dev, sparseQf, 0, &sparseQueue);

    const VkDeviceSize kBufSize = 256u * 1024u;  // 256 KiB sparse residency buffer
    const VkDeviceSize kTileSize = 64u * 1024u;  // 64 KiB tiles
    const VkDeviceSize kTile1Off = 64u * 1024u;  // tile 1 at 64 KiB (tile 0 stays unmapped)
    const uint32_t kDwordsPerTile = (uint32_t)(kTileSize / sizeof(uint32_t));
    const uint32_t kSentinel = 0xDEADBEEFu;
    const uint32_t kUnmappedWrite = 0xCAFEBABEu;
    const uint32_t kMappedPat = 0xA55A1234u;

    VkBufferCreateInfo sbci = {};
    sbci.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    sbci.flags = VK_BUFFER_CREATE_SPARSE_BINDING_BIT | VK_BUFFER_CREATE_SPARSE_RESIDENCY_BIT;
    sbci.size = kBufSize;
    sbci.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    sbci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;

    VkBuffer sparseBuf = VK_NULL_HANDLE;
    r = pCreateBuffer(dev, &sbci, NULL, &sparseBuf);
    if (r != VK_SUCCESS) return fail_vk("vkCreateBuffer(sparse-prr)", r);

    VkMemoryRequirements sreq = {};
    pGetBufferMemoryRequirements(dev, sparseBuf, &sreq);
    uint32_t devMemType = find_mem_type(memProps, sreq.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (devMemType == UINT32_MAX) devMemType = find_mem_type(memProps, sreq.memoryTypeBits, 0);
    if (devMemType == UINT32_MAX) { printf("FAIL: no sparse memory type\n"); return 1; }

    VkMemoryAllocateInfo tai = {};
    tai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    tai.allocationSize = kTileSize;
    tai.memoryTypeIndex = devMemType;
    VkDeviceMemory tileMem = VK_NULL_HANDLE;
    r = pAllocateMemory(dev, &tai, NULL, &tileMem);
    if (r != VK_SUCCESS) return fail_vk("vkAllocateMemory(prr tile1)", r);

    VkBufferCreateInfo rbci = {};
    rbci.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    rbci.size = kBufSize;
    rbci.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    rbci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    VkBuffer rbBuf = VK_NULL_HANDLE;
    r = pCreateBuffer(dev, &rbci, NULL, &rbBuf);
    if (r != VK_SUCCESS) return fail_vk("vkCreateBuffer(prr readback)", r);

    VkMemoryRequirements rbreq = {};
    pGetBufferMemoryRequirements(dev, rbBuf, &rbreq);
    uint32_t rbMemType = find_mem_type(memProps, rbreq.memoryTypeBits,
                                       VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    if (rbMemType == UINT32_MAX)
        rbMemType = find_mem_type(memProps, rbreq.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT);
    if (rbMemType == UINT32_MAX) { printf("FAIL: no host-visible readback mem type\n"); return 1; }

    VkMemoryAllocateInfo rbai = {};
    rbai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    rbai.allocationSize = rbreq.size;
    rbai.memoryTypeIndex = rbMemType;
    VkDeviceMemory rbMem = VK_NULL_HANDLE;
    r = pAllocateMemory(dev, &rbai, NULL, &rbMem);
    if (r != VK_SUCCESS) return fail_vk("vkAllocateMemory(prr readback)", r);
    r = pBindBufferMemory(dev, rbBuf, rbMem, 0);
    if (r != VK_SUCCESS) return fail_vk("vkBindBufferMemory(prr readback)", r);

    void *rbMap = NULL;
    r = pMapMemory(dev, rbMem, 0, kBufSize, 0, &rbMap);
    if (r != VK_SUCCESS || !rbMap) return fail_vk("vkMapMemory(prr readback)", r);

    VkCommandPoolCreateInfo cpci = {};
    cpci.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    cpci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    cpci.queueFamilyIndex = gfxQf;
    VkCommandPool cmdPool = VK_NULL_HANDLE;
    r = pCreateCommandPool(dev, &cpci, NULL, &cmdPool);
    if (r != VK_SUCCESS) return fail_vk("vkCreateCommandPool(prr)", r);

    VkCommandBufferAllocateInfo cbai = {};
    cbai.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    cbai.commandPool = cmdPool;
    cbai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    cbai.commandBufferCount = 1;
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    r = pAllocateCommandBuffers(dev, &cbai, &cmd);
    if (r != VK_SUCCESS) return fail_vk("vkAllocateCommandBuffers(prr)", r);

    VkFenceCreateInfo fci = {};
    fci.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
    VkFence fence = VK_NULL_HANDLE;
    r = pCreateFence(dev, &fci, NULL, &fence);
    if (r != VK_SUCCESS) return fail_vk("vkCreateFence(prr)", r);

    /* Bind ONLY tile 1 (offset 64 KiB); leave tile 0 (offset 0) unmapped -> PRR zero page */
    {
        VkSparseMemoryBind b1 = {};
        b1.resourceOffset = kTile1Off;
        b1.size = kTileSize;
        b1.memory = tileMem;
        b1.memoryOffset = 0;

        VkSparseBufferMemoryBindInfo bi = {};
        bi.buffer = sparseBuf;
        bi.bindCount = 1;
        bi.pBinds = &b1;

        VkBindSparseInfo bsi = {};
        bsi.sType = VK_STRUCTURE_TYPE_BIND_SPARSE_INFO;
        bsi.bufferBindCount = 1;
        bsi.pBufferBinds = &bi;

        r = pQueueBindSparse(sparseQueue, 1, &bsi, fence);
        if (r != VK_SUCCESS) return fail_vk("vkQueueBindSparse(prr tile1)", r);
        r = pWaitForFences(dev, 1, &fence, VK_TRUE, 5000000000ull);
        if (r != VK_SUCCESS) return fail_vk("vkWaitForFences(prr bind1)", r);
        pResetFences(dev, 1, &fence);
    }

    uint32_t *rb = (uint32_t *)rbMap;

    /* 2. GPU read from unmapped tile 0 -> must return exact 0x00000000 without fault */
    {
        for (uint32_t i = 0; i < kDwordsPerTile; ++i) rb[i] = kSentinel;
        pResetCommandBuffer(cmd, 0);
        VkCommandBufferBeginInfo cbi = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, NULL, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT };
        r = pBeginCommandBuffer(cmd, &cbi);
        if (r != VK_SUCCESS) return fail_vk("vkBeginCommandBuffer(prr read0)", r);

        VkBufferCopy c0 = { 0, 0, kTileSize };
        pCmdCopyBuffer(cmd, sparseBuf, rbBuf, 1, &c0);
        r = pEndCommandBuffer(cmd);
        if (r != VK_SUCCESS) return fail_vk("vkEndCommandBuffer(prr read0)", r);

        VkSubmitInfo si = { VK_STRUCTURE_TYPE_SUBMIT_INFO };
        si.commandBufferCount = 1;
        si.pCommandBuffers = &cmd;
        r = pQueueSubmit(gfxQueue, 1, &si, fence);
        if (r != VK_SUCCESS) return fail_vk("vkQueueSubmit(prr read0)", r);
        r = pWaitForFences(dev, 1, &fence, VK_TRUE, 5000000000ull);
        if (r != VK_SUCCESS) return fail_vk("vkWaitForFences(prr read0)", r);
        pResetFences(dev, 1, &fence);

        uint32_t bad0 = 0;
        for (uint32_t i = 0; i < kDwordsPerTile; ++i) {
            if (rb[i] != 0u) ++bad0;
        }
        printf("[SPARSE-PRR 2/4] unmapped tile0 read: word0=0x%08X (exp=0x00000000 bad=%u)\n", rb[0], bad0);
        if (bad0 != 0) {
            printf("FAIL: unmapped tile0 read returned non-zero (bad=%u first=0x%08X)\n", bad0, rb[0]);
            return 1;
        }
    }

    /* 3. GPU write to unmapped tile 0 (must drop silently without fault) + GPU write to mapped tile 1 */
    {
        for (uint32_t i = 0; i < 2u * kDwordsPerTile; ++i) rb[i] = kSentinel;
        pResetCommandBuffer(cmd, 0);
        VkCommandBufferBeginInfo cbi = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, NULL, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT };
        r = pBeginCommandBuffer(cmd, &cbi);
        if (r != VK_SUCCESS) return fail_vk("vkBeginCommandBuffer(prr write)", r);

        pCmdFillBuffer(cmd, sparseBuf, 0, kTileSize, kUnmappedWrite);
        pCmdFillBuffer(cmd, sparseBuf, kTile1Off, kTileSize, kMappedPat);

        VkMemoryBarrier mb = {};
        mb.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
        mb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        mb.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
        pCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                            0, 1, &mb, 0, NULL, 0, NULL);

        VkBufferCopy cp = { 0, 0, 2u * kTileSize };
        pCmdCopyBuffer(cmd, sparseBuf, rbBuf, 1, &cp);
        r = pEndCommandBuffer(cmd);
        if (r != VK_SUCCESS) return fail_vk("vkEndCommandBuffer(prr write)", r);

        VkSubmitInfo si = { VK_STRUCTURE_TYPE_SUBMIT_INFO };
        si.commandBufferCount = 1;
        si.pCommandBuffers = &cmd;
        r = pQueueSubmit(gfxQueue, 1, &si, fence);
        if (r != VK_SUCCESS) return fail_vk("vkQueueSubmit(prr write)", r);
        r = pWaitForFences(dev, 1, &fence, VK_TRUE, 5000000000ull);
        if (r != VK_SUCCESS) return fail_vk("vkWaitForFences(prr write)", r);
        pResetFences(dev, 1, &fence);

        uint32_t bad0 = 0, bad1 = 0;
        const uint32_t *rb1 = rb + kDwordsPerTile;
        for (uint32_t i = 0; i < kDwordsPerTile; ++i) {
            if (rb[i] != 0u) ++bad0;
            if (rb1[i] != kMappedPat) ++bad1;
        }
        printf("[SPARSE-PRR 3/4] post-write read: unmapped tile0=0x%08X (bad=%u) mapped tile1=0x%08X (exp=0x%08X bad=%u)\n",
               rb[0], bad0, rb1[0], kMappedPat, bad1);
        if (bad0 != 0 || bad1 != 0) {
            printf("FAIL: post-write residency check failed (bad0=%u bad1=%u)\n", bad0, bad1);
            return 1;
        }
    }

    /* 4. Unbind tile 1 back to NULL (PRR zero) and verify readback returns exact 0x00000000 */
    {
        VkSparseMemoryBind unbind1 = {};
        unbind1.resourceOffset = kTile1Off;
        unbind1.size = kTileSize;
        unbind1.memory = VK_NULL_HANDLE;
        unbind1.memoryOffset = 0;

        VkSparseBufferMemoryBindInfo bi = {};
        bi.buffer = sparseBuf;
        bi.bindCount = 1;
        bi.pBinds = &unbind1;

        VkBindSparseInfo bsi = {};
        bsi.sType = VK_STRUCTURE_TYPE_BIND_SPARSE_INFO;
        bsi.bufferBindCount = 1;
        bsi.pBufferBinds = &bi;

        r = pQueueBindSparse(sparseQueue, 1, &bsi, fence);
        if (r != VK_SUCCESS) return fail_vk("vkQueueBindSparse(prr unbind1)", r);
        r = pWaitForFences(dev, 1, &fence, VK_TRUE, 5000000000ull);
        if (r != VK_SUCCESS) return fail_vk("vkWaitForFences(prr unbind1)", r);
        pResetFences(dev, 1, &fence);

        for (uint32_t i = 0; i < kDwordsPerTile; ++i) rb[i] = kSentinel;
        pResetCommandBuffer(cmd, 0);
        VkCommandBufferBeginInfo cbi = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, NULL, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT };
        r = pBeginCommandBuffer(cmd, &cbi);
        if (r != VK_SUCCESS) return fail_vk("vkBeginCommandBuffer(prr post-unbind)", r);

        VkBufferCopy c1 = { kTile1Off, 0, kTileSize };
        pCmdCopyBuffer(cmd, sparseBuf, rbBuf, 1, &c1);
        r = pEndCommandBuffer(cmd);
        if (r != VK_SUCCESS) return fail_vk("vkEndCommandBuffer(prr post-unbind)", r);

        VkSubmitInfo si = { VK_STRUCTURE_TYPE_SUBMIT_INFO };
        si.commandBufferCount = 1;
        si.pCommandBuffers = &cmd;
        r = pQueueSubmit(gfxQueue, 1, &si, fence);
        if (r != VK_SUCCESS) return fail_vk("vkQueueSubmit(prr post-unbind)", r);
        r = pWaitForFences(dev, 1, &fence, VK_TRUE, 5000000000ull);
        if (r != VK_SUCCESS) return fail_vk("vkWaitForFences(prr post-unbind)", r);

        uint32_t badUnbind = 0;
        for (uint32_t i = 0; i < kDwordsPerTile; ++i) {
            if (rb[i] != 0u) ++badUnbind;
        }
        printf("[SPARSE-PRR 4/4] unbound tile1 read: word0=0x%08X (exp=0x00000000 bad=%u)\n", rb[0], badUnbind);
        if (badUnbind != 0) {
            printf("FAIL: unbound tile1 read returned non-zero (bad=%u first=0x%08X)\n", badUnbind, rb[0]);
            return 1;
        }
    }

    pDeviceWaitIdle(dev);
    pUnmapMemory(dev, rbMem);
    pDestroyFence(dev, fence, NULL);
    pDestroyCommandPool(dev, cmdPool, NULL);
    pDestroyBuffer(dev, rbBuf, NULL);
    pFreeMemory(dev, rbMem, NULL);
    pDestroyBuffer(dev, sparseBuf, NULL);
    pFreeMemory(dev, tileMem, NULL);
    pDestroyDevice(dev, NULL);

    printf("PASS: Sparse PRR residency (unmapped read=0, unmapped write dropped silently, mapped tile1 R/W exact, unbind->0)\n");
    return 0;
}

int main(int argc, char **argv)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    setvbuf(stderr, NULL, _IONBF, 0);
    int rounds = 2;
    int window_frames = 0;
    bool wsi_test = false;
    bool sparse_test = false;
    bool sparse_prr_test = false;
    bool dll_explicit = false;
    uint32_t win_size = 720;
    const char *ppm_out = NULL;
    const char *dll_name = "vulkan_freedreno.dll";
    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--rounds") == 0 && i + 1 < argc) {
            rounds = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--window") == 0 && i + 1 < argc) {
            window_frames = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--wsi-test") == 0) {
            wsi_test = true;
        } else if (strcmp(argv[i], "--sparse-test") == 0) {
            sparse_test = true;
        } else if (strcmp(argv[i], "--sparse-prr-test") == 0) {
            sparse_prr_test = true;
        } else if (strcmp(argv[i], "--size") == 0 && i + 1 < argc) {
            win_size = (uint32_t)atoi(argv[++i]);
        } else if (strcmp(argv[i], "--ppm") == 0 && i + 1 < argc) {
            ppm_out = argv[++i];
        } else if (strcmp(argv[i], "--dll") == 0 && i + 1 < argc) {
            dll_name = argv[++i];
            dll_explicit = true;
        }
    }
    if (wsi_test && !dll_explicit) {
        dll_name = "vulkan-1.dll";
    }

    const char *env_icd = getenv("VK_ICD_FILENAMES");
    const char *env_drv = getenv("VK_DRIVER_FILES");
    printf("epivkprobe: loading %s (rounds=%d, wsi_test=%d, sparse_test=%d, sparse_prr_test=%d, TU_DEBUG=%s, VK_ICD_FILENAMES=%s, VK_DRIVER_FILES=%s)\n",
           dll_name, rounds, (int)wsi_test, (int)sparse_test, (int)sparse_prr_test,
           getenv("TU_DEBUG") ? getenv("TU_DEBUG") : "<unset>",
           env_icd ? env_icd : "<unset>",
           env_drv ? env_drv : "<unset>");
    if (wsi_test && !dll_explicit && ((env_icd && env_icd[0]) || (env_drv && env_drv[0]))) {
        printf("WARN: VK_ICD_FILENAMES/VK_DRIVER_FILES is set; unset them to verify OS-wide Vulkan ICD discovery\n");
    }
    fflush(stdout);

    HMODULE mod = LoadLibraryA(dll_name);
    if (!mod) {
        printf("FAIL: LoadLibraryA(%s) err=%lu\n", dll_name, GetLastError());
        return 1;
    }

    auto icd_neg = (PFN_vk_icdNegotiateLoaderICDInterfaceVersion)
        GetProcAddress(mod, "vk_icdNegotiateLoaderICDInterfaceVersion");
    PFN_vk_icdGetInstanceProcAddr icd_gipa = NULL;
    if (icd_neg) {
        uint32_t ver = 5;
        VkResult nr = icd_neg(&ver);
        printf("ICD negotiate: res=%d ver=%u\n", (int)nr, ver);
        icd_gipa = (PFN_vk_icdGetInstanceProcAddr)GetProcAddress(mod, "vk_icdGetInstanceProcAddr");
    }
    if (!icd_gipa) {
        icd_gipa = (PFN_vk_icdGetInstanceProcAddr)GetProcAddress(mod, "vkGetInstanceProcAddr");
    }
    if (!icd_gipa) {
        icd_gipa = (PFN_vk_icdGetInstanceProcAddr)GetProcAddress(mod, "vk_icdGetInstanceProcAddr");
    }
    if (!icd_gipa) {
        printf("FAIL: vkGetInstanceProcAddr / vk_icdGetInstanceProcAddr not found in %s\n", dll_name);
        return 1;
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
    if (window_frames > 0 || wsi_test) {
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
    VkPhysicalDevice pdevs[16] = {};
    uint32_t fetchCount = pdev_count > 16 ? 16 : pdev_count;
    r = pEnumeratePhysicalDevices(inst, &fetchCount, pdevs);
    if (r != VK_SUCCESS && r != VK_INCOMPLETE) return fail_vk("vkEnumeratePhysicalDevices(fetch)", r);

    VkPhysicalDevice pdev = pdevs[0];
    VkPhysicalDeviceProperties props = {};
    for (uint32_t i = 0; i < fetchCount; ++i) {
        VkPhysicalDeviceProperties cand = {};
        pGetPhysicalDeviceProperties(pdevs[i], &cand);
        printf("GPU[%u]: '%s' api=%u.%u.%u driver=0x%X vendor=0x%04X device=0x%04X type=%u\n",
               i, cand.deviceName,
               VK_API_VERSION_MAJOR(cand.apiVersion),
               VK_API_VERSION_MINOR(cand.apiVersion),
               VK_API_VERSION_PATCH(cand.apiVersion),
               cand.driverVersion, cand.vendorID, cand.deviceID, (unsigned)cand.deviceType);
        if (i == 0 || cand.vendorID == 0x5143 || strstr(cand.deviceName, "Turnip") != NULL) {
            pdev = pdevs[i];
            props = cand;
            if (cand.vendorID == 0x5143 || strstr(cand.deviceName, "Turnip") != NULL)
                break;
        }
    }
    printf("Selected GPU: '%s' api=%u.%u.%u driver=0x%X vendor=0x%04X device=0x%04X type=%u\n",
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

    if (sparse_test) {
        int sr = run_sparse_test(icd_gipa, inst, pdev, &memProps, gfxQf, qfCount, qfProps);
        pDestroyInstance(inst, NULL);
        FreeLibrary(mod);
        return sr;
    }

    if (sparse_prr_test) {
        int pr = run_sparse_prr_test(icd_gipa, inst, pdev, &memProps, gfxQf, qfCount, qfProps);
        pDestroyInstance(inst, NULL);
        FreeLibrary(mod);
        return pr;
    }

    if (wsi_test) {
        int wr = run_wsi_test(icd_gipa, inst, pdev, gfxQf);
        pDestroyInstance(inst, NULL);
        FreeLibrary(mod);
        return wr;
    }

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
