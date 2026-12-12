cmake_minimum_required(VERSION 3.16)

project(AirSpool VERSION 0.1.0 LANGUAGES C CXX)

if(NOT WIN32)
    message(FATAL_ERROR "AirSpool currently supports Windows only.")
endif()

option(AIRSPOOL_BUILD_GUI "Build the wxWidgets configuration application" ON)
option(AIRSPOOL_BUILD_SERVICE "Build the Windows service executable" ON)
set(PDFIUM_ROOT "" CACHE PATH "PDFium binary package root")

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(MSVC)
    set(CMAKE_INSTALL_UCRT_LIBRARIES TRUE)
    include(InstallRequiredSystemLibraries)
endif()

add_compile_definitions(
    _WIN32_WINNT=0x0601
    WINVER=0x0601
    UNICODE
    _UNICODE
)

function(airspool_enable_warnings target_name)
    if(MSVC)
        target_compile_options(
            ${target_name} PRIVATE /W4 /permissive- /utf-8)
    endif()
endfunction()

function(airspool_copy_pdfium target_name)
    if(PDFIUM_ROOT)
        set(pdfium_dll "${PDFIUM_ROOT}/bin/pdfium.dll")
        if(NOT EXISTS "${pdfium_dll}")
            message(FATAL_ERROR "PDFIUM_ROOT does not contain bin/pdfium.dll")
        endif()
        add_custom_command(TARGET ${target_name} POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${pdfium_dll}"
                "$<TARGET_FILE_DIR:${target_name}>/pdfium.dll"
            VERBATIM
        )
    endif()
endfunction()

function(airspool_copy_msvc_runtime target_name)
    if(MSVC)
        foreach(runtime_library IN LISTS CMAKE_INSTALL_SYSTEM_RUNTIME_LIBS)
            add_custom_command(TARGET ${target_name} POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    "${runtime_library}"
                    "$<TARGET_FILE_DIR:${target_name}>"
                VERBATIM
            )
        endforeach()
    endif()
endfunction()

add_library(airspool-core STATIC
    src/core/control.cpp
    src/core/config.cpp
    src/core/ipp.cpp
    src/core/job_store.cpp
    src/core/logger.cpp
    src/windows/paths.cpp
    src/windows/printer.cpp
    src/windows/control_client.cpp
    src/windows/service_control.cpp
)

target_include_directories(airspool-core
    PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/include
)

target_link_libraries(airspool-core
    PRIVATE
        advapi32
        rpcrt4
        ole32
        oleaut32
        shell32
        winspool
)

airspool_enable_warnings(airspool-core)

add_library(airspool-render STATIC
    src/render/pdfium_renderer.cpp
    src/render/wic_renderer.cpp
    src/render/urf_renderer.cpp
    src/windows/gdi_print_job.cpp
)

target_include_directories(airspool-render
    PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/include
)

target_link_libraries(airspool-render
    PRIVATE
        airspool-core
        gdi32
        ole32
        windowscodecs
        winspool
)

airspool_enable_warnings(airspool-render)

add_library(airspool-mdns STATIC
    third_party/mdnsresponder/mDNSCore/DNSCommon.c
    third_party/mdnsresponder/mDNSCore/DNSDigest.c
    third_party/mdnsresponder/mDNSCore/mDNS.c
    third_party/mdnsresponder/mDNSCore/uDNS.c
    third_party/mdnsresponder/mDNSShared/DebugServices.c
    third_party/mdnsresponder/mDNSShared/GenLinkedList.c
    third_party/mdnsresponder/mDNSShared/mDNSDebug.c
    third_party/mdnsresponder/mDNSWindows/mDNSWin32.c
    third_party/mdnsresponder/mDNSWindows/Poll.c
    third_party/mdnsresponder/mDNSWindows/PosixCompat.c
    third_party/mdnsresponder/mDNSWindows/Secret.c
    third_party/mdnsresponder/mDNSWindows/SystemService/Firewall.cpp
    third_party/mdnsresponder/mDNSWindows/VisualStudioSupport.cpp
)

target_include_directories(airspool-mdns
    PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/third_party/mdnsresponder/mDNSCore
        ${CMAKE_CURRENT_SOURCE_DIR}/third_party/mdnsresponder/mDNSShared
        ${CMAKE_CURRENT_SOURCE_DIR}/third_party/mdnsresponder/mDNSShared/utilities
        ${CMAKE_CURRENT_SOURCE_DIR}/third_party/mdnsresponder/mDNSWindows
        ${CMAKE_CURRENT_SOURCE_DIR}/third_party/mdnsresponder/mDNSWindows/SystemService
)

target_compile_definitions(airspool-mdns
    PRIVATE
        DEBUG=0
        MDNS_DEBUGMSGS=0
        TARGET_OS_WIN32
        USE_TCP_LOOPBACK
        PLATFORM_NO_STRSEP
        PLATFORM_NO_EPIPE
        PLATFORM_NO_RLIMIT
        WIN32_LEAN_AND_MEAN
        _CRT_SECURE_NO_DEPRECATE
        _CRT_SECURE_CPP_OVERLOAD_STANDARD_NAMES=1
        _WINSOCK_DEPRECATED_NO_WARNINGS
)

if(MSVC)
    target_compile_options(airspool-mdns PRIVATE /W0 /utf-8)
endif()

target_link_libraries(airspool-mdns
    PUBLIC
        crypt32
        iphlpapi
        netapi32
        powrprof
        ws2_32
)

add_library(airspool-runtime STATIC
    src/core/runtime.cpp
    src/net/embedded_discovery.cpp
    src/net/http_server.cpp
)

target_include_directories(airspool-runtime
    PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/include
)

target_link_libraries(airspool-runtime
    PRIVATE
        airspool-core
        airspool-mdns
        airspool-render
        ws2_32
)

airspool_enable_warnings(airspool-runtime)

if(AIRSPOOL_BUILD_SERVICE)
    add_library(airspool-service-support STATIC
        src/service/service_runtime.cpp
        src/windows/control_pipe.cpp
    )

    target_link_libraries(airspool-service-support
        PUBLIC
            airspool-core
            airspool-runtime
        PRIVATE
            advapi32
    )

    airspool_enable_warnings(airspool-service-support)

    add_executable(airspool-service
        src/service/main.cpp
        src/windows/service_host.cpp
    )

    target_link_libraries(airspool-service
        PRIVATE
            airspool-service-support
    )

    airspool_enable_warnings(airspool-service)

    set_target_properties(airspool-service PROPERTIES
        OUTPUT_NAME AirSpoolService
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}"
    )

    airspool_copy_pdfium(airspool-service)
    airspool_copy_msvc_runtime(airspool-service)
endif()

if(AIRSPOOL_BUILD_GUI)
    add_executable(airspool-service-control WIN32
        src/service_control/main.cpp
    )

    target_link_libraries(airspool-service-control
        PRIVATE
            airspool-core
    )

    airspool_enable_warnings(airspool-service-control)

    set_target_properties(airspool-service-control PROPERTIES
        OUTPUT_NAME AirSpoolServiceControl
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}"
    )
    airspool_copy_msvc_runtime(airspool-service-control)

    add_subdirectory(src/gui)
endif()

include(CTest)
if(BUILD_TESTING)
    add_subdirectory(tests)
endif()
