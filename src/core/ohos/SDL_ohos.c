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

#include <dlfcn.h>
#include <pthread.h>
#include <stdio.h>
#include <sys/stat.h>
#include <unistd.h>

#include <AbilityKit/ability_runtime/application_context.h>
#include <ace/xcomponent/native_interface_xcomponent.h>
#include <arkui/native_interface.h>
#include <arkui/native_interface_focus.h>
#include <arkui/native_key_event.h>
#include <arkui/native_node.h>
#include <arkui/native_node_napi.h>
#include <filemanagement/environment/oh_environment.h>
#include <filemanagement/file_uri/oh_file_uri.h>
#include <multimedia/image_framework/image/pixelmap_native.h>
#include <napi/native_api.h>
#include <rawfile/raw_file_manager.h>
#include <window_manager/oh_window.h>
#include <window_manager/oh_window_comm.h>

#include "../../events/SDL_events_c.h"
#include "SDL_events.h"
#include "SDL_main.h"
#include "SDL_mutex.h"
#include "SDL_system.h"

#include "../../video/ohos/SDL_ohosevents.h"
#include "../../video/ohos/SDL_ohosmouse.h"

/* JS thread-related processing interfaces */

static SDL_bool g_ohos_app_started = SDL_FALSE;

/* ============================================= 1. Common start =============================================== */

/* ---- 3.0 Module: SDL ----------------------------------------------------------------- */

/* .. 3.0.0 macros && structs .......................................... */

typedef struct OHOS_Sync
{
    SDL_sem *sem;
    SDL_atomic_t refs;
} OHOS_Sync;

/* .. 3.0.1 fields........... .......................................... */

/* .. 3.0.2 tools ...................................................... */

/* .. 3.0.3 registration ............................................... */

/* .. 3.0.4 invocation ................................................. */

static int Sync_AddRef(OHOS_Sync *sync)
{
    if (sync != NULL) {
        SDL_AtomicIncRef(&sync->refs);
    }
}

static void Sync_Release(OHOS_Sync *sync)
{
    if (sync == NULL) {
        return;
    }
    if (SDL_AtomicDecRef(&sync->refs)) {
        SDL_DestroySemaphore(sync->sem);
        SDL_free(sync);
    }
}

static OHOS_Sync *Sync_Create(void)
{
    OHOS_Sync *sync = (OHOS_Sync *)SDL_calloc(1, sizeof(OHOS_Sync));
    if (sync == NULL) {
        SDL_LogError(SDL_LOG_CATEGORY_SYSTEM, "Sync_Create: out of memory");
        return NULL;
    }
    sync->sem = SDL_CreateSemaphore(0);
    if (sync->sem == NULL) {
        SDL_LogError(SDL_LOG_CATEGORY_SYSTEM, "Sync_Create: cannot create the semaphore");
        SDL_free(sync);
        return NULL;
    }
    SDL_AtomicSet(&sync->refs, 1);
    return sync;
}

static int Sync_Wait(OHOS_Sync *sync, Uint32 timeout)
{
    return (sync != NULL) ? SDL_SemWaitTimeout(sync->sem, timeout) : -1;
}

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
    OHOS_TaskKey key;
    union OHOS_Task *next;

    Uint32 id;
    Uint32 cmd;
    void *data1;
    void *data2;
    void *queue;  /* queue this task belongs to */
    OHOS_Sync *sync; /* optional: posted when this task is done */

} OHOS_WindowTask;

typedef enum
{
    OHOS_STORAGE_CMD_REQUEST_DOWNLOAD_DIR,
} OHOS_StorageCommand;

typedef struct
{
    OHOS_TaskKey key;
    union OHOS_Task *next;

    OHOS_StorageCommand cmd;
    void *data1;
    void *data2;
} OHOS_StorageTask;

typedef union OHOS_Task
{
    OHOS_TaskKey key;

    OHOS_CommonTask common;
    OHOS_WindowTask window;
    OHOS_StorageTask storage;
} OHOS_Task;

/* .. 3.1.1 fields ..................................................... */

static napi_threadsafe_function g_ohos_js_tasks_tsf = NULL;

/* .. 3.1.2 tools ...................................................... */

