#include "webaiprovider/abi.h"

extern "C" {

uint32_t wp_abi_version(void) {
    return (WP_ABI_VERSION_MAJOR << 16) | (WP_ABI_VERSION_MINOR << 8) | WP_ABI_VERSION_PATCH;
}

const char *wp_version_string(void) {
    return WP_VERSION_STRING;
}

}  // extern "C"
