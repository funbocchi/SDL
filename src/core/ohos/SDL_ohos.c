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

#include "SDL_ohos.h"

#include <stdio.h>
#include <dlfcn.h>
#include <pthread.h>
#include <sys/stat.h>
#include <unistd.h>

#include <napi/native_api.h>
#include <multimedia/image_framework/image/pixelmap_native.h>
#include <arkui/native_node.h>
#include <arkui/native_interface.h>
#include <arkui/native_node_napi.h>
#include <arkui/native_key_event.h>
#include <arkui/native_interface_focus.h>
#include <ace/xcomponent/native_interface_xcomponent.h>
#include <window_manager/oh_window_comm.h>
#include <window_manager/oh_window.h>
#include <rawfile/raw_file_manager.h>
#include <AbilityKit/ability_runtime/application_context.h>
#include <filemanagement/environment/oh_environment.h>
#include <filemanagement/file_uri/oh_file_uri.h>

#include "SDL_system.h"
#include "SDL_mutex.h"
#include "SDL_events.h"
#include "SDL_main.h"
#include "../../events/SDL_events_c.h"

#include "../../video/ohos/SDL_ohosmouse.h"
#include "../../video/ohos/SDL_ohosevents.h"
#include "../../video/ohos/SDL_ohosevents.h"


/* Subset of the ArkTS MaximizePresentation enum. */
typedef enum
{
    OHOS_WINDOW_PRESENTATION_EXIT_IMMERSIVE = 1,   /* maximize: title bar and dock stay visible */
    OHOS_WINDOW_PRESENTATION_ENTER_IMMERSIVE = 3   /* fullscreen: title bar and dock hover only */
} OHOS_WindowPresentation;

typedef struct OHOS_WindowRequest
{
    OHOS_WindowCommand          cmd;
    Uint32                      sdl_window_id;
    SDL_sem                    *sem;
    napi_ref                   *ohos_window_ref_slot;
    napi_ref                    ohos_window_ref_value;
    int32_t                    *ohos_window_id_slot;
    int32_t                     ohos_window_id_value;

    SDL_bool                    bordered;
    int                         width, height;
    int                         pos_x, pos_y;
    SDL_bool                    shown;
    SDL_bool                    resizable;
    SDL_bool                    fullscreen;
    char                       *title;
    void                       *queue;          /* queue of this request, used to restart dispatching */

    struct OHOS_WindowRequest  *next;
} OHOS_WindowRequest;

/* Apply for relevant interfaces */

/* WindowEventQ tools */

typedef struct OHOS_WindowEventQ
{
    Uint32                      sdl_window_id;
    napi_ref                    ohos_window_ref;
    SDL_sem                    *sem;
    SDL_mutex                  *lock;
    SDL_bool                    busy;
    OHOS_WindowRequest         *pending_head;
    OHOS_WindowRequest         *pending_tail;
    SDL_bool                    destroying;
    int32_t                     ohos_window_id;

    struct OHOS_WindowEventQ   *next;
} OHOS_WindowEventQ;

static OHOS_WindowEventQ       *g_ohos_window_event_queues = NULL;

static OHOS_WindowEventQ *OHOS_WindowEventQueue_Create(Uint32 sdl_window_id)
{
    OHOS_WindowEventQ *queue = (OHOS_WindowEventQ *)SDL_calloc(1, sizeof(OHOS_WindowEventQ));
    if (queue == NULL) {
        SDL_LogError(SDL_LOG_CATEGORY_VIDEO, "OHOS window %u: failed to allocate event queue", sdl_window_id);
        return NULL;
    }
    queue->sdl_window_id = sdl_window_id;
    queue->lock = SDL_CreateMutex();
    if (queue->lock == NULL) {
        SDL_free(queue);
        SDL_LogError(SDL_LOG_CATEGORY_VIDEO, "OHOS window %u: failed to allocate event queue", sdl_window_id);
        return NULL;
    }
    queue->next = g_ohos_window_event_queues;
    g_ohos_window_event_queues = queue;
    return queue;
}

static OHOS_WindowEventQ *OHOS_WindowEventQueue_Find(Uint32 sdl_window_id)
{
    OHOS_WindowEventQ *queue = g_ohos_window_event_queues;
    
    while (queue && queue->sdl_window_id != sdl_window_id) {
        queue = queue->next;
    }
    return queue;
}

static void OHOS_WindowEventQueue_Enqueue(OHOS_WindowEventQ *queue, OHOS_WindowRequest *request)
{
    SDL_assert(queue != NULL);
    SDL_assert(request != NULL);
    SDL_LockMutex(queue->lock);
    if (queue->pending_tail == NULL) {
        queue->pending_head = request;
        queue->pending_tail = request;
    } else {
        queue->pending_tail->next = request;
        queue->pending_tail = request;
    }
    SDL_UnlockMutex(queue->lock);
    /* TODO: Consider merging some similar operations in the future. */
}

static OHOS_WindowRequest *OHOS_WindowEventQueue_Dequeue(OHOS_WindowEventQ *queue)
{
    OHOS_WindowRequest *request = NULL;

    SDL_assert(queue != NULL);
    SDL_LockMutex(queue->lock);
    if (queue->pending_head != NULL) {
        request = queue->pending_head;
        queue->pending_head = request->next;
        if (queue->pending_tail == request) {
            queue->pending_tail = NULL;
        }
        request->next = NULL;
    }
    SDL_UnlockMutex(queue->lock);
    return request;
}

static void OHOS_WindowEventQueue_Clear(OHOS_WindowEventQ *queue)
{
    OHOS_WindowRequest *request = NULL;
    SDL_assert(queue != NULL);
    SDL_LockMutex(queue->lock);
    request = queue->pending_head;
    queue->pending_head = NULL;
    queue->pending_tail = NULL;
    SDL_UnlockMutex(queue->lock);
    while (request != NULL) {
        OHOS_WindowRequest *next = request->next;
        SDL_free(request);
        request = next;
    }
}

static void OHOS_WindowEventQueue_Destroy(OHOS_WindowEventQ *queue)
{
    if (queue == NULL) {
        return;
    }

    if (queue->lock != NULL) {
        SDL_DestroyMutex(queue->lock);
        queue->lock = NULL;
    }
    
    if (queue->sem != NULL) {
        SDL_DestroySemaphore(queue->sem);
        queue->sem = NULL;
    }
    SDL_free(queue);
}

static void OHOS_WindowEventQueue_Unlink(OHOS_WindowEventQ *queue)
{
    OHOS_WindowEventQ *prev = g_ohos_window_event_queues;

    SDL_assert(prev != NULL);
    SDL_assert(queue != NULL);
    if (prev == queue) {
        g_ohos_window_event_queues = queue->next;
    }else {
        OHOS_WindowEventQ *cur = prev->next;
        while (cur != queue) {
            prev = cur;
            cur = cur->next;
        }
        prev->next = queue->next;
    }
    queue->next = NULL;
}

/* Napi tools */

/* SurfaceHolder interfaces */

static void OHOS_SurfaceHolder_OnCreated(OH_ArkUI_SurfaceHolder *holder)
{
    OHNativeWindow *native_window = NULL;
    Uint32 id = 0;
    SDL_Event event;

    id = (Uint32)(uintptr_t)OH_ArkUI_SurfaceHolder_GetUserData(holder);
    native_window = OH_ArkUI_XComponent_GetNativeWindow(holder);
    SDL_zero(event);
    event.type = OHOS_EVENT_GL;
    event.user.code = OHOS_GL_EVENT_SURFACE_CREATED;
    event.user.windowID = id;
    event.user.data1 = (void *)native_window;
    OHOS_EventQueue_Post(&event);
}

static void OHOS_SurfaceHolder_OnChanged(OH_ArkUI_SurfaceHolder *holder, uint64_t width, uint64_t height)
{
    SDL_Event event;
    Uint32 id;
    id = (Uint32)(uintptr_t)OH_ArkUI_SurfaceHolder_GetUserData(holder);

    SDL_LogError(SDL_LOG_CATEGORY_VIDEO, "OHOS surface changed: window=%u %llux%llu", (unsigned)id, (unsigned long long)width, (unsigned long long)height);
    SDL_zero(event);
    event.type = OHOS_EVENT_GL;
    event.user.code = OHOS_GL_EVENT_SURFACE_CHANGED;
    event.user.windowID = id;
    event.user.data1 = (void *)(uintptr_t)width;
    event.user.data2 = (void *)(uintptr_t)height;
    OHOS_EventQueue_Post(&event);
}

static void OHOS_SurfaceHolder_OnDestroyed(OH_ArkUI_SurfaceHolder *holder)
{
    SDL_Event event;
    Uint32 id;
    id = (Uint32)(uintptr_t)OH_ArkUI_SurfaceHolder_GetUserData(holder);
    SDL_zero(event);
    event.type = OHOS_EVENT_GL;
    event.user.code = OHOS_GL_EVENT_SURFACE_DESTROYED;
    event.user.windowID = id;
    OHOS_EventQueue_Post(&event);
}

static void OHOS_SurfaceHolder_OnShown(OH_ArkUI_SurfaceHolder *holder)
{
    (void)holder;
    // TODO: Used to display the hiding and disappearing of layers
}

/* Node tools */


static void OHOS_Node_RegisterEvents(ArkUI_NodeHandle node, Uint32 sdl_window_id)
{
    int32_t result;
    void *user_data = (void *)(intptr_t)sdl_window_id;

    result = OH_ArkUI_NativeModule_RegisterCommonEvent(node, NODE_TOUCH_EVENT, user_data, OHOS_Node_OnTouchEvent);
    if (result != ARKUI_ERROR_CODE_NO_ERROR) {
        SDL_LogError(SDL_LOG_CATEGORY_VIDEO, "OHOS_Node_RegisterEvents: NODE_TOUCH_EVENT failed (%d)", (int)result);
    }

    result = OH_ArkUI_NativeModule_RegisterCommonEvent(node, NODE_ON_MOUSE, user_data, OHOS_Node_OnMouse);
    if (result != ARKUI_ERROR_CODE_NO_ERROR) {
        SDL_LogError(SDL_LOG_CATEGORY_VIDEO, "OHOS_Node_RegisterEvents: NODE_ON_MOUSE failed (%d)", (int)result);
    }

    result = OH_ArkUI_NativeModule_RegisterCommonEvent(node, NODE_ON_KEY_EVENT, user_data, OHOS_Node_OnKeyEvent);
    if (result != ARKUI_ERROR_CODE_NO_ERROR) {
        SDL_LogError(SDL_LOG_CATEGORY_VIDEO, "OHOS_Node_RegisterEvents: NODE_ON_KEY_EVENT failed (%d)", (int)result);
    }

    result = OH_ArkUI_NativeModule_RegisterCommonEvent(node, NODE_ON_FOCUS, user_data, OHOS_Node_OnFocus);
    if (result != ARKUI_ERROR_CODE_NO_ERROR) {
        SDL_LogError(SDL_LOG_CATEGORY_VIDEO, "OHOS_Node_RegisterEvents: NODE_ON_FOCUS failed (%d)", (int)result);
    }

    result = OH_ArkUI_NativeModule_RegisterCommonEvent(node, NODE_ON_BLUR, user_data, OHOS_Node_OnBlur);
    if (result != ARKUI_ERROR_CODE_NO_ERROR) {
        SDL_LogError(SDL_LOG_CATEGORY_VIDEO, "OHOS_Node_RegisterEvents: NODE_ON_BLUR failed (%d)", (int)result);
    }

    // Currently, this set of interfaces does not support the NODE_ON_AXIS event, and callback registration needs to be completed using the old ArkUI_NativeNodeAPI_1
    // result = OH_ArkUI_NativeModule_RegisterCommonEvent(node, NODE_ON_AXIS, user_data, OHOS_Node_OnAxis);
    // if (result != ARKUI_ERROR_CODE_NO_ERROR) {
    //     SDL_LogError(SDL_LOG_CATEGORY_VIDEO, "OHOS_Node_RegisterEvents: OHOS_Node_OnAxis failed (%d)", (int)result);
    // }

    /* After the subsequent SDK update, the interface channel for registering general node events will be restored. */
    OHOS_Tool_EnsureNodeApi();
    result = node_api->registerNodeEvent(node, NODE_ON_AXIS, 0, user_data);
    if (result != ARKUI_ERROR_CODE_NO_ERROR) {
        SDL_LogError(SDL_LOG_CATEGORY_VIDEO, "OHOS_Node_RegisterEvents: NODE_ON_AXIS failed (%d)", (int)result);
    } else {
        node_api->addNodeEventReceiver(node, OHOS_Node_OnNodeEvent);
    }
}

static ArkUI_NodeHandle OHOS_Node_CreateXComponentWithSurfaceHolder(uint32_t sdl_window_id)
{
    ArkUI_NodeHandle xcomponent = NULL;
    OH_ArkUI_SurfaceCallback *callback = NULL;
    OH_ArkUI_SurfaceHolder *holder = NULL;
    ArkUI_NumberValue percent[] = { { .f32 = 1.0f } };
    ArkUI_AttributeItem percent_item = { percent, 1 };
    ArkUI_NumberValue focus_value[] = { { .i32 = 1 } };
    ArkUI_AttributeItem focus_item = { focus_value, 1 };
    ArkUI_AttributeItem id_item = { NULL };
    char id_buf[32];

    SDL_snprintf(id_buf, sizeof(id_buf), "sdl_xcomponent_%u", (unsigned int)sdl_window_id);
    SDL_LogInfo(SDL_LOG_CATEGORY_VIDEO, "OHOS xcomponent: window=%u id=%s", (unsigned int)sdl_window_id, id_buf);
    id_item.string = id_buf;

    xcomponent = node_api->createNode(ARKUI_NODE_XCOMPONENT);
    node_api->setAttribute(xcomponent, NODE_WIDTH_PERCENT, &percent_item);
    node_api->setAttribute(xcomponent, NODE_HEIGHT_PERCENT, &percent_item);
    node_api->setAttribute(xcomponent, NODE_XCOMPONENT_ID, &id_item);
    /* Keyboard events only reach a focused node, so make the surface focusable by design
       and let a click hand it the focus as well. */
    node_api->setAttribute(xcomponent, NODE_FOCUSABLE, &focus_item);
    node_api->setAttribute(xcomponent, NODE_FOCUS_ON_TOUCH, &focus_item);
    holder = OH_ArkUI_SurfaceHolder_Create(xcomponent);
    callback = OH_ArkUI_SurfaceCallback_Create();
    OH_ArkUI_SurfaceHolder_SetUserData(holder, (void *)(intptr_t)sdl_window_id);
    OH_ArkUI_SurfaceCallback_SetSurfaceCreatedEvent(callback, OHOS_SurfaceHolder_OnCreated);
    OH_ArkUI_SurfaceCallback_SetSurfaceChangedEvent(callback, OHOS_SurfaceHolder_OnChanged);
    OH_ArkUI_SurfaceCallback_SetSurfaceDestroyedEvent(callback, OHOS_SurfaceHolder_OnDestroyed);
    SDL_LogInfo(SDL_LOG_CATEGORY_VIDEO, "OHOS xcomponent: node=%p holder=%p callback=%p add=%d",
                (void *)xcomponent, (void *)holder, (void *)callback,
                (int)OH_ArkUI_SurfaceHolder_AddSurfaceCallback(holder, callback));
    return xcomponent;
}

static void OHOS_Node_DestroyXComponent()
{}

/* NodeContent tools */

static void OHOS_NodeContent_OnEvent(ArkUI_NodeContentEvent *event)
{
    ArkUI_NodeContentEventType type;
    ArkUI_NodeHandle node = NULL;
    ArkUI_NodeContentHandle node_content = NULL;
    uint32_t sdl_window_id = 0;

    node_content = OH_ArkUI_NodeContentEvent_GetNodeContentHandle(event);
    type = OH_ArkUI_NodeContentEvent_GetEventType(event);
    sdl_window_id = (uint32_t)(intptr_t)OH_ArkUI_NodeContent_GetUserData(node_content);
    SDL_LogInfo(SDL_LOG_CATEGORY_VIDEO, "OHOS node content: event=%d content=%p window=%u",
                (int)type, (void *)node_content, (unsigned int)sdl_window_id);

    if (type != NODE_CONTENT_EVENT_ON_ATTACH_TO_WINDOW) {
        return;
    }

    node = OHOS_Node_CreateXComponentWithSurfaceHolder(sdl_window_id);
    if (node == NULL) {
        SDL_LogError(SDL_LOG_CATEGORY_VIDEO, "OHOS node content: xcomponent creation failed");
        return;
    }
    OHOS_Node_RegisterEvents(node, sdl_window_id);

    SDL_LogInfo(SDL_LOG_CATEGORY_VIDEO, "OHOS node content: add %p to %p -> %d",
                (void *)node, (void *)node_content,
                (int)OH_ArkUI_NodeContent_AddNode(node_content, node));

    SDL_LogInfo(SDL_LOG_CATEGORY_VIDEO, "OHOS node content: focus request -> %d",
                (int)OH_ArkUI_FocusRequest(node));
}

/* JS thread-related processing interfaces */
static napi_ref                 g_ohos_ability_ref =               NULL;
static napi_ref                 g_ohos_i18n_ref =                  NULL;
static napi_ref                 g_ohos_window_stage_ref =          NULL;
static Uint32                   g_ohos_main_window_id =            0;

static NativeResourceManager   *g_ohos_resource_manager =          NULL;

static napi_threadsafe_function g_ohos_window_request_tsf =        NULL;
static napi_threadsafe_function g_ohos_app_terminate_tsf =         NULL;
static napi_threadsafe_function g_ohos_factory_request_tsf =       NULL;
static char                     g_ohos_app_library[56] =           "";

