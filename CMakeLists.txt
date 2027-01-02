cmake_minimum_required(VERSION 3.22)

project(webaiprovider
    VERSION 3.3.7
    DESCRIPTION "Multi-language native core and C ABI for webai-provider"
    LANGUAGES C CXX
)

option(WP_BUILD_SHARED "Build shared library libwebaiprovider" ON)
option(WP_BUILD_STATIC "Build static library libwebaiprovider" ON)
option(WP_BUILD_TESTS "Build native C/C++ test binaries" ON)
option(WP_BUILD_BENCHMARKS "Build native C99 benchmark suite" ON)
option(WP_BUILD_LIVE_TOOLS "Build native live test & VCR replay tools" ON)
option(WP_BUILD_ADDONS "Build optional desktop addon targets" OFF)
option(WP_ENABLE_SANITIZERS "Enable ASan and UBSan on supported compilers" OFF)
option(WP_ALLOW_FETCH_DEPS "Allow FetchContent fallback when optional deps are missing" OFF)
set(WP_TLS_BACKEND "openssl" CACHE STRING "Crypto/TLS backend (openssl or boringssl)")

set(CMAKE_POSITION_INDEPENDENT_CODE ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

include(cmake/CompilerFlags.cmake)
include(cmake/Dependencies.cmake)

set(WP_SENTINEL_SOURCES
    src/sentinel/base64.c
    src/sentinel/clock.c
    src/sentinel/fnv1a.c
    src/sentinel/pow.c
    src/sentinel/xor.c
)

set(WP_CORE_CXX_SOURCES
    src/abi_version.cpp
    src/memory.cpp
    src/error.cpp
    src/state_machine.cpp
    src/timing.cpp
    src/cookie_policy.cpp
    src/runtime.cpp
    src/account.cpp
    src/client.cpp
    src/details.cpp
    src/models_resolver.cpp
    src/store.cpp
    src/pager.cpp
    src/operation.cpp
    src/async/reactor.cpp
    src/async/dns_resolver.cpp
    src/sentinel_bridge.cpp
    src/sentinel/sentinel_vm.cpp
    src/audio/audio_pcm.cpp
    src/audio/s3_protobuf.cpp
    src/audio/speech_engines.cpp
    src/concurrency/cancel_token.cpp
    src/frames/sse_decoder.cpp
    src/frames/jspb_decoder.cpp
    src/compression/lz4_codec.cpp
    src/json/json.cpp
    src/transport/retry.cpp
    src/transport/network_policy.cpp
    src/transport/tap_recorder.cpp
    src/transport/curl_transport.cpp
    src/transport/curl_websocket.cpp
    src/providers/common.cpp
    src/providers/chatgpt_provider.cpp
    src/providers/claude_provider.cpp
    src/providers/gemini_provider.cpp
    src/providers/grok_provider.cpp
    src/providers/factory.cpp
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
        ${CMAKE_CURRENT_SOURCE_DIR}/src/sentinel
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
    set(wp_abi_header "${CMAKE_CURRENT_SOURCE_DIR}/include/webaiprovider/abi.h")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${wp_abi_header}")
    file(STRINGS "${wp_abi_header}" wp_major_line REGEX "^#define WP_ABI_VERSION_MAJOR [0-9]+u$")
    string(REGEX MATCH "[0-9]+" wp_abi_major "${wp_major_line}")
    if(wp_abi_major STREQUAL "")
        message(FATAL_ERROR "Missing core ABI major in ${wp_abi_header}")
    endif()
    add_library(webaiprovider_shared SHARED $<TARGET_OBJECTS:webaiprovider_obj>)
    set_target_properties(webaiprovider_shared PROPERTIES
        OUTPUT_NAME webaiprovider
        VERSION ${PROJECT_VERSION}
        SOVERSION "${wp_abi_major}"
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

include(GNUInstallDirs)
foreach(core_target IN ITEMS webaiprovider_static webaiprovider_shared)
    if(TARGET ${core_target})
        install(TARGETS ${core_target}
            ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
            LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
            RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
    endif()
endforeach()
if(WP_BUILD_STATIC OR WP_BUILD_SHARED)
    install(DIRECTORY include/webaiprovider DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
        PATTERN "browser_auth.h" EXCLUDE)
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
    target_include_directories(test_sentinel PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src/sentinel)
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
    target_include_directories(test_audio PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src ${CMAKE_CURRENT_SOURCE_DIR}/src/sentinel)
    wp_apply_target_flags(test_audio)
    target_compile_options(test_audio PRIVATE ${WP_TEST_UNDEF_NDEBUG})
    target_link_libraries(test_audio PRIVATE webaiprovider_static)
    add_test(NAME core_audio COMMAND test_audio)

    add_executable(test_core_engines tests/test_core_engines.cpp)
    target_include_directories(test_core_engines PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
    target_compile_definitions(test_core_engines PRIVATE WP_FIXTURES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures")
    wp_apply_target_flags(test_core_engines)
    target_compile_options(test_core_engines PRIVATE ${WP_TEST_UNDEF_NDEBUG})
    target_link_libraries(test_core_engines PRIVATE webaiprovider_static)
    add_test(NAME core_engines COMMAND test_core_engines)

    add_executable(test_reactor tests/test_reactor.cpp)
    target_include_directories(test_reactor PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
    wp_apply_target_flags(test_reactor)
    target_compile_options(test_reactor PRIVATE ${WP_TEST_UNDEF_NDEBUG})
    target_link_libraries(test_reactor PRIVATE webaiprovider_static)
    add_test(NAME core_reactor COMMAND test_reactor)

    add_executable(test_operation tests/test_operation.cpp)
    target_include_directories(test_operation PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
    wp_apply_target_flags(test_operation)
    target_compile_options(test_operation PRIVATE ${WP_TEST_UNDEF_NDEBUG})
    target_link_libraries(test_operation PRIVATE webaiprovider_static)
    add_test(NAME core_operation COMMAND test_operation)
endif()

if(WP_BUILD_ADDONS)
    add_library(webaiprovider_browser_auth_obj OBJECT
        src/browser_auth.cpp
    )
    target_compile_definitions(webaiprovider_browser_auth_obj PRIVATE
        WP_EXPORTS=1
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
            target_link_libraries(webaiprovider_browser_auth_static PUBLIC crypt32 advapi32 ws2_32)
        endif()
    endif()

    if(WP_BUILD_SHARED AND TARGET webaiprovider_shared)
        add_library(webaiprovider_browser_auth_shared SHARED
            $<TARGET_OBJECTS:webaiprovider_browser_auth_obj>
        )
        set_target_properties(webaiprovider_browser_auth_shared PROPERTIES
            OUTPUT_NAME webaiprovider_browser_auth
            VERSION ${PROJECT_VERSION}
            SOVERSION 2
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
            target_link_libraries(webaiprovider_browser_auth_shared PRIVATE crypt32 advapi32 ws2_32)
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

if(WP_BUILD_LIVE_TOOLS AND WP_BUILD_STATIC AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tools/live_tests/c_live_runner/main.cpp")
    find_package(Threads REQUIRED)
    set(WP_LIVE_COMMON_SOURCES
        tools/live_tests/common/credentials.cpp
        tools/live_tests/common/journal.cpp
        tools/live_tests/common/report.cpp
    )

    add_executable(wp_live_tests
        ${WP_LIVE_COMMON_SOURCES}
        tools/live_tests/c_live_runner/scenarios.cpp
        tools/live_tests/c_live_runner/main.cpp
    )
    target_include_directories(wp_live_tests PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src
        ${CMAKE_CURRENT_SOURCE_DIR}/tools/live_tests/common
    )
    target_compile_definitions(wp_live_tests PRIVATE
        WP_REPO_ROOT="${CMAKE_CURRENT_SOURCE_DIR}"
    )
    wp_apply_target_flags(wp_live_tests)
    target_link_libraries(wp_live_tests PRIVATE
        webaiprovider_static
        wp::yyjson
        wp::crypto
        Threads::Threads
    )
    if(WP_BUILD_ADDONS AND TARGET webaiprovider_browser_auth_static)
        target_compile_definitions(wp_live_tests PRIVATE WP_HAS_BROWSER_AUTH=1)
        target_link_libraries(wp_live_tests PRIVATE webaiprovider_browser_auth_static)
    endif()

    add_executable(wp_replay_server
        tools/live_tests/replay_server/matcher.cpp
        tools/live_tests/replay_server/http_ws_server.cpp
        tools/live_tests/replay_server/main.cpp
    )
    target_include_directories(wp_replay_server PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src
        ${CMAKE_CURRENT_SOURCE_DIR}/tools/live_tests/common
    )
    wp_apply_target_flags(wp_replay_server)
    target_link_libraries(wp_replay_server PRIVATE
        webaiprovider_static
        wp::yyjson
        wp::crypto
        Threads::Threads
    )

    add_executable(wp_api_parity_c
        tools/live_tests/parity/c_parity/main.cpp
        tools/live_tests/common/credentials.cpp
    )
    target_include_directories(wp_api_parity_c PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src
        ${CMAKE_CURRENT_SOURCE_DIR}/tools/live_tests/common
    )
    wp_apply_target_flags(wp_api_parity_c)
    target_link_libraries(wp_api_parity_c PRIVATE
        webaiprovider_static
        wp::yyjson
        wp::crypto
        Threads::Threads
    )
endif()
