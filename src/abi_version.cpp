#include "webaiprovider/abi.h"

extern "C" {

uint32_t wp_abi_version(void) {
    return WP_ABI_VERSION;
}

const char *wp_version_string(void) {
    return WP_VERSION_STRING;
}

}  // extern "C"