static SDL_bool                 g_ohos_app_started =               SDL_FALSE;

/* Window event listeners */

typedef struct OHOS_WindowListener
{
    Uint32  sdl_window_id;
    int32_t ohos_window_id;
} OHOS_WindowListener;

static napi_value OHOS_JS_Window_OnWillClose(napi_env env, napi_callback_info info)
{
    void *data = NULL;
    OHOS_WindowListener *listener = NULL;
    SDL_Event event;
    napi_deferred deferred = NULL;
    napi_value promise = NULL;
    napi_value result = NULL;

    napi_get_cb_info(env, info, 0, NULL, NULL, &data);
    listener = (OHOS_WindowListener *)data;
    SDL_zero(event);
    event.type = OHOS_EVENT_WINDOW;
    event.user.code = OHOS_WINDOW_EVENT_WILL_CLOSE;
    event.user.windowID = listener->sdl_window_id;
    OHOS_EventQueue_Post(&event);

    napi_create_promise(env, &deferred, &promise);
    napi_get_boolean(env, true, &result);
    napi_resolve_deferred(env, deferred, result);

    return promise;
}

static napi_value OHOS_JS_Window_OnWindowEvent(napi_env env, napi_callback_info info)
{
    size_t argc = 1;
    napi_value argv[1] = { NULL };
    napi_value retval = NULL;
    void *data = NULL;
    OHOS_WindowListener *listener = NULL;
    SDL_Event event;
    int32_t event_type = 0;

    napi_get_cb_info(env, info, &argc, argv, NULL, &data);
    listener = (OHOS_WindowListener *)data;
    napi_get_value_int32(env, argv[0], &event_type);

    SDL_zero(event);
    event.type = OHOS_EVENT_WINDOW;
    event.user.code = OHOS_WINDOW_EVENT_STATE_CHANGED;
    event.user.windowID = listener->sdl_window_id;
    event.user.data1 = (void *)(uintptr_t)event_type;
    OHOS_EventQueue_Post(&event);

    if (event_type == 7 /* WINDOW_DESTROYED */) {
        SDL_free(listener);
    }

    napi_get_undefined(env, &retval);
    return retval;
}

static napi_value OHOS_JS_Window_OnRectChange(napi_env env, napi_callback_info info)
{
    napi_value retval = NULL;
    void *data = NULL;
    OHOS_WindowListener *listener = NULL;
    WindowManager_WindowProperties properties;
    SDL_Rect *rect = NULL;
    SDL_Event event;

    napi_get_cb_info(env, info, 0, NULL, NULL, &data);
    listener = (OHOS_WindowListener *)data;
    rect = (SDL_Rect *)SDL_calloc(1, sizeof(SDL_Rect));

    OH_WindowManager_GetWindowProperties(listener->ohos_window_id, &properties);

    /* drawableRect is relative to the window origin, windowRect to the screen origin. */
    rect->x = (int32_t)properties.windowRect.posX + (int32_t)properties.drawableRect.posX;
    rect->y = (int32_t)properties.windowRect.posY + (int32_t)properties.drawableRect.posY;
    rect->w = (int32_t)properties.drawableRect.width;
    rect->h = (int32_t)properties.drawableRect.height;

    SDL_LogError(SDL_LOG_CATEGORY_VIDEO, "OHOS rect change: window=%d,%d %dx%d drawable=%d,%d %dx%d", (int)properties.windowRect.posX, (int)properties.windowRect.posY, (int)properties.windowRect.width, (int)properties.windowRect.height, (int)properties.drawableRect.posX, (int)properties.drawableRect.posY, (int)properties.drawableRect.width, (int)properties.drawableRect.height);
    SDL_zero(event);
    event.type = OHOS_EVENT_WINDOW;
    event.user.code = OHOS_WINDOW_EVENT_RECT_CHANGED;
    event.user.windowID = listener->sdl_window_id;
    event.user.data1 = (void *)rect;
    event.user.data2 = (void *)(uintptr_t)properties.displayId;
    OHOS_EventQueue_Post(&event);

    napi_get_undefined(env, &retval);
    return retval;
}

static napi_value OHOS_JS_Window_OnStatusChange(napi_env env, napi_callback_info info)
{
    size_t argc = 1;
    napi_value argv[1] = { NULL };
    napi_value retval = NULL;
    void *data = NULL;
    OHOS_WindowListener *listener = NULL;
    SDL_Event sdl_event;
    int32_t status = 0;

    napi_get_cb_info(env, info, &argc, argv, NULL, &data);
    listener = (OHOS_WindowListener *)data;
    napi_get_value_int32(env, argv[0], &status);

    SDL_zero(sdl_event);
    sdl_event.type = OHOS_EVENT_WINDOW;
    sdl_event.user.code = OHOS_WINDOW_EVENT_STATUS_CHANGED;
    sdl_event.user.windowID = listener->sdl_window_id;
    sdl_event.user.data1 = (void *)(intptr_t)status;
    OHOS_EventQueue_Post(&sdl_event);

    napi_get_undefined(env, &retval);
    return retval;
}

static napi_value OHOS_JS_Window_OnDisplayIdChange(napi_env env, napi_callback_info info)
{
    size_t argc = 1;
    napi_value argv[1] = { NULL };
    napi_value retval = NULL;
    void *data = NULL;
    OHOS_WindowListener *listener = NULL;
    SDL_Event sdl_event;
    int32_t display_id = 0;

    napi_get_cb_info(env, info, &argc, argv, NULL, &data);
    listener = (OHOS_WindowListener *)data;
    napi_get_value_int32(env, argv[0], &display_id);

    SDL_zero(sdl_event);
    sdl_event.type = OHOS_EVENT_WINDOW;
    sdl_event.user.code = OHOS_WINDOW_EVENT_DISPLAY_CHANGED;
    sdl_event.user.windowID = listener->sdl_window_id;
    sdl_event.user.data1 = (void *)(intptr_t)display_id;
    OHOS_EventQueue_Post(&sdl_event);

    napi_get_undefined(env, &retval);
    return retval;
}

static napi_value OHOS_JS_Window_OnVisibilityChange(napi_env env, napi_callback_info info)
{
    size_t argc = 1;
    napi_value argv[1] = { NULL };
    napi_value retval = NULL;
    void *data = NULL;
    OHOS_WindowListener *listener = NULL;
    SDL_Event sdl_event;
    bool visible = false;

    napi_get_cb_info(env, info, &argc, argv, NULL, &data);
    listener = (OHOS_WindowListener *)data;
    napi_get_value_bool(env, argv[0], &visible);

    SDL_zero(sdl_event);
    sdl_event.type = OHOS_EVENT_WINDOW;
    sdl_event.user.code = OHOS_WINDOW_EVENT_VISIBILITY_CHANGED;
    sdl_event.user.windowID = listener->sdl_window_id;
    sdl_event.user.data1 = (void *)(intptr_t)(visible ? SDL_TRUE : SDL_FALSE);
    OHOS_EventQueue_Post(&sdl_event);

    napi_get_undefined(env, &retval);
    return retval;
}

static void OHOS_JS_Window_RegisterListeners(napi_env env, napi_value window, Uint32 sdl_window_id, int32_t ohos_window_id)
{
    napi_value on_fn = NULL;
    napi_value type = NULL;
    napi_value handler = NULL;
    napi_value argv[2];
    napi_value ignored = NULL;
    OHOS_WindowListener *listener = NULL;
    void *data = NULL;

    listener = (OHOS_WindowListener *)SDL_calloc(1, sizeof(OHOS_WindowListener));
    if (listener == NULL) {
        SDL_OutOfMemory();
        return;
    }
    listener->sdl_window_id = sdl_window_id;
    listener->ohos_window_id = ohos_window_id;
    data = (void *)listener;

    napi_get_named_property(env, window, "on", &on_fn);

    napi_create_string_utf8(env, "windowEvent", NAPI_AUTO_LENGTH, &type);
    napi_create_function(env, "ohosWindowEvent", NAPI_AUTO_LENGTH, OHOS_JS_Window_OnWindowEvent, data, &handler);
    argv[0] = type;
    argv[1] = handler;
    napi_call_function(env, window, on_fn, 2, argv, &ignored);

    napi_create_string_utf8(env, "windowRectChange", NAPI_AUTO_LENGTH, &type);
    napi_create_function(env, "ohosWindowRectChange", NAPI_AUTO_LENGTH, OHOS_JS_Window_OnRectChange, data, &handler);
    argv[0] = type;
    argv[1] = handler;
    napi_call_function(env, window, on_fn, 2, argv, &ignored);

    napi_create_string_utf8(env, "windowStatusChange", NAPI_AUTO_LENGTH, &type);
    napi_create_function(env, "ohosWindowStatusChange", NAPI_AUTO_LENGTH, OHOS_JS_Window_OnStatusChange, data, &handler);
    argv[0] = type;
    argv[1] = handler;
    napi_call_function(env, window, on_fn, 2, argv, &ignored);

    napi_create_string_utf8(env, "displayIdChange", NAPI_AUTO_LENGTH, &type);
    napi_create_function(env, "ohosDisplayIdChange", NAPI_AUTO_LENGTH, OHOS_JS_Window_OnDisplayIdChange, data, &handler);
    argv[0] = type;
    argv[1] = handler;
    napi_call_function(env, window, on_fn, 2, argv, &ignored);

    napi_create_string_utf8(env, "windowVisibilityChange", NAPI_AUTO_LENGTH, &type);
    napi_create_function(env, "ohosWindowVisibilityChange", NAPI_AUTO_LENGTH, OHOS_JS_Window_OnVisibilityChange, data, &handler);
    argv[0] = type;
    argv[1] = handler;
    napi_call_function(env, window, on_fn, 2, argv, &ignored);

    napi_create_string_utf8(env, "windowWillClose", NAPI_AUTO_LENGTH, &type);
    napi_create_function(env, "ohosWindowWillClose", NAPI_AUTO_LENGTH, OHOS_JS_Window_OnWillClose, data, &handler);
    argv[0] = type;
    argv[1] = handler;
    napi_call_function(env, window, on_fn, 2, argv, &ignored);
}

static void OHOS_JS_Window_UnregisterListeners(napi_env env, napi_value window)
{
    napi_value off_fn = NULL;
    napi_value type = NULL;
    napi_value ignored = NULL;

    napi_get_named_property(env, window, "off", &off_fn);

    napi_create_string_utf8(env, "windowEvent", NAPI_AUTO_LENGTH, &type);
    napi_call_function(env, window, off_fn, 1, &type, &ignored);

    napi_create_string_utf8(env, "windowRectChange", NAPI_AUTO_LENGTH, &type);
    napi_call_function(env, window, off_fn, 1, &type, &ignored);

    napi_create_string_utf8(env, "windowStatusChange", NAPI_AUTO_LENGTH, &type);
    napi_call_function(env, window, off_fn, 1, &type, &ignored);

    napi_create_string_utf8(env, "displayIdChange", NAPI_AUTO_LENGTH, &type);
    napi_call_function(env, window, off_fn, 1, &type, &ignored);

    napi_create_string_utf8(env, "windowVisibilityChange", NAPI_AUTO_LENGTH, &type);
    napi_call_function(env, window, off_fn, 1, &type, &ignored);

    napi_create_string_utf8(env, "windowWillClose", NAPI_AUTO_LENGTH, &type);
    napi_call_function(env, window, off_fn, 1, &type, &ignored);
}

static napi_value OHOS_JS_Window_Dispatch(napi_env env, napi_callback_info info);

static napi_value OHOS_JS_Window_OnRequestDone(napi_env env, napi_callback_info info)
{
    napi_value retval = NULL;
    napi_value dispatch_fn = NULL;
    void *data = NULL;
    OHOS_WindowRequest *request = NULL;
    OHOS_WindowEventQ *queue = NULL;
    SDL_bool destroyed = SDL_FALSE;

    napi_get_cb_info(env, info, 0, NULL, NULL, &data);
    request = (OHOS_WindowRequest *)data;
    queue = (OHOS_WindowEventQ *)request->queue;
    destroyed = (request->cmd == OHOS_WINDOW_DESTROY) ? SDL_TRUE : SDL_FALSE;

    if (request->sem != NULL) {
        SDL_SemPost(request->sem);
    }
    if (request->title != NULL) {
        SDL_free(request->title);
    }
    SDL_free(request);

    /* The next request used to be started from the command's promise, which never
       runs when that promise rejects, so the queue is restarted from here instead. */
    if (!destroyed && queue != NULL) {
        napi_create_function(env, "dispatch", NAPI_AUTO_LENGTH, OHOS_JS_Window_Dispatch, queue, &dispatch_fn);
        napi_call_function(env, NULL, dispatch_fn, 0, NULL, NULL);
    }

    napi_get_undefined(env, &retval);
    return retval;
}

static napi_value OHOS_JS_Window_OnContentLoaded(napi_env env, napi_callback_info info)
{
    napi_value retval = NULL;

    /* The page creates the XComponent itself and hands it over through handleNodeContent,
       so nothing has to be built here. */
    napi_get_undefined(env, &retval);
    return retval;
}

static napi_value OHOS_JS_Window_OnWindowObtained(napi_env env, napi_callback_info info)
{
    size_t argc = 1;
    napi_value argv[1] = { NULL };
    napi_value load_content_fn = NULL, fn = NULL;
    void *data = NULL;
    OHOS_WindowRequest *request = NULL;
    napi_value promise = NULL;
    napi_value path = NULL, properteis = NULL, id = NULL;
    napi_value storage = NULL;
    napi_value load_args[2] = { NULL, NULL };
    SDL_Event event;

    napi_get_cb_info(env, info, &argc, argv, NULL, &data);
    request = (OHOS_WindowRequest *)data;
    napi_create_reference(env, argv[0], 1, request->ohos_window_ref_slot);
    request->ohos_window_ref_value = *request->ohos_window_ref_slot;
    napi_get_named_property(env, argv[0], "getWindowProperties", &fn);
    napi_call_function(env, argv[0], fn, 0, NULL, &properteis);
    napi_get_named_property(env, properteis, "id", &id);
    {
        napi_value win_rect = NULL, r = NULL;
        int32_t l = 0, t = 0, w = 0, h = 0;

        napi_get_named_property(env, properteis, "windowRect", &win_rect);
        if (win_rect != NULL) {
            napi_get_named_property(env, win_rect, "left", &r); napi_get_value_int32(env, r, &l);
            napi_get_named_property(env, win_rect, "top", &r); napi_get_value_int32(env, r, &t);
            napi_get_named_property(env, win_rect, "width", &r); napi_get_value_int32(env, r, &w);
            napi_get_named_property(env, win_rect, "height", &r); napi_get_value_int32(env, r, &h);
            SDL_LogError(SDL_LOG_CATEGORY_VIDEO, "OHOS window rect: %d,%d %dx%d", l, t, w, h);
        }
    }
    napi_get_value_int32(env, id, request->ohos_window_id_slot);
    request->ohos_window_id_value = *request->ohos_window_id_slot;

    /* Hand the OHOS window id to the SDL thread; SDL_WindowData stores it for the
       cursor hooks, which need it to address the window. */
    SDL_zero(event);
    event.type = OHOS_EVENT_WINDOW;
    event.user.code = OHOS_WINDOW_EVENT_ID_ASSIGNED;
    event.user.windowID = request->sdl_window_id;
    event.user.data1 = (void *)(intptr_t)request->ohos_window_id_value;
    OHOS_EventQueue_Post(&event);

    /* The window id is known now, so the window listeners can carry it. */
    OHOS_JS_Window_RegisterListeners(env, argv[0], request->sdl_window_id, request->ohos_window_id_value);
    napi_create_string_utf8(env, g_ohos_window_page_name, NAPI_AUTO_LENGTH, &path);
    napi_get_named_property(env, argv[0], "loadContent", &load_content_fn);

    /* The page reads the createInfo object out of the storage this library hands over. */
    if (g_ohos_local_storage_factory_ref != NULL) {
        napi_value factory = NULL;
        napi_value create_info = NULL;
        napi_value properties = NULL;
        napi_value window_id_value = NULL;

        napi_get_reference_value(env, g_ohos_local_storage_factory_ref, &factory);

        napi_create_object(env, &create_info);
        napi_create_uint32(env, request->sdl_window_id, &window_id_value);
        napi_set_named_property(env, create_info, "sdlWindowId", window_id_value);

        napi_create_object(env, &properties);
        napi_set_named_property(env, properties, "createInfo", create_info);

        napi_call_function(env, factory, factory, 1, &properties, &storage);
    }

    load_args[0] = path;
    load_args[1] = storage;
    SDL_LogInfo(SDL_LOG_CATEGORY_VIDEO, "OHOS window: page=%s storage=%p",
                g_ohos_window_page_name, (void *)storage);
    napi_call_function(env, argv[0], load_content_fn, storage != NULL ? 2 : 1, load_args, &promise);

    return promise;
}

