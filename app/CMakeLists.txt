cmake_minimum_required(VERSION 3.10)

project(luckfox_ai_security LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Third-party include dirs (always available)
set(THIRD_PARTY_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../third_party")

add_executable(security-terminal
    src/main.cpp
    src/config.cpp
    src/runtime.cpp
    src/image_source.cpp
    src/detector.cpp
    src/alarm.cpp
)

target_include_directories(security-terminal PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/include
    ${THIRD_PARTY_DIR}/rknn/include
    ${THIRD_PARTY_DIR}/stb
)

# Detect host vs cross-compile
if(CMAKE_CROSSCOMPILING)
    # RV1106 / ARM cross-compile — enable real RKNN
    target_compile_definitions(security-terminal PRIVATE USE_RKNN)

    target_link_directories(security-terminal PRIVATE
        ${THIRD_PARTY_DIR}/rknn/lib
    )
    target_link_libraries(security-terminal PRIVATE rknnmrt)
    message(STATUS "RKNN: ENABLED (cross-compile → links librknnmrt)")
else()
    # Host build — no NPU, compile stubs only
    target_link_libraries(security-terminal PRIVATE dl)
    message(STATUS "RKNN: disabled (host build, stubs only)")
endif()