static bool Task_Tool_KeyEqual(OHOS_TaskKey value, OHOS_TaskKey other)
{
    return (value.type == other.type && value.id == other.id);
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

static OHOS_TaskQueue *g_ohos_task_queues = NULL;
static SDL_mutex *g_ohos_task_queues_lock = NULL;

/* .. 3.1.2 forward declarations ...................................................... */

static void Window_ActivateTask(napi_env env, OHOS_TaskQueue *queue);

static void Storage_ActivateTask(napi_env env, OHOS_TaskQueue *queue);

/* .. 3.1.4 invocation ................................................. */

static OHOS_TaskQueue *TaskQueue_Request(OHOS_TaskKey key)
{
    OHOS_TaskQueue *queue = NULL;
    OHOS_TaskQueue *existing = NULL;

    SDL_assert(g_ohos_task_queues_lock != NULL);

    queue = (OHOS_TaskQueue *)SDL_calloc(1, sizeof(OHOS_TaskQueue));
    if (queue == NULL) {
        SDL_OutOfMemory();
        return NULL;
    }
    queue->key.type = key.type;
    queue->key.id = key.id;
    queue->lock = SDL_CreateMutex();
    if (queue->lock == NULL) {
        SDL_free(queue);
        SDL_OutOfMemory();
        return NULL;
    }

    SDL_LockMutex(g_ohos_task_queues_lock);
    for (existing = g_ohos_task_queues; existing != NULL; existing = existing->next) {
        if (Task_Tool_KeyEqual(queue->key, key)) {
            break;
        }
    }
    if (existing != NULL) {
        SDL_UnlockMutex(g_ohos_task_queues_lock);
        SDL_SetError("OHOS_TaskQueue_Request: reuing the queue for type(%u) id(%u)", (unsigned int)key.type, (unsigned int)key.id);
        SDL_DestroyMutex(queue->lock);
        SDL_free(queue);
        return NULL;
    }
    queue->next = g_ohos_task_queues;
    g_ohos_task_queues = queue;

    SDL_UnlockMutex(g_ohos_task_queues_lock);
    return queue;
}

static OHOS_TaskQueue *TaskQueue_Get(OHOS_TaskKey key)
{
    OHOS_TaskQueue *queue = NULL;

    if (g_ohos_task_queues_lock == NULL) {
        SDL_SetError("the task queue lock is not initialized");
        return NULL;
    }

    SDL_LockMutex(g_ohos_task_queues_lock);
    for (queue = g_ohos_task_queues; queue != NULL; queue = queue->next) {
        if (Task_Tool_KeyEqual(queue->key, key)) {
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

static void TaskQueue_Clear(OHOS_TaskQueue *queue)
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

static void TaskQueue_Unlink(OHOS_TaskQueue *queue)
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

static void TaskQueue_Release(OHOS_TaskQueue *queue)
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

static OHOS_Task *TaskQueue_Dequeue(OHOS_TaskQueue *queue)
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
        queue->busy = SDL_FALSE;
    }
    SDL_UnlockMutex(queue->lock);
    return task;
}

static int TaskQueue_Enqueue(OHOS_TaskQueue *queue, const OHOS_Task *task)
{
    OHOS_Task *new_task = NULL;
    
    SDL_assert(queue != NULL);
    SDL_assert(queue->lock != NULL);
    SDL_assert(task != NULL);

    new_task = (OHOS_Task *)SDL_malloc(sizeof(OHOS_Task *));
    if (new_task == NULL) {
        SDL_LogError(SDL_LOG_CATEGORY_SYSTEM, "");
        return -1;
    }
    SDL_memcpy(new_task, task, sizeof(*new_task));
    new_task->common.next = NULL;
    SDL_LockMutex(queue->lock);
    if (queue->pending_tail != NULL) {
        queue->pending_tail->common.next = new_task;
        queue->pending_tail = new_task;
    } else {
        queue->pending_head = queue->pending_tail = new_task;
    }
    SDL_UnlockMutex(queue->lock);
    return 0;
}

static void TaskQueue_Activate(napi_env env, napi_value js_cb, void *context, void *data)
{
    OHOS_TaskQueue *queue = (OHOS_TaskQueue *)data;

    if (queue == NULL) {
        SDL_LogWarn(SDL_LOG_CATEGORY_SYSTEM,
                    "TaskQueue_Activate: the queue is NULL");
        return;
    }

    SDL_assert(queue->lock != NULL);

    SDL_LockMutex(queue->lock);
    if (queue->busy) {
        SDL_UnlockMutex(queue->lock);
        SDL_LogDebug(SDL_LOG_CATEGORY_SYSTEM,
                     "TaskQueue_Activate: queue %u (type %u) is busy, the wake is ignored",
                     (unsigned int)queue->key.id, (unsigned int)queue->key.type);
        return;
    } else {
        queue->busy = SDL_TRUE;
    }
    SDL_UnlockMutex(queue->lock);
    switch (queue->key.type) {
    case OHOS_Task_Window:
        Window_ActivateTask(env, queue);
        break;
    case OHOS_Task_Storage:
        Storage_ActivateTask(env, queue);
        break;
    default:
        SDL_LogWarn(SDL_LOG_CATEGORY_SYSTEM,
                    "TaskQueue_Activate: unknown queue type %u of queue %u",
                    (unsigned int)queue->key.type, (unsigned int)queue->key.id);
        SDL_LockMutex(queue->lock);
        queue->busy = SDL_FALSE;
        SDL_UnlockMutex(queue->lock);
        break;
    }
}

static void TaskQueue_Wake(OHOS_TaskQueue *queue)
{
    if (queue == NULL) {
        SDL_LogError(SDL_LOG_CATEGORY_APPLICATION,
                     "OHOS_JS_Task_Wake: invalid parameter");
        return;
    }
    if (g_ohos_js_tasks_tsf == NULL) {
        SDL_LogError(SDL_LOG_CATEGORY_APPLICATION,
                     "OHOS_JS_Task_Wake: the JS task thread-safe function is not ready");
        return;
    }
    napi_call_threadsafe_function(g_ohos_js_tasks_tsf, queue, napi_tsfn_blocking);
}

/* .. 3.1.3 registeration .............................................. */

static int TaskQueue_Init(void)
{
    g_ohos_task_queues_lock = SDL_CreateMutex();
    if (g_ohos_task_queues_lock == NULL) {
        SDL_LogError(SDL_LOG_CATEGORY_SYSTEM, "Out of memory");
        return -1;
    }
    return 0;
}

static void TaskQueue_Quit(void)
{
    if (g_ohos_task_queues_lock != NULL) {
        SDL_DestroyMutex(g_ohos_task_queues_lock);
        g_ohos_task_queues_lock = NULL;
    }
}

/* ============================================= 1. Common end ================================================= */

/* ============================================= 2. Tool start ================================================= */

/* ---- 2.0 Module: Napi ----------------------------------------------------- */

/* tools */

static int Napi_Tool_CheckStatus(napi_status status, const char *what)
{
    if (status == napi_ok) {
        return 0;
    } else {
        SDL_LogWarn(SDL_LOG_CATEGORY_SYSTEM,
                    "Tool_Napi_CheckStatus: %s failed (status=%d)",
                    (what != NULL) ? what : "the napi call", (int)status);
        return -1;
    }
}

static napi_value Tool_Napi_CreateString(napi_env env, const char *value)
{
    napi_value retval = NULL;
    napi_status status;

    status = napi_create_string_utf8(env, value, NAPI_AUTO_LENGTH, &retval);
    Napi_Tool_CheckStatus(status, "napi_create_string_utf8");
    return retval;
}

static napi_value Tool_Napi_CreateDouble(napi_env env, double value)
{
    napi_value retval = NULL;
    napi_status status;

    status = napi_create_uint32(env, value, &retval);
    Napi_Tool_CheckStatus(status, "napi_create_uint32");
    return retval;
}

static napi_value Tool_Napi_CreateUint32(napi_env env, uint32_t value)
{
    napi_value retval = NULL;
    napi_status status;

    status = napi_create_uint32(env, value, &retval);
    Napi_Tool_CheckStatus(status, "napi_create_uint32");
    return retval;
}

static napi_value Tool_Napi_CreateInt32(napi_env env, int32_t value)
{
    napi_value retval = NULL;
    napi_status status;

    status = napi_create_int32(env, value, &retval);
    Napi_Tool_CheckStatus(status, "napi_create_int32");
    return retval;
}

static napi_value Tool_Napi_CreateBoolean(napi_env env, bool value)
{
    napi_value retval = NULL;
    napi_status status;

    status = napi_get_boolean(env, value, &retval);
    Napi_Tool_CheckStatus(status, "napi_get_boolean");
    return retval;
}

static napi_value Tool_Napi_CreateUndefined(napi_env env)
{
    napi_value retval = NULL;
    napi_status status;

    status = napi_get_undefined(env, &retval);
    Napi_Tool_CheckStatus(status, "napi_get_undefined");
    return retval;
}

static napi_value Tool_Napi_CreateObj(napi_env env)
{
    napi_value retval = NULL;
    napi_status status;

    status = napi_create_object(env, &retval);
    Napi_Tool_CheckStatus(status, "napi_create_object");
    return retval;
}

static napi_ref Tool_Napi_CreateRef(napi_env env, napi_value value)
{
    napi_ref retval = NULL;
    napi_status status;

    status = napi_create_reference(env, value, 1, &retval);
    Napi_Tool_CheckStatus(status, "napi_create_reference");

    return retval;
}

static void Tool_Napi_DeleteRef(napi_env env, napi_ref *ref)
{
    napi_delete_reference(env, *ref);
    ref = NULL;
}

static napi_threadsafe_function Tool_Napi_CreateTSFN(napi_env env)
{
}

static void Tool_Napi_ReleaseTSFN(napi_threadsafe_function *func, napi_threadsafe_function_release_mode mode)
{
    napi_status status;

    status = napi_release_threadsafe_function(*func, mode);
    func = NULL;
    Napi_Tool_CheckStatus(status, "napi_release_threadsafe_function");
}

static napi_value Tool_Napi_CreateFN(napi_env env, const char *name, napi_callback callback, void *data)
{
    napi_value retval = NULL;
    napi_status status;

    status = napi_create_function(env, name, NAPI_AUTO_LENGTH, callback, data, &retval);
    Napi_Tool_CheckStatus(status, "napi_create_function");

    return retval;
}

static napi_valuetype Tool_Napi_TypeOf(napi_env env, napi_value value)
{
    napi_valuetype retval = napi_undefined;
    napi_status status;

    status = napi_typeof(env, value, &retval);
    Napi_Tool_CheckStatus(status, "napi_typeof");
    
    return retval;
}

static napi_value Tool_Napi_GetProperty(napi_env env, napi_value value, napi_value key)
{
    napi_value retval = NULL;
    napi_status status;

    status = napi_get_property(env, value, key, &retval);
    Napi_Tool_CheckStatus(status, "napi_get_property");

    return retval;
}

static napi_value Tool_Napi_Get(napi_env env, napi_value obj, const char *name)
{
    napi_value retval = NULL;
    napi_status status;

    status = napi_get_named_property(env, obj, name, &retval);
    Napi_Tool_CheckStatus(status, "napi_get_named_property");

    return retval;
}

static napi_value Tool_Napi_GetPropertyNames(napi_env env, napi_value value)
{
    napi_value retval = NULL;
    napi_status status;

    status = napi_get_property_names(env, value, &retval);
    Napi_Tool_CheckStatus(status, "napi_get_property_names");

    return retval;
}

static uint32_t Tool_Napi_GetArrayLength(napi_env env, napi_value value)
{
    uint32_t retval = 0;
    napi_status status;

    status = napi_get_array_length(env, value, &retval);
    Napi_Tool_CheckStatus(status, "napi_get_array_length");

    return retval;
}

static napi_value Tool_Napi_GetElement(napi_env env, napi_value value, uint32_t index)
{
    napi_value retval = NULL;
    napi_status status;

    status = napi_get_element(env, value, index, &retval);
    Napi_Tool_CheckStatus(status, "napi_get_element");

    return retval;
}

static napi_value Tool_Napi_Call(napi_env env, napi_value recv, napi_value fn, size_t argc, const napi_value *argv)
{
    napi_value retval = NULL;
    napi_status status;

    status = napi_call_function(env, recv, fn, argc, argv, &retval);
    Napi_Tool_CheckStatus(status, "napi_call_function");

    return retval;
}

static napi_value Tool_Napi_CallMethods(napi_env env, napi_value recv, const char *name, size_t argc, const napi_value *argv)
{
    napi_value fn = NULL;

    fn = Tool_Napi_Get(env, recv, name);
    if (fn == NULL) {
        return NULL;
    }

    return Tool_Napi_Call(env, recv, fn, argc, argv);
}

static double Tool_Napi_GetDouble(napi_env env, napi_value value)
{
    double retval = 0.0;
    napi_status status;

    status = napi_get_value_double(env, value, &retval);
    Napi_Tool_CheckStatus(status, "napi_get_value_double");

    return retval;
}

static int32_t Tool_Napi_GetInt32(napi_env env, napi_value value)
{
    int32_t retval = 0.0;
    napi_status status;

    status = napi_get_value_int32(env, value, &retval);
    Napi_Tool_CheckStatus(status, "napi_get_value_int32");

    return retval;
}

static bool Tool_Napi_GetBoolean(napi_env env, napi_value value)
{
    bool retval = false;
    napi_status status;

    status = napi_get_value_bool(env, value, &retval);
    Napi_Tool_CheckStatus(status, "napi_get_value_bool");

    return retval;
}

static int Tool_Napi_SetUint32(napi_env env, napi_value obj, const char *name, uint32_t value)
{
    napi_value holder = NULL;
    napi_status status;
    int retval = -1;


    if (obj == NULL || name == NULL) {
        SDL_LogWarn(SDL_LOG_CATEGORY_SYSTEM, "Tool_Napi_SetUint32: invalid parameter");
        goto endfunc;
    }
    holder = Tool_Napi_CreateUint32(env, value);
    if (holder == NULL) {
        goto endfunc;
    }
    status = napi_set_named_property(env, obj, name, holder);
    if (Napi_Tool_CheckStatus(status, "napi_set_named_property")) {
        goto endfunc;
    }
    retval = 0;

endfunc:
    return retval;
}

/**
 * \brief Creates a promise that is already resolved with the given value.
 *
 * \param env the NAPI environment of the JS thread.
 * \param value the resolution value, or NULL to resolve with undefined.
 * \returns the promise, or NULL on failure.
 */
static napi_value Tool_Napi_PromiseResolve(napi_env env, napi_value value)
{
    napi_value promise = NULL;
    napi_deferred deferred = NULL;
    napi_status status;

    status = napi_create_promise(env, &deferred, &promise);
    if (Napi_Tool_CheckStatus(status, "napi_create_promise")) {
        return NULL;
    }
    if (value == NULL) {
        value = Tool_Napi_CreateUndefined(env);
    }
    napi_resolve_deferred(env, deferred, value);

    return promise;
}

static napi_value Tool_Napi_PromiseResolved(napi_env env)
{
    return Tool_Napi_PromiseResolve(env, NULL);
}

static napi_value Tool_Napi_PromiseThen(napi_env env, napi_value promise, napi_callback callback, void *data, const char *name)
{
    napi_value then_fn = NULL;
    napi_value handler = NULL;
    napi_value retval = NULL;

    if (promise == NULL ||
        napi_get_named_property(env, promise, "then", &then_fn) != napi_ok ||
        then_fn == NULL) {
        SDL_LogWarn(SDL_LOG_CATEGORY_SYSTEM,
                    "Tool_Napi_PromiseThen: the value has no then()");
        return NULL;
    }
    napi_create_function(env, name ? name : "then", NAPI_AUTO_LENGTH, callback, data, &handler);
    napi_call_function(env, promise, then_fn, 1, &handler, &retval);
    return retval;
}

static napi_value Tool_Napi_PromiseFinally(napi_env env, napi_value promise, napi_callback callback, void *data, const char *name)
{
    napi_value finally_fn = NULL;
    napi_value handler = NULL;
    napi_value retval = NULL;

    if (promise == NULL ||
        napi_get_named_property(env, promise, "finally", &finally_fn) != napi_ok ||
        finally_fn == NULL) {
        SDL_LogWarn(SDL_LOG_CATEGORY_SYSTEM,
                    "Tool_Napi_PromiseFinally: the value has no finally()");
        return NULL;
    }
    napi_create_function(env, name ? name : "finally", NAPI_AUTO_LENGTH, callback, data, &handler);
    napi_call_function(env, promise, finally_fn, 1, &handler, &retval);
    return retval;
}

/* .. 2.0.1 forward declarations ....................................... */

/* Input callbacks registered by OHOS_Node_RegisterEvents (module 7). */
static void Node_Event_OnTouch(ArkUI_NodeEvent *event);
static void Node_Event_OnMouse(ArkUI_NodeEvent *event);
static void Node_Event_OnKey(ArkUI_NodeEvent *event);
static void Node_Event_OnFocus(ArkUI_NodeEvent *event);
static void Node_Event_OnBlur(ArkUI_NodeEvent *event);
static void Node_Event_OnAxis(ArkUI_NodeEvent *event);
static void Node_Event_OnEvent(ArkUI_NodeEvent *event);

/* ---- 2.1 Module: SurfaceHolder -------------------------------------------- */

/* .. 2.1.1 Callbacks .................................................. */

static void SurfaceHolder_Event_OnCreated(OH_ArkUI_SurfaceHolder *holder)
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

static void SurfaceHolder_Event_OnChanged(OH_ArkUI_SurfaceHolder *holder, uint64_t width, uint64_t height)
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

static void SurfaceHolder_Event_OnDestroyed(OH_ArkUI_SurfaceHolder *holder)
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

static void SurfaceHolder_Event_OnShown(OH_ArkUI_SurfaceHolder *holder)
{
    (void)holder;
    // TODO: Used to display the hiding and disappearing of layers
}

/* ---- 2.2 Module: Node ----------------------------------------------------- */

/* .. 2.2.1 macros && structs .......................................... */

/* .. 2.2.2 fields ..................................................... */

ArkUI_NativeNodeAPI_1 *g_ohos_node_api = NULL;
ArkUI_NativeNodeAPI_1 *g_ohos_multi_node_api = NULL;

/* .. 2.2.3 tools ...................................................... */

/* .. 2.2.4 registration ............................................... */

static int OHOS_JS_Node_Init(napi_env env)
{
    OH_ArkUI_GetModuleInterface(ARKUI_NATIVE_NODE, ArkUI_NativeNodeAPI_1, g_ohos_node_api);
    OH_ArkUI_GetModuleInterface(ARKUI_MULTI_THREAD_NATIVE_NODE, ArkUI_NativeNodeAPI_1, g_ohos_multi_node_api);

    if (g_ohos_node_api == NULL /* || g_ohos_multi_node_api == NULL */) {
        SDL_LogError(SDL_LOG_CATEGORY_SYSTEM, "");
        return -1;
    }
    return 0;
}

/* .. 2.2.1 Callbacks .................................................. */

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

/* .. 2.2.2 Tools ...................................................... */

static void OHOS_Node_RegisterEvents(ArkUI_NodeHandle node, Uint32 sdl_window_id)
{
    int32_t result;
    void *user_data = (void *)(intptr_t)sdl_window_id;

    result = OH_ArkUI_NativeModule_RegisterCommonEvent(node, NODE_TOUCH_EVENT, user_data, Node_Event_OnTouch);
    if (result != ARKUI_ERROR_CODE_NO_ERROR) {
        SDL_LogError(SDL_LOG_CATEGORY_VIDEO, "OHOS_Node_RegisterEvents: NODE_TOUCH_EVENT failed (%d)", (int)result);
    }

    result = OH_ArkUI_NativeModule_RegisterCommonEvent(node, NODE_ON_MOUSE, user_data, Node_Event_OnMouse);
    if (result != ARKUI_ERROR_CODE_NO_ERROR) {
        SDL_LogError(SDL_LOG_CATEGORY_VIDEO, "OHOS_Node_RegisterEvents: NODE_ON_MOUSE failed (%d)", (int)result);
    }

    result = OH_ArkUI_NativeModule_RegisterCommonEvent(node, NODE_ON_KEY_EVENT, user_data, Node_Event_OnKey);
    if (result != ARKUI_ERROR_CODE_NO_ERROR) {
        SDL_LogError(SDL_LOG_CATEGORY_VIDEO, "OHOS_Node_RegisterEvents: NODE_ON_KEY_EVENT failed (%d)", (int)result);
    }

    result = OH_ArkUI_NativeModule_RegisterCommonEvent(node, NODE_ON_FOCUS, user_data, Node_Event_OnFocus);
    if (result != ARKUI_ERROR_CODE_NO_ERROR) {
        SDL_LogError(SDL_LOG_CATEGORY_VIDEO, "OHOS_Node_RegisterEvents: NODE_ON_FOCUS failed (%d)", (int)result);
    }

    result = OH_ArkUI_NativeModule_RegisterCommonEvent(node, NODE_ON_BLUR, user_data, Node_Event_OnBlur);
    if (result != ARKUI_ERROR_CODE_NO_ERROR) {
        SDL_LogError(SDL_LOG_CATEGORY_VIDEO, "OHOS_Node_RegisterEvents: NODE_ON_BLUR failed (%d)", (int)result);
    }

    // Currently, this set of interfaces does not support the NODE_ON_AXIS event, and callback registration needs to be completed using the old ArkUI_NativeNodeAPI_1
    // result = OH_ArkUI_NativeModule_RegisterCommonEvent(node, NODE_ON_AXIS, user_data, Node_Event_OnAxis);
    // if (result != ARKUI_ERROR_CODE_NO_ERROR) {
    //     SDL_LogError(SDL_LOG_CATEGORY_VIDEO, "OHOS_Node_RegisterEvents: Node_Event_OnAxis failed (%d)", (int)result);
    // }

    /* After the subsequent SDK update, the interface channel for registering general node events will be restored. */
    OHOS_Tool_EnsureNodeApi();
    result = node_api->registerNodeEvent(node, NODE_ON_AXIS, 0, user_data);
    if (result != ARKUI_ERROR_CODE_NO_ERROR) {
        SDL_LogError(SDL_LOG_CATEGORY_VIDEO, "OHOS_Node_RegisterEvents: NODE_ON_AXIS failed (%d)", (int)result);
    } else {
        node_api->addNodeEventReceiver(node, Node_Event_OnEvent);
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
    OH_ArkUI_SurfaceCallback_SetSurfaceCreatedEvent(callback, SurfaceHolder_Event_OnCreated);
    OH_ArkUI_SurfaceCallback_SetSurfaceChangedEvent(callback, SurfaceHolder_Event_OnChanged);
    OH_ArkUI_SurfaceCallback_SetSurfaceDestroyedEvent(callback, SurfaceHolder_Event_OnDestroyed);
    SDL_LogInfo(SDL_LOG_CATEGORY_VIDEO, "OHOS xcomponent: node=%p holder=%p callback=%p add=%d",
                (void *)xcomponent, (void *)holder, (void *)callback,
                (int)OH_ArkUI_SurfaceHolder_AddSurfaceCallback(holder, callback));
    return xcomponent;
}

static void OHOS_Node_DestroyXComponent()
{
}

/* ---- 2.3 Module: NodeContent ---------------------------------------------- */

/* .. 2.3.1 Callbacks .................................................. */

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

/* ---- 2.4 Registration ----------------------------------------------------- */

/* ---- 2.5 Invocation ------------------------------------------------------- */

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

static OHOS_FactoryEntry g_ohos_factories[OHOS_FACTORY_MAX];
static size_t g_ohos_factory_count = 0;

/* ---- 3.2 Module tools ----------------------------------------------------- */

static int Factory_Tool_Check(napi_env env, napi_value factories)
{
    napi_valuetype type = napi_undefined;

    if (factories == NULL) {
        SDL_LogError(SDL_LOG_CATEGORY_SYSTEM,
                     "OHOS_JS_Factory_Check: the ArkTS factories are missing");
        return -1;
    }
    type = Tool_Napi_TypeOf(env, factories);
    if (type != napi_object) {
        SDL_LogError(SDL_LOG_CATEGORY_SYSTEM,
                     "OHOS_JS_Factory_Check: the ArkTS factories are not an object (type=%d)",
                     (int)type);
        return -1;
    }
    if (g_ohos_factory_count != 0) {
        SDL_LogWarn(SDL_LOG_CATEGORY_SYSTEM,
                    "OHOS_JS_Factory_Check: the factories were already initialized, cleaning up");
        return -1;
    }

    return 0;
}
/* ---- 3.4 Invocation ------------------------------------------------------- */

static napi_value Factory_CallRecord(napi_env env, const char *name)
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

static napi_value Factory_Call(napi_env env, const char *bucket, const char *name, napi_value *argv, size_t argc)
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
    record = Factory_CallRecord(env, bucket);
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

/* ---- 3.3 Registeration ---------------------------------------------------- */

static int Factory_Init(napi_env env, napi_value factories)
{
    napi_value names = NULL;
    uint32_t count = 0;

    if (Factory_Tool_Check(env, factories)) {
        return -1;
    }
    names = Tool_Napi_GetPropertyNames(env, factories);
    if (names == NULL) {
        SDL_LogError(SDL_LOG_CATEGORY_SYSTEM, "");
        return -1;
    }
    count = Tool_Napi_GetArrayLength(env, names);

    for (uint32_t i = 0; i < count; ++i) {
        napi_value key = NULL, value = NULL;
        napi_valuetype type = napi_undefined;
        OHOS_FactoryEntry *entry = NULL;
        size_t written = 0;

        key = Tool_Napi_GetElement(env, names, i);
        value = Tool_Napi_GetProperty(env, factories, key);
        type = Tool_Napi_TypeOf(env, value);
        if (type != napi_function) {
            continue;
        }
        if (g_ohos_factory_count >= SDL_arraysize(g_ohos_factories)) {
            SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "OHOS_JS_Factory_Init: the factory table is full");
            return -1;
        }
        entry = &g_ohos_factories[g_ohos_factory_count];

        /* Consider encapsulation in the future. */
        napi_get_value_string_utf8(env, key, entry->name, sizeof(entry->name), &written);

        entry->ref = Tool_Napi_CreateRef(env, value);
        ++g_ohos_factory_count;
    }
    return 0;
}

static void Factory_Quit(napi_env env)
{
    for (size_t i = 0; i < g_ohos_factory_count; ++i) {
        if (g_ohos_factories[i].ref != NULL) {
            Tool_Napi_DeleteRef(env, &g_ohos_factories[i].ref);
            g_ohos_factories[i].ref = NULL;
        }
    }
    SDL_zero(g_ohos_factories);
    g_ohos_factory_count = 0;
}


/* ============================================= 3. Factory end ================================================ */

/* ============================================= 4. Application start ========================================== */

/* ---- 3.0 Module macros && structs ----------------------------------------- */

#define OHOS_APP_LIBRARY_DEFAULT "libmain.so"

/* ---- 3.1 Moudle fields ---------------------------------------------------- */

static napi_threadsafe_function g_ohos_app_terminate_tsf = NULL;

static napi_ref g_ohos_ability_ref = NULL;

/* ---- 3.2 Module tools ----------------------------------------------------- */

static void Application_RunTerminate(napi_env env, napi_value js_cb, void *context, void *data)
{
    napi_value ability = NULL;
    napi_value context = NULL;
    napi_value fn = NULL;

    SDL_assert(g_ohos_app_terminate_tsf != NULL);
    SDL_assert(g_ohos_ability_ref != NULL);

    napi_get_reference_value(env, g_ohos_ability_ref, &ability);
    napi_get_named_property(env, ability, "context", &context);
    napi_get_named_property(env, context, "terminateSelf", fn);
    napi_call_function(env, context, fn, 0, NULL, NULL);
}

/* ---- 3.4 Invocation ------------------------------------------------------- */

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

/* ---- 3.3 Registeration ---------------------------------------------------- */

static int Application_Init(napi_env env, napi_value ability)
{
    napi_value resource_name = NULL;

    if (ability == NULL) {
        SDL_LogError(SDL_LOG_CATEGORY_SYSTEM, "Application_Init: invalid params");
        return -1;
    }
    g_ohos_ability_ref = Tool_Napi_CreateRef(env, ability);
    if (g_ohos_ability_ref == NULL) {
        SDL_LogError(SDL_LOG_CATEGORY_SYSTEM, "Application_Init: cannot reference the ability");
        return -1;
    }
    resource_name = Tool_Napi_CreateString(env, "ohosAppTerminateTSF");
    napi_create_threadsafe_function(env, NULL, NULL, resource_name, 0, 1, NULL, NULL, NULL,
                                    Application_RunTerminate, &g_ohos_app_terminate_tsf);
    if (g_ohos_app_terminate_tsf == NULL) {
        SDL_LogError(SDL_LOG_CATEGORY_SYSTEM, "");
        return -1;
    }

    return 0;
}

static void Application_Quit(napi_env env)
{
    if (g_ohos_ability_ref != NULL) {
        Tool_Napi_DeleteRef(env, &g_ohos_ability_ref);
        SDL_LogDebug(SDL_LOG_CATEGORY_SYSTEM, "");
    }
    if (g_ohos_app_terminate_tsf != NULL) {
        Tool_Napi_ReleaseTSFN(&g_ohos_app_terminate_tsf, napi_tsfn_release);
        SDL_LogDebug(SDL_LOG_CATEGORY_SYSTEM, "");
    }
}

/* ============================================= 4. Application end ============================================ */

/* ============================================= 5. Storage start ============================================== */

/* ---- 3.0 Module macros && structs ----------------------------------------- */

#define OHOS_DOWNLOAD_DIR_URI "file://docs/storage/Users/currentUser/Download"

/* ---- 3.1 Moudle fields ---------------------------------------------------- */

static napi_ref g_ohos_resource_manager_ref = NULL;

/* ---- 3.2 Module tools ----------------------------------------------------- */

static int Storage_Tool_CheckPath(const char *path)
{
    struct stat st;
    const char *reason = NULL;

    if (path == NULL) {
        SDL_LogError(SDL_LOG_CATEGORY_APPLICATION,
                     "Storage_Tool_CheckPath: invalid parameter");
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
                "Storage_Tool_CheckPath: %s '%s'",
                reason, (path != NULL) ? path : "(null)");
    return -1;
}

/* ---- 3.4 Invocation ------------------------------------------------------- */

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
    if (size == 0 || maxnum == 0 || (total_bytes / maxnum) != size) {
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

static int Storage_RequestExternalDir(char *path, size_t len)
{
    if (g_ohos_factory_request_tsf == NULL) {
        return -1;
    }
    OHOS_JSTask task;
}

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
        if (Storage_Tool_CheckPath(s_ohos_external_storage_path)) {
            char request[512];
            SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION,
                        "SDL_OHOSGetExternalStoragePath: '%s' is not usable, asking the picker for it",
                        (s_ohos_external_storage_path != NULL) ? s_ohos_external_storage_path : "(NULL)");
            SDL_free(s_ohos_external_storage_path);
            s_ohos_external_storage_path = NULL;
            if (!Storage_RequestExternalDir(request, sizeof(request))) {
                s_ohos_external_storage_path = SDL_strdup(request);
            }
        }
    }

    return s_ohos_external_storage_path;
}

