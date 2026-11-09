/* Copyright (c) 2024-2025 Qualcomm Innovation Center, Inc. All rights reserved.
 * SPDX-License-Identifier: BSD-3-Clause-Clear
 */

#undef LOG_TAG
#define LOG_TAG "SurfaceExtension-GPP"
// #define LOG_NDEBUG 0
#include "dlfcn.h"
#include <cutils/misc.h>
#include <private/android_filesystem_config.h>
#include <cutils/properties.h>
#include "QtiSurfaceExtensionGPP.h"
#include <com_android_graphics_libgui_flags.h>

using ::android::IGraphicBufferProducer;
using ::android::sp;
using ::android::status_t;
using ::android::IBinder;

typedef status_t (*InitFunc_t)(sp<IGraphicBufferProducer>*, const sp<IBinder>&);
typedef void (*DeinitFunc_t)(const sp<IBinder>&);
static constexpr uint32_t BQ_LAYER_COUNT = 1;
#define GPP_INIT_RETRY_INTERVAL_MS 500
#define GPP_INIT_RETRY_MAX_ATTEMPTS 5

namespace android::libguiextension {
namespace {
// Registering for death makes isBinderAlive reflect a stopped producer without a per-frame IPC.
class GppProducerDeathRecipient final : public IBinder::DeathRecipient {
public:
    void binderDied(const wp<IBinder>&) override {}
};

const sp<IBinder::DeathRecipient> kProducerDeathRecipient =
        sp<GppProducerDeathRecipient>::make();
} // namespace

QtiSurfaceExtensionGPP::QtiSurfaceExtensionGPP(
        Surface* surface,
        const sp<IBinder> handle,
        sp<IGraphicBufferProducer>* gbp)
    : mIsEnable(false),
      mSurface(surface),
      mIsSupported(true),
      mConnectedToGpu(false),
      mClientSetBufferCount(0),
      mSessionConflictRetryCount(0),
      mLastSessionConflictRetryTimestamp(0),
      mOriginalGbp(*gbp),
      mGbp(nullptr),
      mHandle(handle),
      mLibHandler(nullptr),
      mFuncInit(nullptr),
      mFuncDeinit(nullptr),
      mLastQueuedBufferSlot(-1),
      mAutoPrerotation(false),
      mPresentMode(0) {
    // FIRST_APPLICATION_UID / AID_APP_START is first uid for 3rd party application.
    // The system application will not enter this logic.
    mUID = getuid();
    if (mUID % AID_USER_OFFSET < FIRST_APPLICATION_UID) {
        mIsSupported = false;
        return;
    }

    mLibHandler = dlopen("libgppextension.so", RTLD_NOW|RTLD_GLOBAL);
    if (!mLibHandler) {
        ALOGV("%s: mHandle %p, failed dlopen libgppextension, err %s",
            __FUNCTION__, mHandle.get(), dlerror());
        mIsSupported = false;
        return;
    }
    mFuncInit = dlsym(mLibHandler, "Init");
    mFuncDeinit = dlsym(mLibHandler, "Deinit");
    if (!mFuncInit || !mFuncDeinit) {
        ALOGV("%s: mHandle %p, failed dlsym functions, err %s",
            __FUNCTION__, mHandle.get(), dlerror());
        dlclose(mLibHandler);
        mLibHandler = nullptr;
        mIsSupported = false;
        return;
    }
    ALOGV("Created Surface Extension for GPP, original buffer producer = %p", mOriginalGbp.get());
}

status_t QtiSurfaceExtensionGPP::Connect(int api,
                                         IGraphicBufferProducer::QueueBufferOutput* output) {
    std::lock_guard lock(mMutex);
    if (mSurface->mIsConnected) {
        return mSurface->mGraphicBufferProducer->connect(mSurface->mListenerProxy, api,
                                                        mSurface->mProducerControlledByApp, output);
    }

    mAPI = api;
    mProducerControlledByApp = mSurface->mProducerControlledByApp;
    if (api == NATIVE_WINDOW_API_EGL && GetEnableRequest() == 1 && mIsSupported &&
        IsSessionConflictRetryAllowed() && mSurface->mDequeuedSlots.empty() &&
        !mSurface->mSharedBufferMode) {
        if (ConnectGpp(false, output) == OK) {
            mConnectedToGpu = true;
            return OK;
        }
    } else if (api != NATIVE_WINDOW_API_EGL) {
        ALOGV("Connect api %d is not EGL. No need to enable GPP feather.", api);
    }

    const status_t status = ConnectOriginal(false, output);
    mConnectedToGpu = status == OK && api == NATIVE_WINDOW_API_EGL;
    return status;
}

void QtiSurfaceExtensionGPP::Disconnect() {
    std::lock_guard lock(mMutex);
    if (mConnectedToGpu || mIsEnable) {
        StopSession();
        PublishProducer(mOriginalGbp, false);
    }
    mConnectedToGpu = false;
    mAutoPrerotation = false;
    mLastQueuedBufferSlot = -1;
}

void QtiSurfaceExtensionGPP::StopSession() {
    if (!mSessionActive) return;
    if (mGbp != nullptr) {
        IInterface::asBinder(mGbp)->unlinkToDeath(kProducerDeathRecipient);
    }
    reinterpret_cast<DeinitFunc_t>(mFuncDeinit)(mHandle);
    mSessionActive = false;
}

bool QtiSurfaceExtensionGPP::IsSessionConflictRetryAllowed() const {
    const nsecs_t now = systemTime(SYSTEM_TIME_MONOTONIC);
    const nsecs_t intervalNs = milliseconds_to_nanoseconds(GPP_INIT_RETRY_INTERVAL_MS);
    return mSessionConflictRetryCount < GPP_INIT_RETRY_MAX_ATTEMPTS &&
           (now - mLastSessionConflictRetryTimestamp >= intervalNs);
}

int QtiSurfaceExtensionGPP::GetEnableRequest() {
    const int property = property_get_int32("vendor.gpp.frc.enable", 0x11);
    // A failed session attach is not a permanent surface capability decision. A later
    // off/on choice must retry on the same producer after the service becomes ready.
    if (property != mLastEnableProperty) {
        mLastEnableProperty = property;
        mSessionConflictRetryCount = 0;
        mLastSessionConflictRetryTimestamp = 0;
        if (mFuncInit && mFuncDeinit && mUID % AID_USER_OFFSET >= FIRST_APPLICATION_UID) {
            mIsSupported = true;
        }
    }
    // Malformed properties stay inactive.
    if (property == 0x21) return 0;
    if (property == 0x22) return 1;
    return -1;
}

status_t QtiSurfaceExtensionGPP::ConnectProducer(
        const sp<IGraphicBufferProducer>& producer, bool reconnect,
        IGraphicBufferProducer::QueueBufferOutput* output) {
    sp<Surface::ProducerListenerProxy> listener = mSurface->mListenerProxy;
    if (reconnect && listener != nullptr) {
        listener = listener->clone();
    }
    const status_t status = producer->connect(listener, mAPI, mProducerControlledByApp, output);
    if (status != OK || !reconnect) return status;

    producer->setAutoPrerotation(mAutoPrerotation);
    if (mPresentMode != 0) {
        producer->setPresentMode(mPresentMode);
    }
    TransferBuffersToNewQueue(producer);
    mSurface->mListenerProxy = std::move(listener);
    return OK;
}

status_t QtiSurfaceExtensionGPP::ConnectGpp(bool reconnect,
                                           IGraphicBufferProducer::QueueBufferOutput* output) {
    ALOGV("Enabling GPP feather");
    sp<IGraphicBufferProducer> candidate = mOriginalGbp;
    const status_t initStatus = reinterpret_cast<InitFunc_t>(mFuncInit)(&candidate, mHandle);
    if (initStatus != OK) {
        if (initStatus == NAME_NOT_FOUND || initStatus == INVALID_OPERATION) {
            mIsSupported = false;
            ALOGV("Failed to init GPP: Surface or App is not supported by GPP");
        } else if (initStatus == ALREADY_EXISTS) {
            mLastSessionConflictRetryTimestamp = systemTime(SYSTEM_TIME_MONOTONIC);
            mSessionConflictRetryCount++;
            if (mSessionConflictRetryCount >= GPP_INIT_RETRY_MAX_ATTEMPTS) {
                mIsSupported = false;
            }
            ALOGE("Failed to init GPP: Exist another session. Retry attempt %d",
                  mSessionConflictRetryCount);
        } else {
            mIsSupported = false;
            ALOGE("Failed to init GPP: Unknown error.");
        }
        return initStatus;
    }

    // Init hands the original queue to the service. Release the session
    // before restoring the original if the new input queue cannot connect.
    const status_t status = candidate != nullptr && candidate != mOriginalGbp
            ? ConnectProducer(candidate, reconnect, output)
            : NO_INIT;
    if (status != OK) {
        ALOGW("GPP producer connect failed: %d", status);
        reinterpret_cast<DeinitFunc_t>(mFuncDeinit)(mHandle);
        mOriginalReconnectPending = reconnect;
        return status;
    }

    mSessionActive = true;
    mIsSupported = true;
    mSessionConflictRetryCount = 0;
    mLastSessionConflictRetryTimestamp = 0;
    PublishProducer(candidate, true);
    return OK;
}

status_t QtiSurfaceExtensionGPP::ConnectOriginal(
        bool reconnect, IGraphicBufferProducer::QueueBufferOutput* output) {
    const status_t status = ConnectProducer(mOriginalGbp, reconnect, output);
    if (status == OK) {
        PublishProducer(mOriginalGbp, false);
    }
    return status;
}

status_t QtiSurfaceExtensionGPP::DynamicEnable() {
    std::lock_guard lock(mMutex);
    if (!mConnectedToGpu) {
        ALOGV("Unsupport Surface");
        return OK;
    }
    const int enable = GetEnableRequest();
    if (mDisconnecting || mSlotOperations != 0 ||
        !mSurface->mDequeuedSlots.empty() || mSurface->mSharedBufferMode) {
        return mOriginalReconnectPending ? NO_INIT : OK;
    }

    IGraphicBufferProducer::QueueBufferOutput output;
    if (mOriginalReconnectPending) {
        const status_t status = ConnectOriginal(true, &output);
        if (status != OK) return status;
    }

    if (!mIsSupported) {
        ALOGV("Unsupport Surface");
        return OK;
    }
    if (enable < 0) return OK;
    if (enable == 1 && mIsEnable && !IInterface::asBinder(mGbp)->isBinderAlive()) {
        StopSession();
        mOriginalReconnectPending = true;
        const status_t status = ConnectOriginal(true, &output);
        if (status != OK) return status;
        mSessionConflictRetryCount = 0;
        mLastSessionConflictRetryTimestamp = 0;
    }

    ALOGV("Property enable = %d, before dynamic enable, mGraphicBufferProducer = %p ", enable,
          mSurface->mGraphicBufferProducer.get());
    if (mIsEnable == enable) {
        ALOGV("No need to change BufferProducer");
        return OK;
    }

    status_t status;
    if (enable == 1) {
        if (!IsSessionConflictRetryAllowed()) return OK;
        status = ConnectGpp(true, &output);
    } else {
        ALOGV("Disabling GPP feather");
        // The service owns the original queue until Deinit. If that handoff
        // fails, restore the GPP session through the same Init/connect path.
        StopSession();
        mOriginalReconnectPending = true;
        status = ConnectOriginal(true, &output);
        if (status != OK) {
            ALOGW("Original producer reconnect failed: %d", status);
            ConnectGpp(true, &output);
        }
    }

    if (status == OK) {
        ALOGV("GPP dynamic On/Off succeeded, mIsEnable = %d", mIsEnable);
        ALOGV("After dynamic enable, mGraphicBufferProducer = %p, mOriginalGbp = %p",
              mSurface->mGraphicBufferProducer.get(), mOriginalGbp.get());
        return OK;
    }
    ALOGV("GPP dynamic On/Off failed, mIsEnable = %d", mIsEnable);
    // The last committed producer stays published until a connection succeeds.
    return mOriginalReconnectPending ? ConnectOriginal(true, &output) : OK;
}

void QtiSurfaceExtensionGPP::PublishProducer(const sp<IGraphicBufferProducer>& producer,
                                            bool enabled) {
    auto& current = mSurface->mGraphicBufferProducer;
    if (current != producer && mSurface->mSurfaceDeathListener != nullptr) {
        IInterface::asBinder(current)->unlinkToDeath(mSurface->mSurfaceDeathListener);
        if (mSurface->mIsConnected && !mDisconnecting) {
            IInterface::asBinder(producer)->linkToDeath(mSurface->mSurfaceDeathListener);
        }
    }
    if (enabled) {
        IInterface::asBinder(producer)->linkToDeath(kProducerDeathRecipient);
        if (static_cast<uint32_t>(mFrameRate) != 0) {
            ALOGI("App set FrameRate %.1f, overwrite with 0.0 after GPP enabled", mFrameRate);
            mOriginalGbp->setFrameRate(0.0f, mCompatibility, mChangeFrameRateStrategy);
        }
    } else if (current != producer || mOriginalReconnectPending) {
        // Only a switched or internally reconnected queue lost these settings.
        // An app connect to the same queue sets them again itself.
        if (static_cast<uint32_t>(mFrameRate) != 0 &&
            (mIsEnable || mOriginalReconnectPending || mDisconnecting)) {
            ALOGI("Change back to App set FrameRate %.1f", mFrameRate);
            producer->setFrameRate(mFrameRate, mCompatibility, mChangeFrameRateStrategy);
        }
        if (mSidebandStream.seted) {
            producer->setSidebandStream(mSidebandStream.stream);
        }
    }
    current = producer;
    mGbp = enabled ? producer : nullptr;
    mIsEnable = enabled;
    mOriginalReconnectPending = false;
}

int QtiSurfaceExtensionGPP::query(int what, int *outValue) const {
    std::lock_guard _lock{mMutex};

    if (mOriginalGbp == nullptr) {
        ALOGE("mIsEnable = %d , mOriginalGbp must not be NULL", mIsEnable);
        return BAD_VALUE;
    }

    if (mIsEnable == true) {
        switch (what) {
            case NATIVE_WINDOW_WIDTH:
            case NATIVE_WINDOW_HEIGHT:
            case NATIVE_WINDOW_FORMAT:
            case NATIVE_WINDOW_CONSUMER_USAGE_BITS:
            case NATIVE_WINDOW_STICKY_TRANSFORM:
            case NATIVE_WINDOW_CONSUMER_RUNNING_BEHIND:
            case NATIVE_WINDOW_DEFAULT_DATASPACE:
            case NATIVE_WINDOW_BUFFER_AGE:
            case NATIVE_WINDOW_CONSUMER_IS_PROTECTED:
                // Call the mOriginalGbp directly to avoid unnecessary binder call due to those values of mGbp are the same as mOriginalGbp.
                return mOriginalGbp->query(what, outValue);
            case NATIVE_WINDOW_LAYER_COUNT:
                // All BufferQueue buffers have a single layer.
                *outValue = BQ_LAYER_COUNT;
                return NO_ERROR;
            case NATIVE_WINDOW_MIN_UNDEQUEUED_BUFFERS:
                if (mGbp != nullptr) {
                    return mGbp->query(what, outValue);
                } else {
                    ALOGW("mGbp is NULL");
                    return BAD_VALUE;
                }
            default:
                return BAD_VALUE;
        }
    } else {
        return mOriginalGbp->query(what, outValue);
    }
}

QtiSurfaceExtensionGPP::~QtiSurfaceExtensionGPP() {
    StopSession();
    if (mLibHandler != nullptr) {
        dlclose(mLibHandler);
    }
    mLibHandler = nullptr;
    ALOGV("~QtiSurfaceExtensionGPP()");
}

void QtiSurfaceExtensionGPP::TransferBuffersToNewQueue(
        const sp<IGraphicBufferProducer>& producer) {
    if (mSurface == nullptr) {
        ALOGE("NULL Surface");
        return;
    }
    int count = 0;
    for (int slot = 0; slot < (int)mSurface->mSlots.size(); ++slot) {
        if (mSurface->mSlots[slot].buffer != nullptr) {
            count++;
        }
    }
    int minUndequeuedBuffers = 0;
    int maxDequeuedBufferCount = 0;
    if (mClientSetBufferCount == 0) {
        maxDequeuedBufferCount = 2;
    } else {
        if (producer->query(
            NATIVE_WINDOW_MIN_UNDEQUEUED_BUFFERS, &minUndequeuedBuffers) == NO_ERROR) {
            maxDequeuedBufferCount = mClientSetBufferCount - minUndequeuedBuffers;
        } else {
            maxDequeuedBufferCount = 2;
        }
    }
    ALOGI("Min undequeued count %d, max dequeued count %d",
        minUndequeuedBuffers, maxDequeuedBufferCount);
    if ((count == 0) || (count != mClientSetBufferCount)) {
        ALOGI("Free buffer count %d mismatch client set buffer count %d",
            count, mClientSetBufferCount);
        producer->allowAllocation(true);
        producer->setMaxDequeuedBufferCount(maxDequeuedBufferCount);
        mSurface->mSlots.assign(mSurface->mSlots.size(), {});
        mLastQueuedBufferSlot = -1;
        return;
    }
    // App should only uses existing buffers rather than dequeue any new
    // slot and request new buffers for dynamic ON/OFF case
    producer->allowAllocation(false);
    producer->setMaxDequeuedBufferCount(maxDequeuedBufferCount);
    ALOGI("DisAllow dequeue new slots and set max dequeued buffer count %d",
        maxDequeuedBufferCount);

    // Slot numbers from the old queue are invalid unless the new queue assigns them.
    std::vector<Surface::BufferSlot> newSlots(mSurface->mSlots.size());
    int newLastQueuedSlot = -1;
    bool transferFailed = false;
    const auto transferSlot = [&](int slot) {
        auto& oldSlot = mSurface->mSlots[slot];
        if (oldSlot.buffer == nullptr) return;
        int newSlot = -1;
        if (producer->attachBuffer(&newSlot, oldSlot.buffer) != OK || newSlot < 0) {
            transferFailed = true;
            return;
        }
        ALOGI("Same buffer %p is mapped from old slot=%d to new slot=%d", &oldSlot.buffer, slot,
              newSlot);
        if (producer->cancelBuffer(newSlot, Fence::NO_FENCE) != OK) {
            transferFailed = true;
            return;
        }
        if (static_cast<size_t>(newSlot) >= newSlots.size()) {
            newSlots.resize(static_cast<size_t>(newSlot) + 1);
        }
        newSlots[newSlot] = std::move(oldSlot);
        if (slot == mLastQueuedBufferSlot) newLastQueuedSlot = newSlot;
    };
    for (int slot = 0; slot < (int)mSurface->mSlots.size(); ++slot) {
        if (slot == mLastQueuedBufferSlot && mSurface->mSlots[slot].buffer != nullptr) {
            ALOGI("mLastQueuedBufferSlot: %d", mLastQueuedBufferSlot);
            continue;
        }
        transferSlot(slot);
    }
    if (mLastQueuedBufferSlot >= 0 &&
        static_cast<size_t>(mLastQueuedBufferSlot) < mSurface->mSlots.size()) {
        transferSlot(mLastQueuedBufferSlot);
    }
    if (transferFailed) {
        producer->allowAllocation(true);
    }
    mSurface->mSlots = std::move(newSlots);
    mLastQueuedBufferSlot = newLastQueuedSlot;
}

void QtiSurfaceExtensionGPP::setFrameRate(float frameRate, int8_t compatibility,
    int8_t changeFrameRateStrategy) {
    std::lock_guard lock(mMutex);
    ALOGI("FrameRate %.1f, compatibility %d changeFrameRateStrategy %d",
        frameRate, compatibility, changeFrameRateStrategy);
    mFrameRate = frameRate;
    mCompatibility = compatibility;
    mChangeFrameRateStrategy = changeFrameRateStrategy;
}

void QtiSurfaceExtensionGPP::setPresentMode(int32_t mode) {
    std::lock_guard lock(mMutex);
    ALOGI("%s: present mode %" PRId32, __func__, mode);
    mPresentMode = mode;
}

} //namespace android::libguiextension