static napi_value OHOS_JS_Window_OnCreate(napi_env env, napi_callback_info info)
{
    void *data = NULL;
    OHOS_WindowRequest *request = NULL;
    napi_value stage = NULL;
    napi_value promise = NULL;

    napi_get_cb_info(env, info, NULL, NULL, NULL, &data);
    request = (OHOS_WindowRequest *)data;
    napi_get_reference_value(env, g_ohos_window_stage_ref, &stage);
    if (request->sdl_window_id == g_ohos_main_window_id) {
        napi_value get_main_window_fn = NULL;
        napi_get_named_property(env, stage, "getMainWindow", &get_main_window_fn);
        napi_call_function(env, stage, get_main_window_fn, 0, NULL, &promise);
    } else {
        napi_value create_sub_window_with_options_fn = NULL;
        napi_value options = NULL;
        char name_buf[64];
        napi_value name = NULL;
        napi_value title = NULL;
        napi_value decor_enable = NULL;
        size_t argc = 2;
        napi_value argv[2] = { NULL };

        SDL_snprintf(name_buf, sizeof(name_buf), "%s_%u", OHOS_WINDOW_SUBWINDOW_NAME, (unsigned int)request->sdl_window_id);
        napi_create_string_utf8(env, name_buf, NAPI_AUTO_LENGTH, &name);
        napi_create_object(env, &options);
        napi_create_string_utf8(env, OHOS_WINDOW_SUBWINDOW_TITLE, NAPI_AUTO_LENGTH, &title);
        napi_get_boolean(env, true, &decor_enable);
        napi_set_named_property(env, options, "enableDecor", decor_enable);
        napi_set_named_property(env, options, "title", title);
        napi_get_named_property(env, stage, "createSubWindowWithOptions", &create_sub_window_with_options_fn);
        argv[0] = name;
        argv[1] = options;
        napi_call_function(env, stage, create_sub_window_with_options_fn, argc, argv, &promise);
    }
    return promise;
}

static napi_value OHOS_JS_Window_OnDestroy(napi_env env, napi_callback_info info)
{
    void *data;
    OHOS_WindowRequest *request = NULL;
    napi_value destroy_fn = NULL, promise = NULL;

    napi_get_cb_info(env, info, 0, NULL, NULL, &data);
    request = (OHOS_WindowRequest *)data;


    if (request->sdl_window_id == g_ohos_main_window_id) {
        napi_value stage = NULL;
        napi_delete_reference(env, request->ohos_window_ref_value);
        napi_get_reference_value(env, g_ohos_window_stage_ref, &stage);
        napi_get_named_property(env, stage, "releaseUIContent", &destroy_fn);
        napi_call_function(env, stage, destroy_fn, 0, NULL, &promise);
    } else {
        napi_value window = NULL;
        napi_get_reference_value(env, request->ohos_window_ref_value, &window);
        napi_delete_reference(env, request->ohos_window_ref_value);
        napi_get_named_property(env, window, "destroyWindow", &destroy_fn);
        napi_call_function(env, window, destroy_fn, 0, NULL, &promise);
    }
    return promise;
}

static napi_value OHOS_JS_Window_OnSetBordered(napi_env env, napi_callback_info info)
{
    void *data = NULL;
    OHOS_WindowRequest *request = NULL;
    napi_value fn = NULL, promise = NULL, window = NULL, bordered = NULL;

    napi_get_cb_info(env, info, 0, NULL, NULL, &data);
    request = (OHOS_WindowRequest *)data;
    napi_get_boolean(env, (request->bordered == SDL_TRUE) ? true : false, &bordered);
    napi_get_reference_value(env, request->ohos_window_ref_value, &window);
    napi_get_named_property(env, window, "setWindowDecorVisible", &fn);
    napi_call_function(env, window, fn, 1, &bordered, &promise);
    return promise;
}

static napi_value OHOS_JS_Window_OnSetPos(napi_env env, napi_callback_info info)
{
    int32_t result;
    void *data = NULL;
    OHOS_WindowRequest *request = NULL;
    WindowManager_WindowProperties window_properties;
    napi_value retval = NULL;
    int32_t pos_y_offset = 0;
    int32_t pos_x = 0, pos_y = 0;
    napi_value window = NULL, fn = NULL, promise = NULL;
    napi_value argv[2] = { NULL };

    napi_get_cb_info(env, info, 0, NULL, NULL, &data);
    request = (OHOS_WindowRequest *)data;
    result = OH_WindowManager_GetWindowProperties(request->ohos_window_id_value, &window_properties);
    if (result != 0) {
        napi_get_undefined(env, &retval);
        return retval;
    }
    pos_y_offset = window_properties.drawableRect.posY;
    pos_x = (int32_t)request->pos_x;
    pos_y = (int32_t)request->pos_y - pos_y_offset;
    napi_create_int32(env, pos_x, &argv[0]);
    napi_create_int32(env, pos_y, &argv[1]);
    napi_get_reference_value(env, request->ohos_window_ref_value, &window);
    napi_get_named_property(env, window, "moveWindowToGlobalDisplay", &fn);
    napi_call_function(env, window, fn, 2, argv, &promise);

    return promise;
}

static napi_value OHOS_JS_Window_OnSetResizable(napi_env env, napi_callback_info info)
{
    void *data = NULL;
    OHOS_WindowRequest *request = NULL;
    napi_value window = NULL, fn = NULL, arg = NULL, promise = NULL;

    napi_get_cb_info(env, info, 0, NULL, NULL, &data);
    request = (OHOS_WindowRequest *)data;
    napi_get_reference_value(env, request->ohos_window_ref_value, &window);
    napi_get_boolean(env, request->resizable ? true : false, &arg);
    napi_get_named_property(env, window, "setResizeByDragEnabled", &fn);
    napi_call_function(env, window, fn, 1, &arg, &promise);

    return promise;
}

static napi_value OHOS_JS_Window_OnSetWindowLimits(napi_env env, OHOS_WindowRequest *request, SDL_bool minimum)
{
    napi_value window = NULL, limits = NULL, fn = NULL, promise = NULL;
    napi_value value = NULL;

    napi_get_reference_value(env, request->ohos_window_ref_value, &window);

    /* Unset members stay at 0, which keeps the current limit untouched. */
    napi_create_object(env, &limits);
    napi_create_int32(env, request->width, &value);
    napi_set_named_property(env, limits, minimum ? "minWidth" : "maxWidth", value);
    napi_create_int32(env, request->height, &value);
    napi_set_named_property(env, limits, minimum ? "minHeight" : "maxHeight", value);

    napi_get_named_property(env, window, "setWindowLimits", &fn);
    napi_call_function(env, window, fn, 1, &limits, &promise);

    return promise;
}

static napi_value OHOS_JS_Window_OnSetMinimumSize(napi_env env, napi_callback_info info)
{
    void *data = NULL;
    OHOS_WindowRequest *request = NULL;

    napi_get_cb_info(env, info, 0, NULL, NULL, &data);
    request = (OHOS_WindowRequest *)data;
    return OHOS_JS_Window_OnSetWindowLimits(env, request, SDL_TRUE);
}

static napi_value OHOS_JS_Window_OnSetMaximumSize(napi_env env, napi_callback_info info)
{
    void *data = NULL;
    OHOS_WindowRequest *request = NULL;

    napi_get_cb_info(env, info, 0, NULL, NULL, &data);
    request = (OHOS_WindowRequest *)data;
    return OHOS_JS_Window_OnSetWindowLimits(env, request, SDL_FALSE);
}

static napi_value OHOS_JS_Window_OnMaximize(napi_env env, napi_callback_info info)
{
    void *data = NULL;
    OHOS_WindowRequest *request = NULL;
    napi_value window = NULL, fn = NULL, arg = NULL, promise = NULL;

    napi_get_cb_info(env, info, 0, NULL, NULL, &data);
    request = (OHOS_WindowRequest *)data;
    if (request->sdl_window_id != g_ohos_main_window_id) {
        napi_get_undefined(env, &promise);
        return promise;
    }

    napi_get_reference_value(env, request->ohos_window_ref_value, &window);
    napi_get_named_property(env, window, "maximize", &fn);
    napi_create_int32(env, OHOS_WINDOW_PRESENTATION_EXIT_IMMERSIVE, &arg);
    napi_call_function(env, window, fn, 1, &arg, &promise);

    return promise;
}

static napi_value OHOS_JS_Window_OnMinimize(napi_env env, napi_callback_info info)
{
    void *data = NULL;
    OHOS_WindowRequest *request = NULL;
    napi_value window = NULL, fn = NULL, promise = NULL;

    napi_get_cb_info(env, info, 0, NULL, NULL, &data);
    request = (OHOS_WindowRequest *)data;
    if (request->sdl_window_id != g_ohos_main_window_id) {
        napi_get_undefined(env, &promise);
        return promise;
    }

    napi_get_reference_value(env, request->ohos_window_ref_value, &window);
    napi_get_named_property(env, window, "minimize", &fn);
    napi_call_function(env, window, fn, 0, NULL, &promise);

    return promise;
}

static napi_value OHOS_JS_Window_OnRestore(napi_env env, napi_callback_info info)
{
    void *data = NULL;
    OHOS_WindowRequest *request = NULL;
    napi_value window = NULL, fn = NULL, promise = NULL;

    napi_get_cb_info(env, info, 0, NULL, NULL, &data);
    request = (OHOS_WindowRequest *)data;
    if (request->sdl_window_id != g_ohos_main_window_id) {
        napi_get_undefined(env, &promise);
        return promise;
    }

    napi_get_reference_value(env, request->ohos_window_ref_value, &window);
    napi_get_named_property(env, window, "restore", &fn);
    napi_call_function(env, window, fn, 0, NULL, &promise);

    return promise;
}

static napi_value OHOS_JS_Window_OnRaise(napi_env env, napi_callback_info info)
{
    void *data = NULL;
    OHOS_WindowRequest *request = NULL;
    napi_value window = NULL, fn = NULL, promise = NULL;

    napi_get_cb_info(env, info, 0, NULL, NULL, &data);
    request = (OHOS_WindowRequest *)data;

    /* raiseToAppTop() only applies to subwindows. */
    if (request->sdl_window_id == g_ohos_main_window_id) {
        napi_get_undefined(env, &promise);
        return promise;
    }

    napi_get_reference_value(env, request->ohos_window_ref_value, &window);
    napi_get_named_property(env, window, "raiseToAppTop", &fn);
    napi_call_function(env, window, fn, 0, NULL, &promise);

    return promise;
}

static napi_value OHOS_JS_Window_OnShow(napi_env env, napi_callback_info info)
{
    void *data = NULL;
    OHOS_WindowRequest *request = NULL;
    napi_value window = NULL, fn = NULL, promise = NULL;

    napi_get_cb_info(env, info, 0, NULL, NULL, &data);
    request = (OHOS_WindowRequest *)data;
    napi_get_reference_value(env, request->ohos_window_ref_value, &window);

    if (request->shown) {
        /* There is no hide(); a hidden main window comes back with restore(). */
        napi_get_named_property(env, window,
                                (request->sdl_window_id == g_ohos_main_window_id) ? "restore" : "showWindow",
                                &fn);
        napi_call_function(env, window, fn, 0, NULL, &promise);
    } else {
        /* There is no hide(); minimizing is the only way to take it off screen. */
        napi_get_named_property(env, window, "minimize", &fn);
        napi_call_function(env, window, fn, 0, NULL, &promise);
    }

    return promise;
}

static napi_value OHOS_JS_Window_OnSetFullscreen(napi_env env, napi_callback_info info)
{
    void *data = NULL;
    OHOS_WindowRequest *request = NULL;
    napi_value window = NULL, fn = NULL, arg = NULL, promise = NULL;

    napi_get_cb_info(env, info, 0, NULL, NULL, &data);
    request = (OHOS_WindowRequest *)data;
    SDL_LogError(SDL_LOG_CATEGORY_VIDEO,
                 "OHOS set fullscreen: window=%u main=%u fullscreen=%d",
                 (unsigned)request->sdl_window_id, (unsigned)g_ohos_main_window_id,
                 (int)request->fullscreen);

    if (request->sdl_window_id != g_ohos_main_window_id) {
        napi_get_undefined(env, &promise);
        return promise;
    }

    napi_get_reference_value(env, request->ohos_window_ref_value, &window);

    if (request->fullscreen) {
        napi_get_named_property(env, window, "maximize", &fn);
        napi_create_int32(env, OHOS_WINDOW_PRESENTATION_ENTER_IMMERSIVE, &arg);
        napi_call_function(env, window, fn, 1, &arg, &promise);
    } else {
        napi_get_named_property(env, window, "recover", &fn);
        napi_call_function(env, window, fn, 0, NULL, &promise);
    }

    return promise;
}

static napi_value OHOS_JS_Window_OnSetTitle(napi_env env, napi_callback_info info)
{
    void *data = NULL;
    OHOS_WindowRequest *request = NULL;
    napi_value window = NULL, fn = NULL, arg = NULL, promise = NULL;

    napi_get_cb_info(env, info, 0, NULL, NULL, &data);
    request = (OHOS_WindowRequest *)data;
    napi_get_reference_value(env, request->ohos_window_ref_value, &window);
    napi_create_string_utf8(env, request->title, NAPI_AUTO_LENGTH, &arg);
    napi_get_named_property(env, window, "setWindowTitle", &fn);
    napi_call_function(env, window, fn, 1, &arg, &promise);

    return promise;
}

static napi_value OHOS_JS_Window_OnSetSize(napi_env env, napi_callback_info info)
{
    void *data = NULL;
    OHOS_WindowRequest *request = NULL;
    napi_value window = NULL;
    napi_value context = NULL;
    napi_value fn = NULL;
    napi_value arg = NULL;
    napi_value result = NULL;
    napi_value exception = NULL;
    napi_value argv[2] = { NULL, NULL };
    napi_value promise = NULL;
    bool decor_visible = false;
    double decor_vp = 0.0;
    double decor_px = 0.0;
    bool pending = false;
    int32_t width = 0;
    int32_t height = 0;

    napi_get_cb_info(env, info, 0, NULL, NULL, &data);
    request = (OHOS_WindowRequest *)data;
    napi_get_reference_value(env, request->ohos_window_ref_value, &window);

    /* Ask the window whether it really shows a title bar instead of trusting the
       request: the previous call may have been rejected by the platform. */
    if (napi_get_named_property(env, window, "getWindowDecorVisible", &fn) == napi_ok &&
        napi_call_function(env, window, fn, 0, NULL, &result) == napi_ok) {
        napi_get_value_bool(env, result, &decor_visible);
    } else {
        decor_visible = (request->bordered == SDL_TRUE);
    }

    /* A window is sized including its title bar while the request carries the size
       of the content area, so the title bar has to be added on top. */
    if (decor_visible) {
        if (napi_get_named_property(env, window, "getWindowDecorHeight", &fn) == napi_ok &&
            napi_call_function(env, window, fn, 0, NULL, &result) == napi_ok) {
            napi_get_value_double(env, result, &decor_vp);

            /* Convert with the window's own UIContext so vp and px are converted
               exactly the way ArkUI converted them when it laid the window out. */
            if (napi_get_named_property(env, window, "getUIContext", &fn) == napi_ok &&
                napi_call_function(env, window, fn, 0, NULL, &context) == napi_ok &&
                napi_get_named_property(env, context, "vp2px", &fn) == napi_ok &&
                napi_create_double(env, decor_vp, &arg) == napi_ok &&
                napi_call_function(env, context, fn, 1, &arg, &result) == napi_ok) {
                napi_get_value_double(env, result, &decor_px);
            }
        }
    }

    /* A rejected call leaves a pending exception that would break the rest of the
       promise chain; the title bar is then simply not accounted for. */
    napi_is_exception_pending(env, &pending);
    if (pending) {
        napi_get_and_clear_last_exception(env, &exception);
        decor_vp = 0.0;
        decor_px = 0.0;
    }

    width = request->width;
    height = request->height + (int32_t)SDL_lround(decor_px);

    /* Temporary: shows what the platform reports until the sizes are trusted. */
    SDL_LogError(SDL_LOG_CATEGORY_VIDEO,
                 "OHOS set size: requested=%dx%d visible=%d decor=%.1fvp/%.1fpx send=%dx%d",
                 request->width, request->height, (int)decor_visible,
                 decor_vp, decor_px, width, height);

    napi_create_int32(env, width, &argv[0]);
    napi_create_int32(env, height, &argv[1]);
    napi_get_named_property(env, window, "resize", &fn);
    napi_call_function(env, window, fn, 2, argv, &promise);
    return promise;
}

static napi_value OHOS_JS_Window_Destroy(napi_env env, napi_value promise, OHOS_WindowRequest *request)
{
    promise = OHOS_Tool_PromiseThen(env, promise, OHOS_JS_Window_OnDestroy, request, NULL);
    return promise;
}

static napi_value OHOS_JS_Window_Create(napi_env env, napi_value promise, OHOS_WindowRequest *request)
{
    if (g_ohos_main_window_id == 0) {
        g_ohos_main_window_id = request->sdl_window_id;
    }
    promise = OHOS_Tool_PromiseThen(env, promise, OHOS_JS_Window_OnCreate,         request, NULL);
    promise = OHOS_Tool_PromiseThen(env, promise, OHOS_JS_Window_OnWindowObtained, request, NULL);
    promise = OHOS_Tool_PromiseThen(env, promise, OHOS_JS_Window_OnContentLoaded,  request, NULL);
    promise = OHOS_Tool_PromiseThen(env, promise, OHOS_JS_Window_OnSetBordered,    request, NULL);
    promise = OHOS_Tool_PromiseThen(env, promise, OHOS_JS_Window_OnSetSize,        request, NULL);
    promise = OHOS_Tool_PromiseThen(env, promise, OHOS_JS_Window_OnSetPos,         request, NULL);
    promise = OHOS_Tool_PromiseThen(env, promise, OHOS_JS_Window_OnSetResizable,   request, NULL);
    return promise;
}

static napi_value OHOS_JS_Window_SetBordered(napi_env env, napi_value promise, OHOS_WindowRequest *request)
{
    promise = OHOS_Tool_PromiseThen(env, promise, OHOS_JS_Window_OnSetBordered,    request, NULL);
    promise = OHOS_Tool_PromiseThen(env, promise, OHOS_JS_Window_OnSetSize,        request, NULL);
    promise = OHOS_Tool_PromiseThen(env, promise, OHOS_JS_Window_OnSetPos,         request, NULL);
    return promise;
}