/* ---- 3.3 Registeration ---------------------------------------------------- */

static int Storage_Init(napi_env env, napi_value resourceMG)
{
    int retval = -1;
    
    g_ohos_resource_manager_ref = Tool_Napi_CreateRef(env, resourceMG);
    if (g_ohos_resource_manager_ref == NULL) {
        SDL_LogError(SDL_LOG_CATEGORY_SYSTEM, "Storage_Init: cannot reference the resourceManager");
        goto endfunc;
    }

    retval = 0;
endfunc:
    return retval;
}

static void Storage_Quit(napi_env env)
{
    if (g_ohos_resource_manager_ref != NULL) {
        Tool_Napi_DeleteRef(env, &g_ohos_resource_manager_ref);
    }
}

/* ============================================= 5. Storage end ================================================ */

/* ============================================= 6. Window start =============================================== */

/* ---- 3.0 Module macros && structs ----------------------------------------- */

#define OHOS_WINDOW_CREATE_TIMEOUT   5000
#define OHOS_WINDOW_MAX              8
#define OHOS_WINDOW_MAINWINDOW_TITLE "default_title"
#define OHOS_WINDOW_SUBWINDOW_TITLE  "default_title"
#define OHOS_WINDOW_SUBWINDOW_NAME   "sdl2_default"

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

typedef enum
{
    OHOS_WINDOW_MAXIMIZE_FOLLOW_APP        = 0,
    OHOS_WINDOW_MAXIMIZE_EXIT_IMMERSIVE    = 1,
    OHOS_WINDOW_MAXIMIZE_ENTER_IMMERSIVE   = 2,
    OHOS_WINDOW_MAXIMIZE_ENTER_IMMERSIVE_DISABLE_HOVER = 3
} OHOS_WindowMaximizePresentation;

/* ---- 3.1 Moudle fields ---------------------------------------------------- */

static char g_ohos_main_window_page_path[256] = "pages/MainWindowPage";
static Uint32 g_ohos_window_ids[OHOS_WINDOW_MAX];
static napi_ref g_ohos_window_refs[OHOS_WINDOW_MAX];
static napi_ref g_ohos_window_stage_ref = NULL;

static Uint32 g_ohos_main_window_id = 0;

/* Serialises slot reservation in OHOS_JS_Window_RegisterObject. NAPI calls are made outside of it. */
static SDL_mutex *g_ohos_window_lock = NULL;

/* ---- 3.2 Module tools ----------------------------------------------------- */

static int Window_Tool_Register(napi_env env, Uint32 sdl_window_id, napi_value window)
{
    napi_ref ref = NULL;
    napi_status status;
    int retval = -1;

    if (g_ohos_window_lock == NULL) {
        g_ohos_window_lock = SDL_CreateMutex();
        if (g_ohos_window_lock == NULL) {
            SDL_LogError(SDL_LOG_CATEGORY_SYSTEM,
                         "");
            goto endfunc;
        }
    }

    status = napi_create_reference(env, window, 1, &ref);
    if (status != napi_ok) {
        SDL_LogError(SDL_LOG_CATEGORY_SYSTEM,
                     "");
        goto endfunc;
    }

    SDL_LockMutex(g_ohos_window_lock);
    for (int i = 0; i < OHOS_WINDOW_MAX; ++i) {
        if (g_ohos_window_refs[i] == NULL) {
            g_ohos_window_refs[i] = ref;
            retval = i;
            break;
        }
    }
    SDL_UnlockMutex(g_ohos_window_lock);
    if (retval == -1) {
        SDL_LogError(SDL_LOG_CATEGORY_VIDEO,
                     "");
        napi_delete_reference(env, ref);
    }
endfunc:
    return retval;
}

static int Window_Tool_Slot(Uint32 sdl_window_id)
{
    int retval = -1;

    for (int i = 0; i < OHOS_WINDOW_MAX; ++i) {
        if (g_ohos_window_ids[i] == sdl_window_id) {
            retval = i;
            break;
        }
    }
    return retval;
}

static napi_value Window_Tool_Lookup(napi_env env, Uint32 sdl_window_id)
{
    int index = -1;
    napi_value window = NULL;

    index = Window_Tool_Slot(sdl_window_id);
    if (index == -1) {
        SDL_LogWarn(SDL_LOG_CATEGORY_VIDEO,
                    "");
        goto endfunc;
    }
    napi_get_reference_value(env, g_ohos_window_refs[index], &window);
    if (window == NULL) {
        SDL_LogError(SDL_LOG_CATEGORY_VIDEO,
                     "");
    }
endfunc:
    return window;
}

static napi_value Window_Tool_Unregister(napi_env env, Uint32 sdl_window_id)
{
    napi_value window = NULL;
    
    int index = Window_Tool_Slot(sdl_window_id);
    if (index == -1) {
        SDL_LogWarn(SDL_LOG_CATEGORY_VIDEO,
                    "");
        return NULL;
    }

    g_ohos_window_ids[index] = -1;
    napi_get_reference_value(env, g_ohos_window_refs[index], &window);
    g_ohos_window_refs[index] = NULL;
    return window;
}

static int Window_Tool_EnqueueTask(OHOS_TaskQueue *queue, OHOS_WindowTask *task)
{
    int retval = -1;

    if (queue == NULL || task == NULL) {
        goto endfunc;
    }
    task->key = queue->key;
    task->queue= queue;
    retval = TaskQueue_Enqueue(queue, (const OHOS_Task *)task);

endfunc:
    return retval;
}

static OHOS_WindowTask *Window_Tool_DequeueTask(OHOS_TaskQueue *queue)
{
    OHOS_Task *temp = NULL;
    OHOS_WindowTask *task = NULL;

    temp = TaskQueue_Dequeue(queue);
    task = (OHOS_WindowTask *)temp;

    return task;
}

static bool Window_Tool_DecorVisible(napi_env env, napi_value window)
{
    return Tool_Napi_GetBoolean(env, Tool_Napi_CallMethods(env, window, "getWindowDecorVisible", 0, NULL));
}

static double Window_Tool_DecorOffset(napi_env env, napi_value window)
{
    napi_value decor_height_vp = NULL;
    napi_value uicontext = NULL;
    double retval = 0.0;

    decor_height_vp = Tool_Napi_CallMethods(env, window, "getWindowDecorHeight", 0, NULL);
    uicontext = Tool_Napi_CallMethods(env, window, "getUIContext", 0, NULL);
    retval = Tool_Napi_GetDouble(env, Tool_Napi_CallMethods(env, uicontext, "vp2px", 1, &decor_height_vp));

    return retval;
}

static void OHOS_Window_ReleaseTask(OHOS_WindowTask *task)
{
    if (task == NULL) {
        return;
    }
    switch (task->cmd) {
        case OHOS_WINDOW_SET_TITLE:
            SDL_free(task->data1);
            break;
        default:
            break;
    }
    if (task->sync != NULL) {
        Sync_Release(task->sync);
        task->sync = NULL;
    }
    SDL_free(task);
}

/* ---- 3.3 Registeration ---------------------------------------------------- */

static int OHOS_JS_Window_Init(napi_env env, napi_value window_stage)
{
    napi_create_reference(env, window_stage, 1, &g_ohos_window_stage_ref);
    if (g_ohos_window_stage_ref == NULL) {
        SDL_LogError(SDL_LOG_CATEGORY_SYSTEM, "");
        return -1;
    }
    return 0;
}

static void OHOS_JS_Window_Quit(napi_env env)
{
    if (g_ohos_window_stage_ref != NULL) {
        napi_delete_reference(env, g_ohos_window_stage_ref);
        g_ohos_window_stage_ref = NULL;
    }
}

/* ---- 3.4 Invocation ------------------------------------------------------- */

/* .. 3.4.1 JS-Thread .................................................. */

/* .. 3.4.1.1 Window listeners ........................................ */

