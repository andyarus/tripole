cmake_minimum_required(VERSION 3.22)
if(NOT DEFINED CMAKE_TOOLCHAIN_FILE)
    set(CMAKE_TOOLCHAIN_FILE "${CMAKE_CURRENT_SOURCE_DIR}/arm-none-eabi.cmake")
endif()
project(tripole_firmware VERSION 0.4.0 LANGUAGES C)
set(CMAKE_C_STANDARD 11)
set(CMAKE_C_EXTENSIONS OFF)
set(CMAKE_C_STANDARD_REQUIRED ON)
find_program(ARM_OBJCOPY arm-none-eabi-objcopy REQUIRED)
find_package(Python3 3.10 COMPONENTS Interpreter REQUIRED)

set(FREERTOS_KERNEL_DIR "" CACHE PATH "Local checkout of FreeRTOS-Kernel V11.1.0")
if(NOT FREERTOS_KERNEL_DIR)
    include(FetchContent)
    if(POLICY CMP0135)
        cmake_policy(SET CMP0135 NEW)
    endif()
    FetchContent_Declare(kernel
        URL https://codeload.github.com/FreeRTOS/FreeRTOS-Kernel/tar.gz/refs/tags/V11.1.0
        URL_HASH SHA256=0e21928b3bcc4f9bcaf7333fb1c8c0299d97e2ec9e13e3faa2c5a7ac8a3bc573
        SOURCE_SUBDIR unused
    )
    FetchContent_MakeAvailable(kernel)
    set(FREERTOS_KERNEL_DIR "${kernel_SOURCE_DIR}")
endif()
set(rtos "${FREERTOS_KERNEL_DIR}")
configure_file("${rtos}/LICENSE.md" "${CMAKE_CURRENT_BINARY_DIR}/FreeRTOS-LICENSE.md" COPYONLY)
file(STRINGS "${rtos}/include/task.h" version_line REGEX "define[ \t]+tskKERNEL_VERSION_NUMBER[ \t]+.*V11[.]1[.]0")
if(NOT version_line)
    message(FATAL_ERROR "Require FreeRTOS-Kernel V11.1.0")
endif()

set(port "${rtos}/portable/GCC/ARM_CM3")
set(ldscript "${CMAKE_CURRENT_SOURCE_DIR}/platform/lm3s6965.ld")
set(out "${CMAKE_CURRENT_BINARY_DIR}")
add_library(freertos STATIC
    "${rtos}/tasks.c" "${rtos}/list.c" "${rtos}/queue.c" "${rtos}/timers.c" "${port}/port.c"
)
target_include_directories(freertos SYSTEM PUBLIC "${rtos}/include" "${port}")
target_include_directories(freertos PUBLIC app platform)

add_executable(tripole-fw.elf
    platform/startup.c platform/board.c app/tasks.c app/wire.c ../src/codec.c
)
target_link_libraries(tripole-fw.elf PRIVATE freertos)
target_include_directories(tripole-fw.elf PRIVATE ../include)
target_compile_options(tripole-fw.elf PRIVATE -Wall -Wextra -Werror -Wpedantic)
foreach(t IN ITEMS freertos tripole-fw.elf)
    target_compile_options(${t} PRIVATE -ffreestanding -ffunction-sections -fdata-sections
        -fstack-usage -fno-delete-null-pointer-checks -g3 -Os)
endforeach()
target_link_options(tripole-fw.elf PRIVATE
    -nostartfiles --specs=nosys.specs -Wl,--gc-sections -Wl,--build-id=none
    "-T${ldscript}" "-Wl,-Map=${out}/tripole-fw.map"
)
set_property(TARGET tripole-fw.elf PROPERTY LINK_DEPENDS "${ldscript}")
add_custom_command(TARGET tripole-fw.elf POST_BUILD
    COMMAND "${ARM_OBJCOPY}" -O binary "$<TARGET_FILE:tripole-fw.elf>" "${out}/tripole-fw.bin"
    BYPRODUCTS "${out}/tripole-fw.bin" "${out}/tripole-fw.map"
    VERBATIM
)
add_custom_target(memory ALL
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/check_memory.py" "${out}"
    BYPRODUCTS "${out}/memory.json"
    DEPENDS tripole-fw.elf
    VERBATIM
)

# Independent bare-metal exercise; no bank or loader in tripole-fw.elf.
set(overlay_ld "${CMAKE_CURRENT_SOURCE_DIR}/overlay/overlay.ld")
add_executable(overlay.elf platform/startup.c platform/board.c overlay/overlay.c)
target_include_directories(overlay.elf PRIVATE platform)
target_compile_options(overlay.elf PRIVATE -ffreestanding -ffunction-sections -fdata-sections
    -g3 -Os -Wall -Wextra -Werror -Wpedantic)
target_link_options(overlay.elf PRIVATE -nostartfiles --specs=nosys.specs -Wl,--gc-sections
    -Wl,--build-id=none "-T${overlay_ld}" "-Wl,-Map=${out}/overlay.map")
set_property(TARGET overlay.elf PROPERTY LINK_DEPENDS "${overlay_ld}")
