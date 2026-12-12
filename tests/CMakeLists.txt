add_executable(airspool-core-tests
    printer_backend_test.cpp
)

target_link_libraries(airspool-core-tests
    PRIVATE
        airspool-core
)

airspool_enable_warnings(airspool-core-tests)

add_test(
    NAME printer-backend
    COMMAND airspool-core-tests
)

add_executable(airspool-config-tests
    config_logger_test.cpp
)

target_link_libraries(airspool-config-tests
    PRIVATE
        airspool-core
)

airspool_enable_warnings(airspool-config-tests)

add_test(
    NAME config-logger
    COMMAND airspool-config-tests
)

add_executable(airspool-http-tests
    http_server_test.cpp
)

target_link_libraries(airspool-http-tests
    PRIVATE
        airspool-runtime
)

airspool_enable_warnings(airspool-http-tests)

add_test(
    NAME http-server
    COMMAND airspool-http-tests
)

add_executable(airspool-ipp-tests
    ipp_codec_test.cpp
)

target_link_libraries(airspool-ipp-tests
    PRIVATE
        airspool-core
)

airspool_enable_warnings(airspool-ipp-tests)

add_test(
    NAME ipp-codec
    COMMAND airspool-ipp-tests
)

add_executable(airspool-virtual-printer-tests
    virtual_printer_test.cpp
)

target_link_libraries(airspool-virtual-printer-tests
    PRIVATE
        airspool-runtime
)

airspool_enable_warnings(airspool-virtual-printer-tests)

add_test(
    NAME virtual-printer
    COMMAND airspool-virtual-printer-tests
)

add_executable(airspool-discovery-tests
    discovery_test.cpp
)

target_link_libraries(airspool-discovery-tests
    PRIVATE
        airspool-runtime
)

airspool_enable_warnings(airspool-discovery-tests)

add_test(
    NAME discovery
    COMMAND airspool-discovery-tests
)

add_executable(airspool-job-store-tests
    job_store_test.cpp
)

target_link_libraries(airspool-job-store-tests
    PRIVATE
        airspool-core
)

airspool_enable_warnings(airspool-job-store-tests)

add_test(
    NAME job-store
    COMMAND airspool-job-store-tests
)

add_executable(airspool-render-tests
    render_test.cpp
)

target_link_libraries(airspool-render-tests
    PRIVATE
        airspool-render
)

airspool_enable_warnings(airspool-render-tests)

add_test(
    NAME render
    COMMAND airspool-render-tests
)

add_executable(airspool-pdfium-tests
    pdfium_test.cpp
)

target_link_libraries(airspool-pdfium-tests
    PRIVATE
        airspool-render
)

airspool_enable_warnings(airspool-pdfium-tests)

add_test(
    NAME pdfium
    COMMAND airspool-pdfium-tests
)

add_executable(airspool-control-tests
    control_test.cpp
)

target_link_libraries(airspool-control-tests
    PRIVATE
        airspool-core
)

airspool_enable_warnings(airspool-control-tests)

add_test(
    NAME control
    COMMAND airspool-control-tests
)

if(TARGET airspool-service-support)
    add_executable(airspool-service-ipc-tests
        service_ipc_test.cpp
    )

    target_link_libraries(airspool-service-ipc-tests
        PRIVATE
            airspool-service-support
    )

    airspool_enable_warnings(airspool-service-ipc-tests)

    add_test(
        NAME service-ipc
        COMMAND airspool-service-ipc-tests
    )
endif()

add_executable(airspool-urf-tests
    urf_test.cpp
)

target_link_libraries(airspool-urf-tests
    PRIVATE
        airspool-render
)

airspool_enable_warnings(airspool-urf-tests)

add_test(
    NAME urf
    COMMAND airspool-urf-tests
)

airspool_copy_pdfium(airspool-virtual-printer-tests)
airspool_copy_pdfium(airspool-render-tests)
airspool_copy_pdfium(airspool-pdfium-tests)