static napi_value Window_Event_OnWillClose(napi_env env, napi_callback_info info)
{
    void *data = NULL;
    Uint32 sdl_window_id;
    SDL_Event event;

    napi_get_cb_info(env, info, 0, NULL, NULL, &data);
    sdl_window_id = (Uint32)(intptr_t)data;
    SDL_zero(event);
    event.type = OHOS_EVENT_WINDOW;
    event.user.code = OHOS_WINDOW_EVENT_WILL_CLOSE;
    event.user.windowID = sdl_window_id;
    OHOS_EventQueue_Post(&event);

    return Tool_Napi_PromiseResolve(env, Tool_Napi_CreateBoolean(env, true));
}

static napi_value Window_Event_OnEvent(napi_env env, napi_callback_info info)
{
    size_t argc = 1;
    napi_value argv[1] = { NULL };
    napi_value retval = NULL;
    void *data = NULL;
    SDL_Event event;
    int32_t event_type = 0;
    Uint32 sdl_window_id;

    napi_get_cb_info(env, info, &argc, argv, NULL, &data);
    sdl_window_id = (Uint32)(intptr_t)data;
    event_type = Tool_Napi_GetInt32(env, argv[0]);

    SDL_zero(event);
    event.type = OHOS_EVENT_WINDOW;
    event.user.code = OHOS_WINDOW_EVENT_STATE_CHANGED;
    event.user.windowID = sdl_window_id;
    event.user.data1 = (void *)(uintptr_t)event_type;
    OHOS_EventQueue_Post(&event);

    retval = Tool_Napi_CreateUndefined(env);
    return retval;
}

static napi_value Window_Event_OnRectChange(napi_env env, napi_callback_info info)
{
    napi_value retval = NULL;
    void *data = NULL;
    Uint32 sdl_window_id = 0;
    napi_value window = NULL;
    napi_value properties = NULL;
    napi_value window_rect = NULL;
    napi_value drawable_rect = NULL;
    SDL_Rect *rect = NULL;
    SDL_Event event;
    int32_t display_id = 0;

    napi_get_cb_info(env, info, 0, NULL, NULL, &data);
    sdl_window_id = (Uint32)(intptr_t)data;

    window = Window_Tool_Lookup(env, sdl_window_id);
    if (window == NULL) {
        goto endfunc;
    }
    properties = Tool_Napi_CallMethods(env, window, "getWindowProperties", 0, NULL);
    window_rect = Tool_Napi_Get(env, properties, "windowRect");
    drawable_rect = Tool_Napi_Get(env, properties, "drawableRect");

    rect = (SDL_Rect *)SDL_calloc(1, sizeof(SDL_Rect));
    if (rect == NULL) {
        goto endfunc;
    }

    /* drawableRect is relative to the window origin, windowRect to the screen origin. */
    rect->x = Tool_Napi_GetInt32(env, Tool_Napi_Get(env, window_rect, "left")) +
              Tool_Napi_GetInt32(env, Tool_Napi_Get(env, drawable_rect, "left"));
    rect->y = Tool_Napi_GetInt32(env, Tool_Napi_Get(env, window_rect, "top")) +
              Tool_Napi_GetInt32(env, Tool_Napi_Get(env, drawable_rect, "top"));
    rect->w = Tool_Napi_GetInt32(env, Tool_Napi_Get(env, drawable_rect, "width"));
    rect->h = Tool_Napi_GetInt32(env, Tool_Napi_Get(env, drawable_rect, "height"));
    display_id = Tool_Napi_GetInt32(env, Tool_Napi_Get(env, properties, "displayId"));

    SDL_zero(event);
    event.type = OHOS_EVENT_WINDOW;
    event.user.code = OHOS_WINDOW_EVENT_RECT_CHANGED;
    event.user.windowID = sdl_window_id;
    event.user.data1 = (void *)rect;
    event.user.data2 = (void *)(intptr_t)display_id;
    OHOS_EventQueue_Post(&event);

endfunc:
    retval = Tool_Napi_CreateUndefined(env);
    return retval;
}

static napi_value Window_Event_OnStatusChange(napi_env env, napi_callback_info info)
{
    size_t argc = 1;
    napi_value argv[1] = { NULL };
    napi_value retval = NULL;
    void *data = NULL;
    SDL_Event sdl_event;
    Uint32 sdl_window_id = 0;
    int32_t status = 0;

    napi_get_cb_info(env, info, &argc, argv, NULL, &data);
    sdl_window_id = (Uint32)(intptr_t)data;
    status = Tool_Napi_GetInt32(env, argv[0]);

    SDL_zero(sdl_event);
    sdl_event.type = OHOS_EVENT_WINDOW;
    sdl_event.user.code = OHOS_WINDOW_EVENT_STATUS_CHANGED;
    sdl_event.user.windowID = sdl_window_id;
    sdl_event.user.data1 = (void *)(intptr_t)status;
    OHOS_EventQueue_Post(&sdl_event);

    retval = Tool_Napi_CreateUndefined(env);
    return retval;
}

static napi_value Window_Event_OnDisplayIdChange(napi_env env, napi_callback_info info)
{
    size_t argc = 1;
    napi_value argv[1] = { NULL };
    napi_value retval = NULL;
    void *data = NULL;
    SDL_Event sdl_event;
    Uint32 sdl_window_id = 0;
    int32_t display_id = 0;

    napi_get_cb_info(env, info, &argc, argv, NULL, &data);
    sdl_window_id = (Uint32)(intptr_t)data;
    display_id = Tool_Napi_GetInt32(env, argv[0]);

    SDL_zero(sdl_event);
    sdl_event.type = OHOS_EVENT_WINDOW;
    sdl_event.user.code = OHOS_WINDOW_EVENT_DISPLAY_CHANGED;
    sdl_event.user.windowID = sdl_window_id;
    sdl_event.user.data1 = (void *)(intptr_t)display_id;
    OHOS_EventQueue_Post(&sdl_event);

    retval = Tool_Napi_CreateUndefined(env);
    return retval;
}

static napi_value Window_Event_OnVisibilityChange(napi_env env, napi_callback_info info)
{
    size_t argc = 1;
    napi_value argv[1] = { NULL };
    napi_value retval = NULL;
    void *data = NULL;
    SDL_Event sdl_event;
    Uint32 sdl_window_id = 0;
    bool visible = false;

    napi_get_cb_info(env, info, &argc, argv, NULL, &data);
    sdl_window_id = (Uint32)(intptr_t)data;
    visible = Tool_Napi_GetBoolean(env, argv[0]);

    SDL_zero(sdl_event);
    sdl_event.type = OHOS_EVENT_WINDOW;
    sdl_event.user.code = OHOS_WINDOW_EVENT_VISIBILITY_CHANGED;
    sdl_event.user.windowID = sdl_window_id;
    sdl_event.user.data1 = (void *)(intptr_t)(visible ? SDL_TRUE : SDL_FALSE);
    OHOS_EventQueue_Post(&sdl_event);

    retval = Tool_Napi_CreateUndefined(env);
    return retval;
}

static int Window_RegisterListeners(napi_env env, napi_value window, Uint32 sdl_window_id)
{
    napi_value argv[2] = { NULL };
    void *data = NULL;

    data = (void *)(intptr_t)sdl_window_id;

    argv[0] = Tool_Napi_CreateString(env, "windowEvent");
    argv[1] = Tool_Napi_CreateFN(env, "ohosWindowEvent", Window_Event_OnEvent, data);
    if (argv[0] == NULL || argv[1] == NULL) {
        SDL_LogError(SDL_LOG_CATEGORY_VIDEO,
                     "Window_RegisterListeners: cannot build the windowEvent listener of window %u",
                     (unsigned int)sdl_window_id);
        return -1;
    }
    Tool_Napi_CallMethods(env, window, "on", 2, argv);

    argv[0] = Tool_Napi_CreateString(env, "windowRectChange");
    argv[1] = Tool_Napi_CreateFN(env, "ohosWindowRectChange", Window_Event_OnRectChange, data);
    if (argv[0] == NULL || argv[1] == NULL) {
        SDL_LogError(SDL_LOG_CATEGORY_VIDEO,
                     "Window_RegisterListeners: cannot build the windowRectChange listener of window %u",
                     (unsigned int)sdl_window_id);
        return -1;
    }
    Tool_Napi_CallMethods(env, window, "on", 2, argv);

    argv[0] = Tool_Napi_CreateString(env, "windowStatusChange");
    argv[1] = Tool_Napi_CreateFN(env, "ohosWindowStatusChange", Window_Event_OnStatusChange, data);
    if (argv[0] == NULL || argv[1] == NULL) {
        SDL_LogError(SDL_LOG_CATEGORY_VIDEO,
                     "Window_RegisterListeners: cannot build the windowStatusChange listener of window %u",
                     (unsigned int)sdl_window_id);
        return -1;
    }
    Tool_Napi_CallMethods(env, window, "on", 2, argv);

    argv[0] = Tool_Napi_CreateString(env, "displayIdChange");
    argv[1] = Tool_Napi_CreateFN(env, "ohosDisplayIdChange", Window_Event_OnDisplayIdChange, data);
    if (argv[0] == NULL || argv[1] == NULL) {
        SDL_LogError(SDL_LOG_CATEGORY_VIDEO,
                     "Window_RegisterListeners: cannot build the displayIdChange listener of window %u",
                     (unsigned int)sdl_window_id);
        return -1;
    }
    Tool_Napi_CallMethods(env, window, "on", 2, argv);

    argv[0] = Tool_Napi_CreateString(env, "windowVisibilityChange");
    argv[1] = Tool_Napi_CreateFN(env, "ohosWindowVisibilityChange", Window_Event_OnVisibilityChange, data);
    if (argv[0] == NULL || argv[1] == NULL) {
        SDL_LogError(SDL_LOG_CATEGORY_VIDEO,
                     "Window_RegisterListeners: cannot build the windowVisibilityChange listener of window %u",
                     (unsigned int)sdl_window_id);
        return -1;
    }
    Tool_Napi_CallMethods(env, window, "on", 2, argv);

    argv[0] = Tool_Napi_CreateString(env, "windowWillClose");
    argv[1] = Tool_Napi_CreateFN(env, "ohosWindowWillClose", Window_Event_OnWillClose, data);
    if (argv[0] == NULL || argv[1] == NULL) {
        SDL_LogError(SDL_LOG_CATEGORY_VIDEO,
                     "Window_RegisterListeners: cannot build the windowWillClose listener of window %u",
                     (unsigned int)sdl_window_id);
        return -1;
    }
    Tool_Napi_CallMethods(env, window, "on", 2, argv);

    return 0;
}

static void Window_UnregisterListeners(napi_env env, napi_value window)
{
    napi_value argv[1] = { NULL };

    argv[0] = Tool_Napi_CreateString(env, "windowEvent");
    Tool_Napi_CallMethods(env, window, "off", 1, argv);

    argv[0] = Tool_Napi_CreateString(env, "windowRectChange");
    Tool_Napi_CallMethods(env, window, "off", 1, argv);

    argv[0] = Tool_Napi_CreateString(env, "windowStatusChange");
    Tool_Napi_CallMethods(env, window, "off", 1, argv);

    argv[0] = Tool_Napi_CreateString(env, "displayIdChange");
    Tool_Napi_CallMethods(env, window, "off", 1, argv);

    argv[0] = Tool_Napi_CreateString(env, "windowVisibilityChange");
    Tool_Napi_CallMethods(env, window, "off", 1, argv);

    argv[0] = Tool_Napi_CreateString(env, "windowWillClose");
    Tool_Napi_CallMethods(env, window, "off", 1, argv);
}

static napi_value OHOS_JS_Window_OnTaskDone(napi_env env, napi_callback_info info)
{
    OHOS_WindowTask *task = NULL;
    OHOS_TaskQueue *queue = NULL;
    napi_value retval = NULL;

    napi_get_cb_info(env, info, NULL, NULL, NULL, (void **)&task);
    queue = task->queue;
    OHOS_Window_ReleaseTask(task);

    Window_ActivateTask(env, queue);
    retval = Tool_Napi_CreateUndefined(env);

    return retval;
}

static napi_value Window_OnTaskSignal(napi_env env, napi_callback_info info)
{

}

static napi_value Window_OnWindowObtained(napi_env env, napi_callback_info info)
{
    size_t argc = 1;
    napi_value argv[1] = { NULL };
    void *data = NULL;
    OHOS_WindowTask *task = NULL;

    napi_value window = NULL;

    napi_value retval = NULL;

    napi_get_cb_info(env, info, &argc, argv, NULL, &data);
    window = argv[0];
    task = (OHOS_WindowTask *)data;

    if (Window_Tool_Register(env, task->key.id, argv[0]) < 0) {
        SDL_LogError(SDL_LOG_CATEGORY_SYSTEM,
                     "OHOS_JS_Window_OnWindowObtained: cannot register window %u",
                     (unsigned int)task->key.id);
        if (task->key.id != g_ohos_main_window_id) {
            napi_value destroy_fn = NULL;

            napi_get_named_property(env, window, "destroyWindow", &destroy_fn);
            napi_call_function(env, window, destroy_fn, 0, NULL, NULL);
        }
        napi_throw_error(env, NULL, "cannot register the window object");
        goto endfunc;
    }
    {
        napi_value get_properties_fn = NULL;
        napi_value properties = NULL;
        napi_value id_value = NULL;
        int32_t ohos_window_id;
        SDL_Event event;

        napi_get_named_property(env, window, "getWindowProperties", &get_properties_fn);
        napi_call_function(env, window, get_properties_fn, 0, NULL, &properties);
        napi_get_named_property(env, properties, "id", &id_value);
        napi_get_value_int32(env, id_value, &ohos_window_id);
        SDL_zero(event);
        event.type = OHOS_EVENT_WINDOW;
        event.user.code = OHOS_WINDOW_EVENT_ID_ASSIGNED;
        event.user.windowID = task->key.id;
        event.user.data1 = (void *)(intptr_t)ohos_window_id;
        OHOS_EventQueue_Post(&event);
        Window_RegisterListeners(env, window, task->key.id);
    }
    {
        size_t load_argc = 2;
        napi_value load_argv[2] = { NULL };
        napi_value storage = NULL;
        napi_value storage_argv[1] = { NULL };
        napi_value obj = NULL;
        napi_value load_fn = NULL;

        if (task->id == g_ohos_main_window_id) {
            napi_create_string_utf8(env, g_ohos_main_window_page_path, NAPI_AUTO_LENGTH, &load_argv[0]);
        } else {
            napi_create_string_utf8(env, g_ohos_main_window_page_path, NAPI_AUTO_LENGTH, &load_argv[0]);
        }

        obj = Tool_Napi_CreateObj(env);
        Tool_Napi_SetUint32(env, obj, "sdlWindowId", task->key.id);
        storage_argv[0] = obj;
        storage = Factory_Call(env, "LocalStorage", "makeNewLocalStorage", storage_argv, 1);
        load_argv[1] = storage;
        napi_get_named_property(env, window, "loadContent", &load_fn);
        napi_call_function(env, window, load_fn, load_argc, load_argv, &retval);
    }

endfunc:
    retval = (retval == NULL) ? Tool_Napi_PromiseResolved(env) : retval;
    return retval;
}

