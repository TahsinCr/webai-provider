cmake_minimum_required(VERSION 3.22)

project(webaiprovider
    VERSION 3.0.1
    DESCRIPTION "Multi-language native core and C ABI for webai-provider"
    LANGUAGES C CXX
)

option(WP_BUILD_SHARED "Build shared library libwebaiprovider" ON)
option(WP_BUILD_STATIC "Build static library libwebaiprovider" ON)
option(WP_BUILD_TESTS "Build native C/C++ test binaries" ON)
option(WP_BUILD_BENCHMARKS "Build native C99 benchmark suite" ON)
option(WP_BUILD_ADDONS "Build optional desktop addon targets" OFF)
option(WP_ENABLE_SANITIZERS "Enable ASan and UBSan on supported compilers" OFF)
option(WP_ALLOW_FETCH_DEPS "Allow FetchContent fallback when optional deps are missing" OFF)
set(WP_TLS_BACKEND "openssl" CACHE STRING "Crypto/TLS backend (openssl or boringssl)")

set(CMAKE_POSITION_INDEPENDENT_CODE ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

include(cmake/CompilerFlags.cmake)
include(cmake/Dependencies.cmake)

set(WP_SENTINEL_SOURCES
    src/core/sentinel/base64.c
    src/core/sentinel/clock.c
    src/core/sentinel/fnv1a.c
    src/core/sentinel/pow.c
    src/core/sentinel/xor.c
)

set(WP_CORE_CXX_SOURCES
    src/core/abi_version.cpp
    src/core/memory.cpp
    src/core/error.cpp
    src/core/state_machine.cpp
    src/core/timing.cpp
    src/core/cookie_policy.cpp
    src/core/runtime.cpp
    src/core/account.cpp
    src/core/client.cpp
    src/core/sentinel_bridge.cpp
    src/core/sentinel/sentinel_vm.cpp
    src/core/audio/audio_pcm.cpp
    src/core/audio/s3_protobuf.cpp
    src/core/audio/speech_engines.cpp
    src/core/concurrency/cancel_token.cpp
    src/core/frames/sse_decoder.cpp
    src/core/frames/jspb_decoder.cpp
    src/core/compression/lz4_codec.cpp
    src/core/json/json.cpp
    src/core/transport/retry.cpp
    src/core/transport/network_policy.cpp
    src/core/transport/curl_transport.cpp
    src/core/transport/curl_websocket.cpp
    src/core/providers/common.cpp
    src/core/providers/chatgpt_provider.cpp
    src/core/providers/claude_provider.cpp
    src/core/providers/gemini_provider.cpp
    src/core/providers/grok_provider.cpp
    src/core/providers/factory.cpp
)

add_library(webaiprovider_obj OBJECT
    ${WP_SENTINEL_SOURCES}
    ${WP_CORE_CXX_SOURCES}
)

target_compile_definitions(webaiprovider_obj PRIVATE
    SENTINEL_STATIC=1
    WP_EXPORTS=1
    WP_HAS_CURL_IMPERSONATE=${WP_HAS_CURL_IMPERSONATE}
    WP_HAS_CURL_WEBSOCKETS=${WP_HAS_CURL_WEBSOCKETS}
)
target_include_directories(webaiprovider_obj
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src
        ${CMAKE_CURRENT_SOURCE_DIR}/src/core/sentinel
)
wp_apply_target_flags(webaiprovider_obj)
target_link_libraries(webaiprovider_obj PRIVATE
    wp::curl
    wp::lz4
    wp::yyjson
    wp::crypto
    Threads::Threads
)

if(WP_BUILD_STATIC)
    add_library(webaiprovider_static STATIC $<TARGET_OBJECTS:webaiprovider_obj>)
    set_target_properties(webaiprovider_static PROPERTIES OUTPUT_NAME webaiprovider)
    target_compile_definitions(webaiprovider_static PUBLIC WP_STATIC=1)
    target_include_directories(webaiprovider_static
        PUBLIC
            $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    )
    target_link_libraries(webaiprovider_static PUBLIC
        wp::curl
        wp::lz4
        wp::yyjson
        wp::crypto
        Threads::Threads
    )
    if(WIN32)
        target_link_libraries(webaiprovider_static PUBLIC ws2_32 crypt32)
    endif()
endif()

if(WP_BUILD_SHARED)
    add_library(webaiprovider_shared SHARED $<TARGET_OBJECTS:webaiprovider_obj>)
    set_target_properties(webaiprovider_shared PROPERTIES
        OUTPUT_NAME webaiprovider
        VERSION ${PROJECT_VERSION}
        SOVERSION 1
    )
    target_include_directories(webaiprovider_shared
        PUBLIC
            $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    )
    target_link_libraries(webaiprovider_shared PRIVATE
        wp::curl
        wp::lz4
        wp::yyjson
        wp::crypto
        Threads::Threads
    )
    if(WP_ENABLE_SANITIZERS AND NOT MSVC)
        target_link_options(webaiprovider_shared PRIVATE -fsanitize=address,undefined)
    endif()
endif()

if(WP_BUILD_TESTS AND WP_BUILD_STATIC)
    enable_testing()

    set(WP_TEST_UNDEF_NDEBUG $<$<BOOL:${MSVC}>:/UNDEBUG>$<$<NOT:$<BOOL:${MSVC}>>:-UNDEBUG>)

    add_executable(test_sentinel
        tests/test_sentinel.c
        ${WP_SENTINEL_SOURCES}
    )
    target_compile_definitions(test_sentinel PRIVATE
        SENTINEL_STATIC=1
        WP_FIXTURES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures"
    )
    target_include_directories(test_sentinel PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src/core/sentinel)
    wp_apply_target_flags(test_sentinel)
    target_compile_options(test_sentinel PRIVATE ${WP_TEST_UNDEF_NDEBUG})
    add_test(NAME sentinel_c99 COMMAND test_sentinel)

    add_executable(test_c_abi tests/test_c_abi.c)
    wp_apply_target_flags(test_c_abi)
    target_compile_options(test_c_abi PRIVATE ${WP_TEST_UNDEF_NDEBUG})
    target_link_libraries(test_c_abi PRIVATE webaiprovider_static)
    set_target_properties(test_c_abi PROPERTIES LINKER_LANGUAGE CXX)
    add_test(NAME core_c99_abi COMMAND test_c_abi)

    add_executable(test_cpp_core tests/test_cpp_core.cpp)
    target_include_directories(test_cpp_core PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
    target_compile_definitions(test_cpp_core PRIVATE WP_FIXTURES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures")
    wp_apply_target_flags(test_cpp_core)
    target_compile_options(test_cpp_core PRIVATE ${WP_TEST_UNDEF_NDEBUG})
    target_link_libraries(test_cpp_core PRIVATE webaiprovider_static)
    add_test(NAME core_cpp20 COMMAND test_cpp_core)

    add_executable(test_transport tests/test_transport.cpp)
    target_include_directories(test_transport PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
    wp_apply_target_flags(test_transport)
    target_compile_options(test_transport PRIVATE ${WP_TEST_UNDEF_NDEBUG})
    target_link_libraries(test_transport PRIVATE webaiprovider_static)
    add_test(NAME core_transport COMMAND test_transport)

    add_executable(test_providers tests/test_providers.cpp)
    target_include_directories(test_providers PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
    target_compile_definitions(test_providers PRIVATE WP_FIXTURES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures")
    wp_apply_target_flags(test_providers)
    target_compile_options(test_providers PRIVATE ${WP_TEST_UNDEF_NDEBUG})
    target_link_libraries(test_providers PRIVATE webaiprovider_static)
    add_test(NAME core_providers COMMAND test_providers)

    add_executable(test_sentinel_vm tests/test_sentinel_vm.cpp)
    target_include_directories(test_sentinel_vm PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
    wp_apply_target_flags(test_sentinel_vm)
    target_compile_options(test_sentinel_vm PRIVATE ${WP_TEST_UNDEF_NDEBUG})
    target_link_libraries(test_sentinel_vm PRIVATE webaiprovider_static)
    add_test(NAME core_sentinel_vm COMMAND test_sentinel_vm)

    add_executable(test_audio tests/test_audio.cpp)
    target_include_directories(test_audio PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src ${CMAKE_CURRENT_SOURCE_DIR}/src/core/sentinel)
    wp_apply_target_flags(test_audio)
    target_compile_options(test_audio PRIVATE ${WP_TEST_UNDEF_NDEBUG})
    target_link_libraries(test_audio PRIVATE webaiprovider_static)
    add_test(NAME core_audio COMMAND test_audio)
endif()

if(WP_BUILD_ADDONS)
    add_library(webaiprovider_browser_auth_obj OBJECT
        src/browser_auth/browser_auth.cpp
    )
    target_compile_definitions(webaiprovider_browser_auth_obj PRIVATE
        WP_EXPORTS=1
        WP_STATIC=1
    )
    target_include_directories(webaiprovider_browser_auth_obj
        PUBLIC
            $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/src
    )
    wp_apply_target_flags(webaiprovider_browser_auth_obj)
    target_link_libraries(webaiprovider_browser_auth_obj PRIVATE
        wp::sqlite3
        wp::yyjson
        wp::crypto
    )

    if(WP_BUILD_STATIC)
        add_library(webaiprovider_browser_auth_static STATIC
            $<TARGET_OBJECTS:webaiprovider_browser_auth_obj>
        )
        set_target_properties(webaiprovider_browser_auth_static PROPERTIES
            OUTPUT_NAME webaiprovider_browser_auth
        )
        target_compile_definitions(webaiprovider_browser_auth_static PUBLIC WP_STATIC=1)
        target_include_directories(webaiprovider_browser_auth_static
            PUBLIC
                $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        )
        target_link_libraries(webaiprovider_browser_auth_static PUBLIC
            webaiprovider_static
            wp::sqlite3
            wp::yyjson
            wp::crypto
        )
        if(WIN32)
            target_link_libraries(webaiprovider_browser_auth_static PUBLIC crypt32)
        endif()
    endif()

    if(WP_BUILD_SHARED AND TARGET webaiprovider_shared)
        add_library(webaiprovider_browser_auth_shared SHARED
            $<TARGET_OBJECTS:webaiprovider_browser_auth_obj>
        )
        set_target_properties(webaiprovider_browser_auth_shared PROPERTIES
            OUTPUT_NAME webaiprovider_browser_auth
            VERSION ${PROJECT_VERSION}
            SOVERSION 1
        )
        target_include_directories(webaiprovider_browser_auth_shared
            PUBLIC
                $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        )
        target_link_libraries(webaiprovider_browser_auth_shared PRIVATE
            webaiprovider_shared
            wp::sqlite3
            wp::yyjson
            wp::crypto
        )
        if(WIN32)
            target_link_libraries(webaiprovider_browser_auth_shared PRIVATE crypt32)
        endif()
        if(WP_ENABLE_SANITIZERS AND NOT MSVC)
            target_link_options(webaiprovider_browser_auth_shared PRIVATE -fsanitize=address,undefined)
        endif()
    endif()

    if(WP_BUILD_TESTS AND TARGET webaiprovider_browser_auth_static)
        add_executable(test_browser_auth tests/test_browser_auth.cpp)
        target_include_directories(test_browser_auth PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
        wp_apply_target_flags(test_browser_auth)
        target_compile_options(test_browser_auth PRIVATE ${WP_TEST_UNDEF_NDEBUG})
        target_link_libraries(test_browser_auth PRIVATE webaiprovider_browser_auth_static)
        add_test(NAME addon_browser_auth COMMAND test_browser_auth)
    endif()
endif()

if(WP_BUILD_BENCHMARKS AND WP_BUILD_STATIC)
    find_package(Threads REQUIRED)
    set(WP_BENCH_SOURCES
        benchmarks/main.c
        benchmarks/bench_common.c
        benchmarks/bench_core.c
        benchmarks/bench_transport.c
        benchmarks/bench_providers.c
        benchmarks/bench_concurrency.c
    )
    if(WP_BUILD_ADDONS AND TARGET webaiprovider_browser_auth_static)
        list(APPEND WP_BENCH_SOURCES benchmarks/bench_browser_auth.c)
    endif()
    add_executable(wp_benchmarks ${WP_BENCH_SOURCES})
    target_include_directories(wp_benchmarks PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/benchmarks)
    wp_apply_target_flags(wp_benchmarks)
    target_link_libraries(wp_benchmarks PRIVATE webaiprovider_static Threads::Threads)
    if(NOT MSVC)
        target_link_libraries(wp_benchmarks PRIVATE m)
    endif()
    if(WP_BUILD_ADDONS AND TARGET webaiprovider_browser_auth_static)
        target_compile_definitions(wp_benchmarks PRIVATE WP_HAS_BROWSER_AUTH=1)
        target_link_libraries(wp_benchmarks PRIVATE webaiprovider_browser_auth_static)
    endif()
    set_target_properties(wp_benchmarks PROPERTIES LINKER_LANGUAGE CXX)
    if(WP_BUILD_TESTS)
        add_test(NAME native_benchmarks_smoke COMMAND wp_benchmarks --quick)
    endif()
endif()