static napi_value OHOS_JS_Window_Show(napi_env env, napi_value promise, OHOS_WindowRequest *request)
{
    promise = OHOS_Tool_PromiseThen(env, promise, OHOS_JS_Window_OnShow,           request, NULL);
    return promise;
}

static napi_value OHOS_JS_Window_Raise(napi_env env, napi_value promise, OHOS_WindowRequest *request)
{
    promise = OHOS_Tool_PromiseThen(env, promise, OHOS_JS_Window_OnRaise,          request, NULL);
    return promise;
}

static napi_value OHOS_JS_Window_Restore(napi_env env, napi_value promise, OHOS_WindowRequest *request)
{
    promise = OHOS_Tool_PromiseThen(env, promise, OHOS_JS_Window_OnRestore,        request, NULL);
    return promise;
}

static napi_value OHOS_JS_Window_SetFullscreen(napi_env env, napi_value promise, OHOS_WindowRequest *request)
{
    promise = OHOS_Tool_PromiseThen(env, promise, OHOS_JS_Window_OnSetFullscreen,  request, NULL);
    return promise;
}

static napi_value OHOS_JS_Window_SetResizable(napi_env env, napi_value promise, OHOS_WindowRequest *request)
{
    promise = OHOS_Tool_PromiseThen(env, promise, OHOS_JS_Window_OnSetResizable,   request, NULL);
    return promise;
}

static napi_value OHOS_JS_Window_SetMinimumSize(napi_env env, napi_value promise, OHOS_WindowRequest *request)
{
    promise = OHOS_Tool_PromiseThen(env, promise, OHOS_JS_Window_OnSetMinimumSize,  request, NULL);
    return promise;
}

static napi_value OHOS_JS_Window_SetMaximumSize(napi_env env, napi_value promise, OHOS_WindowRequest *request)
{
    promise = OHOS_Tool_PromiseThen(env, promise, OHOS_JS_Window_OnSetMaximumSize,  request, NULL);
    return promise;
}

static napi_value OHOS_JS_Window_Maximize(napi_env env, napi_value promise, OHOS_WindowRequest *request)
{
    promise = OHOS_Tool_PromiseThen(env, promise, OHOS_JS_Window_OnMaximize,       request, NULL);
    return promise;
}

static napi_value OHOS_JS_Window_Minimize(napi_env env, napi_value promise, OHOS_WindowRequest *request)
{
    promise = OHOS_Tool_PromiseThen(env, promise, OHOS_JS_Window_OnMinimize,       request, NULL);
    return promise;
}

static napi_value OHOS_JS_Window_SetTitle(napi_env env, napi_value promise, OHOS_WindowRequest *request)
{
    promise = OHOS_Tool_PromiseThen(env, promise, OHOS_JS_Window_OnSetTitle,       request, NULL);
    return promise;
}

static napi_value OHOS_JS_Window_SetSize(napi_env env, napi_value promise, OHOS_WindowRequest *request)
{
    promise = OHOS_Tool_PromiseThen(env, promise, OHOS_JS_Window_OnSetSize,        request, NULL);
    return promise;
}

static napi_value OHOS_JS_Window_SetPos(napi_env env, napi_value promise, OHOS_WindowRequest *request)
{
    promise = OHOS_Tool_PromiseThen(env, promise, OHOS_JS_Window_OnSetPos,         request, NULL);
    return promise;
}

static napi_value OHOS_JS_Window_Dispatch(napi_env env, napi_callback_info info)
{
    napi_value retval = NULL;
    napi_value promise = NULL;
    napi_deferred deferred = NULL;
    OHOS_WindowRequest *request = NULL;
    void *data = NULL;
    OHOS_WindowEventQ *queue = NULL;

    napi_get_cb_info(env, info, 0, NULL, NULL, &data);
    queue = (OHOS_WindowEventQ *)data;
    request = OHOS_WindowEventQueue_Dequeue(queue);
    if (request == NULL) {
        queue->busy = SDL_FALSE;
        napi_get_undefined(env, &retval);
        return retval;
    }
    napi_create_promise(env, &deferred, &promise);

    request->ohos_window_ref_value = queue->ohos_window_ref;
    request->queue = queue;
    request->ohos_window_id_value = queue->ohos_window_id;
    switch (request->cmd) {
        case OHOS_WINDOW_CREATE:
            request->ohos_window_ref_slot = &queue->ohos_window_ref;
            request->ohos_window_id_slot = &queue->ohos_window_id;
            promise = OHOS_JS_Window_Create(env, promise, request);
            break;
        case OHOS_WINDOW_DESTROY:
            OHOS_WindowEventQueue_Destroy(queue);
            promise = OHOS_JS_Window_Destroy(env, promise, request);
            break;
        case OHOS_WINDOW_SET_SIZE:
            promise = OHOS_JS_Window_SetSize(env, promise, request);
            break;
        case OHOS_WINDOW_SET_POS:
            promise = OHOS_JS_Window_SetPos(env, promise, request);
            break;
        case OHOS_WINDOW_SET_TITLE:
            promise = OHOS_JS_Window_SetTitle(env, promise, request);
            break;
        case OHOS_WINDOW_SET_FULLSCREEN:
            promise = OHOS_JS_Window_SetFullscreen(env, promise, request);
            break;
        case OHOS_WINDOW_SHOW:
            promise = OHOS_JS_Window_Show(env, promise, request);
            break;
        case OHOS_WINDOW_SET_BORDERED:
            promise = OHOS_JS_Window_SetBordered(env, promise, request);
            break;
        case OHOS_WINDOW_MAXIMIZE:
            promise = OHOS_JS_Window_Maximize(env, promise, request);
            break;
        case OHOS_WINDOW_MINIMIZE:
            promise = OHOS_JS_Window_Minimize(env, promise, request);
            break;
        case OHOS_WINDOW_RESTORE:
            promise = OHOS_JS_Window_Restore(env, promise, request);
            break;
        case OHOS_WINDOW_RAISE:
            promise = OHOS_JS_Window_Raise(env, promise, request);
            break;
        case OHOS_WINDOW_SET_INPUT_FOCUS:
            break;
        case OHOS_WINDOW_SET_MINIMUM_SIZE:
            promise = OHOS_JS_Window_SetMinimumSize(env, promise, request);
            break;
        case OHOS_WINDOW_SET_MAXIMUM_SIZE:
            promise = OHOS_JS_Window_SetMaximumSize(env, promise, request);
            break;
        case OHOS_WINDOW_SET_RESIZABLE:
            promise = OHOS_JS_Window_SetResizable(env, promise, request);
            break;
    }
    promise = OHOS_Tool_PromiseFinally(env, promise, OHOS_JS_Window_OnRequestDone, request, NULL);
    napi_get_undefined(env, &retval);
    napi_resolve_deferred(env, deferred, retval);
    return retval;
}

static napi_value OHOS_JS_Window_Activate(napi_env env, napi_callback_info info)
{
    size_t argc = 1;
    napi_value argv[1] = {NULL};
    void *ptr = NULL;
    OHOS_WindowEventQ *queue = NULL;
    napi_value retval = NULL;
    napi_value dispatch_fn = NULL;

    napi_get_cb_info(env, info, &argc, argv, NULL, NULL);
    napi_get_value_external(env, argv[0], &ptr);
    queue = (OHOS_WindowEventQ *)ptr;
    ptr = NULL;
    if (queue->busy == SDL_TRUE) {
        SDL_LogError(SDL_LOG_CATEGORY_VIDEO, "OHOS queue: activate ignored, busy");
        napi_get_undefined(env, &retval);
        return retval;
    }
    queue->busy = SDL_TRUE;
    napi_create_function(env, "dispatch", NAPI_AUTO_LENGTH, OHOS_JS_Window_Dispatch, queue, &dispatch_fn);
    napi_call_function(env, NULL, dispatch_fn, 0, NULL, NULL);
    napi_get_undefined(env, &retval);
    return retval;
}

static void OHOS_JS_Window_OnRequest(napi_env env, napi_value js_cb, void *context, void *data)
{
    OHOS_WindowRequest *request = (OHOS_WindowRequest *)data;
    OHOS_WindowEventQ *queue = NULL;
    napi_value queue_ext = NULL;
    
    if (request == NULL) {
        return;
    }
    queue = OHOS_WindowEventQueue_Find(request->sdl_window_id);
    if (queue == NULL) {
        if (request->cmd != OHOS_WINDOW_CREATE) {
            SDL_free(data);
            return;
        }
        queue = OHOS_WindowEventQueue_Create(request->sdl_window_id);
        if (queue == NULL) {
            SDL_free(data);
            return;
        }
        queue->sem = request->sem;
    }
    if (request->cmd == OHOS_WINDOW_DESTROY) {
        OHOS_WindowEventQueue_Clear(queue);
        OHOS_WindowEventQueue_Unlink(queue);
    }
    SDL_LogError(SDL_LOG_CATEGORY_VIDEO, "OHOS queue: enqueue cmd=%d", (int)request->cmd);
    OHOS_WindowEventQueue_Enqueue(queue, request);

    napi_create_external(env, queue, NULL, NULL, &queue_ext);

    napi_call_function(env, NULL, js_cb, 1, &queue_ext, NULL);
}

static napi_value OHOS_JS_Window_Init(napi_env env, napi_value exprts)
{
    napi_value activate_cb = NULL;
    napi_value resource_name = NULL;

    if (g_ohos_window_request_tsf != NULL) {
        return exprts;
    }
    napi_create_function(env, "activate", NAPI_AUTO_LENGTH, OHOS_JS_Window_Activate, NULL, &activate_cb);
    napi_create_string_utf8(env, "ohosWindowEventTSF", NAPI_AUTO_LENGTH, &resource_name);
    napi_create_threadsafe_function(env, activate_cb, NULL, resource_name, 0, 1, NULL, NULL, NULL, OHOS_JS_Window_OnRequest, &g_ohos_window_request_tsf);
    return exprts;
}

static void OHOS_JS_Window_Quit(napi_env env)
{
    (void)env;

    if (g_ohos_window_request_tsf != NULL) {
        napi_release_threadsafe_function(g_ohos_window_request_tsf, napi_tsfn_release);
        g_ohos_window_request_tsf = NULL;
    }
}

static void OHOS_JS_App_TerminateQuit(napi_env env)
{
    (void)env;

    if (g_ohos_app_terminate_tsf != NULL) {
        napi_release_threadsafe_function(g_ohos_app_terminate_tsf, napi_tsfn_release);
        g_ohos_app_terminate_tsf = NULL;
    }
}

/* ==== ArkTS bridge declarations ==== */

/* ---- Macros ---- */

#define OHOS_DOWNLOAD_DIR_URI        "file://docs/storage/Users/currentUser/Download"

/* ---- Macros: end ----*/

/* ---- Types ---- */


/* ============================================= 1. Common start =============================================== */

/* ---- 3.0 Module: Napi   -------------------------------------------------------------- */

/* .. 3.0.0 macros && structs .......................................... */

#define OHOS_ARGS_ONCREATE_REQUIRED   5
#define OHOS_ARGS_ONCREATE_MAX        6
#define OHOS_ARG_ONCREATE_ABILITY     0
#define OHOS_ARG_ONCREATE_WANT        1
#define OHOS_ARG_ONCREATE_LAUNCH      2
#define OHOS_ARG_ONCREATE_RESMGR      3
#define OHOS_ARG_ONCREATE_FACTORIES   4
#define OHOS_ARG_ONCREATE_APP_LIB     5

/* .. 3.0.1 fields........... .......................................... */

ArkUI_NativeNodeAPI_1 *g_ohos_node_api = NULL;
ArkUI_NativeNodeAPI_1 *g_ohos_multi_node_api = NULL;

/* .. 3.0.2 tools ...................................................... */

static ArkUI_NativeNodeAPI_1 *OHOS_Napi_Tool_EnsureNodeApi()
{
    if (g_ohos_node_api == NULL) {
        OH_ArkUI_GetModuleInterface(ARKUI_NATIVE_NODE, ArkUI_NativeNodeAPI_1, g_ohos_node_api);
    }
    /* TODO: Add multi_node_api initialize */
    return g_ohos_node_api;
}

static napi_value OHOS_Tool_PromiseThen(napi_env env, napi_value promise, napi_callback callback, void *data, const char *name)
{
    napi_value then_fn = NULL;
    napi_value handler = NULL;
    napi_value retval = NULL;

    napi_get_named_property(env, promise, "then", &then_fn);
    napi_create_function(env, name ? name : "then", NAPI_AUTO_LENGTH, callback, data, &handler);
    napi_call_function(env, promise, then_fn, 1, &handler, &retval);
    return retval;
}

static napi_value OHOS_Tool_PromiseFinally(napi_env env, napi_value promise, napi_callback callback, void *data, const char *name)
{
    napi_value finally_fn = NULL;
    napi_value handler = NULL;
    napi_value retval = NULL;

    napi_get_named_property(env, promise, "finally", &finally_fn);
    napi_create_function(env, name ? name : "finally", NAPI_AUTO_LENGTH, callback, data, &handler);
    napi_call_function(env, promise, finally_fn, 1, &handler, &retval);
    return retval;
}

/* .. 3.0.3 registration ............................................... */

/* .. 3.0.4 invocation ................................................. */

/* ---- 3.1 Module: JSTask -------------------------------------------------------------- */

/* .. 3.1.0 macros && structs .......................................... */

typedef enum
{
    OHOS_FirstTask = 0,

    OHOS_Task_Window,
    OHOS_Task_Storage,

    OHOS_LastTask
} OHOS_TaskType;

typedef struct
{
    Uint32 type;
    Uint32 id;
} OHOS_TaskKey;

typedef struct OHOS_CommonTask
{
    OHOS_TaskKey key;
    union OHOS_Task *next;
} OHOS_CommonTask;

typedef struct
{
    OHOS_CommonTask common;

    Uint32 id;
    Uint32 cmd;
    void *data1;
    void *data2;

} OHOS_WindowTask;

typedef enum
{
    OHOS_STORAGE_CMD_REQUEST_DOWNLOAD_DIR,
} OHOS_StorageCommand;

typedef struct
{
    OHOS_CommonTask common;

    OHOS_StorageCommand cmd;
    void *data1;
    void *data2;
} OHOS_StorageTask;

typedef union OHOS_Task
{
    OHOS_TaskKey    key;
    OHOS_CommonTask   common;
    OHOS_WindowTask   window;
    OHOS_StorageTask  storage;
} OHOS_Task;

/* .. 3.1.1 fields ..................................................... */

static napi_threadsafe_function g_ohos_js_tasks_tsf = NULL;
static SDL_mutex               *g_ohos_task_queues_lock = NULL;

/* .. 3.1.2 tools ...................................................... */

static SDL_bool OHOS_TaskKey_Equal(OHOS_TaskKey value, OHOS_TaskKey other)
{
    return (value.type == other.type && value.id == other.id) ? SDL_TRUE : SDL_FALSE;
}

/* .. 3.1.3 registration ............................................... */

static void OHOS_JS_Task_Activate(napi_env env, napi_value js_cb, void *context, void *data);

static int OHOS_JS_Task_Init(napi_env env)
{
    napi_value resource_name = NULL;
    napi_status status;

    if (g_ohos_js_tasks_tsf != NULL) {
        SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION,
                    "OHOS_JS_Task_Init: the task thread-safe function is already created, ignoring");
        return 0;
    }
    napi_create_string_utf8(env, "ohosJSTaskTSF", NAPI_AUTO_LENGTH, &resource_name);
    status = napi_create_threadsafe_function(env, NULL, NULL, resource_name, 0, 1, NULL, NULL, NULL, OHOS_JS_Task_Activate, &g_ohos_js_tasks_tsf);
    if (status != napi_ok) {
        SDL_LogError(SDL_LOG_CATEGORY_APPLICATION,
                     "OHOS_JS_Task_Init: cannot create the task thread-safe function (status=%d)",
                     (int)status);
        return -1;
    }
    return 0;
}

static void OHOS_JS_Task_Quit(napi_env env)
{
    (void)env;
    
    if (g_ohos_js_tasks_tsf != NULL) {
        napi_release_threadsafe_function(g_ohos_js_tasks_tsf, napi_tsfn_release);
        g_ohos_js_tasks_tsf = NULL;
    }
}

/* .. 3.1.4 invocation ................................................. */

static int OHOS_TaskQueue_Request(OHOS_TaskKey key)
{
    OHOS_TaskQueue *queue = NULL;
    OHOS_TaskQueue *existing = NULL;

    if (g_ohos_task_queues_lock == NULL) {
        return SDL_SetError("OHOS_TaskQueue_Request: the task queue lock is not initialized");
    }

    queue = (OHOS_TaskQueue *)SDL_calloc(1, sizeof(OHOS_TaskQueue));
    if (queue == NULL) {
        return SDL_OutOfMemory();
    }
    queue->key.type = key.type;
    queue->key.id = key.id;
    queue->lock = SDL_CreateMutex();
    if (queue->lock == NULL) {
        SDL_free(queue);
        return SDL_OutOfMemory();
    }

    SDL_LockMutex(g_ohos_task_queues_lock);
    for (existing = g_ohos_task_queues; existing != NULL; existing = existing->next) {
        if (OHOS_TaskQueueKey_Equal(queue->key, key)) {
            break;
        }
    }
    if (existing != NULL) {
        SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION,
                    "OHOS_TaskQueue_Request: reuing the queue for type(%u) id(%u)",
                    (unsigned int)key.type, (unsigned int)key.id);
        SDL_DestroyMutex(queue->lock);
        SDL_free(queue);
    } else {
        queue->next = g_ohos_task_queues;
        g_ohos_task_queues = queue;
    }
    SDL_UnlockMutex(g_ohos_task_queues_lock);
    return 0;
}

