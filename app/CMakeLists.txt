cmake_minimum_required(VERSION 3.10)

project(luckfox_ai_security LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Third-party include dirs
set(THIRD_PARTY_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../third_party")

add_executable(security-terminal
    src/main.cpp
    src/config.cpp
    src/runtime.cpp
    src/image_source.cpp
    src/detector.cpp
    src/alarm.cpp
    src/streamer.cpp
)

target_include_directories(security-terminal PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/include
    ${THIRD_PARTY_DIR}/rknn/include
    ${THIRD_PARTY_DIR}/stb
)

# Detect host vs cross-compile
if(CMAKE_CROSSCOMPILING)
    # RV1106 / ARM cross-compile — link real RKNN
    target_compile_definitions(security-terminal PRIVATE USE_RKNN USE_RKMPI)
    set_target_properties(security-terminal PROPERTIES
        BUILD_RPATH "\$ORIGIN/../lib"
        INSTALL_RPATH "\$ORIGIN/../lib"
    )

    set(LUCKFOX_THIRD_LIBS_ROOT "$ENV{HOME}/luckfox-pico/project/app/component/third_libs")
    if(DEFINED ENV{LUCKFOX_THIRD_LIBS_ROOT})
        set(LUCKFOX_THIRD_LIBS_ROOT "$ENV{LUCKFOX_THIRD_LIBS_ROOT}")
    endif()
    set(LUCKFOX_RKAIQ_ROOT "$ENV{HOME}/luckfox-pico/media/isp/release_camera_engine_rkaiq_rv1106_arm-rockchip830-linux-uclibcgnueabihf")
    if(DEFINED ENV{LUCKFOX_RKAIQ_ROOT})
        set(LUCKFOX_RKAIQ_ROOT "$ENV{LUCKFOX_RKAIQ_ROOT}")
    endif()

    target_link_directories(security-terminal PRIVATE
        ${THIRD_PARTY_DIR}/rknn/lib
        ${LUCKFOX_THIRD_LIBS_ROOT}/lib/arm-rockchip830-linux-uclibcgnueabihf
        ${THIRD_PARTY_DIR}/rockit/lib
        ${THIRD_PARTY_DIR}/mpp/lib
        ${THIRD_PARTY_DIR}/rtsp/lib
        ${LUCKFOX_RKAIQ_ROOT}/lib
    )
    target_include_directories(security-terminal PRIVATE
        ${LUCKFOX_THIRD_LIBS_ROOT}/include/libjpeg9
        ${THIRD_PARTY_DIR}/rockit/include/rockit/mpi
        ${THIRD_PARTY_DIR}/rtsp/include
        ${LUCKFOX_RKAIQ_ROOT}/include/rkaiq
        ${LUCKFOX_RKAIQ_ROOT}/include/rkaiq/algos
        ${LUCKFOX_RKAIQ_ROOT}/include/rkaiq/common
        ${LUCKFOX_RKAIQ_ROOT}/include/rkaiq/iq_parser
        ${LUCKFOX_RKAIQ_ROOT}/include/rkaiq/iq_parser_v2
        ${LUCKFOX_RKAIQ_ROOT}/include/rkaiq/xcore
        ${LUCKFOX_RKAIQ_ROOT}/include/rkaiq/uAPI2
    )
    target_link_libraries(security-terminal PRIVATE
        rknnmrt
        rtsp
        rockit
        rockchip_mpp
        rkaiq
        rga
        jpeg
        pthread
    )
    message(STATUS "RKNN: ENABLED (cross-compile → links librknnmrt)")
else()
    # Host build — no NPU, compiles stubs only
    find_package(JPEG REQUIRED)
    target_include_directories(security-terminal PRIVATE ${JPEG_INCLUDE_DIRS})
    target_link_libraries(security-terminal PRIVATE dl pthread ${JPEG_LIBRARIES})
    message(STATUS "RKNN: disabled (host build, stubs only)")
endif()
