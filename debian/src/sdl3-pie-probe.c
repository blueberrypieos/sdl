/*
 * Usage: sdl3-pie-probe [-t SECONDS]
 * List displays, Vulkan capabilities and input devices.
 * Watch gamepad events for 10 seconds by default. Use -t 0 for a listing.
 * Copyright (c) 2026 The Blueberry Pie OS Authors
 * SPDX-License-Identifier: BSD-2-Clause
 */
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>

#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>
#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>
#include <SDL3/SDL_vulkan.h>

static const char *text(const char *value)
{
    return value ? value : "-";
}

static void print_mode(const char *kind, const SDL_DisplayMode *mode)
{
    if (mode) {
        printf("  %s %dx%d %.3f Hz density=%.2f %s\n", kind, mode->w, mode->h,
               mode->refresh_rate, mode->pixel_density, SDL_GetPixelFormatName(mode->format));
    } else {
        printf("  %s error=%s\n", kind, SDL_GetError());
    }
}

static void displays(void)
{
    int count;
    SDL_DisplayID *ids = SDL_GetDisplays(&count);
    printf("video=%s\n", text(SDL_GetCurrentVideoDriver()));
    if (!ids) {
        printf("SDL_GetDisplays error=%s\n", SDL_GetError());
        return;
    }
    printf("displays=%d\n", count);
    for (int i = 0; i < count; ++i) {
        int n;
        printf("display %u %s\n", ids[i], text(SDL_GetDisplayName(ids[i])));
        print_mode("current", SDL_GetCurrentDisplayMode(ids[i]));
        print_mode("desktop", SDL_GetDesktopDisplayMode(ids[i]));
        SDL_DisplayMode **modes = SDL_GetFullscreenDisplayModes(ids[i], &n);
        if (!modes) {
            printf("SDL_GetFullscreenDisplayModes error=%s\n", SDL_GetError());
            continue;
        }
        for (int j = 0; j < n; ++j) {
            print_mode("fullscreen", modes[j]);
        }
        SDL_free(modes);
    }
    SDL_free(ids);
}

#define VK_PROC(instance, name) ((PFN_##name)get_proc(instance, #name))

static void physical_devices(PFN_vkGetInstanceProcAddr get_proc, VkInstance instance, bool properties2)
{
    PFN_vkEnumeratePhysicalDevices enumerate = VK_PROC(instance, vkEnumeratePhysicalDevices);
    PFN_vkGetPhysicalDeviceProperties properties = VK_PROC(instance, vkGetPhysicalDeviceProperties);
    PFN_vkGetPhysicalDeviceFeatures features = VK_PROC(instance, vkGetPhysicalDeviceFeatures);
    PFN_vkGetPhysicalDeviceQueueFamilyProperties queues = VK_PROC(instance, vkGetPhysicalDeviceQueueFamilyProperties);
    PFN_vkEnumerateDeviceExtensionProperties extensions = VK_PROC(instance, vkEnumerateDeviceExtensionProperties);
    PFN_vkGetPhysicalDeviceProperties2KHR get2 = properties2 ? VK_PROC(instance, vkGetPhysicalDeviceProperties2KHR) : NULL;
    if (!enumerate || !properties || !features || !queues || !extensions) {
        puts("Vulkan physical device entry points unavailable");
        return;
    }

    uint32_t count = 0;
    VkResult result = enumerate(instance, &count, NULL);
    if (result != VK_SUCCESS || !count) {
        printf("vkEnumeratePhysicalDevices result=%d count=%u\n", result, count);
        return;
    }
    VkPhysicalDevice *devices = SDL_calloc(count, sizeof(*devices));
    if (!devices) {
        printf("devices error=%s\n", SDL_GetError());
        return;
    }
    result = enumerate(instance, &count, devices);
    if (result != VK_SUCCESS) {
        printf("vkEnumeratePhysicalDevices result=%d\n", result);
        SDL_free(devices);
        return;
    }

    for (uint32_t i = 0; i < count; ++i) {
        VkPhysicalDeviceProperties props;
        VkPhysicalDeviceFeatures f;
        uint32_t n = 0;
        properties(devices[i], &props);
        features(devices[i], &f);
        printf("device %u %s Vulkan %u.%u.%u\n", i, props.deviceName,
               VK_VERSION_MAJOR(props.apiVersion), VK_VERSION_MINOR(props.apiVersion), VK_VERSION_PATCH(props.apiVersion));
        printf("  independentBlend=%u imageCubeArray=%u sampleRateShading=%u depthClamp=%u "
               "shaderClipDistance=%u drawIndirectFirstInstance=%u samplerAnisotropy=%u\n",
               f.independentBlend, f.imageCubeArray, f.sampleRateShading, f.depthClamp,
               f.shaderClipDistance, f.drawIndirectFirstInstance, f.samplerAnisotropy);
        printf("  minUniformBufferOffsetAlignment=%llu colorSampleCounts=%#x depthSampleCounts=%#x\n",
               (unsigned long long)props.limits.minUniformBufferOffsetAlignment,
               props.limits.framebufferColorSampleCounts, props.limits.framebufferDepthSampleCounts);
        queues(devices[i], &n, NULL);
        VkQueueFamilyProperties *families = SDL_calloc(n, sizeof(*families));
        if (families) {
            queues(devices[i], &n, families);
            for (uint32_t j = 0; j < n; ++j) {
                printf("  queue %u flags=%#x present=%d\n", j, families[j].queueFlags,
                       SDL_Vulkan_GetPresentationSupport(instance, devices[i], j));
            }
            SDL_free(families);
        }

        result = extensions(devices[i], NULL, &n, NULL);
        if (result != VK_SUCCESS || !n) {
            printf("vkEnumerateDeviceExtensionProperties result=%d count=%u\n", result, n);
            continue;
        }
        VkExtensionProperties *list = SDL_calloc(n, sizeof(*list));
        if (!list) {
            printf("device extensions error=%s\n", SDL_GetError());
            continue;
        }
        result = extensions(devices[i], NULL, &n, list);
        if (result != VK_SUCCESS) {
            printf("vkEnumerateDeviceExtensionProperties result=%d\n", result);
            SDL_free(list);
            continue;
        }
        for (uint32_t j = 0; j < n; ++j) {
            printf("  device extension %s\n", list[j].extensionName);
            if (get2 && SDL_strcmp(list[j].extensionName, VK_KHR_DRIVER_PROPERTIES_EXTENSION_NAME) == 0) {
                VkPhysicalDeviceDriverPropertiesKHR driver = { 0 };
                VkPhysicalDeviceProperties2KHR info = { 0 };
                driver.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES_KHR;
                info.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2_KHR;
                info.pNext = &driver;
                get2(devices[i], &info);
                VkConformanceVersion v = driver.conformanceVersion;
                printf("  driver=%s conformance=%u.%u.%u.%u\n", driver.driverName, v.major, v.minor, v.subminor, v.patch);
            }
        }
        SDL_free(list);
    }
    SDL_free(devices);
}

