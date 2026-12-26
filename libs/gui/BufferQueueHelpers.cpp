/*
 * Copyright 2025 The Android Open Source Project
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *      http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

#define LOG_TAG "BufferQueueHelpers"
#define ATRACE_TAG ATRACE_TAG_GRAPHICS

#include <gui/BufferQueueHelpers.h>

#if defined(__ANDROID__) && !defined(NO_BINDER)
#include <dlfcn.h>
#include <cstring>
#endif
#include <string_view>

namespace android {
namespace BufferQueueHelpers {

std::string_view presentModeToString(int32_t mode) {
    switch (mode) {
        case ANATIVEWINDOW_PRESENT_UNKNOWN:
            return "ANATIVEWINDOW_PRESENT_UNKNOWN";
        case ANATIVEWINDOW_PRESENT_DEFAULT:
            return "ANATIVEWINDOW_PRESENT_DEFAULT";
        case ANATIVEWINDOW_PRESENT_FIFO_LATEST_READY:
            return "ANATIVEWINDOW_PRESENT_FIFO_LATEST_READY";
        default:
            return "UNKNOWN_PRESENT_MODE";
    }
}

bool hasLegacyBufferQueueVtable([[maybe_unused]] const void* object) {
#if defined(__ANDROID__) && !defined(NO_BINDER)
    // These producers and listeners lack the new vtable slots. Identify the
    // defining library without reading beyond the old vtable, including for
    // secondary ConsumerListener bases with no exported type information.
    const void* vtable;
    std::memcpy(&vtable, object, sizeof(vtable));
    Dl_info info{};
    if (dladdr(vtable, &info) && info.dli_fname) {
        std::string_view name(info.dli_fname);
        if (auto slash = name.rfind('/'); slash != std::string_view::npos) {
            name.remove_prefix(slash + 1);
        }
        return name == "libgpphexlpsession.so" || name == "libgppvppgfrcplussession.so" ||
                name == "libwfdavenhancements.so";
    }
#endif
    return false;
}

} // namespace BufferQueueHelpers
} // namespace android