static napi_value Window_RunCreateWindow(napi_env env, OHOS_WindowTask *task)
{
    napi_value retval = NULL;
    napi_value window_stage = NULL;

    SDL_assert(g_ohos_window_stage_ref != NULL);

    napi_get_reference_value(env, g_ohos_window_stage_ref, &window_stage);

    if (window_stage == NULL) {
        SDL_LogError(SDL_LOG_CATEGORY_SYSTEM, "");
        return NULL;
    }

    if (g_ohos_main_window_id == 0) {
        napi_value get_main_window_fn = NULL;
        g_ohos_main_window_id = task->key.id;
        napi_get_named_property(env, window_stage, "getMainWindow", &get_main_window_fn);
        napi_call_function(env, window_stage, get_main_window_fn, 0, NULL, &retval);
    } else {
        napi_value create_sub_window_fn = NULL;
        char name_buf[64] = "";
        napi_value options = NULL;
        napi_value name = NULL;
        napi_value title = NULL;
        napi_value decor_enable = NULL;
        size_t argc = 2;
        napi_value argv[2] = { NULL };

        napi_create_object(env, &options);
        SDL_snprintf(name_buf, sizeof(name_buf), "%s_%u", OHOS_WINDOW_SUBWINDOW_NAME, (unsigned int)task->key.id);
        napi_create_string_utf8(env, name_buf, NAPI_AUTO_LENGTH, &name);
        napi_create_string_utf8(env, OHOS_WINDOW_SUBWINDOW_TITLE, NAPI_AUTO_LENGTH, &title);
        napi_get_boolean(env, SDL_TRUE, &decor_enable);
        napi_set_named_property(env, options, "enableDecor", decor_enable);
        napi_set_named_property(env, options, "title", title);
        napi_get_named_property(env, window_stage, "createSubWindowWithOptions", &create_sub_window_fn);
        argv[0] = name;
        argv[1] = options;
        napi_call_function(env, window_stage, create_sub_window_fn, argc, argv, &retval);
    }
    retval = Tool_Napi_PromiseThen(env, retval, Window_OnWindowObtained, task, "onWindowObtained");

    return retval;
}

static napi_value Window_RunDestroyWindow(napi_env env, OHOS_WindowTask *task)
{
    napi_value window = NULL;
    napi_value destroy_fn = NULL;
    napi_value retval = NULL;

    SDL_assert(g_ohos_window_stage_ref != NULL);

    window = Window_Tool_Unregister(env, task->key.id);
    if (window == NULL) {
        SDL_LogWarn(SDL_LOG_CATEGORY_SYSTEM, "Window_RunDestroyWindow: window %u is not registered", (unsigned int)task->key.id);
        goto endfunc;
    }
    if (task->key.id == g_ohos_main_window_id) {
        napi_value window_stage = NULL;

        napi_get_reference_value(env, g_ohos_window_stage_ref, &window_stage);
        napi_get_named_property(env, window_stage, "releaseUIContent", &destroy_fn);
        napi_call_function(env, window_stage, destroy_fn, 0, NULL, &retval);
        g_ohos_main_window_id = 0;
    } else {
        napi_get_named_property(env, window, "destroyWindow", &destroy_fn);
        napi_call_function(env, window, destroy_fn, 0, NULL, &retval);
    }

endfunc:
    TaskQueue_Release(task->queue);
    retval = (retval == NULL) ? Tool_Napi_PromiseResolved(env) : retval;
    return retval;
}

static napi_value Window_RunSetSize(napi_env env, OHOS_WindowTask *task)
{
    napi_value retval = NULL;
    napi_value window = NULL;
    double decor_offset = 0.0;
    int32_t height = 0;
    int32_t width = 0;

    napi_value resize_fn = NULL;
    napi_value argv[2] = { NULL };

    SDL_assert(env != NULL);
    SDL_assert(task != NULL);
    
    window = Window_Tool_Lookup(env, task->key.id);
    if (window == NULL) {
        SDL_LogError(SDL_LOG_CATEGORY_VIDEO, "Window_RunSetSize: window %u is not registered",
                     (unsigned int)task->key.id);
        goto endfunc;
    }
    decor_offset = Window_Tool_DecorOffset(env, window);
    width = (int32_t)(intptr_t)task->data1;
    height = (int32_t)(intptr_t)task->data2 + (int32_t)SDL_lround(decor_offset);
    napi_create_int32(env, width, &argv[0]);
    napi_create_int32(env, height, &argv[1]);
    napi_get_named_property(env, window, "resize", &resize_fn);
    napi_call_function(env, window, resize_fn, 2, argv, &retval);

endfunc:
    retval = (retval == NULL) ? Tool_Napi_PromiseResolved(env) : retval;
    return retval;
}

static napi_value Window_RunSetPos(napi_env env, OHOS_WindowTask *task)
{
    napi_value retval = NULL;
    napi_value window = NULL;
    napi_value move_fn = NULL;
    napi_value argv[2] = { NULL };
    double decor_offset = 0.0;
    int32_t pos_x = 0;
    int32_t pos_y = 0;

    SDL_assert(env != NULL);
    SDL_assert(task != NULL);

    window = Window_Tool_Lookup(env, task->key.id);
    if (window == NULL) {
        SDL_LogError(SDL_LOG_CATEGORY_VIDEO, "Window_RunSetPos: window %u is not registered",
                     (unsigned int)task->key.id);
        goto endfunc;
    }
    decor_offset = Window_Tool_DecorOffset(env, window);
    pos_x = (int32_t)(intptr_t)task->data1;
    pos_y = (int32_t)(intptr_t)task->data2 - (int32_t)SDL_lround(decor_offset);
    napi_create_int32(env, pos_x, &argv[0]);
    napi_create_int32(env, pos_y, &argv[1]);
    napi_get_named_property(env, window, "moveTo", &move_fn);
    napi_call_function(env, window, move_fn, 2, argv, &retval);

endfunc:
    retval = (retval == NULL) ? Tool_Napi_PromiseResolved(env) : retval;
    return retval;
}

static napi_value Window_RunSetTitle(napi_env env, OHOS_WindowTask *task)
{
    napi_value retval = NULL;
    napi_value window = NULL;
    napi_value title = NULL;

    SDL_assert(env != NULL);
    SDL_assert(task != NULL);

    window = Window_Tool_Lookup(env, task->key.id);
    if (window == NULL) {
        SDL_LogError(SDL_LOG_CATEGORY_VIDEO, "");
        goto endfunc;
    }
    title = Tool_Napi_CreateString(env, (task->data1 != NULL) ? (const char *)task->data1 : "");
    retval = Tool_Napi_CallMethods(env, window, "setWindowTitle", 1, &title);

endfunc:
    retval = (retval == NULL) ? Tool_Napi_PromiseResolved(env) : retval;
    return retval;
}

static napi_value Window_RunSetFullscreenBorderless(napi_env env, OHOS_WindowTask *task)
{
    napi_value retval = NULL;
    napi_value window = NULL;
    bool fullscreen_borderless = (bool)(intptr_t)task->data1;
    
    SDL_assert(env != NULL);
    SDL_assert(task != NULL);

    window = Window_Tool_Lookup(env, task->key.id);
    if (window == NULL) {
        SDL_LogError(SDL_LOG_CATEGORY_VIDEO, "");
        goto endfunc;
    }
    if (fullscreen_borderless) {
        napi_value presentation = NULL;

        presentation = Tool_Napi_CreateInt32(env, OHOS_WINDOW_MAXIMIZE_ENTER_IMMERSIVE_DISABLE_HOVER);
        retval = Tool_Napi_CallMethods(env, window, "maximize", 1, &presentation);
    } else {
        retval = Tool_Napi_CallMethods(env, window, "recover", 0, NULL);
    }

endfunc:
    retval = (retval == NULL) ? Tool_Napi_PromiseResolved(env) : retval;
    return retval;
}

static napi_value Window_RunShow(napi_env env, OHOS_WindowTask *task)
{
    /* The support for this interface varies significantly across
       the main window, sub-windows, and different devices,
       requiring subsequent adjustments. */
    napi_value retval = NULL;
    napi_value window = NULL;
    bool shown = (bool)(intptr_t)(task->data1);

    SDL_assert(env != NULL);
    SDL_assert(task != NULL);

    window = Window_Tool_Lookup(env, task->key.id);
    if (window == NULL) {
        SDL_LogError(SDL_LOG_CATEGORY_VIDEO, "");
        goto endfunc;
    }
    if (shown) {
        if (task->key.id == g_ohos_main_window_id) {
            retval = Tool_Napi_CallMethods(env, window, "restore", 0, NULL);
        } else {
            retval = Tool_Napi_CallMethods(env, window, "showWindow", 0, NULL);
        }
    } else {
        retval = Tool_Napi_CallMethods(env, window, "minimize", 0, NULL);
    }

endfunc:
    retval = (retval == NULL) ? Tool_Napi_PromiseResolved(env) : retval;
    return retval;
}

static napi_value Window_RunSetBordered(napi_env env, OHOS_WindowTask *task)
{
    napi_value retval = NULL;
    napi_value window = NULL;
    napi_value properties = NULL;
    napi_value drawable_rect = NULL;
    int32_t orin_width = 0.0;
    int32_t orin_height = 0.0;
    double decor_offset = 0.0;
    bool orin_decor_visible;
    napi_value bordered_value = NULL;
    napi_value argv[2] = { NULL };

    SDL_assert(env != NULL);
    window = Window_Tool_Lookup(env, task->key.id);
    if (window == NULL) {
        goto endfunc;
    }
    orin_decor_visible = Tool_Napi_GetBoolean(env, Tool_Napi_CallMethods(env, window, "getWindowDecorVisible", 0, NULL));
    if (orin_decor_visible == (bool)(intptr_t)task->data1) {
        SDL_LogDebug(SDL_LOG_CATEGORY_VIDEO, "Window_RunSetBordered: window %u already has decor visible=%s",
                      (unsigned int)task->key.id, orin_decor_visible ? "true" : "false");
        goto endfunc;
    }
    properties = Tool_Napi_CallMethods(env, window, "getWindowProperties", 0, NULL);
    drawable_rect = Tool_Napi_Get(env, properties, "drawableRect");
    orin_width = (int32_t)Tool_Napi_GetDouble(env, Tool_Napi_Get(env, drawable_rect, "width"));
    orin_height = (int32_t)Tool_Napi_GetDouble(env, Tool_Napi_Get(env, drawable_rect, "height"));
    bordered_value = Tool_Napi_CreateBoolean(env, (bool)(intptr_t)task->data1);
    Tool_Napi_CallMethods(env, window, "setWindowDecorVisible", 1, &bordered_value);

    if (!orin_decor_visible) {
        decor_offset = Window_Tool_DecorOffset(env, window);
    }
    orin_height += (int32_t)SDL_lround(decor_offset);
    argv[0] = Tool_Napi_CreateInt32(env, orin_width);
    argv[1] = Tool_Napi_CreateInt32(env, orin_height);
    retval = Tool_Napi_CallMethods(env, window, "resize", 2, argv);
endfunc:
    retval = (retval == NULL) ? Tool_Napi_PromiseResolved(env) : retval;
    return retval;
}

static napi_value Window_RunMaximize(napi_env env, OHOS_WindowTask *task)
{
    napi_value retval = NULL;
    napi_value window = NULL;
    napi_value presentation = NULL;

    SDL_assert(env != NULL);
    SDL_assert(task != NULL);

    window = Window_Tool_Lookup(env, task->key.id);
    if (window == NULL) {
        SDL_LogError(SDL_LOG_CATEGORY_VIDEO,
                     "Window_RunMaximize: window %u is not registered",
                     (unsigned int)task->key.id);
        goto endfunc;
    }
    if (task->key.id != g_ohos_main_window_id) {
        SDL_LogDebug(SDL_LOG_CATEGORY_VIDEO,
                     "Window_RunMaximize: window %u is not the main window",
                     (unsigned int)task->key.id);
        goto endfunc;
    }
    presentation = Tool_Napi_CreateInt32(env, OHOS_WINDOW_MAXIMIZE_EXIT_IMMERSIVE);
    retval = Tool_Napi_CallMethods(env, window, "maximize", 1, &presentation);

endfunc:
    retval = (retval == NULL) ? Tool_Napi_PromiseResolved(env) : retval;
    return retval;
}

static napi_value Window_RunMinimize(napi_env env, OHOS_WindowTask *task)
{
    napi_value retval = NULL;
    napi_value window = NULL;

    SDL_assert(env != NULL);
    SDL_assert(task != NULL);

    window = Window_Tool_Lookup(env, task->key.id);
    if (window == NULL) {
        SDL_LogError(SDL_LOG_CATEGORY_VIDEO,
                     "Window_RunMinimize: window %u is not registered",
                     (unsigned int)task->key.id);
        goto endfunc;
    }
    retval = Tool_Napi_CallMethods(env, window, "minimize", 0, NULL);

endfunc:
    retval = (retval == NULL) ? Tool_Napi_PromiseResolved(env) : retval;
    return retval;
}

static napi_value Window_RunRestore(napi_env env, OHOS_WindowTask *task)
{
    napi_value retval = NULL;
    napi_value window = NULL;

    SDL_assert(env != NULL);
    SDL_assert(task != NULL);

    window = Window_Tool_Lookup(env, task->key.id);
    if (window == NULL) {
        SDL_LogError(SDL_LOG_CATEGORY_VIDEO,
                     "Window_RunRestore: window %u is not registered",
                     (unsigned int)task->key.id);
        goto endfunc;
    }
    if (task->key.id == g_ohos_main_window_id) {
        /* restore() only supports the main window */
        retval = Tool_Napi_CallMethods(env, window, "restore", 0, NULL);
    } else {
        /* For a subwindow minimize() hides it; showWindow() brings it back. */
        retval = Tool_Napi_CallMethods(env, window, "showWindow", 0, NULL);
    }

endfunc:
    retval = (retval == NULL) ? Tool_Napi_PromiseResolved(env) : retval;
    return retval;
}