static void vulkan(PFN_vkGetInstanceProcAddr get_proc)
{
    PFN_vkEnumerateInstanceExtensionProperties extensions = VK_PROC(VK_NULL_HANDLE, vkEnumerateInstanceExtensionProperties);
    PFN_vkCreateInstance create = VK_PROC(VK_NULL_HANDLE, vkCreateInstance);
    Uint32 required_count = 0;
    const char *const *required = SDL_Vulkan_GetInstanceExtensions(&required_count);
    if (!extensions || !create || !required) {
        printf("Vulkan instance setup unavailable error=%s\n", SDL_GetError());
        return;
    }
    for (Uint32 i = 0; i < required_count; ++i) {
        printf("SDL instance extension %s\n", required[i]);
    }

    uint32_t count = 0;
    VkResult result = extensions(NULL, &count, NULL);
    if (result != VK_SUCCESS || !count) {
        printf("vkEnumerateInstanceExtensionProperties result=%d count=%u\n", result, count);
        return;
    }
    VkExtensionProperties *list = SDL_calloc(count, sizeof(*list));
    const char **names = SDL_calloc(required_count + 2, sizeof(*names));
    if (!list || !names) {
        printf("instance extensions error=%s\n", SDL_GetError());
        SDL_free(list);
        SDL_free(names);
        return;
    }
    result = extensions(NULL, &count, list);
    if (result != VK_SUCCESS) {
        printf("vkEnumerateInstanceExtensionProperties result=%d\n", result);
        SDL_free(list);
        SDL_free(names);
        return;
    }

    VkInstanceCreateInfo info = { 0 };
    info.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    info.enabledExtensionCount = required_count;
    info.ppEnabledExtensionNames = names;
    SDL_memcpy(names, required, required_count * sizeof(*names));
    bool properties2 = false;
    for (uint32_t i = 0; i < count; ++i) {
        const char *name = list[i].extensionName;
        printf("instance extension %s\n", name);
        if (SDL_strcmp(name, VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME) == 0) {
            info.flags |= VK_INSTANCE_CREATE_ENUMERATE_PORTABILITY_BIT_KHR;
        } else if (SDL_strcmp(name, VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME) == 0) {
            properties2 = true;
        } else {
            continue;
        }
        names[info.enabledExtensionCount++] = name;
    }

    VkInstance instance;
    result = create(&info, NULL, &instance);
    SDL_free(list);
    SDL_free(names);
    if (result != VK_SUCCESS) {
        printf("vkCreateInstance result=%d\n", result);
        return;
    }
    PFN_vkDestroyInstance destroy = VK_PROC(instance, vkDestroyInstance);
    physical_devices(get_proc, instance, properties2);
    destroy(instance, NULL);
}

