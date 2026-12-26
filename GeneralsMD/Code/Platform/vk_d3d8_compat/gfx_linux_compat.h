// Win32 shims for the native Vulkan backend (gfx_vulkan.cpp / gfx_null.cpp) on Linux.
//
// The backend was written for Win32 against WWLib's win.h, which already provides the
// large Win32 surface (HWND/HMODULE, LoadLibrary, GetProcAddress, GetTickCount,
// QueryPerformanceCounter, GetClientRect, GetSystemMetrics, _stricmp, ...).
// This header adds only the few Win32 entry points that win.h does not define, so the
// backend sources compile on Linux with the same call sites as on Windows.
#pragma once

#include <dlfcn.h>
#include <unistd.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <cmath>

#ifndef LoadLibraryA
static inline HMODULE LoadLibraryA(const char *file) { return (HMODULE)dlopen(file, RTLD_NOW); }
#endif

static inline DWORD GetEnvironmentVariableA(const char *name, char *buffer, DWORD size)
{
    const char *value = name ? getenv(name) : nullptr;
    if (!value || !buffer || size == 0)
    {
        if (buffer && size)
            buffer[0] = 0;
        return 0;
    }
    strncpy(buffer, value, size - 1);
    buffer[size - 1] = 0;
    return (DWORD)strlen(buffer);
}

static inline HWND GetModuleHandle(const char *name)
{
    (void)name;
    return nullptr;
}

static inline DWORD GetCurrentProcessId(void) { return (DWORD)getpid(); }

#ifndef _snprintf
#define _snprintf snprintf
#endif

#ifndef VKGFX_LIBRARY_NAME
#define VKGFX_LIBRARY_NAME "libvulkan.so.1"
#endif