static napi_value Window_RunRaise(napi_env env, OHOS_WindowTask *task)
{
    napi_value retval = NULL;
    napi_value window = NULL;

    SDL_assert(env != NULL);
    SDL_assert(task != NULL);

    window = Window_Tool_Lookup(env, task->key.id);
    if (window == NULL) {
        SDL_LogError(SDL_LOG_CATEGORY_VIDEO,
                     "Window_RunRaise: window %u is not registered",
                     (unsigned int)task->key.id);
        goto endfunc;
    }
    if (task->key.id == g_ohos_main_window_id) {
        /* The main window has no raise API; show it instead. */
        retval = Tool_Napi_CallMethods(env, window, "showWindow", 0, NULL);
    } else {
        /* raiseToAppTop() only applies to subwindows. */
        retval = Tool_Napi_CallMethods(env, window, "raiseToAppTop", 0, NULL);
    }

endfunc:
    retval = (retval == NULL) ? Tool_Napi_PromiseResolved(env) : retval;
    return retval;
}

/* Not implemented: the ArkTS window API has no way to request the input focus. */
static napi_value Window_RunSetInputFocus(napi_env env, OHOS_WindowTask *task)
{
    (void)task;

    return Tool_Napi_PromiseResolved(env);
}

static napi_value Window_RunSetMinimumSize(napi_env env, OHOS_WindowTask *task)
{
    napi_value retval = NULL;
    napi_value window = NULL;
    napi_value limits = NULL;

    SDL_assert(env != NULL);
    SDL_assert(task != NULL);

    window = Window_Tool_Lookup(env, task->key.id);
    if (window == NULL) {
        SDL_LogError(SDL_LOG_CATEGORY_VIDEO,
                     "Window_RunSetMinimumSize: window %u is not registered",
                     (unsigned int)task->key.id);
        goto endfunc;
    }

    /* Unset members stay at 0, which keeps the current limit untouched. */
    limits = Tool_Napi_CreateObj(env);
    if (limits == NULL ||
        Tool_Napi_SetUint32(env, limits, "minWidth", (uint32_t)(intptr_t)task->data1) != 0 ||
        Tool_Napi_SetUint32(env, limits, "minHeight", (uint32_t)(intptr_t)task->data2) != 0) {
        SDL_LogError(SDL_LOG_CATEGORY_VIDEO,
                     "Window_RunSetMinimumSize: cannot build the limits of window %u",
                     (unsigned int)task->key.id);
        goto endfunc;
    }
    retval = Tool_Napi_CallMethods(env, window, "setWindowLimits", 1, &limits);

endfunc:
    retval = (retval == NULL) ? Tool_Napi_PromiseResolved(env) : retval;
    return retval;
}

static napi_value Window_RunSetMaximumSize(napi_env env, OHOS_WindowTask *task)
{
    napi_value retval = NULL;
    napi_value window = NULL;
    napi_value limits = NULL;

    SDL_assert(env != NULL);
    SDL_assert(task != NULL);

    window = Window_Tool_Lookup(env, task->key.id);
    if (window == NULL) {
        SDL_LogError(SDL_LOG_CATEGORY_VIDEO,
                     "Window_RunSetMaximumSize: window %u is not registered",
                     (unsigned int)task->key.id);
        goto endfunc;
    }

    /* Unset members stay at 0, which keeps the current limit untouched. */
    limits = Tool_Napi_CreateObj(env);
    if (limits == NULL ||
        Tool_Napi_SetUint32(env, limits, "maxWidth", (uint32_t)(intptr_t)task->data1) != 0 ||
        Tool_Napi_SetUint32(env, limits, "maxHeight", (uint32_t)(intptr_t)task->data2) != 0) {
        SDL_LogError(SDL_LOG_CATEGORY_VIDEO,
                     "Window_RunSetMaximumSize: cannot build the limits of window %u",
                     (unsigned int)task->key.id);
        goto endfunc;
    }
    retval = Tool_Napi_CallMethods(env, window, "setWindowLimits", 1, &limits);

endfunc:
    retval = (retval == NULL) ? Tool_Napi_PromiseResolved(env) : retval;
    return retval;
}

static napi_value Window_RunSetResizable(napi_env env, OHOS_WindowTask *task)
{
    napi_value retval = NULL;
    napi_value window = NULL;
    napi_value resizable = NULL;

    SDL_assert(env != NULL);
    SDL_assert(task != NULL);

    window = Window_Tool_Lookup(env, task->key.id);
    if (window == NULL) {
        SDL_LogError(SDL_LOG_CATEGORY_VIDEO,
                     "Window_RunSetResizable: window %u is not registered",
                     (unsigned int)task->key.id);
        goto endfunc;
    }
    resizable = Tool_Napi_CreateBoolean(env, (task->data1 != NULL));
    retval = Tool_Napi_CallMethods(env, window, "setResizeByDragEnabled", 1, &resizable);

endfunc:
    retval = (retval == NULL) ? Tool_Napi_PromiseResolved(env) : retval;
    return retval;
}

static void Window_ActivateTask(napi_env env, OHOS_TaskQueue *queue)
{
    OHOS_WindowTask *task = NULL;
    napi_value promise = NULL;

    SDL_assert(queue != NULL);

    task = Window_Tool_DequeueTask(queue);
    if (task == NULL) {
        SDL_LogDebug(SDL_LOG_CATEGORY_SYSTEM, "Window_ActivateTask: the queue of window %u is empty (type %u)",
                     (unsigned int)queue->key.id, (unsigned int)queue->key.type);
        return;
    }

    switch (task->cmd) {
    case OHOS_WINDOW_CREATE:
        promise = Window_RunCreateWindow(env, task);
        break;
    case OHOS_WINDOW_DESTROY:
        promise = Window_RunDestroyWindow(env, task);
        break;
    case OHOS_WINDOW_SET_SIZE:
        promise = Window_RunSetSize(env, task);
        break;
    case OHOS_WINDOW_SET_POS:
        promise = Window_RunSetPos(env, task);
        break;
    case OHOS_WINDOW_SET_TITLE:
        promise = Window_RunSetTitle(env, task);
        break;
    case OHOS_WINDOW_SET_FULLSCREEN:
        promise = Window_RunSetFullscreenBorderless(env, task);
        break;
    case OHOS_WINDOW_SHOW:
        promise = Window_RunShow(env, task);
        break;
    case OHOS_WINDOW_SET_BORDERED:
        promise = Window_RunSetBordered(env, task);
        break;
    case OHOS_WINDOW_MAXIMIZE:
        promise = Window_RunMaximize(env, task);
        break;
    case OHOS_WINDOW_MINIMIZE:
        promise = Window_RunMinimize(env, task);
        break;
    case OHOS_WINDOW_RESTORE:
        promise = Window_RunRestore(env, task);
        break;
    case OHOS_WINDOW_RAISE:
        promise = Window_RunRaise(env, task);
        break;
    case OHOS_WINDOW_SET_INPUT_FOCUS:
        promise = Window_RunSetInputFocus(env, task);
        break;
    case OHOS_WINDOW_SET_MINIMUM_SIZE:
        promise = Window_RunSetMinimumSize(env, task);
        break;
    case OHOS_WINDOW_SET_MAXIMUM_SIZE:
        promise = Window_RunSetMaximumSize(env, task);
        break;
    case OHOS_WINDOW_SET_RESIZABLE:
        promise = Window_RunSetResizable(env, task);
        break;

    default:
        SDL_LogWarn(SDL_LOG_CATEGORY_VIDEO,
                    "Window_ActivateTask: unknown command %u of window %u",
                    (unsigned int)task->cmd, (unsigned int)task->key.id);
        break;
    }

    if (promise == NULL) {
        SDL_LogWarn(SDL_LOG_CATEGORY_VIDEO,
                    "");
        OHOS_Window_ReleaseTask(task);
        Window_ActivateTask(env, queue);
        return;
    }

    Tool_Napi_PromiseFinally(env, promise, OHOS_JS_Window_OnTaskDone, task, NULL);
}

/* .. 3.4.2 SDL-Thread ................................................. */

int OHOS_Window_Create(Uint32 sdl_window_id, SDL_bool bordered, int width, int height, int pos_x, int pos_y, SDL_bool resizable)
{
    OHOS_TaskKey key;
    OHOS_Sync *sync = NULL;
    OHOS_TaskQueue *queue = NULL;
    OHOS_WindowTask task;

    key.type = OHOS_Task_Window;
    key.id = sdl_window_id;
    queue = TaskQueue_Request(key);
    if (queue == NULL) {
        SDL_LogError(SDL_LOG_CATEGORY_VIDEO,
                     "OHOS_Window_Create: cannot create the queue of window %u",
                     (unsigned int)sdl_window_id);
        return -1;
    }

    sync = Sync_Create();
    if (sync == NULL) {
        SDL_LogError(SDL_LOG_CATEGORY_VIDEO,
                     "OHOS_Window_Create: cannot create the sync of window %u",
                     (unsigned int)sdl_window_id);
        TaskQueue_Unlink(queue);
        TaskQueue_Release(queue);
        return -1;
    }

    SDL_zero(task);
    task.cmd = OHOS_WINDOW_CREATE;
    Window_Tool_EnqueueTask(queue, &task);
    SDL_LogDebug(SDL_LOG_CATEGORY_VIDEO,
                 "OHOS_Window_Create: queued the create task of window %u",
                 (unsigned int)sdl_window_id);

    SDL_zero(task);
    task.cmd = OHOS_WINDOW_SET_SIZE;
    task.data1 = (void *)(intptr_t)width;
    task.data2 = (void *)(intptr_t)height;
    Window_Tool_EnqueueTask(queue, &task);
    SDL_LogDebug(SDL_LOG_CATEGORY_VIDEO,
                 "OHOS_Window_Create: queued the size task of window %u, %dx%d",
                 (unsigned int)sdl_window_id, width, height);

    SDL_zero(task);
    task.cmd = OHOS_WINDOW_SET_POS;
    task.data1 = (void *)(intptr_t)pos_x;
    task.data2 = (void *)(intptr_t)pos_y;
    Window_Tool_EnqueueTask(queue, &task);
    SDL_LogDebug(SDL_LOG_CATEGORY_VIDEO,
                 "OHOS_Window_Create: queued the position task of window %u, %d,%d",
                 (unsigned int)sdl_window_id, pos_x, pos_y);

    SDL_zero(task);
    task.cmd = OHOS_WINDOW_SET_BORDERED;
    task.data1 = (void *)(intptr_t)bordered;
    task.sync = sync;
    Sync_AddRef(sync);
    Window_Tool_EnqueueTask(queue, &task);
    SDL_LogDebug(SDL_LOG_CATEGORY_VIDEO,
                 "OHOS_Window_Create: queued the bordered task of window %u, bordered=%d",
                 (unsigned int)sdl_window_id, (int)bordered);

    TaskQueue_Wake(queue);

    if (Sync_Wait(sync, OHOS_WINDOW_CREATE_TIMEOUT)) {
        SDL_LogWarn(SDL_LOG_CATEGORY_VIDEO,
                    "OHOS_Window_Create: window %u creation timed out",
                    (unsigned int)sdl_window_id);
        Sync_Release(sync);
        return SDL_SetError("OHOS window creation timed out");
    }
    SDL_LogDebug(SDL_LOG_CATEGORY_VIDEO,
                 "OHOS_Window_Create: window %u created",
                 (unsigned int)sdl_window_id);
    Sync_Release(sync);
    return 0;
}

void OHOS_Window_Destroy(Uint32 sdl_window_id)
{
    OHOS_TaskKey key;
    OHOS_TaskQueue *queue = NULL;
    OHOS_WindowTask task;

    key.id = sdl_window_id;
    key.type = OHOS_Task_Window;

    queue = TaskQueue_Get(key);
    if (queue == NULL) {
        SDL_LogDebug(SDL_LOG_CATEGORY_SYSTEM, "OHOS_Window_Destroy: window%u has no queue",
                     (unsigned int)sdl_window_id);
        return;
    }
    TaskQueue_Unlink(queue);
    TaskQueue_Clear(queue);
    SDL_zero(task);
    task.key = key;
    task.cmd = OHOS_WINDOW_DESTROY;

    Window_Tool_EnqueueTask(queue, &task);

    TaskQueue_Wake(queue);
}

void OHOS_Window_SetPos(Uint32 sdl_window_id, int pos_x, int pos_y)
{
    OHOS_TaskKey key;
    OHOS_TaskQueue *queue = NULL;
    OHOS_WindowTask task;

    key.type = OHOS_Task_Window;
    key.id = sdl_window_id;

    queue = TaskQueue_Get(key);
    if (queue == NULL) {
        SDL_LogWarn(SDL_LOG_CATEGORY_VIDEO,
                    "OHOS_Window_SetPos: window %u has no queue",
                    (unsigned int)sdl_window_id);
        return;
    }
    SDL_zero(task);
    task.cmd = OHOS_WINDOW_SET_POS;
    task.data1 = (void *)(intptr_t)pos_x;
    task.data2 = (void *)(intptr_t)pos_y;
    if (Window_Tool_EnqueueTask(queue, &task) != 0) {
        return;
    }

    TaskQueue_Wake(queue);
}

void OHOS_Window_SetSize(Uint32 sdl_window_id, int width, int height)
{
    OHOS_TaskKey key;
    OHOS_TaskQueue *queue = NULL;
    OHOS_WindowTask task;

    key.type = OHOS_Task_Window;
    key.id = sdl_window_id;

    queue = TaskQueue_Get(key);
    if (queue == NULL) {
        SDL_LogWarn(SDL_LOG_CATEGORY_VIDEO,
                    "OHOS_Window_SetSize: window %u has no queue",
                    (unsigned int)sdl_window_id);
        return;
    }
    SDL_zero(task);
    task.cmd = OHOS_WINDOW_SET_SIZE;
    task.data1 = (void *)(intptr_t)width;
    task.data2 = (void *)(intptr_t)height;
    if (Window_Tool_EnqueueTask(queue, &task) != 0) {
        return;
    }

    TaskQueue_Wake(queue);
}