static void gpu(bool minimal)
{
    const char *profile = minimal ? "minimal" : "default";
    SDL_PropertiesID props = SDL_CreateProperties();
    if (!props ||
        !SDL_SetBooleanProperty(props, SDL_PROP_GPU_DEVICE_CREATE_SHADERS_SPIRV_BOOLEAN, true) ||
        !SDL_SetBooleanProperty(props, SDL_PROP_GPU_DEVICE_CREATE_DEBUGMODE_BOOLEAN, false) ||
        (minimal &&
         (!SDL_SetBooleanProperty(props, SDL_PROP_GPU_DEVICE_CREATE_FEATURE_ANISOTROPY_BOOLEAN, false) ||
          !SDL_SetBooleanProperty(props, SDL_PROP_GPU_DEVICE_CREATE_FEATURE_CLIP_DISTANCE_BOOLEAN, false) ||
          !SDL_SetBooleanProperty(props, SDL_PROP_GPU_DEVICE_CREATE_FEATURE_DEPTH_CLAMPING_BOOLEAN, false) ||
          !SDL_SetBooleanProperty(props, SDL_PROP_GPU_DEVICE_CREATE_FEATURE_INDIRECT_DRAW_FIRST_INSTANCE_BOOLEAN, false)))) {
        printf("%s GPU properties error=%s\n", profile, SDL_GetError());
        SDL_DestroyProperties(props);
        return;
    }
    SDL_ClearError();
    bool supported = SDL_GPUSupportsProperties(props);
    printf("%s SDL_GPUSupportsProperties=%d error=\"%s\"\n", profile, supported, SDL_GetError());
    SDL_ClearError();
    SDL_GPUDevice *device = minimal ? SDL_CreateGPUDeviceWithProperties(props)
                                    : SDL_CreateGPUDevice(SDL_GPU_SHADERFORMAT_SPIRV, false, NULL);
    printf("%s %s=%d error=\"%s\"\n", profile, minimal ? "SDL_CreateGPUDeviceWithProperties" : "SDL_CreateGPUDevice",
           device != NULL, SDL_GetError());
    if (device) {
        SDL_DestroyGPUDevice(device);
    }
    SDL_DestroyProperties(props);
}

static void joystick(SDL_JoystickID id)
{
    char guid[33];
    SDL_GUIDToString(SDL_GetJoystickGUIDForID(id), guid, sizeof(guid));
    printf("joystick %u name=\"%s\" vendor=0x%04x product=0x%04x GUID=%s", id,
           text(SDL_GetJoystickNameForID(id)), SDL_GetJoystickVendorForID(id),
           SDL_GetJoystickProductForID(id), guid);
    SDL_Joystick *joy = SDL_OpenJoystick(id);
    if (joy) {
        printf(" buttons=%d axes=%d hats=%d", SDL_GetNumJoystickButtons(joy),
               SDL_GetNumJoystickAxes(joy), SDL_GetNumJoystickHats(joy));
        SDL_CloseJoystick(joy);
    } else {
        printf(" open error=\"%s\"", SDL_GetError());
    }
    char *mapping = SDL_GetGamepadMappingForID(id);
    printf(" mapping=%s\n", text(mapping));
    SDL_free(mapping);
}

static void gamepad(SDL_JoystickID id)
{
    if (SDL_GetGamepadFromID(id)) {
        return;
    }
    char guid[33];
    SDL_GUIDToString(SDL_GetGamepadGUIDForID(id), guid, sizeof(guid));
    printf("gamepad %u name=\"%s\" vendor=0x%04x product=0x%04x GUID=%s", id,
           text(SDL_GetGamepadNameForID(id)), SDL_GetGamepadVendorForID(id),
           SDL_GetGamepadProductForID(id), guid);
    SDL_Gamepad *pad = SDL_OpenGamepad(id);
    if (pad) {
        int buttons = 0, axes = 0;
        for (int i = 0; i < SDL_GAMEPAD_BUTTON_COUNT; ++i) {
            buttons += SDL_GamepadHasButton(pad, (SDL_GamepadButton)i);
        }
        for (int i = 0; i < SDL_GAMEPAD_AXIS_COUNT; ++i) {
            axes += SDL_GamepadHasAxis(pad, (SDL_GamepadAxis)i);
        }
        printf(" buttons=%d axes=%d", buttons, axes);
    } else {
        printf(" open error=\"%s\"", SDL_GetError());
    }
    char *mapping = pad ? SDL_GetGamepadMapping(pad) : SDL_GetGamepadMappingForID(id);
    printf(" mapping=%s\n", text(mapping));
    SDL_free(mapping);
}