static OHOS_TaskQueue *OHOS_TaskQueue_Get(OHOS_TaskKey key)
{
    OHOS_TaskQueue *queue = NULL;

    if (g_ohos_task_queues_lock == NULL) {
        SDL_SetError("the task queue lock is not initialized");
        return NULL;
    }

    SDL_LockMutex(g_ohos_task_queues_lock);
    for (queue = g_ohos_task_queues; queue != NULL; queue = queue->next) {
        if (OHOS_TaskKey_Equal(queue->key, key)) {
            break;
        }
    }
    SDL_UnlockMutex(g_ohos_task_queues_lock);
    if (queue == NULL) {
        SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION,
                    "OHOS_TaskQueue_Get: no queue for type(%u) id(%u)",
                    (unsigned int)key.type, (unsigned int)key.id);
    }
    return queue;
}

static void OHOS_TaskQueue_Clear(OHOS_TaskQueue *queue)
{
    OHOS_Task *task = NULL;

    if (queue == NULL) {
        SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION,
                     "OHOS_TaskQueue_Clear: queue is NULL, nothing to release");
        return;
    }
    SDL_assert(queue->lock != NULL);
    SDL_LockMutex(queue->lock);
    task = queue->pending_head;
    queue->pending_head = queue->pending_tail = NULL;
    SDL_UnlockMutex(queue->lock);
    while (task != NULL) {
        OHOS_Task *next = task->common.next;
        SDL_free(task);
        task = next;
    }
}

static void OHOS_TaskQueue_Unlink(OHOS_TaskQueue *queue)
{
    OHOS_TaskQueue *prev = NULL;

    SDL_assert(g_ohos_task_queues != NULL);
    SDL_assert(g_ohos_task_queues_lock != NULL);

    SDL_LockMutex(g_ohos_task_queues_lock);
    prev = g_ohos_task_queues;
    if (prev == queue) {
        g_ohos_task_queues = queue->next;
    } else {
        OHOS_TaskQueue *cur = prev->next;
        while (cur != queue) {
            prev = cur;
            cur = cur->next;
        }
        prev->next = queue->next;
    }
    SDL_UnlockMutex(g_ohos_task_queues_lock);
    queue->next = NULL;
}

static void OHOS_TaskQueue_Release(OHOS_TaskQueue *queue)
{
    if (queue == NULL) {
        SDL_LogDebug(SDL_LOG_CATEGORY_APPLICATION,
                     "OHOS_TaskQueue_Release: queue is NULL, nothing to release");
        return;
    }
    if (queue->lock != NULL) {
        SDL_DestroyMutex(queue->lock);
        queue->lock = NULL;
    }
    SDL_free(queue);
}

/* ---- 3.2 Module: TaskQueue ------------------------------------------------ */

/* .. 3.1.0 macros && structs .......................................... */

typedef struct OHOS_TaskQueue
{
    OHOS_TaskKey key;
    SDL_bool busy;
    SDL_mutex *lock;
    OHOS_Task *pending_head;
    OHOS_Task *pending_tail;

    struct OHOS_TaskQueue *next;
} OHOS_TaskQueue;

/* .. 3.1.1 fields ..................................................... */

static OHOS_TaskQueue          *g_ohos_task_queues = NULL;

/* .. 3.1.2 forward declarations ...................................................... */

static void OHOS_JS_Window_ActivateTask(napi_env env, OHOS_TaskQueue *queue);

static void OHOS_JS_Storage_ActivateTask(napi_env env, OHOS_TaskQueue *queue);

/* .. 3.1.3 registeration .............................................. */

/* .. 3.1.4 invocation ................................................. */

static OHOS_Task *OHOS_TaskQueue_Dequeue(OHOS_TaskQueue *queue)
{
    OHOS_Task *task = NULL;

    SDL_LockMutex(queue->lock);
    if (queue->pending_head != NULL) {
        task = (OHOS_Task *)queue->pending_head;
        queue->pending_head = queue->pending_head->common.next;
        if (queue->pending_head == NULL) {
            queue->pending_tail = NULL;
        } else {
            SDL_LogDebug(SDL_LOG_CATEGORY_APPLICATION,
                         "OHOS_TaskQueue_Dequeue: more tasks are pending (type(%u) id(%u))",
                         (unsigned int)queue->key.type, (unsigned int)queue->key.id);
        }
    } else {
        SDL_LogDebug(SDL_LOG_CATEGORY_APPLICATION,
                     "OHOS_TaskQueue_Dequeue: the queue is empty (type(%u) id(%u))",
                     (unsigned int)queue->key.type, (unsigned int)queue->key.id);
    }
    SDL_UnlockMutex(queue->lock);
    return task;
}

static void OHOS_TaskQueue_Enqueue(OHOS_TaskQueue *queue, OHOS_Task *task)
{
    task->common.next = NULL;
    SDL_LockMutex(queue->lock);
    if (queue->pending_tail != NULL) {
        queue->pending_tail->common.next = task;
        queue->pending_tail = task;
    } else {
        queue->pending_tail = task;
        queue->pending_head = task;
    }
    SDL_UnlockMutex(queue->lock);
}

static void OHOS_JS_TaskQueue_Activate(napi_env env, napi_value js_cb, void *context, void *data)
{
    OHOS_TaskQueue *queue = (OHOS_TaskQueue *)data;

    if (queue == NULL) {
        SDL_LogWarn();
        return;
    }

    SDL_assert(queue->lock != NULL);
    SDL_LockMutex(queue->lock);
    if (queue->busy) {
        SDL_UnlockMutex(queue->lock);
        SDL_LogDebug();
        return;
    } else {
        queue->busy = SDL_TRUE;
    }
    SDL_UnlockMutex(queue->lock);
    switch (queue->key.type) {
        case OHOS_Task_Window:
            OHOS_JS_Window_ActivateTask(env, queue);
            break;
        case OHOS_Task_Storage:
            OHOS_JS_Storage_ActivateTask(env, queue);
            break;
        default:
            break;
    }
}

static int OHOS_ThreadSafeFunction_TaskCall(OHOS_Task *task, Uint32 timeout_ms)
{
    if (g_ohos_js_tasks_tsf == NULL) {
        return SDL_SetError("the JS task thread-safe function is not ready");
    }
}

/* ============================================= 1. Common end ================================================= */

/* ============================================= 2. Tool start ================================================= */

/* ---- 2.0 Module macros && structs ----------------------------------------- */

/* ---- 2.1 Module: NodeContnet ---------------------------------------------- */

/* .. 2.1.1 Callbacks .................................................. */


static void OHOS_Node_PushFocusEvent(ArkUI_NodeEvent *event, SDL_bool focused)
{
    SDL_Event sdl_event;
    Uint32 sdl_window_id;

    sdl_window_id = (Uint32)(uintptr_t)OH_ArkUI_NodeEvent_GetUserData(event);
    if (sdl_window_id == 0) {
        return;
    }

    SDL_zero(sdl_event);
    sdl_event.type = OHOS_EVENT_WINDOW;
    sdl_event.user.code = OHOS_WINDOW_EVENT_FOCUS_CHANGED;
    sdl_event.user.windowID = sdl_window_id;
    sdl_event.user.data1 = (void *)(intptr_t)focused;
    OHOS_EventQueue_Post(&sdl_event);
}

/* ---- 2.2 Module tools ----------------------------------------------------- */

/* ---- 2.3 Registeration ---------------------------------------------------- */

/* ---- 2.4 Invocation ------------------------------------------------------- */

/* ============================================= 2. Tool end =================================================== */

/* ============================================= 3. Factory start ============================================== */

/* ---- 3.0 Module macros && structs ----------------------------------------- */

#define OHOS_FACTORY_MAX             8
#define OHOS_FACTORY_REQUEST_TIMEOUT 5000

typedef struct
{
    char name[64];
    napi_ref ref;
} OHOS_FactoryEntry;

/* ---- 3.1 Moudle fields ---------------------------------------------------- */

static OHOS_FactoryEntry        g_ohos_factories[OHOS_FACTORY_MAX];
static size_t                   g_ohos_factory_count = 0;

/* ---- 3.2 Module tools ----------------------------------------------------- */

static int  OHOS_JS_Factory_Tool_Check (napi_env env, napi_value factories)
{
    napi_valuetype type = napi_undefined;

    if (factories == NULL) {
        SDL_LogError(SDL_LOG_CATEGORY_APPLICATION,
                     "OHOS_JS_Factory_Check: the ArkTS factories are missing");
        return -1;
    }
    napi_typeof(env, factories, &type);
    if (type != napi_object) {
        SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, 
                     "OHOS_JS_Factory_Check: the ArkTS factories are not an object (type=%d)", 
                     (int)type);
        return -1;
    }
    if (g_ohos_factory_count != 0) {
        SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION, 
                    "OHOS_JS_Factory_Check: the factories were already initialized, cleaning up");
        return -1;
    }

    return 0;
}

/* ---- 3.3 Registeration ---------------------------------------------------- */

static int  OHOS_JS_Factory_Init(napi_env env, napi_value factories)
{
    napi_value names = NULL;
    uint32_t count = 0;
    
    if (OHOS_JS_Factory_Tool_Check(env, factories)) {
        return -1;
    }
    napi_get_property_names(env, factories, &names);
    napi_get_array_length(env, names, &count);

    for (uint32_t i = 0; i < count; ++i) {
        napi_value key = NULL, value = NULL;
        napi_valuetype type = napi_undefined;
        OHOS_FactoryEntry *entry;
        size_t written = 0;

        napi_get_element(env, names, i, &key);
        napi_get_property(env, factories, key, &value);
        napi_typeof(env, value, &type);
        if (type != napi_function) {
            continue;
        }
        if (g_ohos_factory_count >= SDL_arraysize(g_ohos_factories)) {
            SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "OHOS_JS_Factory_Init: the factory table is full");
            return -1;
        }
        entry = &g_ohos_factories[g_ohos_factory_count];
        napi_get_value_string_utf8(env, key, entry->name, sizeof(entry->name), &written);
        
        napi_create_reference(env, value, 1, &entry->ref);
        ++g_ohos_factory_count;
    }
    return 0;
}

static void OHOS_JS_Factory_Quit(napi_env env)
{
    for (size_t i = 0; i < g_ohos_factory_count; ++i) {
        if (g_ohos_factories[i].ref != NULL) {
            napi_delete_reference(env, g_ohos_factories[i].ref);
            g_ohos_factories[i].ref = NULL;
        }
    }
    SDL_zero(g_ohos_factories);
    g_ohos_factory_count = 0;
}

/* ---- 3.4 Invocation ------------------------------------------------------- */

static napi_value OHOS_JS_Factory_CallRecord(napi_env env, const char *name)
{
    napi_value factory = NULL;
    napi_value record = NULL;
    napi_valuetype type = napi_undefined;
    bool found = false;
    
    for (size_t i = 0; i < g_ohos_factory_count; ++i) {
        if (SDL_strcmp(g_ohos_factories[i].name, name) == 0) {
            if (napi_get_reference_value(env, g_ohos_factories[i].ref, &factory) != napi_ok ||
                factory == NULL) {
                SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION,
                            "OHOS_JS_Factory_CallRecord: the reference of '%s' cannot be resolved", name);
                break;
            }
            found = true;
            break;
        }
    }
    if (!found) {
        SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION,
                    "OHOS_JS_Factory_CallRecord: no factory named '%s'", name);
        /* FIXME: Perhaps it's not a fatal mistake? */
        return NULL;
    }

    napi_call_function(env, factory, factory, 0, NULL, &record);
    napi_typeof(env, record, &type);
    if (type != napi_object) {
        SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION,
                    "OHOS_JS_Factory_CallRecord: '%s' did not return an object", name);
        return NULL;
    }
    return record;
}

static napi_value OHOS_JS_Factory_Call(napi_env env, const char *bucket, const char *name, napi_value *argv, size_t argc)
{
    napi_value retval = NULL;
    napi_value record = NULL;
    napi_value fn = NULL;
    napi_valuetype type = napi_undefined;

    SDL_assert(env != NULL);
    if (bucket == NULL || name == NULL) {
        SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION,
                    "OHOS_JS_Factory_Call: the bucket or the name is missing");
        return NULL;
    }
    record = OHOS_JS_Factory_CallRecord(env, bucket);
    if (record == NULL) {
        /* CallRecord already reported why the factory could not be called. */
        return NULL;
    }
    napi_get_named_property(env, record, name, &fn);
    napi_typeof(env, fn, &type);
    if (type != napi_function) {
        SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION,
                    "OHOS_JS_Factory_Call: '%s.%s' is missing or not a function",
                    bucket, name);
        return NULL;
    }

    napi_call_function(env, record, fn, argc, argv, &retval);
    return retval;
}

/* ============================================= 3. Factory end ================================================ */

/* ============================================= 4. Application start ========================================== */

/* ---- 3.0 Module macros && structs ----------------------------------------- */

#define OHOS_APP_LIBRARY_DEFAULT     "libmain.so"

/* ---- 3.1 Moudle fields ---------------------------------------------------- */

/* ---- 3.2 Module tools ----------------------------------------------------- */

/* ---- 3.3 Registeration ---------------------------------------------------- */

/* ---- 3.4 Invocation ------------------------------------------------------- */

/* ============================================= 4. Application end ============================================ */

/* ============================================= 5. Storage start ============================================== */

/* ---- 3.0 Module macros && structs ----------------------------------------- */

#define OHOS_DOWNLOAD_DIR_URI        "file://docs/storage/Users/currentUser/Download"

/* ---- 3.1 Moudle fields ---------------------------------------------------- */

/* ---- 3.2 Module tools ----------------------------------------------------- */

/* ---- 3.3 Registeration ---------------------------------------------------- */

/* ---- 3.4 Invocation ------------------------------------------------------- */

/* ============================================= 5. Storage end ================================================ */

/* ============================================= 6. Window start =============================================== */

/* ---- 3.0 Module macros && structs ----------------------------------------- */

#define OHOS_WINDOW_CREATE_TIMEOUT   5000
#define OHOS_WINDOW_SUBWINDOW_TITLE "default_title"
#define OHOS_WINDOW_SUBWINDOW_NAME  "sdl2_default"

typedef enum
{
    OHOS_WINDOW_CREATE,
    OHOS_WINDOW_DESTROY,
    OHOS_WINDOW_SET_SIZE,
    OHOS_WINDOW_SET_POS,
    OHOS_WINDOW_SET_TITLE,
    OHOS_WINDOW_SET_FULLSCREEN,
    OHOS_WINDOW_SHOW,
    OHOS_WINDOW_SET_BORDERED,
    OHOS_WINDOW_MAXIMIZE,
    OHOS_WINDOW_MINIMIZE,
    OHOS_WINDOW_RESTORE,
    OHOS_WINDOW_RAISE,
    OHOS_WINDOW_SET_INPUT_FOCUS,
    OHOS_WINDOW_SET_MINIMUM_SIZE,
    OHOS_WINDOW_SET_MAXIMUM_SIZE,
    OHOS_WINDOW_SET_RESIZABLE
} OHOS_WindowCommand;

/* ---- 3.1 Moudle fields ---------------------------------------------------- */

static char g_ohos_window_page_name[256] = "pages/MainWindowPage";

/* ---- 3.2 Module tools ----------------------------------------------------- */

/**
 * \brief Fills, queues and submits a window task.
 *
 * The task is taken from the queue keyed by \c sdl_window_id and the JS thread
 * is woken up to process it.
 *
 * \param sdl_window_id the SDL window id; also the id of the queue.
 * \param cmd the command the JS thread has to execute.
 * \param data1 first command argument, or NULL when the command needs none.
 * \param data2 second command argument, or NULL when the command needs none.
 * \returns 0 on success, -1 on failure with the reason stored via SDL_SetError.
 */
static int OHOS_Window_SubmitTask(Uint32 sdl_window_id, OHOS_WindowCommand cmd, void *data1, void *data2)
{
    OHOS_Task *task = NULL;
    OHOS_TaskQueue *queue = NULL;

    task = (OHOS_Task *)SDL_calloc(1, sizeof(OHOS_Task));
    if (task == NULL) {
        return SDL_OutOfMemory();
    }
    task->key.type = OHOS_Task_Window;
    task->key.id = sdl_window_id;
    task->window.cmd = cmd;
    task->window.data1 = data1;
    task->window.data2 = data2;

    queue = OHOS_TaskQueue_Get(task->key);
    if (queue == NULL) {
        SDL_free(task);
        return SDL_SetError("the window task queue is not available");
    }

    /* From here on the task belongs to the JS thread. */
    OHOS_TaskQueue_Enqueue(queue, task);

    if (napi_call_threadsafe_function(g_ohos_js_tasks_tsf, queue, napi_tsfn_blocking) != napi_ok) {
        /* The task is queued already; the next submission processes it. */
        SDL_LogWarn(SDL_LOG_CATEGORY_VIDEO,
                    "OHOS_Window_SubmitTask: cannot wake the JS thread");
    }
    return 0;
}

/* ---- 3.3 Registeration ---------------------------------------------------- */

/* ---- 3.4 Invocation ------------------------------------------------------- */

/* .. 3.4.1 JS-Thread .................................................. */

/* .. 3.4.2 SDL-Thread ................................................. */