void OHOS_Window_SetBordered(Uint32 sdl_window_id, SDL_bool bordered)
{
    OHOS_TaskKey key;
    OHOS_TaskQueue *queue = NULL;
    OHOS_WindowTask task;

    key.type = OHOS_Task_Window;
    key.id = sdl_window_id;

    queue = TaskQueue_Get(key);
    if (queue == NULL) {
        SDL_LogError(SDL_LOG_CATEGORY_VIDEO,
                     "OHOS_Window_SetBordered: window %u has no queue",
                     (unsigned int)sdl_window_id);
        return;
    }
    SDL_zero(task);
    task.cmd = OHOS_WINDOW_SET_BORDERED;
    task.data1 = (void *)(intptr_t)bordered;
    if (Window_Tool_EnqueueTask(queue, &task) != 0) {
        SDL_LogWarn(SDL_LOG_CATEGORY_VIDEO,
                    "OHOS_Window_SetBordered: cannot queue the bordered task of window %u",
                    (unsigned int)sdl_window_id);
        return;
    }
    SDL_LogDebug(SDL_LOG_CATEGORY_VIDEO,
                 "OHOS_Window_SetBordered: queued the bordered task of window %u, bordered=%d",
                 (unsigned int)sdl_window_id, (int)bordered);

    TaskQueue_Wake(queue);
}

void OHOS_Window_SetTitle(Uint32 sdl_window_id, const char *title)
{
    OHOS_TaskKey key;
    OHOS_TaskQueue *queue = NULL;
    char *copy = NULL;
    OHOS_WindowTask task;

    key.type = OHOS_Task_Window;
    key.id = sdl_window_id;

    queue = TaskQueue_Get(key);
    if (queue == NULL) {
        SDL_LogError(SDL_LOG_CATEGORY_VIDEO,
                     "OHOS_Window_SetTitle: window %u has no queue",
                     (unsigned int)sdl_window_id);
        return;
    }
    copy = SDL_strdup(title ? title : "");
    if (copy == NULL) {
        SDL_LogWarn(SDL_LOG_CATEGORY_VIDEO,
                    "OHOS_Window_SetTitle: out of memory for the title copy of window %u",
                    (unsigned int)sdl_window_id);
        return;
    }
    SDL_zero(task);
    task.cmd = OHOS_WINDOW_SET_TITLE;
    task.data1 = copy;
    if (Window_Tool_EnqueueTask(queue, &task) != 0) {
        SDL_LogWarn(SDL_LOG_CATEGORY_VIDEO,
                    "OHOS_Window_SetTitle: cannot queue the title task of window %u",
                    (unsigned int)sdl_window_id);
        SDL_free(copy);          /* 未入队，归属仍在 SDL 线程 */
        return;
    }
    SDL_LogDebug(SDL_LOG_CATEGORY_VIDEO,
                 "OHOS_Window_SetTitle: queued the title task of window %u, title='%s'",
                 (unsigned int)sdl_window_id, copy);

    TaskQueue_Wake(queue);
}

void OHOS_Window_Show(Uint32 sdl_window_id)
{
    OHOS_TaskKey key;
    OHOS_TaskQueue *queue = NULL;
    OHOS_WindowTask task;

    key.type = OHOS_Task_Window;
    key.id = sdl_window_id;

    queue = TaskQueue_Get(key);
    if (queue == NULL) {
        SDL_LogError(SDL_LOG_CATEGORY_VIDEO,
                     "OHOS_Window_Show: window %u has no queue",
                     (unsigned int)sdl_window_id);
        return;
    }
    SDL_zero(task);
    task.cmd = OHOS_WINDOW_SHOW;
    task.data1 = (void *)(intptr_t)SDL_TRUE;
    if (Window_Tool_EnqueueTask(queue, &task) != 0) {
        SDL_LogWarn(SDL_LOG_CATEGORY_VIDEO,
                    "OHOS_Window_Show: cannot queue the show task of window %u",
                    (unsigned int)sdl_window_id);
        return;
    }
    SDL_LogDebug(SDL_LOG_CATEGORY_VIDEO,
                 "OHOS_Window_Show: queued the show task of window %u",
                 (unsigned int)sdl_window_id);

    TaskQueue_Wake(queue);
}

void OHOS_Window_Hide(Uint32 sdl_window_id)
{
    OHOS_TaskKey key;
    OHOS_TaskQueue *queue = NULL;
    OHOS_WindowTask task;

    key.type = OHOS_Task_Window;
    key.id = sdl_window_id;

    queue = TaskQueue_Get(key);
    if (queue == NULL) {
        SDL_LogError(SDL_LOG_CATEGORY_VIDEO,
                     "OHOS_Window_Hide: window %u has no queue",
                     (unsigned int)sdl_window_id);
        return;
    }
    SDL_zero(task);
    task.cmd = OHOS_WINDOW_SHOW;
    task.data1 = (void *)(intptr_t)SDL_FALSE;
    if (Window_Tool_EnqueueTask(queue, &task) != 0) {
        SDL_LogWarn(SDL_LOG_CATEGORY_VIDEO,
                    "OHOS_Window_Hide: cannot queue the hide task of window %u",
                    (unsigned int)sdl_window_id);
        return;
    }
    SDL_LogDebug(SDL_LOG_CATEGORY_VIDEO,
                 "OHOS_Window_Hide: queued the hide task of window %u",
                 (unsigned int)sdl_window_id);

    TaskQueue_Wake(queue);
}

void OHOS_Window_SetMinimumSize(Uint32 sdl_window_id, int width, int height)
{
    OHOS_TaskKey key;
    OHOS_TaskQueue *queue = NULL;
    OHOS_WindowTask task;

    key.type = OHOS_Task_Window;
    key.id = sdl_window_id;

    queue = TaskQueue_Get(key);
    if (queue == NULL) {
        SDL_LogError(SDL_LOG_CATEGORY_VIDEO,
                     "OHOS_Window_SetMinimumSize: window %u has no queue",
                     (unsigned int)sdl_window_id);
        return;
    }
    SDL_zero(task);
    task.cmd = OHOS_WINDOW_SET_MINIMUM_SIZE;
    task.data1 = (void *)(intptr_t)width;
    task.data2 = (void *)(intptr_t)height;
    if (Window_Tool_EnqueueTask(queue, &task) != 0) {
        SDL_LogWarn(SDL_LOG_CATEGORY_VIDEO,
                    "OHOS_Window_SetMinimumSize: cannot queue the task of window %u",
                    (unsigned int)sdl_window_id);
        return;
    }
    SDL_LogDebug(SDL_LOG_CATEGORY_VIDEO,
                 "OHOS_Window_SetMinimumSize: queued the task of window %u, %dx%d",
                 (unsigned int)sdl_window_id, width, height);

    TaskQueue_Wake(queue);
}

void OHOS_Window_SetMaximumSize(Uint32 sdl_window_id, int width, int height)
{
    OHOS_TaskKey key;
    OHOS_TaskQueue *queue = NULL;
    OHOS_WindowTask task;

    key.type = OHOS_Task_Window;
    key.id = sdl_window_id;

    queue = TaskQueue_Get(key);
    if (queue == NULL) {
        SDL_LogError(SDL_LOG_CATEGORY_VIDEO,
                     "OHOS_Window_SetMaximumSize: window %u has no queue",
                     (unsigned int)sdl_window_id);
        return;
    }
    SDL_zero(task);
    task.cmd = OHOS_WINDOW_SET_MAXIMUM_SIZE;
    task.data1 = (void *)(intptr_t)width;
    task.data2 = (void *)(intptr_t)height;
    if (Window_Tool_EnqueueTask(queue, &task) != 0) {
        SDL_LogWarn(SDL_LOG_CATEGORY_VIDEO,
                    "OHOS_Window_SetMaximumSize: cannot queue the task of window %u",
                    (unsigned int)sdl_window_id);
        return;
    }
    SDL_LogDebug(SDL_LOG_CATEGORY_VIDEO,
                 "OHOS_Window_SetMaximumSize: queued the task of window %u, %dx%d",
                 (unsigned int)sdl_window_id, width, height);

    TaskQueue_Wake(queue);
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
    OHOS_TaskKey key;
    OHOS_TaskQueue *queue = NULL;
    OHOS_WindowTask task;

    key.type = OHOS_Task_Window;
    key.id = sdl_window_id;

    queue = TaskQueue_Get(key);
    if (queue == NULL) {
        SDL_LogError(SDL_LOG_CATEGORY_VIDEO,
                     "OHOS_Window_Raise: window %u has no queue",
                     (unsigned int)sdl_window_id);
        return;
    }
    SDL_zero(task);
    task.cmd = OHOS_WINDOW_RAISE;
    if (Window_Tool_EnqueueTask(queue, &task) != 0) {
        SDL_LogWarn(SDL_LOG_CATEGORY_VIDEO,
                    "OHOS_Window_Raise: cannot queue the raise task of window %u",
                    (unsigned int)sdl_window_id);
        return;
    }
    SDL_LogDebug(SDL_LOG_CATEGORY_VIDEO,
                 "OHOS_Window_Raise: queued the raise task of window %u",
                 (unsigned int)sdl_window_id);

    TaskQueue_Wake(queue);
}

void OHOS_Window_Maximize(Uint32 sdl_window_id)
{
    OHOS_TaskKey key;
    OHOS_TaskQueue *queue = NULL;
    OHOS_WindowTask task;

    key.type = OHOS_Task_Window;
    key.id = sdl_window_id;

    queue = TaskQueue_Get(key);
    if (queue == NULL) {
        SDL_LogError(SDL_LOG_CATEGORY_VIDEO,
                     "OHOS_Window_Maximize: window %u has no queue",
                     (unsigned int)sdl_window_id);
        return;
    }
    SDL_zero(task);
    task.cmd = OHOS_WINDOW_MAXIMIZE;
    if (Window_Tool_EnqueueTask(queue, &task) != 0) {
        SDL_LogWarn(SDL_LOG_CATEGORY_VIDEO,
                    "OHOS_Window_Maximize: cannot queue the maximize task of window %u",
                    (unsigned int)sdl_window_id);
        return;
    }
    SDL_LogDebug(SDL_LOG_CATEGORY_VIDEO,
                 "OHOS_Window_Maximize: queued the maximize task of window %u",
                 (unsigned int)sdl_window_id);

    TaskQueue_Wake(queue);
}

void OHOS_Window_Minimize(Uint32 sdl_window_id)
{
    OHOS_TaskKey key;
    OHOS_TaskQueue *queue = NULL;
    OHOS_WindowTask task;

    key.type = OHOS_Task_Window;
    key.id = sdl_window_id;

    queue = TaskQueue_Get(key);
    if (queue == NULL) {
        SDL_LogError(SDL_LOG_CATEGORY_VIDEO,
                     "OHOS_Window_Minimize: window %u has no queue",
                     (unsigned int)sdl_window_id);
        return;
    }
    SDL_zero(task);
    task.cmd = OHOS_WINDOW_MINIMIZE;
    if (Window_Tool_EnqueueTask(queue, &task) != 0) {
        SDL_LogWarn(SDL_LOG_CATEGORY_VIDEO,
                    "OHOS_Window_Minimize: cannot queue the minimize task of window %u",
                    (unsigned int)sdl_window_id);
        return;
    }
    SDL_LogDebug(SDL_LOG_CATEGORY_VIDEO,
                 "OHOS_Window_Minimize: queued the minimize task of window %u",
                 (unsigned int)sdl_window_id);

    TaskQueue_Wake(queue);
}

void OHOS_Window_Restore(Uint32 sdl_window_id)
{
    OHOS_TaskKey key;
    OHOS_TaskQueue *queue = NULL;
    OHOS_WindowTask task;

    key.type = OHOS_Task_Window;
    key.id = sdl_window_id;

    queue = TaskQueue_Get(key);
    if (queue == NULL) {
        SDL_LogError(SDL_LOG_CATEGORY_VIDEO,
                     "OHOS_Window_Restore: window %u has no queue",
                     (unsigned int)sdl_window_id);
        return;
    }
    SDL_zero(task);
    task.cmd = OHOS_WINDOW_RESTORE;
    if (Window_Tool_EnqueueTask(queue, &task) != 0) {
        SDL_LogWarn(SDL_LOG_CATEGORY_VIDEO,
                    "OHOS_Window_Restore: cannot queue the restore task of window %u",
                    (unsigned int)sdl_window_id);
        return;
    }
    SDL_LogDebug(SDL_LOG_CATEGORY_VIDEO,
                 "OHOS_Window_Restore: queued the restore task of window %u",
                 (unsigned int)sdl_window_id);

    TaskQueue_Wake(queue);
}

void OHOS_Window_SetResizable(Uint32 sdl_window_id, SDL_bool resizable)
{
    OHOS_TaskKey key;
    OHOS_TaskQueue *queue = NULL;
    OHOS_WindowTask task;

    key.type = OHOS_Task_Window;
    key.id = sdl_window_id;

    queue = TaskQueue_Get(key);
    if (queue == NULL) {
        SDL_LogError(SDL_LOG_CATEGORY_VIDEO,
                     "OHOS_Window_SetResizable: window %u has no queue",
                     (unsigned int)sdl_window_id);
        return;
    }
    SDL_zero(task);
    task.cmd = OHOS_WINDOW_SET_RESIZABLE;
    task.data1 = (void *)(intptr_t)resizable;
    if (Window_Tool_EnqueueTask(queue, &task) != 0) {
        SDL_LogWarn(SDL_LOG_CATEGORY_VIDEO,
                    "OHOS_Window_SetResizable: cannot queue the resizable task of window %u",
                    (unsigned int)sdl_window_id);
        return;
    }
    SDL_LogDebug(SDL_LOG_CATEGORY_VIDEO,
                 "OHOS_Window_SetResizable: queued the resizable task of window %u, resizable=%d",
                 (unsigned int)sdl_window_id, (int)resizable);

    TaskQueue_Wake(queue);
}

void OHOS_Window_SetAlwaysOnTop(Uint32 sdl_window_id, SDL_bool on_top)
{
    (void)sdl_window_id;
    (void)on_top;

    SDL_Unsupported();
}

