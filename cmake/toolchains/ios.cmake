# Reusable CMake toolchain file for Apple iOS (device & simulator) cross-compilation.
# Usage:
#   cmake -B build/ios-arm64 -DCMAKE_TOOLCHAIN_FILE=cmake/toolchains/ios.cmake \
#     -DWP_IOS_SDK=iphoneos -DWP_CURL_IMPERSONATE_ROOT=/path/to/ios-curl \
#     -DWP_BORINGSSL_ROOT=/path/to/ios-boringssl

set(CMAKE_SYSTEM_NAME iOS)
set(WP_IOS_SDK "iphoneos" CACHE STRING "iOS SDK: iphoneos or iphonesimulator")
set(CMAKE_OSX_SYSROOT "${WP_IOS_SDK}")
if(WP_IOS_SDK STREQUAL "iphonesimulator")
    set(CMAKE_OSX_ARCHITECTURES "arm64;x86_64" CACHE STRING "iOS simulator architectures")
else()
    set(CMAKE_OSX_ARCHITECTURES "arm64" CACHE STRING "iOS device architecture")
endif()
set(CMAKE_OSX_DEPLOYMENT_TARGET "15.0" CACHE STRING "Minimum iOS version")

set(WP_BUILD_ADDONS OFF CACHE BOOL "Desktop addons disabled on iOS" FORCE)
set(WP_BUILD_TESTS OFF CACHE BOOL "Host tests disabled during cross-compile" FORCE)
set(WP_BUILD_SHARED OFF CACHE BOOL "Static library preferred for iOS XCFramework packaging" FORCE)
set(WP_TLS_BACKEND "boringssl" CACHE STRING "Use BoringSSL on iOS" FORCE)
