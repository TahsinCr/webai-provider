function(wp_apply_target_flags target)
    if(MSVC)
        target_compile_definitions(${target} PRIVATE
            WIN32_LEAN_AND_MEAN
            NOMINMAX
            _CRT_SECURE_NO_WARNINGS
        )
        target_compile_options(${target} PRIVATE
            /W4 /WX /permissive-
            $<$<COMPILE_LANGUAGE:C>:/std:c11>
            $<$<COMPILE_LANGUAGE:CXX>:/std:c++20 /EHsc>
        )
    else()
        target_compile_options(${target} PRIVATE
            -Wall -Wextra -Werror
            $<$<COMPILE_LANGUAGE:C>:-std=c99 -pedantic>
            $<$<COMPILE_LANGUAGE:CXX>:-std=c++20>
        )
        if(NOT WIN32)
            target_compile_options(${target} PRIVATE -fvisibility=hidden)
            target_compile_options(${target} PRIVATE $<$<COMPILE_LANGUAGE:CXX>:-fvisibility-inlines-hidden>)
        endif()
        if(WP_ENABLE_SANITIZERS)
            target_compile_options(${target} PRIVATE -fsanitize=address,undefined -fno-omit-frame-pointer)
            target_link_options(${target} PRIVATE -fsanitize=address,undefined)
        endif()
    endif()
endfunction()
