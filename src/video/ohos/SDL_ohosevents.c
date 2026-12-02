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

#ifdef SDL_VIDEO_DRIVER_OHOS

#include "SDL_ohosevents.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <unistd.h>

#include "SDL_ohosvideo.h"
#include "SDL_ohoswindow.h"
#include "SDL_ohoskeyboard.h"
#include "SDL_ohosmouse.h"
#include "SDL_ohostouch.h"
#ifdef SDL_VIDEO_OPENGL_EGL
#include "SDL_ohosgles.h"
#endif

/* banished */

#define OHOS_EVENT_QUEUE_SIZE 1024

static SDL_Event  ohos_event_queue[OHOS_EVENT_QUEUE_SIZE];
static int        ohos_event_queue_head;
static int        ohos_event_queue_count;
static SDL_mutex *ohos_event_queue_lock = NULL;

void OHOS_InitEvents(void)
{
    if (ohos_event_queue_lock == NULL) {
        ohos_event_queue_lock = SDL_CreateMutex();
        if (ohos_event_queue_lock == NULL) {
            SDL_LogError(SDL_LOG_CATEGORY_VIDEO,
                         "OHOS_InitEvents: SDL_CreateMutex failed: %s", SDL_GetError());
            return;
        }
    }

    SDL_zero(ohos_event_queue);

    ohos_event_queue_head = 0;
    ohos_event_queue_count = 0;
}

void OHOS_QuitEvents(void)
{
    if (ohos_event_queue_lock != NULL) {
        SDL_DestroyMutex(ohos_event_queue_lock);
        ohos_event_queue_lock = NULL;
    }

    ohos_event_queue_head = 0;
    ohos_event_queue_count = 0;
}

/* The event is copied by value into the ring buffer: the caller keeps ownership of
   the value it passes and may let it go out of scope once this returns. */
void OHOS_EventQueue_Post(const SDL_Event *event)
{
    SDL_VideoDevice *device;

    if (event == NULL) {
        return;
    }

    SDL_LockMutex(ohos_event_queue_lock);
    /* Unloading the oldest event when the queue is full */
    if (ohos_event_queue_count == OHOS_EVENT_QUEUE_SIZE) {
        /* Keep the newest input: drop the oldest sample instead of blocking. */
        ohos_event_queue_head = (ohos_event_queue_head + 1) % OHOS_EVENT_QUEUE_SIZE;
        --ohos_event_queue_count;
    }
    ohos_event_queue[(ohos_event_queue_head + ohos_event_queue_count) % OHOS_EVENT_QUEUE_SIZE] = *event;
    ++ohos_event_queue_count;
    SDL_UnlockMutex(ohos_event_queue_lock);

    device = SDL_GetVideoDevice();
    if (device != NULL) {
        OHOS_SendWakeupEvent(device, NULL);
    }
}

static SDL_bool OHOS_EventQueue_Pop(SDL_Event *event)
{
    SDL_bool retval = SDL_FALSE;

    SDL_LockMutex(ohos_event_queue_lock);
    if (ohos_event_queue_count > 0) {
        *event = ohos_event_queue[ohos_event_queue_head];
        ohos_event_queue_head = (ohos_event_queue_head + 1) % OHOS_EVENT_QUEUE_SIZE;
        --ohos_event_queue_count;
        retval = SDL_TRUE;
    }
    SDL_UnlockMutex(ohos_event_queue_lock);

    return retval;
}

static void OHOS_Tool_DrainWakeup(int fd)
{
    char buf[64];

    while (read(fd, buf, sizeof(buf)) > 0) {
    }
}

void OHOS_PumpEvents(_THIS)
{
    SDL_Event event;

    while (OHOS_EventQueue_Pop(&event)) {
        switch (event.type) {
        case OHOS_EVENT_WINDOW:
            OHOS_Window_HandleEvent(_this, &event);
            break;
        case OHOS_EVENT_GL:
#ifdef SDL_VIDEO_OPENGL_EGL
            OHOS_GL_HandleEvent(_this, &event);
#endif
            break;
        case OHOS_EVENT_MOUSE:
            OHOS_Mouse_HandleEvent(_this, &event);
            break;
        case OHOS_EVENT_KEYBOARD:
            OHOS_Keyboard_HandleEvent(_this, &event);
            break;
        case OHOS_EVENT_TOUCH:
            OHOS_Touch_HandleEvent(_this, &event);
            break;
        }
    }
}

void OHOS_SendWakeupEvent(_THIS, SDL_Window *window)
{
    SDL_VideoData *data = (SDL_VideoData *)_this->driverdata;
    char byte = 0;

    (void)window;

    if (!data || !data->events_ready || data->wake_write < 0) {
        return;
    }

    (void)write(data->wake_write, &byte, 1);
}

int OHOS_WaitEventTimeout(_THIS, int timeout)
{
    SDL_VideoData *data = (SDL_VideoData *)_this->driverdata;
    struct pollfd pfd;
    int ret;

    if (!data || !data->events_ready || data->wake_fd < 0) {
        return -1;
    }

    pfd.fd = data->wake_fd;
    pfd.events = POLLIN;
    pfd.revents = 0;

    ret = poll(&pfd, 1, timeout);
    if (ret > 0) {
        OHOS_Tool_DrainWakeup(data->wake_fd);
        return 1;
    }
    if (ret == 0) {
        return 0;
    }
    return (errno == EINTR) ? 1 : -1;
}

#endif /* SDL_VIDEO_DRIVER_OHOS */

/* vi: set ts=4 sw=4 expandtab: */