int OHOS_Window_Create(Uint32 sdl_window_id, SDL_bool bordered, int width, int height, int pos_x, int pos_y, SDL_bool resizable)
{
    SDL_sem *sem = NULL;
    OHOS_WindowRequest *request = NULL;
    napi_status status;

    request = (OHOS_WindowRequest *)SDL_calloc(1, sizeof(OHOS_WindowRequest));
    sem = SDL_CreateSemaphore(0);
    if (request == NULL || sem == NULL) {
        SDL_DestroySemaphore(sem);
        SDL_free(request);
        return SDL_OutOfMemory();
    }
    request->cmd = OHOS_WINDOW_CREATE;
    request->sdl_window_id = sdl_window_id;
    request->bordered = bordered;
    request->width = width;
    request->height = height;
    request->pos_x = pos_x;
    request->pos_y = pos_y;
    request->resizable = resizable;
    request->sem = sem;
    status = napi_call_threadsafe_function(g_ohos_window_request_tsf, request, napi_tsfn_nonblocking);
    SDL_LogError(SDL_LOG_CATEGORY_VIDEO, "OHOS_Window_Create push status=%d", (int)status);
    if (status != napi_ok) {
        SDL_DestroySemaphore(sem);
        SDL_free(request);
        return SDL_SetError("OHOS window channel closed");
    }
    if (SDL_SemWaitTimeout(sem, OHOS_WINDOW_CREATE_TIMEOUT) != 0) {
        return SDL_SetError("OHOS window creation timed out");
    }
    return 0;
}

void OHOS_Window_Destroy(Uint32 sdl_window_id)
{
    OHOS_WindowRequest *request = NULL;

    request = (OHOS_WindowRequest *)SDL_calloc(1, sizeof(OHOS_WindowRequest));
    if (request == NULL) {
        SDL_LogError(SDL_LOG_CATEGORY_VIDEO,
                     "OHOS window %u: out of memory for destroy request", sdl_window_id);
        return;
    }
    request->cmd = OHOS_WINDOW_DESTROY;
    request->sdl_window_id = sdl_window_id;
    napi_call_threadsafe_function(g_ohos_window_request_tsf, request, napi_tsfn_nonblocking);
}

void OHOS_Window_SetPos(Uint32 sdl_window_id, int pos_x, int pos_y)
{
    if (OHOS_Window_SubmitTask(sdl_window_id,
                               OHOS_WINDOW_SET_POS,
                               (void *)(intptr_t)pos_x,
                               (void *)(intptr_t)pos_y) != 0) {
        SDL_LogWarn(SDL_LOG_CATEGORY_VIDEO,
                    "OHOS_Window_SetPos: %s", SDL_GetError());
    }
}

void OHOS_Window_SetSize(Uint32 sdl_window_id, int width, int height)
{
    if (OHOS_Window_SubmitTask(sdl_window_id,
                               OHOS_WINDOW_SET_SIZE,
                               (void *)(intptr_t)width,
                               (void *)(intptr_t)height) != 0) {
        SDL_LogWarn(SDL_LOG_CATEGORY_VIDEO,
                    "OHOS_Window_SetSize: %s", SDL_GetError());
    }
}

void OHOS_Window_SetBordered(Uint32 sdl_window_id, SDL_bool bordered)
{
    if (OHOS_Window_SubmitTask(sdl_window_id,
                               OHOS_WINDOW_SET_BORDERED,
                               (void *)(intptr_t)bordered,
                               NULL) != 0) {
        SDL_LogWarn(SDL_LOG_CATEGORY_VIDEO,
                    "OHOS_Window_SetBordered: %s", SDL_GetError());
    }
}

void OHOS_Window_SetTitle(Uint32 sdl_window_id, const char *title)
{
    char *copy = NULL;

    copy = SDL_strdup(title ? title : "");
    if (copy == NULL) {
        SDL_LogWarn(SDL_LOG_CATEGORY_VIDEO,
                    "OHOS_Window_SetTitle: out of memory for the title copy by (%u)",
                    sdl_window_id);
        return;
    }
    if (OHOS_Window_SubmitTask(sdl_window_id, OHOS_WINDOW_SET_TITLE, copy, NULL) != 0) {
        SDL_LogWarn(SDL_LOG_CATEGORY_VIDEO,
                    "OHOS_Window_SetTitle: %s", SDL_GetError());
        SDL_free(copy);      /* 未入队，归属仍在 SDL 线程 */
    }
}

void OHOS_Window_Show(Uint32 sdl_window_id)
{
    OHOS_WindowRequest *request = NULL;

    request = (OHOS_WindowRequest *)SDL_calloc(1, sizeof(OHOS_WindowRequest));
    if (request == NULL) {
        SDL_LogError(SDL_LOG_CATEGORY_VIDEO,
                     "OHOS window %u: out of memory for show request", sdl_window_id);
        return;
    }
    request->cmd = OHOS_WINDOW_SHOW;
    request->sdl_window_id = sdl_window_id;
    request->shown = SDL_TRUE;
    napi_call_threadsafe_function(g_ohos_window_request_tsf, request, napi_tsfn_nonblocking);
}

void OHOS_Window_Hide(Uint32 sdl_window_id)
{
    OHOS_WindowRequest *request = NULL;

    request = (OHOS_WindowRequest *)SDL_calloc(1, sizeof(OHOS_WindowRequest));
    if (request == NULL) {
        SDL_LogError(SDL_LOG_CATEGORY_VIDEO,
                     "OHOS window %u: out of memory for hide request", sdl_window_id);
        return;
    }
    request->cmd = OHOS_WINDOW_SHOW;
    request->sdl_window_id = sdl_window_id;
    request->shown = SDL_FALSE;
    napi_call_threadsafe_function(g_ohos_window_request_tsf, request, napi_tsfn_nonblocking);
}

void OHOS_Window_SetMinimumSize(Uint32 sdl_window_id, int width, int height)
{
    OHOS_WindowRequest *request = NULL;

    request = (OHOS_WindowRequest *)SDL_calloc(1, sizeof(OHOS_WindowRequest));
    if (request == NULL) {
        SDL_LogError(SDL_LOG_CATEGORY_VIDEO,
                     "OHOS window %u: out of memory for set-minimum-size request", sdl_window_id);
        return;
    }
    request->cmd = OHOS_WINDOW_SET_MINIMUM_SIZE;
    request->sdl_window_id = sdl_window_id;
    request->width = width;
    request->height = height;
    napi_call_threadsafe_function(g_ohos_window_request_tsf, request, napi_tsfn_nonblocking);
}

void OHOS_Window_SetMaximumSize(Uint32 sdl_window_id, int width, int height)
{
    OHOS_WindowRequest *request = NULL;

    request = (OHOS_WindowRequest *)SDL_calloc(1, sizeof(OHOS_WindowRequest));
    if (request == NULL) {
        SDL_LogError(SDL_LOG_CATEGORY_VIDEO,
                     "OHOS window %u: out of memory for set-maximum-size request", sdl_window_id);
        return;
    }
    request->cmd = OHOS_WINDOW_SET_MAXIMUM_SIZE;
    request->sdl_window_id = sdl_window_id;
    request->width = width;
    request->height = height;
    napi_call_threadsafe_function(g_ohos_window_request_tsf, request, napi_tsfn_nonblocking);
}

int OHOS_Window_SetOpacity(Uint32 sdl_window_id, float opacity)
{
    (void)sdl_window_id;
    (void)opacity;

    return SDL_Unsupported();
}

int OHOS_Window_SetModalFor(Uint32 modal_window_id, Uint32 parent_window_id)
{
    (void)modal_window_id;
    (void)parent_window_id;

    return SDL_Unsupported();
}

int OHOS_Window_SetInputFocus(Uint32 sdl_window_id)
{
    (void)sdl_window_id;

    return SDL_Unsupported();
}

void OHOS_Window_Raise(Uint32 sdl_window_id)
{
    OHOS_WindowRequest *request = NULL;

    request = (OHOS_WindowRequest *)SDL_calloc(1, sizeof(OHOS_WindowRequest));
    if (request == NULL) {
        SDL_LogError(SDL_LOG_CATEGORY_VIDEO,
                     "OHOS window %u: out of memory for raise request", sdl_window_id);
        return;
    }
    request->cmd = OHOS_WINDOW_RAISE;
    request->sdl_window_id = sdl_window_id;
    napi_call_threadsafe_function(g_ohos_window_request_tsf, request, napi_tsfn_nonblocking);
}

void OHOS_Window_Maximize(Uint32 sdl_window_id)
{
    OHOS_WindowRequest *request = NULL;

    request = (OHOS_WindowRequest *)SDL_calloc(1, sizeof(OHOS_WindowRequest));
    if (request == NULL) {
        SDL_LogError(SDL_LOG_CATEGORY_VIDEO,
                     "OHOS window %u: out of memory for maximize request", sdl_window_id);
        return;
    }
    request->cmd = OHOS_WINDOW_MAXIMIZE;
    request->sdl_window_id = sdl_window_id;
    napi_call_threadsafe_function(g_ohos_window_request_tsf, request, napi_tsfn_nonblocking);
}

void OHOS_Window_Minimize(Uint32 sdl_window_id)
{
    OHOS_WindowRequest *request = NULL;

    request = (OHOS_WindowRequest *)SDL_calloc(1, sizeof(OHOS_WindowRequest));
    if (request == NULL) {
        SDL_LogError(SDL_LOG_CATEGORY_VIDEO,
                     "OHOS window %u: out of memory for minimize request", sdl_window_id);
        return;
    }
    request->cmd = OHOS_WINDOW_MINIMIZE;
    request->sdl_window_id = sdl_window_id;
    napi_call_threadsafe_function(g_ohos_window_request_tsf, request, napi_tsfn_nonblocking);
}

void OHOS_Window_Restore(Uint32 sdl_window_id)
{
    OHOS_WindowRequest *request = NULL;

    request = (OHOS_WindowRequest *)SDL_calloc(1, sizeof(OHOS_WindowRequest));
    if (request == NULL) {
        SDL_LogError(SDL_LOG_CATEGORY_VIDEO,
                     "OHOS window %u: out of memory for restore request", sdl_window_id);
        return;
    }
    request->cmd = OHOS_WINDOW_RESTORE;
    request->sdl_window_id = sdl_window_id;
    napi_call_threadsafe_function(g_ohos_window_request_tsf, request, napi_tsfn_nonblocking);
}

void OHOS_Window_SetResizable(Uint32 sdl_window_id, SDL_bool resizable)
{
    OHOS_WindowRequest *request = NULL;

    request = (OHOS_WindowRequest *)SDL_calloc(1, sizeof(OHOS_WindowRequest));
    if (request == NULL) {
        SDL_LogError(SDL_LOG_CATEGORY_VIDEO,
                     "OHOS window %u: out of memory for set-resizable request", sdl_window_id);
        return;
    }
    request->cmd = OHOS_WINDOW_SET_RESIZABLE;
    request->sdl_window_id = sdl_window_id;
    request->resizable = resizable;
    napi_call_threadsafe_function(g_ohos_window_request_tsf, request, napi_tsfn_nonblocking);
}

void OHOS_Window_SetAlwaysOnTop(Uint32 sdl_window_id, SDL_bool on_top)
{
    (void)sdl_window_id;
    (void)on_top;

    SDL_Unsupported();
}

void OHOS_Window_SetFullscreen(Uint32 sdl_window_id, SDL_bool fullscreen)
{
    OHOS_WindowRequest *request = NULL;

    request = (OHOS_WindowRequest *)SDL_calloc(1, sizeof(OHOS_WindowRequest));
    if (request == NULL) {
        SDL_LogError(SDL_LOG_CATEGORY_VIDEO,
                     "OHOS window %u: out of memory for set-fullscreen request", sdl_window_id);
        return;
    }
    request->cmd = OHOS_WINDOW_SET_FULLSCREEN;
    request->sdl_window_id = sdl_window_id;
    request->fullscreen = fullscreen;
    napi_call_threadsafe_function(g_ohos_window_request_tsf, request, napi_tsfn_nonblocking);
}

void OHOS_Window_SetMouseGrab(Uint32 sdl_window_id, SDL_bool grabbed)
{
    (void)sdl_window_id;
    (void)grabbed;

    SDL_Unsupported();
}

void OHOS_Window_SetKeyboardGrab(Uint32 sdl_window_id, SDL_bool grabbed)
{
    (void)sdl_window_id;
    (void)grabbed;

    SDL_Unsupported();
}

int OHOS_Window_SetGammaRamp(Uint32 sdl_window_id, const Uint16 *ramp)
{
    (void)sdl_window_id;
    (void)ramp;

    return SDL_Unsupported();
}

int OHOS_Window_GetGammaRamp(Uint32 sdl_window_id, Uint16 *ramp)
{
    (void)sdl_window_id;
    (void)ramp;

    return SDL_Unsupported();
}

void *OHOS_Window_GetICCProfile(Uint32 sdl_window_id, size_t *size)
{
    (void)sdl_window_id;
    (void)size;
    return NULL;
}

void OHOS_Window_SetMouseRect(Uint32 sdl_window_id)
{
    (void)sdl_window_id;

    SDL_Unsupported();
}

int OHOS_Window_Flash(Uint32 sdl_window_id, SDL_FlashOperation operation)
{
    (void)sdl_window_id;
    (void)operation;

    return SDL_Unsupported();
}

static void OHOS_JS_Window_ActivateTask(napi_env env, OHOS_TaskQueue *queue)
{}

/* ============================================= 6. Window end ================================================= */

/* ============================================= 7. Input start ================================================ */

/* ---- 7.0 Module macros && structs ----------------------------------------- */

#define OHOS_WHEEL_PIXELS_PER_NOTCH 12.0f

/* ---- 7.1 Moudle fields ---------------------------------------------------- */

/* ---- 7.2 Module tools ----------------------------------------------------- */

/* .. 7.2.1 Callbacks ..................................................*/

static void OHOS_Node_OnAxis(ArkUI_NodeEvent *event)
{
    ArkUI_UIInputEvent *input_event = NULL;
    Uint32 sdl_window_id = 0;
    int32_t type = 0;
    int32_t tool_type = 0;
    int32_t action = 0;
    OHOS_FloatPair axis;
    SDL_Event sdl_event;
    double x = 0.0f, y = 0.0f;


    input_event = OH_ArkUI_NodeEvent_GetInputEvent(event);
    /* Filter non-axis-type events */
    if (OH_ArkUI_UIInputEvent_GetType(input_event) != ARKUI_UIINPUTEVENT_TYPE_AXIS) {
        return;
    }

    sdl_window_id = (Uint32)(uintptr_t)OH_ArkUI_NodeEvent_GetUserData(event);
    /* Filter out invalid events */
    if (sdl_window_id == 0) {
        return;
    }

    action = OH_ArkUI_AxisEvent_GetAxisAction(input_event);
    if (action != UI_AXIS_EVENT_ACTION_UPDATE && action != UI_AXIS_EVENT_ACTION_BEGIN) {
        return;
    }

    if (OH_ArkUI_AxisEvent_HasAxis(input_event, UI_AXIS_TYPE_PINCH_AXIS)) {
        /* Analyze pinch axis events */
        OH_ArkUI_AxisEvent_GetPinchAxisScaleValue(input_event);
    }
    if (OH_ArkUI_AxisEvent_HasAxis(input_event, UI_AXIS_TYPE_HORIZONTAL_AXIS)) {
        x = OH_ArkUI_AxisEvent_GetHorizontalAxisValue(input_event);
    }
    if (OH_ArkUI_AxisEvent_HasAxis(input_event, UI_AXIS_TYPE_VERTICAL_AXIS)) {
        y = -OH_ArkUI_AxisEvent_GetVerticalAxisValue(input_event);
    }

    tool_type = OH_ArkUI_UIInputEvent_GetToolType(input_event);
    if (tool_type == UI_INPUT_EVENT_TOOL_TYPE_MOUSE) {
        int32_t step = OH_ArkUI_AxisEvent_GetScrollStep(input_event);
        if (step > 0) {
            x *= step;
            y *= step;
        }
    } else if (tool_type == UI_INPUT_EVENT_TOOL_TYPE_TOUCHPAD) {
        /* The relevant analysis and processing when the event source is the touchpad. */
    }
    /* pixels -> notches; SDL reports positive values when scrolling away from the user */
    x /= OHOS_WHEEL_PIXELS_PER_NOTCH;
    y /= OHOS_WHEEL_PIXELS_PER_NOTCH;

    axis.f[0] = (float)x;
    axis.f[1] = (float)y;

    SDL_zero(sdl_event);
    sdl_event.type = OHOS_EVENT_MOUSE;
    sdl_event.user.windowID = sdl_window_id;
    sdl_event.user.code = OHOS_MOUSE_EVENT_AXIS;
    sdl_event.user.data1 = (void *)(intptr_t)axis.u;
    OHOS_EventQueue_Post(&sdl_event);
}