static void input(int seconds)
{
    int count;
    SDL_JoystickID *ids = SDL_GetJoysticks(&count);
    if (ids) {
        printf("joysticks=%d\n", count);
        for (int i = 0; i < count; ++i) {
            joystick(ids[i]);
        }
        SDL_free(ids);
    } else {
        printf("SDL_GetJoysticks error=%s\n", SDL_GetError());
    }

    ids = SDL_GetGamepads(&count);
    if (ids) {
        printf("gamepads=%d\n", count);
        for (int i = 0; i < count; ++i) {
            gamepad(ids[i]);
        }
        SDL_free(ids);
    } else {
        printf("SDL_GetGamepads error=%s\n", SDL_GetError());
    }

    printf("watching gamepads for %d seconds\n", seconds);
    Uint64 end = SDL_GetTicks() + (Uint64)seconds * 1000;
    for (;;) {
        SDL_Event event;
        Uint64 now = SDL_GetTicks();
        if (now >= end) {
            break;
        }
        if (!SDL_WaitEventTimeout(&event, (int)SDL_min(end - now, 1000))) {
            continue;
        }
        switch (event.type) {
        case SDL_EVENT_GAMEPAD_ADDED:
            gamepad(event.gdevice.which);
            break;
        case SDL_EVENT_GAMEPAD_REMOVED: {
            SDL_Gamepad *pad = SDL_GetGamepadFromID(event.gdevice.which);
            if (pad) {
                SDL_CloseGamepad(pad);
            }
            printf("gamepad %u removed\n", event.gdevice.which);
            break;
        }
        case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
        case SDL_EVENT_GAMEPAD_BUTTON_UP:
            printf("gamepad %u button %u %s %s\n", event.gbutton.which, event.gbutton.button,
                   text(SDL_GetGamepadStringForButton((SDL_GamepadButton)event.gbutton.button)),
                   event.gbutton.down ? "down" : "up");
            break;
        case SDL_EVENT_GAMEPAD_AXIS_MOTION:
            printf("gamepad %u axis %u %s value=%d\n", event.gaxis.which, event.gaxis.axis,
                   text(SDL_GetGamepadStringForAxis((SDL_GamepadAxis)event.gaxis.axis)), event.gaxis.value);
            break;
        case SDL_EVENT_QUIT:
            return;
        }
    }
}

int main(int argc, char **argv)
{
    int seconds = 10;
    if (argc != 1) {
        char *end;
        if (argc != 3 || SDL_strcmp(argv[1], "-t") != 0) {
            fprintf(stderr, "Usage: %s [-t SECONDS]\n", argv[0]);
            return 2;
        }
        errno = 0;
        long duration = strtol(argv[2], &end, 10);
        if (errno || end == argv[2] || *end || duration < 0 || duration > INT_MAX) {
            fprintf(stderr, "Invalid duration: %s\n", argv[2]);
            return 2;
        }
        seconds = (int)duration;
    }

    setvbuf(stdout, NULL, _IOLBF, 0);
    SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");
    if (!SDL_Init(SDL_INIT_VIDEO)) {
        fprintf(stderr, "SDL_Init error=%s\n", SDL_GetError());
        return 1;
    }
    displays();
    if (SDL_Vulkan_LoadLibrary(NULL)) {
        PFN_vkGetInstanceProcAddr get_proc = (PFN_vkGetInstanceProcAddr)SDL_Vulkan_GetVkGetInstanceProcAddr();
        if (get_proc) {
            vulkan(get_proc);
        } else {
            printf("SDL_Vulkan_GetVkGetInstanceProcAddr error=%s\n", SDL_GetError());
        }
        SDL_Vulkan_UnloadLibrary();
    } else {
        printf("SDL_Vulkan_LoadLibrary error=%s\n", SDL_GetError());
    }
    gpu(false);
    gpu(true);
    if (!SDL_InitSubSystem(SDL_INIT_GAMEPAD)) {
        fprintf(stderr, "SDL_InitSubSystem gamepad error=%s\n", SDL_GetError());
        SDL_Quit();
        return 1;
    }
    input(seconds);
    SDL_Quit();
    return 0;
}
