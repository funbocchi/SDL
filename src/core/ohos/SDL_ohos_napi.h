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

#ifndef SDL_OHOS_NAPI_H
#define SDL_OHOS_NAPI_H

#include <napi/native_api.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---- Value: C -> JS && JS -> C ------------------------------------------------ */

/**
 * \brief Creates a JS string value from a UTF-8 C string.
 *
 * \param env the NAPI environment.
 * \param value the C string to wrap.
 * \returns the new JS string, or NULL on failure.
 */
extern napi_value OHOS_Napi_Value_CreateString(napi_env env, const char *value);

/**
 * \brief Converts a JS string value to a UTF-8 C string in the given buffer.
 *
 * \param env the NAPI environment.
 * \param value the JS value to convert.
 * \param buf destination buffer, or NULL to query the required length.
 * \param bufsize size of buf in bytes.
 * \returns the number of bytes copied, excluding the terminating null byte; or 0 on failure.
 */
extern size_t OHOS_Napi_Value_ToString(napi_env env, napi_value value, char *buf, size_t bufsize);

/**
 * \brief Creates a JS number value from a double.
 *
 * \param env the NAPI environment.
 * \param value the double value to wrap.
 * \returns the new JS number, or NULL on failure.
 */
extern napi_value OHOS_Napi_Value_CreateDouble(napi_env env, double value);

/**
 * \brief Converts a JS number value to a double.
 *
 * \param env the NAPI environment.
 * \param value the JS value to convert.
 * \returns the converted double, or 0.0 on failure.
 */
extern double OHOS_Napi_Value_ToDouble(napi_env env, napi_value value);

/**
 * \brief Creates a JS number value from an unsigned 32-bit integer.
 *
 * \param env the NAPI environment.
 * \param value the unsigned integer value to wrap.
 * \returns the new JS number, or NULL on failure.
 */
extern napi_value OHOS_Napi_Value_CreateUint32(napi_env env, uint32_t value);

/**
 * \brief Converts a JS number value to an unsigned 32-bit integer.
 *
 * \param env the NAPI environment.
 * \param value the JS value to convert.
 * \returns the converted unsigned integer, or 0 on failure.
 */
extern uint32_t OHOS_Napi_Value_ToUint32(napi_env env, napi_value value);

/**
 * \brief Creates a JS number value from a signed 32-bit integer.
 *
 * \param env the NAPI environment.
 * \param value the integer value to wrap.
 * \returns the new JS number, or NULL on failure.
 */
extern napi_value OHOS_Napi_Value_CreateInt32(napi_env env, int32_t value);

/**
 * \brief Converts a JS number value to a signed 32-bit integer.
 *
 * \param env the NAPI environment.
 * \param value the JS value to convert.
 * \returns the converted integer, or 0 on failure.
 */
extern int32_t OHOS_Napi_Value_ToInt32(napi_env env, napi_value value);

/**
 * \brief Creates a JS boolean value from a C boolean.
 *
 * \param env the NAPI environment.
 * \param value the boolean value to wrap.
 * \returns the new JS boolean, or NULL on failure.
 */
extern napi_value OHOS_Napi_Value_CreateBoolean(napi_env env, bool value);

/**
 * \brief Converts a JS boolean value to a C boolean.
 *
 * \param env the NAPI environment.
 * \param value the JS value to convert.
 * \returns the converted boolean, or false on failure.
 */
extern bool OHOS_Napi_Value_ToBoolean(napi_env env, napi_value value);

/**
 * \brief Creates a new plain JS object.
 *
 * \param env the NAPI environment.
 * \returns the new JS object, or NULL on failure.
 */
extern napi_value OHOS_Napi_Value_CreateObject(napi_env env);

/* ---- Value: singleton getters -------------------------------------- */

/**
 * \brief Gets the JS undefined value.
 *
 * \param env the NAPI environment.
 * \returns the JS undefined value, or NULL on failure.
 */
extern napi_value OHOS_Napi_Value_GetUndefined(napi_env env);

/**
 * \brief Gets the JS null value.
 *
 * \param env the NAPI environment.
 * \returns the JS null value, or NULL on failure.
 */
extern napi_value OHOS_Napi_Value_GetNull(napi_env env);

/* ---- Property ------------------------------------------------------ */

/**
 * \brief Reads a property from a JS object using a JS property key.
 *
 * \param env the NAPI environment.
 * \param obj the JS object.
 * \param key the JS property key.
 * \returns the property value, or NULL on failure.
 */
extern napi_value OHOS_Napi_Property_Get(napi_env env, napi_value object, napi_value key);

