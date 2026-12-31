# SPDX-License-Identifier: MIT. Copyright (c) 2026 LayerFirst CAD Contributors.
# Links the STEP converter for browsers: main.cpp (or an object file made from it) with OpenCASCADE.
# Run through build.mjs. Nothing here refers to any other program.
cmake_minimum_required(VERSION 3.20)
project(StepConverterWeb LANGUAGES CXX)
if(NOT EMSCRIPTEN)
    message(FATAL_ERROR "Configure this folder through build.mjs.")
endif()
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

set(OCCT_PREFIX "" CACHE PATH "Folder OpenCASCADE was installed to")
set(JSON_INCLUDE "" CACHE PATH "Folder that holds nlohmann/json.hpp")
set(STEP_OBJECT "" CACHE FILEPATH "Compiled converter. Empty: compile main.cpp")

if(STEP_OBJECT)
    set_source_files_properties("${STEP_OBJECT}" PROPERTIES EXTERNAL_OBJECT TRUE GENERATED TRUE)
    add_executable(step "${STEP_OBJECT}")
    set_target_properties(step PROPERTIES LINKER_LANGUAGE CXX)
else()
    add_executable(step "${CMAKE_CURRENT_SOURCE_DIR}/../main.cpp")
    include(../stl2step.cmake)
    add_trueform(step "${JSON_INCLUDE}")
    target_include_directories(step PRIVATE "${OCCT_PREFIX}/include/opencascade" "${JSON_INCLUDE}")
    target_compile_options(step PRIVATE -O2 -fwasm-exceptions -Wno-deprecated-declarations)
endif()

file(GLOB OCCT_LIBS "${OCCT_PREFIX}/lib/*.a")
if(NOT OCCT_LIBS)
    message(FATAL_ERROR "No OpenCASCADE libraries in ${OCCT_PREFIX}/lib")
endif()
target_link_libraries(step PRIVATE -Wl,--start-group ${OCCT_LIBS} -Wl,--end-group)
# Running out of memory must end the whole program. Without this OpenCASCADE can lose a solid and still report success.
target_link_options(step PRIVATE
    -O2 -fwasm-exceptions -sABORTING_MALLOC=1
    -sMODULARIZE=1 -sEXPORT_ES6=1 -sEXPORT_NAME=createStep
    -sENVIRONMENT=worker,node -sINVOKE_RUN=0 -sEXIT_RUNTIME=0 -sFORCE_FILESYSTEM=1
    -sALLOW_MEMORY_GROWTH=1 -sINITIAL_MEMORY=67108864 -sMAXIMUM_MEMORY=2147483648 -sSTACK_SIZE=8388608
    -sEXPORTED_RUNTIME_METHODS=FS,callMain)
set_target_properties(step PROPERTIES SUFFIX ".mjs")
