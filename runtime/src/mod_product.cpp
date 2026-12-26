#include "mod_product.h"

// Defined by the file DriftDroid Builder adds to a mod's build (see mod_product.h). Windows' object
// format has no undefined weak symbols; the builder makes Android and Switch files only.
#if defined(__ELF__)
extern "C" __attribute__((weak)) const char* RuntimeBuiltModId();
#endif

namespace ModProduct {

const Mod* Built() noexcept {
#if defined(__ELF__)
    static const Mod* const mod = RuntimeBuiltModId != nullptr ? Find(RuntimeBuiltModId()) : nullptr;
    return mod;
#else
    return nullptr;
#endif
}

} // namespace ModProduct
