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

#include "SDL_ohos_napi.h"

/**
 * \brief Checks a NAPI call status and logs an error on failure.
 *
 * \param status the NAPI status code to check.
 * \param what name of the failed NAPI operation.
 * \returns 0 on success, -1 on failure.
 */
static int Napi_Tool_Status_Check(napi_status status, const char *what)
{
    /* TODO: check status and log an error on failure. */
    return 0;
}

napi_value OHOS_Napi_Value_CreateString(napi_env env, const char *value)
{
    napi_value retval = NULL;
    napi_status status;

    status = napi_create_string_utf8(env, value, NAPI_AUTO_LENGTH, &retval);
    /* TODO: check status with Napi_Tool_Status_Check */

    return retval;
}

size_t OHOS_Napi_Value_ToString(napi_env env, napi_value value, char *buf, size_t bufsize)
{
    size_t retval = 0;
    napi_status status;

    status = napi_get_value_string_utf8(env, value, buf, bufsize, &retval);
    /* TODO: check status with Napi_Tool_Status_Check */

    return retval;
}

napi_value OHOS_Napi_Value_CreateDouble(napi_env env, double value)
{
    napi_value retval = NULL;
    napi_status status;

    status = napi_create_double(env, value, &retval);
    /* TODO: check status with Napi_Tool_Status_Check */

    return retval;
}

double OHOS_Napi_Value_ToDouble(napi_env env, napi_value value)
{
    double retval = 0.0;
    napi_status status;

    status = napi_get_value_double(env, value, &retval);
    /* TODO: check status with Napi_Tool_Status_Check */

    return retval;
}

napi_value OHOS_Napi_Value_CreateUint32(napi_env env, uint32_t value)
{
    napi_value retval = NULL;
    napi_status status;

    status = napi_create_uint32(env, value, &retval);
    /* TODO: check status with Napi_Tool_Status_Check */

    return retval;
}

uint32_t OHOS_Napi_Value_ToUint32(napi_env env, napi_value value)
{
    uint32_t retval = 0;
    napi_status status;

    status = napi_get_value_uint32(env, value, &retval);
    /* TODO: check status with Napi_Tool_Status_Check */

    return retval;
}

napi_value OHOS_Napi_Value_CreateInt32(napi_env env, int32_t value)
{
    napi_value retval = NULL;
    napi_status status;

    status = napi_create_int32(env, value, &retval);
    /* TODO: check status with Napi_Tool_Status_Check */

    return retval;
}

int32_t OHOS_Napi_Value_ToInt32(napi_env env, napi_value value)
{
    int32_t retval = 0;
    napi_status status;

    status = napi_get_value_int32(env, value, &retval);
    /* TODO: check status with Napi_Tool_Status_Check */

    return retval;
}

napi_value OHOS_Napi_Value_CreateBoolean(napi_env env, bool value)
{
    napi_value retval = NULL;
    napi_status status;

    status = napi_get_boolean(env, value, &retval);
    /* TODO: check status with Napi_Tool_Status_Check */

    return retval;
}

bool OHOS_Napi_Value_ToBoolean(napi_env env, napi_value value)
{
    bool retval = false;
    napi_status status;

    status = napi_get_value_bool(env, value, &retval);
    /* TODO: check status with Napi_Tool_Status_Check */

    return retval;
}

napi_value OHOS_Napi_Value_CreateObject(napi_env env)
{
    napi_value retval = NULL;
    napi_status status;

    status = napi_create_object(env, &retval);
    /* TODO: check status with Napi_Tool_Status_Check */

    return retval;
}

napi_value OHOS_Napi_Value_GetUndefined(napi_env env)
{
    napi_value retval = NULL;
    napi_status status;

    status = napi_get_undefined(env, &retval);
    /* TODO: check status with Napi_Tool_Status_Check */

    return retval;
}

napi_value OHOS_Napi_Value_GetNull(napi_env env)
{
    napi_value retval = NULL;
    napi_status status;

    status = napi_get_null(env, &retval);
    /* TODO: check status with Napi_Tool_Status_Check */

    return retval;
}

