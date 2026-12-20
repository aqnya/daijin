cmake_minimum_required(VERSION 3.16)
project(sroot VERSION 0.1.11 LANGUAGES C CXX)

include(GNUInstallDirs)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS ON)

option(SROOT_BUILD_TESTS "Build local host tests" ON)

add_library(sroot_shim SHARED shim/sroot_shim.c)
target_compile_definitions(sroot_shim PRIVATE _GNU_SOURCE)
target_compile_options(sroot_shim PRIVATE -Wall -Wextra -O2)

add_executable(sroot
    src/common.cpp
    src/config.cpp
    src/exec.cpp
    src/loader.cpp
    src/main.cpp
    src/memory.cpp
    src/path.cpp
    src/seccomp.cpp
    src/supervisor.cpp
    src/supervisor_cred.cpp
    src/supervisor_dirs.cpp
    src/supervisor_exec.cpp
    src/supervisor_fs.cpp
    src/supervisor_util.cpp
)
target_include_directories(sroot PRIVATE include)
target_compile_definitions(sroot PRIVATE
    _GNU_SOURCE
    SROOT_DEFAULT_SHIM="${CMAKE_INSTALL_FULL_LIBDIR}/libsroot_shim.so"
)
target_compile_options(sroot PRIVATE -Wall -Wextra -Wpedantic -O2)

install(TARGETS sroot RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}")
install(TARGETS sroot_shim LIBRARY DESTINATION "${CMAKE_INSTALL_LIBDIR}")

# AArch64 guest-libc shims shipped with the source tree.  They let a bionic
# sroot (Termux) run an Alpine/musl or Ubuntu/glibc rootfs without requiring the
# user to cross-compile a shim first.  Other architectures can still use
# --shim with a locally built helper.
if(CMAKE_SYSTEM_PROCESSOR MATCHES "aarch64|arm64")
    foreach(libc IN ITEMS musl glibc)
        set(prebuilt_shim "${CMAKE_CURRENT_SOURCE_DIR}/prebuilt/aarch64-${libc}/libsroot_shim.so")
        if(EXISTS "${prebuilt_shim}")
            configure_file("${prebuilt_shim}" "${CMAKE_BINARY_DIR}/libsroot_shim_${libc}.so" COPYONLY)
            install(FILES "${prebuilt_shim}"
                    DESTINATION "${CMAKE_INSTALL_LIBDIR}"
                    RENAME "libsroot_shim_${libc}.so")
        endif()
    endforeach()
endif()

if(SROOT_BUILD_TESTS AND CMAKE_CROSSCOMPILING)
    message(STATUS "sroot: integration tests disabled while cross-compiling")
    set(SROOT_BUILD_TESTS OFF)
endif()

if(SROOT_BUILD_TESTS)
    enable_testing()
    find_package(Python3 COMPONENTS Interpreter REQUIRED)

    # Static, so the test does not need a complete dynamic rootfs.
    add_executable(sroot_guest_checks tests/guest_checks.c)
    target_compile_options(sroot_guest_checks PRIVATE -Wall -Wextra -O2)
    target_link_options(sroot_guest_checks PRIVATE -static)
    set_target_properties(sroot_guest_checks PROPERTIES LINK_DEPENDS "")

    add_library(sroot_test_exec_interposer SHARED tests/exec_interposer.c)
    target_compile_definitions(sroot_test_exec_interposer PRIVATE _GNU_SOURCE)
    target_compile_options(sroot_test_exec_interposer PRIVATE -Wall -Wextra -O2)
    target_link_libraries(sroot_test_exec_interposer PRIVATE ${CMAKE_DL_LIBS})

    add_test(NAME sroot.integration
        COMMAND "${Python3_EXECUTABLE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_integration.py"
                --sroot "$<TARGET_FILE:sroot>"
                --shim "$<TARGET_FILE:sroot_shim>"
                --guest-checks "$<TARGET_FILE:sroot_guest_checks>"
                --exec-interposer "$<TARGET_FILE:sroot_test_exec_interposer>"
    )
    set_tests_properties(sroot.integration PROPERTIES TIMEOUT 120)
endif()