static void OHOS_Node_OnMouse(ArkUI_NodeEvent *event)
{
    ArkUI_UIInputEvent *input_event;
    OHOS_FloatPair position, delta;
    SDL_Event sdl_event;
    Uint32 sdl_window_id;
    int32_t action;
    int32_t button;

    input_event = OH_ArkUI_NodeEvent_GetInputEvent(event);
    if (OH_ArkUI_UIInputEvent_GetType(input_event) != ARKUI_UIINPUTEVENT_TYPE_MOUSE) {
        return;
    }

    sdl_window_id = (Uint32)(uintptr_t)OH_ArkUI_NodeEvent_GetUserData(event);
    if (sdl_window_id == 0) {
        return;
    }

    action = OH_ArkUI_MouseEvent_GetMouseAction(input_event);

    SDL_zero(sdl_event);
    sdl_event.type = OHOS_EVENT_MOUSE;
    sdl_event.user.windowID = sdl_window_id;

    switch (action) {
    case UI_MOUSE_EVENT_ACTION_MOVE:
        position.f[0] = OH_ArkUI_PointerEvent_GetX(input_event);
        position.f[1] = OH_ArkUI_PointerEvent_GetY(input_event);
        delta.f[0] = OH_ArkUI_MouseEvent_GetRawDeltaX(input_event);
        delta.f[1] = OH_ArkUI_MouseEvent_GetRawDeltaY(input_event);

        sdl_event.user.code = OHOS_MOUSE_EVENT_MOVE;
        sdl_event.user.data1 = (void *)(intptr_t)position.u;
        sdl_event.user.data2 = (void *)(intptr_t)delta.u;
        break;

    case UI_MOUSE_EVENT_ACTION_PRESS:
    case UI_MOUSE_EVENT_ACTION_RELEASE:
        button = OH_ArkUI_MouseEvent_GetMouseButton(input_event);
        if (button == UI_MOUSE_EVENT_BUTTON_NONE) {
            return;
        }

        sdl_event.user.code = OHOS_MOUSE_EVENT_BUTTON;
        sdl_event.user.data1 = (void *)(intptr_t)button;
        sdl_event.user.data2 = (void *)(intptr_t)((action == UI_MOUSE_EVENT_ACTION_PRESS) ? SDL_PRESSED : SDL_RELEASED);
        break;

    case UI_MOUSE_EVENT_ACTION_CANCEL:
        sdl_event.user.code = OHOS_MOUSE_EVENT_CANCEL;
        break;

    default:
        return;
    }

    OHOS_EventQueue_Post(&sdl_event);
}

static void OHOS_Node_OnKeyEvent(ArkUI_NodeEvent *event)
{
    ArkUI_UIInputEvent *input_event;
    ArkUI_KeyEventType key_event_type;
    SDL_Event sdl_event;
    Uint32 sdl_window_id;
    int32_t key_code;

    input_event = OH_ArkUI_NodeEvent_GetInputEvent(event);
    if (input_event == NULL) {
        return;
    }
    if (OH_ArkUI_UIInputEvent_GetType(input_event) != ARKUI_UIINPUTEVENT_TYPE_KEY) {
        return;
    }

    sdl_window_id = (Uint32)(uintptr_t)OH_ArkUI_NodeEvent_GetUserData(event);
    if (sdl_window_id == 0) {
        return;
    }

    /* Only physical presses and releases matter; LONG_PRESS is SDL's own repeat
       business and CLICK is a synthesised down+up pair. */
    key_event_type = OH_ArkUI_KeyEvent_GetType(input_event);
    if (key_event_type != ARKUI_KEY_EVENT_DOWN &&
        key_event_type != ARKUI_KEY_EVENT_UP) {
        return;
    }

    key_code = OH_ArkUI_KeyEvent_GetKeyCode(input_event);
    if (key_code == ARKUI_KEYCODE_UNKNOWN) {
        return;
    }
    /* Capture keyboard input to prevent other locations from responding again. */
    OH_ArkUI_KeyEvent_SetConsumed(input_event, true);
    OH_ArkUI_KeyEvent_StopPropagation(input_event, true);

    SDL_zero(sdl_event);
    sdl_event.type = OHOS_EVENT_KEYBOARD;
    sdl_event.user.code = OHOS_KEYBOARD_EVENT_KEY;
    sdl_event.user.windowID = sdl_window_id;
    sdl_event.user.data1 = (void *)(intptr_t)key_code;
    sdl_event.user.data2 = (void *)(intptr_t)key_event_type;
    OHOS_EventQueue_Post(&sdl_event);
}

static void OHOS_Node_OnTouchEvent(ArkUI_NodeEvent *event)
{
    ArkUI_UIInputEvent *input_event;
    OHOS_FloatPair position;
    SDL_Event sdl_event;
    Uint32 sdl_window_id;
    uint32_t changed_index = 0;
    int32_t action;
    int32_t finger_id;

    input_event = OH_ArkUI_NodeEvent_GetInputEvent(event);
    if (input_event == NULL) {
        return;
    }
    if (OH_ArkUI_UIInputEvent_GetType(input_event) != ARKUI_UIINPUTEVENT_TYPE_TOUCH) {
        return;
    }
    /* A mouse reports its clicks as touch events as well, which would be turned into
       a second, synthetic mouse press by SDL, so events driven by a pointing device
       are left to the mouse handler. */
    if (OH_ArkUI_UIInputEvent_GetToolType(input_event) == UI_INPUT_EVENT_TOOL_TYPE_MOUSE) {
        return;
    }

    sdl_window_id = (Uint32)(uintptr_t)OH_ArkUI_NodeEvent_GetUserData(event);
    if (sdl_window_id == 0) {
        return;
    }

    /* A touch event carries the whole set of pointers, but only the one that
       changed is a new sample for SDL, so it is pulled out by index. */
    if (OH_ArkUI_PointerEvent_GetChangedPointerId(input_event, &changed_index) != ARKUI_ERROR_CODE_NO_ERROR) {
        return;
    }

    action = OH_ArkUI_UIInputEvent_GetAction(input_event);
    finger_id = OH_ArkUI_PointerEvent_GetPointerId(input_event, changed_index);
    position.f[0] = OH_ArkUI_PointerEvent_GetXByIndex(input_event, changed_index);
    position.f[1] = OH_ArkUI_PointerEvent_GetYByIndex(input_event, changed_index);

    SDL_zero(sdl_event);
    sdl_event.type = OHOS_EVENT_TOUCH;
    sdl_event.user.code = OHOS_TOUCH_EVENT_POINT;
    sdl_event.user.windowID = sdl_window_id;
    sdl_event.user.data1 = (void *)(intptr_t)position.u;
    sdl_event.user.data2 = (void *)(intptr_t)(((Uint64)(Uint32)action << 32) | (Uint32)finger_id);
    OHOS_EventQueue_Post(&sdl_event);
}

static void OHOS_Node_OnFocus(ArkUI_NodeEvent *event)
{
    SDL_Event sdl_event;
    Uint32 sdl_window_id;

    sdl_window_id = (Uint32)(uintptr_t)OH_ArkUI_NodeEvent_GetUserData(event);
    if (sdl_window_id == 0) {
        SDL_LogError();
        return;
    }
    
    SDL_zero(sdl_event);
    sdl_event.type = OHOS_EVENT_WINDOW;
    sdl_event.user.code = OHOS_WINDOW_EVENT_FOCUS_CHANGED;
}

static void OHOS_Node_OnBlur(ArkUI_NodeEvent *event)
{
    OHOS_Node_PushFocusEvent(event, SDL_FALSE);
}

static void OHOS_Node_OnNodeEvent(ArkUI_NodeEvent *event)
{
    if (OH_ArkUI_NodeEvent_GetEventType(event) == NODE_ON_AXIS) {
        OHOS_Node_OnAxis(event);
    }
}

/* ---- 7.3 Registeration ---------------------------------------------------- */

/* ---- 7.4 Invocation ------------------------------------------------------- */

/* ============================================= 7. Input end ================================================== */


/* Task submission:
 * hands a task to the JS thread through the thread-safe function.
 */

/* ---- Task tools: end ---- */

static int OHOS_Storage_RequestExternalDir(char *path, size_t len)
{
    if (g_ohos_factory_request_tsf == NULL) {
        return -1;
    }
    OHOS_JSTask task;
}

/* ==== Cross-thread factory calls: end ==== */

/* ==== SDL thread interfaces ==== */

/* ---- Storage ---- */

/* Storage tools:
 * POSIX helpers used only by the code below.
 */

static int OHOS_Storage_Tool_CheckPath(const char *path)
{
    struct stat st;
    const char *reason = NULL;

    if (path == NULL) {
        SDL_LogError(SDL_LOG_CATEGORY_APPLICATION,
                     "OHOS_Storage_Tool_CheckPath: invalid parameter");
        return -1;
    }
    if (stat(path, &st)) {
        reason = "cannot stat";
        goto err;
    }
    if (!S_ISDIR(st.st_mode)) {
        reason = "not a directory";
        goto err;
    }
    if (access(path, R_OK | W_OK)) {
        reason = "no read/write permission";
        goto err;
    }
    return 0;
    err:
    SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION,
                "OHOS_Storage_Tool_CheckPath: %s '%s'",
                reason, (path != NULL) ? path : "(null)");
    return -1;
}

/* Storage interfaces:
 *
 */

const char *SDL_OHOSGetInternalStoragePath(void)
{
    static char *s_ohos_internal_storage_path = NULL;

    if (s_ohos_internal_storage_path == NULL) {
        char *path = NULL;
        size_t slen = 128;
        int32_t writelen = 0;

        while (true) {
            void *ptr = SDL_realloc(path, slen + 1);
            AbilityRuntime_ErrorCode error_code;
            if (ptr == NULL) {
                SDL_free(path);
                SDL_OutOfMemory();
                return NULL;
            }
            path = (char *)ptr;
            error_code = OH_AbilityRuntime_ApplicationContextGetFilesDir(path, slen, &writelen);
            if (error_code == ABILITY_RUNTIME_ERROR_CODE_NO_ERROR) {
                break;
            } else if (error_code != ABILITY_RUNTIME_ERROR_CODE_PARAM_INVALID) {
                SDL_SetError("OH_AbilityRuntime_ApplicationContextGetFilesDir failed: %d", (int)error_code);
                SDL_free(path);
                return NULL;
            }
            slen *= 2;
        }

        s_ohos_internal_storage_path = (char *)SDL_realloc(path, SDL_strlen(path) + 1);
        if (s_ohos_internal_storage_path == NULL) {
            s_ohos_internal_storage_path = path;
        }
    }
    return s_ohos_internal_storage_path;
}

const char *SDL_OHOSGetExternalStoragePath(void)
{
    static char *s_ohos_external_storage_path = NULL;

    if (s_ohos_external_storage_path == NULL) {
        char bundle[512];
        char *download_path = NULL;
        FileManagement_ErrCode file_err;
        AbilityRuntime_ErrorCode bundle_err;
        int32_t writelen;

        bundle_err = OH_AbilityRuntime_ApplicationContextGetBundleName(bundle, sizeof(bundle), &writelen);
        if (bundle_err != ABILITY_RUNTIME_ERROR_CODE_NO_ERROR) {
            SDL_SetError("SDL_OHOSGetExternalStoragePath: OH_AbilityRuntime_ApplicationContextGetBundleName failed: %d",
                         (int)bundle_err);
            return NULL;
        }
        file_err = OH_Environment_GetUserDownloadDir(&download_path);
        if (file_err == ERR_DEVICE_NOT_SUPPORTED) {
            SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION,
                        "SDL_OHOSGetExternalStoragePath: OH_Environment_GetUserDownloadDir is not supported on this device, falling back to the URI conversion");
            OH_FileUri_GetPathFromUri(OHOS_DOWNLOAD_DIR_URI, sizeof(OHOS_DOWNLOAD_DIR_URI) - 1, &download_path);
        }
        SDL_asprintf(&s_ohos_external_storage_path, "%s/%s", download_path, bundle);
        SDL_free(download_path);
        download_path = NULL;
        if (OHOS_Storage_Tool_CheckPath(s_ohos_external_storage_path)) {
            char request[512];
            SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION,
                        "SDL_OHOSGetExternalStoragePath: '%s' is not usable, asking the picker for it",
                        (s_ohos_external_storage_path != NULL) ? s_ohos_external_storage_path : "(NULL)");
            SDL_free(s_ohos_external_storage_path);
            s_ohos_external_storage_path = NULL;
            if (!OHOS_Storage_RequestExternalDir(request, sizeof(request))) {
                s_ohos_external_storage_path = SDL_strdup(request);
            }
        }
    }

    return s_ohos_external_storage_path;
}

/* ---- Storage: end ---- */

/* ==== SDL thread interfaces: end ==== */

/* SDL thread-related processing interfaces */

void OHOS_App_Terminate(void)
{
    if (g_ohos_app_terminate_tsf == NULL) {
        return;
    }

    napi_call_threadsafe_function(g_ohos_app_terminate_tsf, NULL, napi_tsfn_nonblocking);
}

void OHOS_Window_ResetMainWindowId(void)
{
    g_ohos_main_window_id = 0;
}

/* System locale */

#define OHOS_LOCALE_MAX 64

static char      g_ohos_system_locale[OHOS_LOCALE_MAX];
static SDL_mutex *g_ohos_locale_lock = NULL;

/* Runs on the JS thread: the i18n object is only reachable through NAPI there. */
static SDL_bool OHOS_JS_UpdateSystemLocale(napi_env env)
{
    napi_value i18n = NULL, fn = NULL, language = NULL, region = NULL;
    char language_buf[16] = { 0 };
    char region_buf[16] = { 0 };
    char locale[OHOS_LOCALE_MAX];
    char *dash;
    SDL_bool changed = SDL_FALSE;

    if (g_ohos_i18n_ref == NULL) {
        return SDL_FALSE;
    }
    napi_get_reference_value(env, g_ohos_i18n_ref, &i18n);
    if (i18n == NULL) {
        return SDL_FALSE;
    }

    napi_get_named_property(env, i18n, "getSystemLanguage", &fn);
    napi_call_function(env, i18n, fn, 0, NULL, &language);
    napi_get_named_property(env, i18n, "getSystemRegion", &fn);
    napi_call_function(env, i18n, fn, 0, NULL, &region);

    if (napi_get_value_string_utf8(env, language, language_buf, sizeof(language_buf), NULL) != napi_ok ||
        napi_get_value_string_utf8(env, region, region_buf, sizeof(region_buf), NULL) != napi_ok) {
        return SDL_FALSE;
    }

    /* "zh-Hans" carries a script subtag that SDL does not expect. */
    dash = SDL_strchr(language_buf, '-');
    if (dash != NULL) {
        *dash = '\0';
    }

    SDL_snprintf(locale, sizeof(locale), "%s_%s", language_buf, region_buf);

    if (g_ohos_locale_lock != NULL) {
        SDL_LockMutex(g_ohos_locale_lock);
    }
    if (SDL_strcmp(g_ohos_system_locale, locale) != 0) {
        SDL_strlcpy(g_ohos_system_locale, locale, sizeof(g_ohos_system_locale));
        changed = SDL_TRUE;
    }
    if (g_ohos_locale_lock != NULL) {
        SDL_UnlockMutex(g_ohos_locale_lock);
    }

    return changed;
}

void OHOS_Locale_GetPreferredLocales(char *buf, size_t buflen)
{
    if (buf == NULL || buflen == 0) {
        return;
    }

    if (g_ohos_locale_lock != NULL) {
        SDL_LockMutex(g_ohos_locale_lock);
    }
    SDL_strlcpy(buf, g_ohos_system_locale, buflen);
    if (g_ohos_locale_lock != NULL) {
        SDL_UnlockMutex(g_ohos_locale_lock);
    }
}

/* Starts the application: the OHOS ability hands control to this library, which then
   loads the application library and runs its main function on a separate thread. */
static void *OHOS_StartMainThread(void *unused)
{
    static char prog[] = "app";
    char *argv[] = { prog, NULL };
    SDL_main_func p_main;
    void *handle;

    (void)unused;

    SDL_SetMainReady();

    handle = dlopen(g_ohos_app_library, RTLD_NOW | RTLD_LOCAL);
    if (!handle) {
        g_ohos_app_started = SDL_FALSE;
        return NULL;
    }
    p_main = (SDL_main_func)dlsym(handle, "SDL_main");
    if (!p_main) {
        SDL_LogError(SDL_LOG_CATEGORY_APPLICATION,
                     "OHOS_Main_StartApp: '%s' does not export SDL_main", g_ohos_app_library);
        dlclose(handle);
        g_ohos_app_started = SDL_FALSE;
        return NULL;
    }
    p_main(1, argv);
    dlclose(handle);
    g_ohos_app_started = SDL_FALSE;
    return NULL;
}

static void OHOS_Main_StartApp(void)
{
    pthread_t thread;
    int rc;

    if (g_ohos_app_started) {
        return;
    }
    g_ohos_app_started = SDL_TRUE;

    rc = pthread_create(&thread, NULL, OHOS_StartMainThread, NULL);
    if (rc != 0) {
        g_ohos_app_started = SDL_FALSE;
        SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "OHOS_Main_StartApp: pthread_create=%d", rc);
        return;
    }
    pthread_detach(thread);
}

/* Creates the TSFN that terminates the UIAbility from the SDL thread. */
static void OHOS_JS_App_TerminateInit(napi_env env, napi_value ability)
{
    napi_value context = NULL;
    napi_value terminate_fn = NULL;
    napi_value bind_fn = NULL;
    napi_value bound_fn = NULL;
    napi_value resource_name = NULL;

    if (ability == NULL) {
        return;
    }
    if (napi_get_named_property(env, ability, "context", &context) != napi_ok || context == NULL) {
        return;
    }
    if (napi_get_named_property(env, context, "terminateSelf", &terminate_fn) != napi_ok || terminate_fn == NULL) {
        return;
    }
    if (napi_get_named_property(env, terminate_fn, "bind", &bind_fn) != napi_ok || bind_fn == NULL) {
        return;
    }

    /* terminateSelf.bind(context) keeps the receiver inside the function itself. */
    napi_call_function(env, terminate_fn, bind_fn, 1, &context, &bound_fn);

    napi_create_string_utf8(env, "ohosAppTerminateTSF", NAPI_AUTO_LENGTH, &resource_name);
    napi_create_threadsafe_function(env, bound_fn, NULL, resource_name,
                                    0, 1, NULL, NULL, NULL, NULL,
                                    &g_ohos_app_terminate_tsf);
}

