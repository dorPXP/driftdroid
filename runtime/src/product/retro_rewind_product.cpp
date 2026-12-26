#include "runtime_product.h"

namespace RuntimeProduct {

const Descriptor& Active() noexcept {
    static const Descriptor descriptor{
        Kind::RetroRewind,
        ModProduct::Built() != nullptr ? ModProduct::Built()->name : "Retro Rewind",
    };
    return descriptor;
}

// No-op: this provider's Active() answer is fixed. Exists only so
// android_jni_bridge.cpp's nativeSetActiveProduct links against this provider too - see
// runtime_product.h.
void SetActive(Kind) noexcept {}

} // namespace RuntimeProduct