void OHOS_Window_SetFullscreen(Uint32 sdl_window_id, SDL_bool fullscreen)
{
    OHOS_TaskKey key;
    OHOS_TaskQueue *queue = NULL;
    OHOS_WindowTask task;

    key.type = OHOS_Task_Window;
    key.id = sdl_window_id;

    queue = TaskQueue_Get(key);
    if (queue == NULL) {
        SDL_LogError(SDL_LOG_CATEGORY_VIDEO,
                     "OHOS_Window_SetFullscreen: window %u has no queue",
                     (unsigned int)sdl_window_id);
        return;
    }
    SDL_zero(task);
    task.cmd = OHOS_WINDOW_SET_FULLSCREEN;
    task.data1 = (void *)(intptr_t)fullscreen;
    if (Window_Tool_EnqueueTask(queue, &task) != 0) {
        SDL_LogWarn(SDL_LOG_CATEGORY_VIDEO,
                    "OHOS_Window_SetFullscreen: cannot queue the fullscreen task of window %u",
                    (unsigned int)sdl_window_id);
        return;
    }
    SDL_LogDebug(SDL_LOG_CATEGORY_VIDEO,
                 "OHOS_Window_SetFullscreen: queued the fullscreen task of window %u, fullscreen=%d",
                 (unsigned int)sdl_window_id, (int)fullscreen);

    TaskQueue_Wake(queue);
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

/* ============================================= 6. Window end ================================================= */

/* ============================================= 7. Input start ================================================ */

/* ---- 7.0 Module macros && structs ----------------------------------------- */

#define OHOS_WHEEL_PIXELS_PER_NOTCH 12.0f

/* ---- 7.1 Moudle fields ---------------------------------------------------- */

/* ---- 7.2 Module tools ----------------------------------------------------- */

/* .. 7.2.1 Callbacks ..................................................*/

static void Node_Event_OnAxis(ArkUI_NodeEvent *event)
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

static void Node_Event_OnMouse(ArkUI_NodeEvent *event)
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

static void Node_Event_OnKey(ArkUI_NodeEvent *event)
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

static void Node_Event_OnTouch(ArkUI_NodeEvent *event)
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

static void Node_Event_OnFocus(ArkUI_NodeEvent *event)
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

static void Node_Event_OnBlur(ArkUI_NodeEvent *event)
{
    OHOS_Node_PushFocusEvent(event, SDL_FALSE);
}

static void Node_Event_OnEvent(ArkUI_NodeEvent *event)
{
    if (OH_ArkUI_NodeEvent_GetEventType(event) == NODE_ON_AXIS) {
        Node_Event_OnAxis(event);
    }
}

/* ---- 7.3 Registeration ---------------------------------------------------- */

/* ---- 7.4 Invocation ------------------------------------------------------- */

/* ============================================= 7. Input end ================================================== */

/* ============================================= 8. Locale start ============================================== */

/* ---- 3.0 Module macros && structs ----------------------------------------- */

/* ---- 3.1 Moudle fields ---------------------------------------------------- */

/* ---- 3.2 Module tools ----------------------------------------------------- */

/* ---- 3.3 Registeration ---------------------------------------------------- */

static int OHOS_JS_Locale_Init(napi_env env, napi_value i81n)
{
}

static void OHOS_JS_Locale_Quit(napi_env env)
{
}

/* ---- 3.4 Invocation ------------------------------------------------------- */

/**
 * \brief Fills buf with the preferred locales of the system.
 *
 * \param buf buffer that receives the locale list, or NULL.
 * \param buflen size of buf in bytes.
 */
void OHOS_Locale_GetPreferredLocales(char *buf, size_t buflen)
{
    (void)buf;
    (void)buflen;
}

/* ============================================= 8. Locale end ================================================ */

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

/* ============================================= 9. Handles start ============================================= */

/* ---- 9.0 Module macros && structs ----------------------------------------- */

#define OHOS_ARGS_ONCREATE_REQUIRED 5
#define OHOS_ARGS_ONCREATE_MAX      6
#define OHOS_ARG_ONCREATE_ABILITY   0
#define OHOS_ARG_ONCREATE_WANT      1
#define OHOS_ARG_ONCREATE_LAUNCH    2
#define OHOS_ARG_ONCREATE_RESMGR    3
#define OHOS_ARG_ONCREATE_FACTORIES 4
#define OHOS_ARG_ONCREATE_APP_LIB   5

/* ---- 9.1 Moudle fields ---------------------------------------------------- */

static char g_ohos_app_library[56] = "";

/* ---- 9.2 Module tools ----------------------------------------------------- */

static int OHOS_JS_Library_Init(napi_env env, napi_value app_lib)
{
    if (app_lib != NULL) {
        size_t copied = 0;
        napi_get_value_string_utf8(env, app_lib, g_ohos_app_library, sizeof(g_ohos_app_library), &copied);
        if (copied == 0) {
            SDL_LogError(SDL_LOG_CATEGORY_SYSTEM, "");
            return -1;
        }
    } else {
        SDL_strlcpy(g_ohos_app_library, OHOS_APP_LIBRARY_DEFAULT, sizeof(g_ohos_app_library));
        return 0;
    }
}

static void OHOS_JS_Library_Quit(void)
{
    SDL_zero(g_ohos_app_library);
}

/* ---- 9.3 Registration ---------------------------------------------------- */

/* ---- 9.4 Invocation ------------------------------------------------------ */

static napi_value Handles_Ability_OnCreate(napi_env env, napi_callback_info info)
{
    size_t argc = OHOS_ARGS_ONCREATE_MAX;
    napi_value argv[OHOS_ARGS_ONCREATE_MAX] = { NULL };
    napi_value retval = NULL;
    int result = 1;

    napi_get_cb_info(env, info, &argc, argv, NULL, NULL);
    if (argc < OHOS_ARGS_ONCREATE_REQUIRED || argc > OHOS_ARGS_ONCREATE_MAX) {
        SDL_LogError(SDL_LOG_CATEGORY_APPLICATION,
                     "handleAbilityOnCreate: expected %d to %d arguments, got %zu",
                     OHOS_ARGS_ONCREATE_REQUIRED, OHOS_ARGS_ONCREATE_MAX, argc);
        napi_create_int32(env, result, &retval);
        return retval;
    }

    if (Application_Init(env, argv[OHOS_ARG_ONCREATE_ABILITY]) ||
        Storage_Init(env, argv[OHOS_ARG_ONCREATE_RESMGR]) ||
        Factory_Init(env, argv[OHOS_ARG_ONCREATE_FACTORIES])) {
    }
    OHOS_JS_Library_Init(env, argv[OHOS_ARG_ONCREATE_APP_LIB]);

    retval = Tool_Napi_CreateUndefined(env);
    return retval;
}

static napi_value Handles_Ability_OnWindowStageCreate(napi_env env, napi_callback_info info)
{
    size_t argc = 1;
    napi_value argv[1] = { NULL };
    napi_value retval = NULL;
    int result = 1;

    napi_get_cb_info(env, info, &argc, argv, NULL, NULL);

    if (OHOS_JS_Window_Init(env, argv[0]) ||
        TaskQueue_Init()) {
        SDL_LogError(SDL_LOG_CATEGORY_SYSTEM, "");
        goto endfunc;
    }

    OHOS_Main_StartApp();
    result = 0;
endfunc:
    napi_create_int32(env, result, &retval);
    return retval;
}

static napi_value Handles_Ability_OnWindowStageWillDestroy(napi_env env, napi_callback_info info)
{
    size_t argc = 1;
    napi_value argv[1] = { NULL };
    napi_value retval = NULL;

    napi_get_cb_info(env, info, &argc, argv, NULL, NULL);

    OHOS_JS_Window_Quit(env);
    TaskQueue_Quit();

    retval = Tool_Napi_CreateUndefined(env);
    return retval;
}

static napi_value Handles_Ability_OnWindowStageRestore(napi_env env, napi_callback_info info)
{
    size_t argc = 2;
    napi_value argv[2] = { NULL, NULL };
    napi_value retval = NULL;

    napi_get_cb_info(env, info, &argc, argv, NULL, NULL);

    retval = Tool_Napi_CreateUndefined(env);
    return retval;
}

static napi_value Handles_Ability_OnWindowStageDestroy(napi_env env, napi_callback_info info)
{
    napi_value retval = NULL;
    OHOS_JS_Window_Quit(env);
    retval = Tool_Napi_CreateUndefined(env);
    return retval;
}

static napi_value Handles_Ability_OnWillForeground(napi_env env, napi_callback_info info)
{
    size_t argc = 1;
    napi_value argv[1] = { NULL };
    napi_value retval = NULL;

    napi_get_cb_info(env, info, &argc, argv, NULL, NULL);
    SDL_SendAppEvent(SDL_APP_WILLENTERFOREGROUND);

    retval = Tool_Napi_CreateUndefined(env);
    return retval;
}

static napi_value Handles_Ability_OnForeground(napi_env env, napi_callback_info info)
{
    size_t argc = 1;
    napi_value argv[1] = { NULL };
    napi_value retval = NULL;

    napi_get_cb_info(env, info, &argc, argv, NULL, NULL);

    retval = Tool_Napi_CreateUndefined(env);
    return retval;
}

static napi_value Handles_Ability_OnDidForeground(napi_env env, napi_callback_info info)
{
    size_t argc = 1;
    napi_value argv[1] = { NULL };
    napi_value retval = NULL;

    napi_get_cb_info(env, info, &argc, argv, NULL, NULL);
    SDL_SendAppEvent(SDL_APP_DIDENTERFOREGROUND);

    retval = Tool_Napi_CreateUndefined(env);
    return retval;
}

static napi_value Handles_Ability_OnWillBackground(napi_env env, napi_callback_info info)
{
    size_t argc = 1;
    napi_value argv[1] = { NULL };
    napi_value retval = NULL;

    napi_get_cb_info(env, info, &argc, argv, NULL, NULL);
    SDL_SendAppEvent(SDL_APP_WILLENTERBACKGROUND);

    retval = Tool_Napi_CreateUndefined(env);
    return retval;
}

static napi_value Handles_Ability_OnBackground(napi_env env, napi_callback_info info)
{
    size_t argc = 1;
    napi_value argv[1] = { NULL };
    napi_value retval = NULL;

    napi_get_cb_info(env, info, &argc, argv, NULL, NULL);

    retval = Tool_Napi_CreateUndefined(env);
    return retval;
}

static napi_value Handles_Ability_OnDidBackground(napi_env env, napi_callback_info info)
{
    size_t argc = 1;
    napi_value argv[1] = { NULL };
    napi_value retval = NULL;

    napi_get_cb_info(env, info, &argc, argv, NULL, NULL);
    SDL_SendAppEvent(SDL_APP_DIDENTERBACKGROUND);
    retval = Tool_Napi_CreateUndefined(env);
    return retval;
}

static napi_value Handles_Ability_OnPrepareToTerminate(napi_env env, napi_callback_info info)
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

static napi_value Handles_Ability_OnPrepareToTerminateAsync(napi_env env, napi_callback_info info)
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

static napi_value Handles_Ability_OnConfigurationUpdate(napi_env env, napi_callback_info info)
{
    size_t argc = 2;
    napi_value argv[2] = { NULL, NULL };
    napi_value retval = NULL;

    napi_get_cb_info(env, info, &argc, argv, NULL, NULL);

    retval = Tool_Napi_CreateUndefined(env);
    return retval;
}

static napi_value Handles_Ability_OnMemoryLevel(napi_env env, napi_callback_info info)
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
    retval = Tool_Napi_CreateUndefined(env);
    return retval;
}

static napi_value Handles_Ability_OnDestroy(napi_env env, napi_callback_info info)
{
    size_t argc = 1;
    napi_value argv[1] = { NULL };
    napi_value retval = NULL;

    napi_get_cb_info(env, info, &argc, argv, NULL, NULL);

    Application_Quit(env);
    Storage_Quit(env);
    OHOS_JS_Library_Quit();

    retval = Tool_Napi_CreateUndefined(env);
    return retval;
}

static napi_value Handles_NodeContent_Register(napi_env env, napi_callback_info info)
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

    retval = Tool_Napi_CreateUndefined(env);
    return retval;
}
/* ============================================= 9. Handles end =============================================== */

static napi_value Handles_Init(napi_env env, napi_value exports)
{
    napi_property_descriptor desc[] = {
        { "handleAbilityOnCreate", NULL, Handles_Ability_OnCreate, NULL, NULL, NULL, napi_default, NULL },
        { "handleAbilityOnWindowStageCreate", NULL, Handles_Ability_OnWindowStageCreate, NULL, NULL, NULL, napi_default, NULL },
        { "handleAbilityOnWindowStageWillDestroy", NULL, Handles_Ability_OnWindowStageWillDestroy, NULL, NULL, NULL, napi_default, NULL },
        { "handleAbilityOnWindowStageRestore", NULL, Handles_Ability_OnWindowStageRestore, NULL, NULL, NULL, napi_default, NULL },
        { "handleAbilityOnWindowStageDestroy", NULL, Handles_Ability_OnWindowStageDestroy, NULL, NULL, NULL, napi_default, NULL },
        { "handleAbilityOnWillForeground", NULL, Handles_Ability_OnWillForeground, NULL, NULL, NULL, napi_default, NULL },
        { "handleAbilityOnForeground", NULL, Handles_Ability_OnForeground, NULL, NULL, NULL, napi_default, NULL },
        { "handleAbilityOnDidForeground", NULL, Handles_Ability_OnDidForeground, NULL, NULL, NULL, napi_default, NULL },
        { "handleAbilityOnWillBackground", NULL, Handles_Ability_OnWillBackground, NULL, NULL, NULL, napi_default, NULL },
        { "handleAbilityOnBackground", NULL, Handles_Ability_OnBackground, NULL, NULL, NULL, napi_default, NULL },
        { "handleAbilityOnDidBackground", NULL, Handles_Ability_OnDidBackground, NULL, NULL, NULL, napi_default, NULL },
        { "handleAbilityOnPrepareToTerminate", NULL, Handles_Ability_OnPrepareToTerminate, NULL, NULL, NULL, napi_default, NULL },
        { "handleAbilityOnPrepareToTerminateAsync", NULL, Handles_Ability_OnPrepareToTerminateAsync, NULL, NULL, NULL, napi_default, NULL },
        { "handleAbilityOnConfigurationUpdate", NULL, Handles_Ability_OnConfigurationUpdate, NULL, NULL, NULL, napi_default, NULL },
        { "handleAbilityOnMemoryLevel", NULL, Handles_Ability_OnMemoryLevel, NULL, NULL, NULL, napi_default, NULL },
        { "handleAbilityOnDestroy", NULL, Handles_Ability_OnDestroy, NULL, NULL, NULL, napi_default, NULL },
        { "handleNodeContentRegister", NULL, Handles_NodeContent_Register, NULL, NULL, NULL, napi_default, NULL },
    };
    napi_define_properties(env, exports, sizeof(desc) / sizeof(desc[0]), desc);

    return exports;
}

static napi_module g_ohos_napi_module = {
    .nm_version = 1,
    .nm_flags = 0,
    .nm_filename = NULL,
    .nm_register_func = Handles_Init,
    .nm_modname = "SDL2",
    .nm_priv = NULL,
    .reserved = { 0 }
};

__attribute__((constructor)) void Handles_RegisterModule(void)
{
    napi_module_register(&g_ohos_napi_module);
}

/* vi: set ts=4 sw=4 expandtab: */