/**
 * \brief Reads a named property from a JS object.
 *
 * \param env the NAPI environment.
 * \param obj the JS object.
 * \param name the UTF-8 property name.
 * \returns the property value, or NULL on failure.
 */
extern napi_value OHOS_Napi_Property_GetNamed(napi_env env, napi_value object, const char *utf8name);

/**
 * \brief Gets the names of the properties of a JS object.
 *
 * \param env the NAPI environment.
 * \param obj the JS object.
 * \returns the JS array of property names, or NULL on failure.
 */
extern napi_value OHOS_Napi_Property_GetNames(napi_env env, napi_value object);

/* ---- Array --------------------------------------------------------- */

/**
 * \brief Returns the length of a JS array.
 *
 * \param env the NAPI environment.
 * \param array the JS array.
 * \returns the array length, or 0 on failure.
 */
extern uint32_t OHOS_Napi_Array_GetLength(napi_env env, napi_value array);

/**
 * \brief Reads an indexed element from a JS array.
 *
 * \param env the NAPI environment.
 * \param array the JS array.
 * \param index the element index.
 * \returns the element value, or NULL on failure.
 */
extern napi_value OHOS_Napi_Array_GetElement(napi_env env, napi_value array, uint32_t index);

/* ---- Function ------------------------------------------------------ */

/**
 * \brief Creates a JS function backed by a native callback.
 *
 * \param env the NAPI environment.
 * \param name the UTF-8 function name.
 * \param callback the native callback implementation.
 * \param data the user data passed to the callback.
 * \returns the new JS function, or NULL on failure.
 */
extern napi_value OHOS_Napi_Function_Create(napi_env env, const char *name, napi_callback callback, void *data);

/**
 * \brief Calls a JS function value.
 *
 * \param env the NAPI environment.
 * \param recv the receiver (`this`) for the call.
 * \param fn the JS function to call.
 * \param argc the number of arguments.
 * \param argv the argument array.
 * \returns the call result, or NULL on failure.
 */
extern napi_value OHOS_Napi_Function_Call(napi_env env, napi_value recv, napi_value fn, size_t argc, const napi_value *argv);

/* ---- Method -------------------------------------------------------- */

/**
 * \brief Calls a named method on a JS object.
 *
 * \param env the NAPI environment.
 * \param obj the JS object.
 * \param name the UTF-8 method name.
 * \param argc the number of arguments.
 * \param argv the argument array.
 * \returns the call result, or NULL on failure.
 */
extern napi_value OHOS_Napi_Method_Call(napi_env env, napi_value object, const char *name, size_t argc, const napi_value *argv);

/* ---- Promise ------------------------------------------------------- */

/**
 * \brief Creates a pending JS promise and its deferred handle.
 *
 * \param env the NAPI environment.
 * \param deferred_res receives the deferred handle used to settle the promise.
 * \param promise_res receives the new JS promise.
 * \returns 0 on success, -1 on failure.
 */
extern int OHOS_Napi_Promise_Create(napi_env env, napi_deferred *deferred_res, napi_value *promise_res);

/**
 * \brief Attaches a fulfillment handler to a JS promise.
 *
 * \param env the NAPI environment.
 * \param promise the promise to continue.
 * \param callback the native fulfillment handler.
 * \param data the user data passed to the callback.
 * \param name the JS handler function name, or NULL for a default.
 * \returns the promise returned by then(), or NULL on failure.
 */
extern napi_value OHOS_Napi_Promise_Then(napi_env env, napi_value promise, napi_callback callback, void *data, const char *name);

/**
 * \brief Attaches a rejection handler to a JS promise.
 *
 * \param env the NAPI environment.
 * \param promise the promise to continue.
 * \param callback the native rejection handler.
 * \param data the user data passed to the callback.
 * \param name the JS handler function name, or NULL for a default.
 * \returns the promise returned by catch(), or NULL on failure.
 */
extern napi_value OHOS_Napi_Promise_Catch(napi_env env, napi_value promise, napi_callback callback, void *data, const char *name);

/**
 * \brief Attaches a finally handler to a JS promise.
 *
 * \param env the NAPI environment.
 * \param promise the promise to continue.
 * \param callback the native finally handler.
 * \param data the user data passed to the callback.
 * \param name the JS handler function name, or NULL for a default.
 * \returns the promise returned by finally(), or NULL on failure.
 */
extern napi_value OHOS_Napi_Promise_Finally(napi_env env, napi_value promise, napi_callback callback, void *data, const char *name);

#ifdef __cplusplus
}
#endif

#endif /* SDL_OHOS_NAPI_H */

/* vi: set ts=4 sw=4 expandtab: */
