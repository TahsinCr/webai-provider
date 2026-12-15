include(CheckSymbolExists)
include(CMakePushCheckState)

find_package(Threads REQUIRED)
find_package(PkgConfig QUIET)

# --- Crypto / TLS backend (OpenSSL or BoringSSL) ---
if(WP_TLS_BACKEND STREQUAL "boringssl" AND DEFINED WP_BORINGSSL_ROOT)
    find_path(WP_CRYPTO_INCLUDE_DIR openssl/evp.h PATHS "${WP_BORINGSSL_ROOT}/include" NO_DEFAULT_PATH REQUIRED)
    find_library(WP_CRYPTO_LIBRARY crypto PATHS "${WP_BORINGSSL_ROOT}/lib" "${WP_BORINGSSL_ROOT}/lib64" NO_DEFAULT_PATH REQUIRED)
    add_library(wp::crypto UNKNOWN IMPORTED)
    set_target_properties(wp::crypto PROPERTIES
        IMPORTED_LOCATION "${WP_CRYPTO_LIBRARY}"
        INTERFACE_INCLUDE_DIRECTORIES "${WP_CRYPTO_INCLUDE_DIR}"
    )
else()
    find_package(OpenSSL REQUIRED Crypto)
    add_library(wp::crypto INTERFACE IMPORTED)
    target_link_libraries(wp::crypto INTERFACE OpenSSL::Crypto)
endif()

# --- libcurl / libcurl-impersonate ---
add_library(wp::curl INTERFACE IMPORTED)
if(DEFINED WP_CURL_IMPERSONATE_ROOT AND NOT WP_CURL_IMPERSONATE_ROOT STREQUAL "")
    find_path(WP_CURL_INCLUDE_DIR curl/curl.h PATHS "${WP_CURL_IMPERSONATE_ROOT}/include" NO_DEFAULT_PATH REQUIRED)
    find_library(WP_CURL_LIBRARY NAMES curl-impersonate curl PATHS "${WP_CURL_IMPERSONATE_ROOT}/lib" "${WP_CURL_IMPERSONATE_ROOT}/lib64" NO_DEFAULT_PATH REQUIRED)
    target_include_directories(wp::curl INTERFACE "${WP_CURL_INCLUDE_DIR}")
    target_link_libraries(wp::curl INTERFACE "${WP_CURL_LIBRARY}")
else()
    if(PkgConfig_FOUND)
        pkg_check_modules(PC_LIBCURL QUIET IMPORTED_TARGET libcurl)
    endif()
    if(TARGET PkgConfig::PC_LIBCURL)
        target_link_libraries(wp::curl INTERFACE PkgConfig::PC_LIBCURL)
    else()
        find_package(CURL REQUIRED)
        target_link_libraries(wp::curl INTERFACE CURL::libcurl)
    endif()
endif()

cmake_push_check_state(RESET)
get_target_property(_wp_curl_inc wp::curl INTERFACE_INCLUDE_DIRECTORIES)
get_target_property(_wp_curl_libs wp::curl INTERFACE_LINK_LIBRARIES)
if(_wp_curl_inc)
    set(CMAKE_REQUIRED_INCLUDES ${_wp_curl_inc})
endif()
if(_wp_curl_libs)
    set(CMAKE_REQUIRED_LIBRARIES ${_wp_curl_libs})
endif()
check_symbol_exists(curl_easy_impersonate "curl/curl.h" WP_HAVE_CURL_IMPERSONATE)
check_symbol_exists(curl_ws_send "curl/curl.h;curl/websockets.h" WP_HAVE_CURL_WEBSOCKETS)
cmake_pop_check_state()

set(WP_HAS_CURL_IMPERSONATE $<BOOL:${WP_HAVE_CURL_IMPERSONATE}>)
set(WP_HAS_CURL_WEBSOCKETS $<BOOL:${WP_HAVE_CURL_WEBSOCKETS}>)

# --- lz4 ---
find_path(WP_LZ4_INCLUDE_DIR NAMES lz4.h)
find_library(WP_LZ4_LIBRARY NAMES lz4)
if(NOT WP_LZ4_INCLUDE_DIR OR NOT WP_LZ4_LIBRARY)
    if(PkgConfig_FOUND)
        pkg_check_modules(PC_LZ4 REQUIRED IMPORTED_TARGET liblz4)
        add_library(wp::lz4 INTERFACE IMPORTED)
        target_link_libraries(wp::lz4 INTERFACE PkgConfig::PC_LZ4)
    else()
        message(FATAL_ERROR "liblz4 headers/library not found. Install liblz4-dev or set CMAKE_PREFIX_PATH.")
    endif()
else()
    add_library(wp::lz4 UNKNOWN IMPORTED)
    set_target_properties(wp::lz4 PROPERTIES
        IMPORTED_LOCATION "${WP_LZ4_LIBRARY}"
        INTERFACE_INCLUDE_DIRECTORIES "${WP_LZ4_INCLUDE_DIR}"
    )
endif()

# --- yyjson ---
find_path(WP_YYJSON_INCLUDE_DIR NAMES yyjson.h)
find_library(WP_YYJSON_LIBRARY NAMES yyjson)
if(WP_YYJSON_INCLUDE_DIR AND WP_YYJSON_LIBRARY)
    add_library(wp::yyjson UNKNOWN IMPORTED)
    set_target_properties(wp::yyjson PROPERTIES
        IMPORTED_LOCATION "${WP_YYJSON_LIBRARY}"
        INTERFACE_INCLUDE_DIRECTORIES "${WP_YYJSON_INCLUDE_DIR}"
    )
elseif(WP_ALLOW_FETCH_DEPS)
    include(FetchContent)
    set(YYJSON_BUILD_TESTS OFF CACHE BOOL "" FORCE)
    set(YYJSON_DISABLE_UTILS OFF CACHE BOOL "" FORCE)
    FetchContent_Declare(
        yyjson
        GIT_REPOSITORY https://github.com/ibireme/yyjson.git
        GIT_TAG 0.10.0
    )
    FetchContent_MakeAvailable(yyjson)
    add_library(wp::yyjson ALIAS yyjson)
else()
    message(FATAL_ERROR "yyjson not found on system. Install yyjson or configure with -DWP_ALLOW_FETCH_DEPS=ON.")
endif()

# --- Optional Desktop Addon Dependencies ---
if(WP_BUILD_ADDONS)
    find_package(SQLite3 REQUIRED)
    add_library(wp::sqlite3 INTERFACE IMPORTED)
    if(TARGET SQLite3::SQLite3)
        target_link_libraries(wp::sqlite3 INTERFACE SQLite3::SQLite3 ${CMAKE_DL_LIBS})
    elseif(TARGET SQLite::SQLite3)
        target_link_libraries(wp::sqlite3 INTERFACE SQLite::SQLite3 ${CMAKE_DL_LIBS})
    else()
        target_include_directories(wp::sqlite3 INTERFACE ${SQLite3_INCLUDE_DIRS})
        target_link_libraries(wp::sqlite3 INTERFACE ${SQLite3_LIBRARIES} ${CMAKE_DL_LIBS})
    endif()
endif()
