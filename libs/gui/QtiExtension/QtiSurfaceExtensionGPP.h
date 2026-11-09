/* Copyright (c) 2024-2025 Qualcomm Innovation Center, Inc. All rights reserved.
 * SPDX-License-Identifier: BSD-3-Clause-Clear
 */
#pragma once

#include <utils/Condition.h>
#include <utils/RefBase.h>
#include <utils/Timers.h>
#include <mutex>
#include "../include/gui/Surface.h"

namespace android {

namespace libguiextension {

class QtiSurfaceExtensionGPP {
public:
    QtiSurfaceExtensionGPP(Surface* surface, const sp<IBinder> handle, sp<IGraphicBufferProducer>* gbp);
    status_t Connect(int api, IGraphicBufferProducer::QueueBufferOutput* output);
    void Disconnect();
    status_t DynamicEnable();
    inline bool IsGPPEnabled() const {
        std::lock_guard lock(mMutex);
        return mIsEnable;
    }
    inline bool IsGPPSupported() const {
        std::lock_guard lock(mMutex);
        return mIsSupported && mConnectedToGpu;
    }
    int getUid() const { return mUID; }
    int query(int what, int* outValue) const;
    void setBufferCount(int bufferCount) {
        std::lock_guard lock(mMutex);
        mClientSetBufferCount = bufferCount;
    }
    void setFrameRate(float frameRate, int8_t compatibility, int8_t changeFrameRateStrategy);
    void setQueuedBufferSlot(int slot) {
        std::lock_guard lock(mMutex);
        mLastQueuedBufferSlot = slot;
    }
    void setAutoPrerotation(bool autoPrerotation) {
        std::lock_guard lock(mMutex);
        mAutoPrerotation = autoPrerotation;
    }
    void setPresentMode(int32_t mode);

    struct SidebandStream {
       bool seted = false;
       sp<NativeHandle> stream = nullptr;
    };
    inline void setSidebandStream(const sp<NativeHandle>& stream) {
       std::lock_guard lock(mMutex);
       mSidebandStream.seted = true;
       mSidebandStream.stream = stream;
    }
    ~QtiSurfaceExtensionGPP();
private:
    friend class android::Surface;

    // These fields are protected by Surface::mMutex. They live here to keep Surface's ABI.
    size_t mSlotOperations = 0;
    bool mDisconnecting = false;
    // Signalled when a pinned producer call ends; Surface::connect waits on it.
    Condition mSlotOperationsDone;
    uint64_t mConnectionGeneration = 0;

    bool mIsEnable = false;
    bool mSessionActive = false;
    bool mOriginalReconnectPending = false;
    Surface* mSurface;
    bool mIsSupported;
    int mLastEnableProperty = -1;
    bool mConnectedToGpu;
    int mUID = 0;
    int mClientSetBufferCount = 0;
    float mFrameRate = 0.0f;
    int8_t mCompatibility = 0;
    int8_t mChangeFrameRateStrategy = 0;
    int mSessionConflictRetryCount;

    nsecs_t mLastSessionConflictRetryTimestamp;

    sp<IGraphicBufferProducer> mOriginalGbp;
    sp<IGraphicBufferProducer> mGbp;
    sp<IBinder> mHandle;
    void* mLibHandler;
    void* mFuncInit;
    void* mFuncDeinit;
    SidebandStream mSidebandStream;
    int mAPI = 0;
    bool mProducerControlledByApp = false;
    mutable std::mutex mMutex;
    int mLastQueuedBufferSlot;
    bool mAutoPrerotation;
    int32_t mPresentMode;
    int GetEnableRequest();
    status_t ConnectGpp(bool reconnect, IGraphicBufferProducer::QueueBufferOutput* output);
    status_t ConnectOriginal(bool reconnect, IGraphicBufferProducer::QueueBufferOutput* output);
    status_t ConnectProducer(const sp<IGraphicBufferProducer>& producer, bool reconnect,
                             IGraphicBufferProducer::QueueBufferOutput* output);
    void StopSession();
    void PublishProducer(const sp<IGraphicBufferProducer>& producer, bool enabled);
    void TransferBuffersToNewQueue(const sp<IGraphicBufferProducer>& producer);
    bool IsSessionConflictRetryAllowed() const;
};

} // namespace libguiextension
} // namespace android