/* SDL_RWops backed by the resources packed inside the HAP. */

int OHOS_ResourceManager_FileOpen(SDL_RWops *ctx, const char *file, const char *mode)
{
    RawFile64 *rawfile = NULL;

    if (SDL_strncmp(file, "assets://", 9) == 0) {
        file += 9;
    }

    SDL_assert(g_ohos_resource_manager != NULL);
    SDL_assert(ctx != NULL);

    if (mode && (SDL_strcmp(mode, "r") != 0) && (SDL_strcmp(mode, "rb") != 0)) {
        return SDL_SetError("RawFile access is read-only");
    }

    rawfile = OH_ResourceManager_OpenRawFile64(g_ohos_resource_manager, file);
    if (rawfile == NULL) {
        return SDL_SetError("Failed to open rawfile");
    }

    ctx->hidden.ohosio.rawfile = (void *)rawfile;
    return 0;
}

Sint64 OHOS_ResourceManager_FileSize(SDL_RWops *ctx)
{
    return (Sint64)OH_ResourceManager_GetRawFileSize64((RawFile64 *)ctx->hidden.ohosio.rawfile);
}

Sint64 OHOS_ResourceManager_FileSeek(SDL_RWops *ctx, Sint64 offset, int whence)
{
    if (OH_ResourceManager_SeekRawFile64((RawFile64 *)ctx->hidden.ohosio.rawfile, (int64_t)offset, whence) < 0) {
        return SDL_SetError("RawFile seek failed");
    }
    return (Sint64)OH_ResourceManager_GetRawFileOffset64((RawFile64 *)ctx->hidden.ohosio.rawfile);
}

size_t OHOS_ResourceManager_FileRead(SDL_RWops *ctx, void *ptr, size_t size, size_t maxnum)
{
    RawFile64 *rawfile = (RawFile64 *)ctx->hidden.ohosio.rawfile;
    size_t total_bytes;
    size_t bytes;

    total_bytes = size * maxnum;
    if (size ==0 || maxnum == 0 || (total_bytes / maxnum) != size) {
        return 0;
    }
    bytes = (size_t)OH_ResourceManager_ReadRawFile64(rawfile, ptr, (int64_t)total_bytes);

    if (bytes < total_bytes) {
        if (OH_ResourceManager_GetRawFileRemainingLength64(rawfile) != 0) {
            SDL_SetError("RawFile read failed");
            return 0;
        }
    }
    return bytes / size;
}

size_t OHOS_ResourceManager_FileWrite(SDL_RWops *ctx, const void *ptr, size_t size, size_t num)
{
    (void)ctx;
    (void)ptr;
    (void)size;
    (void)num;

    /* The resources inside the HAP are read only. */
    return SDL_SetError("Cant't write to a rawfile");
}

int OHOS_ResourceManager_FileClose(SDL_RWops *ctx)
{
    OH_ResourceManager_CloseRawFile64((RawFile64 *)ctx->hidden.ohosio.rawfile);
    return 0;
}

/* Register related interfaces and bind UIAbility lifecycle callback functions. */

static napi_value OHOS_Napi_HandleAbilityOnCreate(napi_env env, napi_callback_info info)
{
    size_t argc = OHOS_ARGS_ONCREATE_MAX;
    napi_value argv[OHOS_ARGS_ONCREATE_MAX] = { NULL };
    napi_value retval = NULL;

    napi_get_cb_info(env, info, &argc, argv, NULL, NULL);
    if (argc < OHOS_ARGS_ONCREATE_REQUIRED || argc > OHOS_ARGS_ONCREATE_MAX) {
        SDL_LogError(SDL_LOG_CATEGORY_APPLICATION,
                     "handleAbilityOnCreate: expected %d to %d arguments, got %zu",
                     OHOS_ARGS_ONCREATE_REQUIRED, OHOS_ARGS_ONCREATE_MAX, argc);
        napi_get_undefined(env, &retval);
        return retval;
    }

    OHOS_JS_App_TerminateInit(env, argv[OHOS_ARG_ONCREATE_ABILITY]);

    if (argv[OHOS_ARG_ONCREATE_RESMGR] != NULL) {
        g_ohos_resource_manager = OH_ResourceManager_InitNativeResourceManager(env, argv[OHOS_ARG_ONCREATE_RESMGR]);
        if (g_ohos_resource_manager == NULL) {
            // TODO: Exit directly when parameters are invalid.
        }
    } else {
        // TODO: Exit directly when parameters are invalid. 
    }

    if (argv[OHOS_ARG_ONCREATE_FACTORIES] != NULL) {
        napi_value module = NULL;
        napi_value factory = NULL;

        if (napi_get_named_property(env, argv[OHOS_ARG_ONCREATE_FACTORIES], "LocalStorage", &module) != napi_ok ||
            module == NULL || napi_get_named_property(env, module, "makeNewLocalStorage", &factory) != napi_ok ||
            factory == NULL) {
            SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "handleAbilityOnCreate: the LocalStorage factory is missing");
        } else {
            napi_create_reference(env, factory, 1, &g_ohos_local_storage_factory_ref);
        }
    }

    if (argv[OHOS_ARG_ONCREATE_APP_LIB] != NULL) {
        size_t copied = 0;
        if (napi_get_value_string_utf8(env,
                                       argv[OHOS_ARG_ONCREATE_APP_LIB],
                                       g_ohos_app_library, sizeof(g_ohos_app_library),
                                       &copied) != napi_ok ||
           copied == 0) {
            SDL_strlcpy(g_ohos_app_library, OHOS_APP_LIBRARY_DEFAULT, sizeof(g_ohos_app_library));
        }
    } else {
        SDL_strlcpy(g_ohos_app_library, OHOS_APP_LIBRARY_DEFAULT, sizeof(g_ohos_app_library));
    }

    napi_get_undefined(env, &retval);
    return retval;
}

static napi_value OHOS_Napi_HandleAbilityOnWindowStageCreate(napi_env env, napi_callback_info info)
{
    size_t argc = 2;
    napi_value argv[2] = { NULL, NULL };
    napi_value retval = NULL;

    napi_get_cb_info(env, info, &argc, argv, NULL, NULL);
    napi_create_reference(env, argv[1], 1, &g_ohos_window_stage_ref);
    OHOS_JS_Window_Init(env, NULL);
    OHOS_Main_StartApp();
    napi_get_undefined(env, &retval);
    return retval;
}

static napi_value OHOS_Napi_HandleAbilityOnWindowStageWillDestroy(napi_env env, napi_callback_info info)
{
    size_t argc = 2;
    napi_value argv[2] = { NULL, NULL };
    napi_value retval = NULL;

    napi_get_cb_info(env, info, &argc, argv, NULL, NULL);
    SDL_SendAppEvent(SDL_APP_TERMINATING);
    napi_delete_reference(env, g_ohos_window_stage_ref);
    g_ohos_window_stage_ref = NULL;
    napi_get_undefined(env, &retval);
    return retval;
}

static napi_value OHOS_Napi_HandleAbilityOnWindowStageRestore(napi_env env, napi_callback_info info)
{
    size_t argc = 2;
    napi_value argv[2] = { NULL, NULL };
    napi_value retval = NULL;

    napi_get_cb_info(env, info, &argc, argv, NULL, NULL);

    napi_get_undefined(env, &retval);
    return retval;
}

static napi_value OHOS_Napi_HandleAbilityOnWindowStageDestroy(napi_env env, napi_callback_info info)
{
    size_t argc = 1;
    napi_value argv[1] = { NULL };
    napi_value retval = NULL;

    napi_get_cb_info(env, info, &argc, argv, NULL, NULL);

    OHOS_JS_Window_Quit(env);
    napi_get_undefined(env, &retval);
    return retval;
}

static napi_value OHOS_Napi_HandleAbilityOnWillForeground(napi_env env, napi_callback_info info)
{
    size_t argc = 1;
    napi_value argv[1] = { NULL };
    napi_value retval = NULL;

    napi_get_cb_info(env, info, &argc, argv, NULL, NULL);
    SDL_SendAppEvent(SDL_APP_WILLENTERFOREGROUND);

    napi_get_undefined(env, &retval);
    return retval;
}

static napi_value OHOS_Napi_HandleAbilityOnForeground(napi_env env, napi_callback_info info)
{
    size_t argc = 1;
    napi_value argv[1] = { NULL };
    napi_value retval = NULL;

    napi_get_cb_info(env, info, &argc, argv, NULL, NULL);

    napi_get_undefined(env, &retval);
    return retval;
}

static napi_value OHOS_Napi_HandleAbilityOnDidForeground(napi_env env, napi_callback_info info)
{
    size_t argc = 1;
    napi_value argv[1] = { NULL };
    napi_value retval = NULL;

    napi_get_cb_info(env, info, &argc, argv, NULL, NULL);
    SDL_SendAppEvent(SDL_APP_DIDENTERFOREGROUND);

    napi_get_undefined(env, &retval);
    return retval;
}

static napi_value OHOS_Napi_HandleAbilityOnWillBackground(napi_env env, napi_callback_info info)
{
    size_t argc = 1;
    napi_value argv[1] = { NULL };
    napi_value retval = NULL;

    napi_get_cb_info(env, info, &argc, argv, NULL, NULL);
    SDL_SendAppEvent(SDL_APP_WILLENTERBACKGROUND);

    napi_get_undefined(env, &retval);
    return retval;
}

static napi_value OHOS_Napi_HandleAbilityOnBackground(napi_env env, napi_callback_info info)
{
    size_t argc = 1;
    napi_value argv[1] = { NULL };
    napi_value retval = NULL;

    napi_get_cb_info(env, info, &argc, argv, NULL, NULL);

    napi_get_undefined(env, &retval);
    return retval;
}

static napi_value OHOS_Napi_HandleAbilityOnDidBackground(napi_env env, napi_callback_info info)
{
    size_t argc = 1;
    napi_value argv[1] = { NULL };
    napi_value retval = NULL;

    napi_get_cb_info(env, info, &argc, argv, NULL, NULL);
    SDL_SendAppEvent(SDL_APP_DIDENTERBACKGROUND);
    napi_get_undefined(env, &retval);
    return retval;
}

static napi_value OHOS_Napi_HandleAbilityOnPrepareToTerminate(napi_env env, napi_callback_info info)
{
    size_t argc = 1;
    napi_value argv[1] = { NULL };
    napi_value retval = NULL;
    napi_valuetype ability_type = napi_undefined;

    napi_get_cb_info(env, info, &argc, argv, NULL, NULL);
    napi_typeof(env, argv[0], &ability_type);
    SDL_LogInfo(SDL_LOG_CATEGORY_VIDEO, "OHOS ability onPrepareToTerminate: argc=%u ability=%p(%d)",
                (unsigned int)argc, (void *)argv[0], (int)ability_type);

    napi_get_boolean(env, true, &retval);
    return retval;
}

static napi_value OHOS_Napi_HandleAbilityOnPrepareToTerminateAsync(napi_env env, napi_callback_info info)
{
    size_t argc = 1;
    napi_value argv[1] = { NULL };
    napi_value retval = NULL;
    napi_value resolution = NULL;
    napi_deferred deferred = NULL;

    napi_get_cb_info(env, info, &argc, argv, NULL, NULL);

    napi_create_promise(env, &deferred, &retval);
    napi_get_boolean(env, true, &resolution);
    napi_resolve_deferred(env, deferred, resolution);
    return retval;
}

static napi_value OHOS_Napi_HandleAbilityOnConfigurationUpdate(napi_env env, napi_callback_info info)
{
    size_t argc = 2;
    napi_value argv[2] = { NULL, NULL };
    napi_value retval = NULL;

    napi_get_cb_info(env, info, &argc, argv, NULL, NULL);

    napi_get_undefined(env, &retval);
    return retval;
}

static napi_value OHOS_Napi_HandleAbilityOnMemoryLevel(napi_env env, napi_callback_info info)
{
    size_t argc = 2;
    napi_value argv[2] = { NULL, NULL };
    napi_value retval = NULL;
    int32_t level = 0;

    napi_get_cb_info(env, info, &argc, argv, NULL, NULL);
    napi_get_value_int32(env, argv[1], &level);
    if (level == 2) {
        SDL_SendAppEvent(SDL_APP_LOWMEMORY);
    }
    napi_get_undefined(env, &retval);
    return retval;
}

static napi_value OHOS_Napi_HandleAbilityOnDestroy(napi_env env, napi_callback_info info)
{
    size_t argc = 1;
    napi_value argv[1] = { NULL };
    napi_value retval = NULL;

    napi_get_cb_info(env, info, &argc, argv, NULL, NULL);

    if (g_ohos_resource_manager != NULL) {
        OH_ResourceManager_ReleaseNativeResourceManager(g_ohos_resource_manager);
        g_ohos_resource_manager = NULL;
    }
    if (g_ohos_local_storage_factory_ref != NULL) {
        napi_delete_reference(env, g_ohos_local_storage_factory_ref);
        g_ohos_local_storage_factory_ref = NULL;
    }
    SDL_zero(g_ohos_app_library);

    OHOS_JS_App_TerminateQuit(env);
    OHOS_RestorePointer();
    napi_get_undefined(env, &retval);
    return retval;
}

static napi_value OHOS_Napi_HandleNodeContent(napi_env env, napi_callback_info info)
{
    size_t argc = 2;
    napi_value argv[2] = { NULL };
    napi_value retval = NULL;
    ArkUI_NodeContentHandle content = NULL;
    uint32_t sdl_window_id = 0;

    napi_get_cb_info(env, info, &argc, argv, NULL, NULL);

    OH_ArkUI_GetNodeContentFromNapiValue(env, argv[0], &content);
    napi_get_value_uint32(env, argv[1], &sdl_window_id);
    OHOS_Tool_EnsureNodeApi();
    OH_ArkUI_NodeContent_SetUserData(content, (void *)(intptr_t)sdl_window_id);
    OH_ArkUI_NodeContent_RegisterCallback(content, OHOS_NodeContent_OnEvent);

    napi_get_undefined(env, &retval);
    return retval;
}

static napi_value OHOS_Napi_InitModule(napi_env env, napi_value exports)
{
    napi_property_descriptor desc[] = {
        {"handleAbilityOnCreate",                    NULL, OHOS_Napi_HandleAbilityOnCreate, NULL, NULL, NULL, napi_default, NULL},
        {"handleAbilityOnWindowStageCreate",         NULL, OHOS_Napi_HandleAbilityOnWindowStageCreate, NULL, NULL, NULL, napi_default, NULL},
        {"handleAbilityOnWindowStageWillDestroy",    NULL, OHOS_Napi_HandleAbilityOnWindowStageWillDestroy, NULL, NULL, NULL, napi_default, NULL},
        {"handleAbilityOnWindowStageRestore",        NULL, OHOS_Napi_HandleAbilityOnWindowStageRestore, NULL, NULL, NULL, napi_default, NULL},
        {"handleAbilityOnWindowStageDestroy",        NULL, OHOS_Napi_HandleAbilityOnWindowStageDestroy, NULL, NULL, NULL, napi_default, NULL},
        {"handleAbilityOnWillForeground",            NULL, OHOS_Napi_HandleAbilityOnWillForeground, NULL, NULL, NULL, napi_default, NULL},
        {"handleAbilityOnForeground",                NULL, OHOS_Napi_HandleAbilityOnForeground, NULL, NULL, NULL, napi_default, NULL},
        {"handleAbilityOnDidForeground",             NULL, OHOS_Napi_HandleAbilityOnDidForeground, NULL, NULL, NULL, napi_default, NULL},
        {"handleAbilityOnWillBackground",            NULL, OHOS_Napi_HandleAbilityOnWillBackground, NULL, NULL, NULL, napi_default, NULL},
        {"handleAbilityOnBackground",                NULL, OHOS_Napi_HandleAbilityOnBackground, NULL, NULL, NULL, napi_default, NULL},
        {"handleAbilityOnDidBackground",             NULL, OHOS_Napi_HandleAbilityOnDidBackground, NULL, NULL, NULL, napi_default, NULL},
        {"handleAbilityOnPrepareToTerminate",        NULL, OHOS_Napi_HandleAbilityOnPrepareToTerminate, NULL, NULL, NULL, napi_default, NULL},
        {"handleAbilityOnPrepareToTerminateAsync",   NULL, OHOS_Napi_HandleAbilityOnPrepareToTerminateAsync, NULL, NULL, NULL, napi_default, NULL},
        {"handleAbilityOnConfigurationUpdate",       NULL, OHOS_Napi_HandleAbilityOnConfigurationUpdate, NULL, NULL, NULL, napi_default, NULL},
        {"handleAbilityOnMemoryLevel",               NULL, OHOS_Napi_HandleAbilityOnMemoryLevel, NULL, NULL, NULL, napi_default, NULL},
        {"handleAbilityOnDestroy",                   NULL, OHOS_Napi_HandleAbilityOnDestroy, NULL, NULL, NULL, napi_default, NULL},
        {"handleNodeContent",                        NULL, OHOS_Napi_HandleNodeContent, NULL, NULL, NULL, napi_default, NULL},
    };
    napi_define_properties(env, exports, sizeof(desc)/sizeof(desc[0]), desc);

    return exports;
}

static napi_module g_ohos_napi_module = {
    .nm_version = 1,
    .nm_flags = 0,
    .nm_filename = NULL,
    .nm_register_func = OHOS_Napi_InitModule,
    .nm_modname = "SDL2",
    .nm_priv = NULL,
    .reserved = {0}
};

__attribute__((constructor)) void OHOS_Napi_RegisterModule(void)
{
    napi_module_register(&g_ohos_napi_module);
}

/* vi: set ts=4 sw=4 expandtab: */
