/*
  Simple DirectMedia Layer
  Copyright (C) 1997-2026 Sam Lantinga <slouken@libsdl.org>

  This software is provided 'as-is', without any express or implied
  warranty.  In no event will the authors be held liable for any damages
  arising from the use of this software.

  Permission is granted to anyone to use this software for any purpose,
  including commercial applications, and to alter it and redistribute it
  freely, subject to the following restrictions:

  1. The origin of this software must not be misrepresented; you must not
     claim that you wrote the original software. If you use this software
     in a product, an acknowledgment in the product documentation would be
     appreciated but is not required.
  2. Altered source versions must be plainly marked as such, and must not be
     misrepresented as being the original software.
  3. This notice may not be removed or altered from any source distribution.
*/
#include "../../SDL_internal.h"

#ifdef __OHOS__

#include "SDL_rwopsohos.h"

#include <rawfile/raw_file.h>
#include <rawfile/raw_file_manager.h>

/* Set once by the ability through napi, see OHOS_Napi_HandleResourceManager. */
static NativeResourceManager *ohos_resource_manager = NULL;

void OHOS_RawFileSetResourceManager(void *resourceManager)
{
    ohos_resource_manager = (NativeResourceManager *)resourceManager;
}

static Sint64 OHOS_RawFileSize(SDL_RWops *context)
{
    RawFile *file = (RawFile *)context->hidden.unknown.data1;

    return (Sint64)OH_ResourceManager_GetRawFileSize(file);
}

static Sint64 OHOS_RawFileSeek(SDL_RWops *context, Sint64 offset, int whence)
{
    RawFile *file = (RawFile *)context->hidden.unknown.data1;

    if (OH_ResourceManager_SeekRawFile(file, (long)offset, whence) != 0) {
        return -1;
    }
    return (Sint64)OH_ResourceManager_GetRawFileOffset(file);
}

static size_t OHOS_RawFileRead(SDL_RWops *context, void *ptr, size_t size, size_t maxnum)
{
    RawFile *file = (RawFile *)context->hidden.unknown.data1;
    size_t total;
    int result;

    if (size == 0 || maxnum == 0) {
        return 0;
    }

    total = size * maxnum;
    if (total / size != maxnum) {
        return 0; /* overflow */
    }

    result = OH_ResourceManager_ReadRawFile(file, ptr, total);
    if (result <= 0) {
        return 0;
    }
    return (size_t)result / size;
}

static size_t OHOS_RawFileWrite(SDL_RWops *context, const void *ptr, size_t size, size_t num)
{
    (void)context;
    (void)ptr;
    (void)size;
    (void)num;

    /* Resources shipped inside the HAP are read only. */
    return 0;
}

static int OHOS_RawFileClose(SDL_RWops *context)
{
    if (context != NULL) {
        RawFile *file = (RawFile *)context->hidden.unknown.data1;

        if (file != NULL) {
            OH_ResourceManager_CloseRawFile(file);
        }
        SDL_FreeRW(context);
    }
    return 0;
}

SDL_RWops *OHOS_RawFileOpen(const char *file, const char *mode)
{
    SDL_RWops *rwops;
    RawFile *raw;

    if (ohos_resource_manager == NULL || file == NULL || mode == NULL) {
        return NULL;
    }

    /* The resources are read only, so anything but a read mode is refused. */
    if (SDL_strchr(mode, 'w') != NULL || SDL_strchr(mode, 'a') != NULL || SDL_strchr(mode, '+') != NULL) {
        return NULL;
    }

    raw = OH_ResourceManager_OpenRawFile(ohos_resource_manager, file);
    if (raw == NULL) {
        return NULL;
    }

    rwops = SDL_AllocRW();
    if (rwops == NULL) {
        OH_ResourceManager_CloseRawFile(raw);
        return NULL;
    }

    rwops->size = OHOS_RawFileSize;
    rwops->seek = OHOS_RawFileSeek;
    rwops->read = OHOS_RawFileRead;
    rwops->write = OHOS_RawFileWrite;
    rwops->close = OHOS_RawFileClose;
    rwops->type = SDL_RWOPS_UNKNOWN;
    rwops->hidden.unknown.data1 = raw;

    return rwops;
}

#endif /* __OHOS__ */

/* vi: set ts=4 sw=4 expandtab: */
