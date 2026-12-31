/*
 * Copyright 2020 The Android Open Source Project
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

#pragma once

#include <inttypes.h>
#include <iosfwd>
#include <iostream>
#include <vector>

#include <math/HashCombine.h>

namespace android {

struct BlurRegion {
    // BackgroundBlurDrawable.MATERIAL_FACE_LIGHT and MATERIAL_FACE_DARK: glass that carries its
    // own tone right over an app or the wallpaper, for the theme of the content on it.
    static constexpr int32_t kFaceLight = 15;
    static constexpr int32_t kFaceDark = 16;

    uint32_t blurRadius;
    float cornerRadiusTLX;
    float cornerRadiusTLY;
    float cornerRadiusTRX;
    float cornerRadiusTRY;
    float cornerRadiusBLX;
    float cornerRadiusBLY;
    float cornerRadiusBRX;
    float cornerRadiusBRY;
    float alpha;
    int left;
    int top;
    int right;
    int bottom;
    std::vector<uint8_t> pathData;
    int32_t material = 0;

    bool isFace() const { return material == kFaceLight || material == kFaceDark; }

    // The panel that the ColorOS shade draws behind itself, in the dark and the light theme.
    static constexpr int32_t kPanelDark = 5;
    static constexpr int32_t kPanelLight = 6;

    // The glass that the ColorOS bouncer draws behind itself.
    static constexpr int32_t kBouncer = 12;

    // The dock of the launcher, below the glass on it.
    static constexpr int32_t kDock = 11;

    // Glass that the ColorOS shade draws behind itself over its whole window.
    bool isShadeBackdrop() const {
        return material == kPanelDark || material == kPanelLight || material == kBouncer;
    }

    // SystemUI keeps the region of such glass at the lowest alpha while the glass is away. It only
    // tells that the shade draws its own glass, so it is neither blurred nor drawn.
    bool isShadeBackdropMarker() const { return isShadeBackdrop() && alpha < 1.5f / 255.0f; }

    // Such glass while it is there.
    bool isPanel() const { return isShadeBackdrop() && !isShadeBackdropMarker(); }

    // Glass on a panel or on the dimmed shade: tiles in either theme, and cards in the dark one.
    bool isOnPanel() const {
        return material == 1 || material == 3 || material == 14 || material == 17;
    }

    // Content relies on the tone of this glass, so it is a flat fill where blur is off.
    bool isToned() const { return isFace() || isPanel() || isOnPanel(); }

    // Such a fill. Clients never send a region with no radius.
    bool isFlat() const { return isToned() && blurRadius == 0; }

    inline bool operator==(const BlurRegion& other) const {
        return blurRadius == other.blurRadius && cornerRadiusTLX == other.cornerRadiusTLX &&
                cornerRadiusTLY == other.cornerRadiusTLY &&
                cornerRadiusTRX == other.cornerRadiusTRX &&
                cornerRadiusTRY == other.cornerRadiusTRY &&
                cornerRadiusBLX == other.cornerRadiusBLX &&
                cornerRadiusBLY == other.cornerRadiusBLY &&
                cornerRadiusBRX == other.cornerRadiusBRX &&
                cornerRadiusBRY == other.cornerRadiusBRY && alpha == other.alpha &&
                left == other.left && top == other.top && right == other.right &&
                bottom == other.bottom && pathData == other.pathData &&
                material == other.material;
    }

    inline bool operator!=(const BlurRegion& other) const { return !(*this == other); }
};

// Whether any of the regions is drawn. A marker alone needs nothing of what is behind it.
inline bool hasVisibleBlurRegion(const std::vector<BlurRegion>& regions) {
    for (const BlurRegion& region : regions) {
        if (!region.isShadeBackdropMarker()) return true;
    }
    return false;
}

inline bool hasTonedGlass(const std::vector<BlurRegion>& regions) {
    for (const BlurRegion& region : regions) {
        if (region.isToned()) return true;
    }
    return false;
}

// Drops all regions but toned glass, which stays as flat fills because its content relies on it.
inline void flattenTonedGlass(std::vector<BlurRegion>& regions) {
    std::erase_if(regions, [](const BlurRegion& region) { return !region.isToned(); });
    for (BlurRegion& region : regions) {
        region.blurRadius = 0;
    }
}

namespace {
// A newline character followed by N*4 spaces.
static inline constexpr std::string IndentedNewline(uint8_t indent) {
    return "\n" + std::string(static_cast<size_t>(indent * 4), ' ');
}
} // namespace

static inline void PrintTo(const BlurRegion& blurRegion, ::std::ostream* os,
                           const uint8_t currentIndent = 0) {
    const std::string newline = IndentedNewline(currentIndent + 1);
    *os << "BlurRegion {";
    *os << newline << ".blurRadius = " << blurRegion.blurRadius;
    *os << newline << ".cornerRadiusTLX = " << blurRegion.cornerRadiusTLX;
    *os << newline << ".cornerRadiusTLY = " << blurRegion.cornerRadiusTLY;
    *os << newline << ".cornerRadiusTRX = " << blurRegion.cornerRadiusTRX;
    *os << newline << ".cornerRadiusTRY = " << blurRegion.cornerRadiusTRY;
    *os << newline << ".cornerRadiusBLX = " << blurRegion.cornerRadiusBLX;
    *os << newline << ".cornerRadiusBLY = " << blurRegion.cornerRadiusBLY;
    *os << newline << ".cornerRadiusBRX = " << blurRegion.cornerRadiusBRX;
    *os << newline << ".cornerRadiusBRY = " << blurRegion.cornerRadiusBRY;
    *os << newline << ".alpha = " << blurRegion.alpha;
    *os << newline << ".left = " << blurRegion.left;
    *os << newline << ".top = " << blurRegion.top;
    *os << newline << ".right = " << blurRegion.right;
    *os << newline << ".bottom = " << blurRegion.bottom;
    *os << newline << ".pathDataSize = " << blurRegion.pathData.size();
    *os << IndentedNewline(currentIndent) << "}";
}

// copied from skia/src/core/SkBlurMask.cpp
inline float convertBlurUserRadiusToSigma(float radius) {
    return radius > 0 ? 0.57735f * radius + 0.5f : 0.0f;
}
// copied from skia/src/core/SkBlurEngine.h
inline float convertBlurSigmaToKernelRadius(float sigma) {
    return sigma <= 0.03f ? 0 : ceilf(3.f * sigma);
}

} // namespace android

namespace std {
template <>
struct hash<android::BlurRegion> {
    size_t operator()(const android::BlurRegion& region) const {
        std::string_view sv(reinterpret_cast<const char*>(region.pathData.data()),
                            region.pathData.size());
        return android::hashCombine(region.blurRadius, region.cornerRadiusTLX,
                                    region.cornerRadiusTLY, region.cornerRadiusTRX,
                                    region.cornerRadiusTRY, region.cornerRadiusBLX,
                                    region.cornerRadiusBLY, region.cornerRadiusBRX,
                                    region.cornerRadiusBRY, region.alpha, region.left, region.top,
                                    region.right, region.bottom, std::hash<std::string_view>{}(sv),
                                    region.material);
    }
};
} // namespace std