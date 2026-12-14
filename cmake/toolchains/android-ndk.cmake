# Reusable CMake toolchain wrapper for Android NDK cross-compilation.
# Usage:
#   cmake -B build/android-arm64 -DCMAKE_TOOLCHAIN_FILE=cmake/toolchains/android-ndk.cmake \
#     -DANDROID_NDK=/path/to/ndk -DWP_CURL_IMPERSONATE_ROOT=/path/to/android-curl \
#     -DWP_BORINGSSL_ROOT=/path/to/android-boringssl

if(NOT DEFINED ANDROID_NDK AND DEFINED ENV{ANDROID_NDK_HOME})
    set(ANDROID_NDK "$ENV{ANDROID_NDK_HOME}")
endif()
if(NOT DEFINED ANDROID_NDK AND DEFINED ENV{ANDROID_NDK_ROOT})
    set(ANDROID_NDK "$ENV{ANDROID_NDK_ROOT}")
endif()
if(NOT DEFINED ANDROID_NDK)
    message(FATAL_ERROR "Set ANDROID_NDK (or ANDROID_NDK_HOME) when using android-ndk.cmake")
endif()

set(ANDROID_ABI "arm64-v8a" CACHE STRING "Android target ABI")
set(ANDROID_PLATFORM "android-24" CACHE STRING "Minimum Android API level")
set(ANDROID_STL "c++_shared" CACHE STRING "Android C++ runtime STL")

set(WP_BUILD_ADDONS OFF CACHE BOOL "Desktop addons disabled on Android" FORCE)
set(WP_BUILD_TESTS OFF CACHE BOOL "Host tests disabled during cross-compile" FORCE)
set(WP_TLS_BACKEND "boringssl" CACHE STRING "Use BoringSSL on Android" FORCE)

include("${ANDROID_NDK}/build/cmake/android.toolchain.cmake")
