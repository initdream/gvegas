cmake_minimum_required(VERSION 3.10)

if(NOT CMAKE_C_FLAGS MATCHES "(^| )-m32( |$)")
    set(CMAKE_C_FLAGS "${CMAKE_C_FLAGS} -m32")
endif()
if(NOT CMAKE_CXX_FLAGS MATCHES "(^| )-m32( |$)")
    set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -m32")
endif()
if(NOT CMAKE_EXE_LINKER_FLAGS MATCHES "(^| )-m32( |$)")
    set(CMAKE_EXE_LINKER_FLAGS "${CMAKE_EXE_LINKER_FLAGS} -m32")
endif()

project(gvegas C CXX)

set(CMAKE_C_STANDARD 11)
set(CMAKE_CXX_STANDARD 14)

set(PORT_NAME "gvegas")

option(GV_WITH_IAP "Build the offline store shim (requires generated src/iap_products.h)" ON)
option(GV_GLOT_TAP "Build GLOTv3 telemetry tap + DNS redirection (GV_GLOT_REDIRECT)" OFF)
option(GV_KB_MOUSE "Build native keyboard + mouse capture input" OFF)
if(GV_WITH_IAP AND NOT EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/src/iap_products.h)
    message(WARNING "src/iap_products.h not found: building without the store. "
                    "Run tools/regen_data.py on the game data to generate it.")
    set(GV_WITH_IAP OFF)
endif()

set(CORE_SRC
    ${CMAKE_CURRENT_SOURCE_DIR}/src/main.c
    ${CMAKE_CURRENT_SOURCE_DIR}/src/patches.c
    ${CMAKE_CURRENT_SOURCE_DIR}/src/so_util.c
    ${CMAKE_CURRENT_SOURCE_DIR}/src/imports.c
    ${CMAKE_CURRENT_SOURCE_DIR}/src/egl_shim.c
    ${CMAKE_CURRENT_SOURCE_DIR}/src/opensles_shim.c
    ${CMAKE_CURRENT_SOURCE_DIR}/src/pthread_bridge.c
    ${CMAKE_CURRENT_SOURCE_DIR}/src/jni_shim.c
    ${CMAKE_CURRENT_SOURCE_DIR}/src/mouse.c
    ${CMAKE_CURRENT_SOURCE_DIR}/src/keyboard.c
    ${CMAKE_CURRENT_SOURCE_DIR}/src/util.c
)

if(GV_WITH_IAP)
    list(APPEND CORE_SRC ${CMAKE_CURRENT_SOURCE_DIR}/src/iap_shim.c)
else()
    list(APPEND CORE_SRC ${CMAKE_CURRENT_SOURCE_DIR}/src/iap_shim_stub.c)
endif()

add_executable(${PORT_NAME} ${CORE_SRC})

if(GV_GLOT_TAP)
    target_compile_definitions(${PORT_NAME} PRIVATE GV_GLOT_TAP=1)
endif()

if(GV_KB_MOUSE)
    target_compile_definitions(${PORT_NAME} PRIVATE GV_KB_MOUSE=1)
endif()

set_target_properties(${PORT_NAME} PROPERTIES ENABLE_EXPORTS TRUE)

target_include_directories(${PORT_NAME} PRIVATE src)

target_link_libraries(${PORT_NAME} PRIVATE
    SDL2
    EGL
    GLESv2
    openal
    mpg123
    m
    pthread
    dl
    gcc_s
    stdc++
)