napi_value OHOS_Napi_Property_Get(napi_env env, napi_value object, napi_value key)
{
    napi_value retval = NULL;
    napi_status status;

    status = napi_get_property(env, object, key, &retval);
    /* TODO: check status with Napi_Tool_Status_Check */

    return retval;
}

napi_value OHOS_Napi_Property_GetNamed(napi_env env, napi_value object, const char *utf8name)
{
    napi_value retval = NULL;
    napi_status status;

    status = napi_get_named_property(env, object, utf8name, &retval);
    /* TODO: check status with Napi_Tool_Status_Check */

    return retval;
}

napi_value OHOS_Napi_Property_GetNames(napi_env env, napi_value object)
{
    napi_value retval = NULL;
    napi_status status;

    status = napi_get_property_names(env, object, &retval);
    /* TODO: check status with Napi_Tool_Status_Check */

    return retval;
}

uint32_t OHOS_Napi_Array_GetLength(napi_env env, napi_value array)
{
    uint32_t retval = 0;
    napi_status status;

    status = napi_get_array_length(env, array, &retval);
    /* TODO: check status with Napi_Tool_Status_Check */

    return retval;
}

napi_value OHOS_Napi_Array_GetElement(napi_env env, napi_value array, uint32_t index)
{
    napi_value retval = NULL;
    napi_status status;

    status = napi_get_element(env, array, index, &retval);
    /* TODO: check status with Napi_Tool_Status_Check */

    return retval;
}

napi_value OHOS_Napi_Function_Create(napi_env env, const char *utf8name, napi_callback callback, void *data)
{
    napi_value retval = NULL;
    napi_status status;

    status = napi_create_function(env, utf8name, NAPI_AUTO_LENGTH, callback, data, &retval);
    /* TODO: check status with Napi_Tool_Status_Check */

    return retval;
}

napi_value OHOS_Napi_Function_Call(napi_env env, napi_value recv, napi_value fn, size_t argc, const napi_value *argv)
{
    napi_value retval = NULL;
    napi_status status;

    status = napi_call_function(env, recv, fn, argc, argv, &retval);
    /* TODO: check status with Napi_Tool_Status_Check */

    return retval;
}

napi_value OHOS_Napi_Method_Call(napi_env env, napi_value object, const char *name, size_t argc, const napi_value *argv)
{
    napi_value fn = NULL;

    fn = OHOS_Napi_Property_GetNamed(env, object, name);
    if (fn == NULL) {
        return NULL;
    }
    return OHOS_Napi_Function_Call(env, object, fn, argc, argv);
}

int OHOS_Napi_Promise_Create(napi_env env, napi_deferred *deferred_res, napi_value *promise_res)
{
    napi_value promise = NULL;
    napi_deferred deferred = NULL;
    napi_status status;

    status = napi_create_promise(env, &deferred, &promise);
    /* TODO: check status with Napi_Tool_Status_Check */

    if (promise == NULL || deferred == NULL) {
        return -1;
    }
    *deferred_res = deferred;
    *promise_res = promise;
    return 0;
}

napi_value OHOS_Napi_Promise_Then(napi_env env, napi_value promise, napi_callback callback, void *data, const char *name)
{
    napi_value handler = NULL;

    handler = OHOS_Napi_Function_Create(env, name ? name : "then", callback, data);
    if (handler == NULL) {
        return NULL;
    }
    return OHOS_Napi_Method_Call(env, promise, "then", 1, &handler);
}

napi_value OHOS_Napi_Promise_Catch(napi_env env, napi_value promise, napi_callback callback, void *data, const char *name)
{
    napi_value handler = NULL;

    handler = OHOS_Napi_Function_Create(env, name ? name : "catch", callback, data);
    if (handler == NULL) {
        return NULL;
    }
    return OHOS_Napi_Method_Call(env, promise, "catch", 1, &handler);
}

napi_value OHOS_Napi_Promise_Finally(napi_env env, napi_value promise, napi_callback callback, void *data, const char *name)
{
    napi_value handler = NULL;

    handler = OHOS_Napi_Function_Create(env, name ? name : "finally", callback, data);
    if (handler == NULL) {
        return NULL;
    }
    return OHOS_Napi_Method_Call(env, promise, "finally", 1, &handler);
}

/* vi: set ts=4 sw=4 expandtab: */
