find_package(wxWidgets 3.2 REQUIRED COMPONENTS core base)

add_executable(airspool-gui WIN32
    app.cpp
    app.rc
    main_frame.cpp
    main_frame.hpp
)

target_include_directories(airspool-gui
    BEFORE PRIVATE
        ${wxWidgets_INCLUDE_DIRS}
)

target_compile_definitions(airspool-gui
    PRIVATE
        _CRT_SECURE_NO_WARNINGS
        AIRSPOOL_VERSION="${PROJECT_VERSION}"
        ${wxWidgets_DEFINITIONS}
        $<$<CONFIG:Debug>:${wxWidgets_DEFINITIONS_DEBUG}>
)

target_compile_options(airspool-gui
    PRIVATE
        ${wxWidgets_CXX_FLAGS}
)

target_link_directories(airspool-gui
    PRIVATE
        ${wxWidgets_LIBRARY_DIRS}
)

target_link_libraries(airspool-gui
    PRIVATE
        airspool-core
        ${wxWidgets_LIBRARIES}
)

if(MSVC)
    target_link_options(airspool-gui PRIVATE /MANIFEST:NO)
endif()

airspool_enable_warnings(airspool-gui)

set_target_properties(airspool-gui PROPERTIES
    OUTPUT_NAME AirSpool
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}"
)

airspool_copy_msvc_runtime(airspool-gui)

add_dependencies(airspool-gui airspool-service-control)
