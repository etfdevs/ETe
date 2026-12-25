if(NOT USE_DISCORD OR NOT BUILD_CLIENT)
    return()
endif()

include(utils/arch)

set(DISCORD_RPC_USE_DLOPEN ${USE_DISCORD_DLOPEN})
set(DISCORD_RPC_BUNDLED FALSE)

if(USE_INTERNAL_DISCORD AND WIN32)
    if(ARCH STREQUAL "x86_64")
        set(DISCORD_RPC_ARCH x64)
    elseif(ARCH STREQUAL "x86")
        set(DISCORD_RPC_ARCH x86)
    else()
        message(FATAL_ERROR
            "Bundled discord-rpc is not available for Windows ${ARCH}.\n"
            "Disable USE_INTERNAL_DISCORD and provide a system discord-rpc instead.")
    endif()

    if(MSVC)
        set(DISCORD_RPC_COMPILER msvc)
    elseif(MINGW)
        set(DISCORD_RPC_COMPILER mingw)
    else()
        message(FATAL_ERROR "Bundled discord-rpc is only supported with MSVC or MinGW")
    endif()

    set(DISCORD_RPC_ROOT "${DEPS_DIR}/discord-rpc")
    set(DISCORD_RPC_BUNDLE_DIR "${DISCORD_RPC_ROOT}/windows/${DISCORD_RPC_COMPILER}/${DISCORD_RPC_ARCH}")

    set(DISCORD_RPC_INCLUDE_DIR "${DISCORD_RPC_ROOT}/include")
    set(DISCORD_RPC_RUNTIME "${DISCORD_RPC_BUNDLE_DIR}/discord-rpc.dll")
    set(DISCORD_RPC_DEF "${DISCORD_RPC_ROOT}/def/discord-rpc.def")

    if(NOT EXISTS "${DISCORD_RPC_INCLUDE_DIR}/discord_rpc.h" OR
       NOT EXISTS "${DISCORD_RPC_INCLUDE_DIR}/discord_register.h" OR
       NOT EXISTS "${DISCORD_RPC_RUNTIME}" OR
       NOT EXISTS "${DISCORD_RPC_DEF}")
        message(FATAL_ERROR "Bundled discord-rpc package is incomplete: ${DISCORD_RPC_ROOT}")
    endif()

    # Import libraries are build artifacts generated from the shared .def,
    # just like the bundled SDL packages.
    set(DISCORD_RPC_GEN_DIR "${CMAKE_BINARY_DIR}/deps/discord-rpc/${DISCORD_RPC_COMPILER}/${DISCORD_RPC_ARCH}")
    file(MAKE_DIRECTORY "${DISCORD_RPC_GEN_DIR}")

    if(MSVC)
        # CMAKE_AR can be stale when Visual Studio is updated without clearing
        # the build directory. Fall back to the lib.exe next to the compiler.
        set(DISCORD_RPC_IMPLIB_TOOL "${CMAKE_AR}")
        if(NOT EXISTS "${DISCORD_RPC_IMPLIB_TOOL}")
            unset(DISCORD_RPC_IMPLIB_TOOL)
            get_filename_component(DISCORD_RPC_COMPILER_DIR "${CMAKE_C_COMPILER}" DIRECTORY)
            find_program(DISCORD_RPC_IMPLIB_TOOL NAMES lib.exe HINTS "${DISCORD_RPC_COMPILER_DIR}" NO_DEFAULT_PATH)
        endif()
        if(NOT DISCORD_RPC_IMPLIB_TOOL)
            message(FATAL_ERROR "lib.exe not found; cannot create the discord-rpc import library")
        endif()

        set(DISCORD_RPC_IMPLIB_TOOL_NAME "lib.exe")
        set(DISCORD_RPC_LIBRARY "${DISCORD_RPC_GEN_DIR}/discord-rpc.lib")
        execute_process(
            COMMAND "${DISCORD_RPC_IMPLIB_TOOL}" /nologo "/machine:${LIB_ARCH}"
                    "/def:${DISCORD_RPC_DEF}" "/out:${DISCORD_RPC_LIBRARY}"
            WORKING_DIRECTORY "${DISCORD_RPC_GEN_DIR}"
            RESULT_VARIABLE DISCORD_RPC_IMPLIB_RESULT
            OUTPUT_VARIABLE DISCORD_RPC_IMPLIB_OUTPUT
            ERROR_VARIABLE DISCORD_RPC_IMPLIB_ERROR)
    elseif(MINGW)
        if(NOT CMAKE_DLLTOOL)
            find_program(DISCORD_RPC_DLLTOOL NAMES dlltool llvm-dlltool)
            if(NOT DISCORD_RPC_DLLTOOL)
                message(FATAL_ERROR "dlltool not found; cannot create the discord-rpc import library")
            endif()
        else()
            set(DISCORD_RPC_DLLTOOL "${CMAKE_DLLTOOL}")
        endif()

        set(DISCORD_RPC_IMPLIB_TOOL_NAME "dlltool")
        set(DISCORD_RPC_LIBRARY "${DISCORD_RPC_GEN_DIR}/libdiscord-rpc.dll.a")
        execute_process(
            COMMAND "${DISCORD_RPC_DLLTOOL}" -d "${DISCORD_RPC_DEF}"
                    -D discord-rpc.dll -l "${DISCORD_RPC_LIBRARY}"
            WORKING_DIRECTORY "${DISCORD_RPC_GEN_DIR}"
            RESULT_VARIABLE DISCORD_RPC_IMPLIB_RESULT
            OUTPUT_VARIABLE DISCORD_RPC_IMPLIB_OUTPUT
            ERROR_VARIABLE DISCORD_RPC_IMPLIB_ERROR)
    endif()

    if(NOT DISCORD_RPC_IMPLIB_RESULT EQUAL 0 OR NOT EXISTS "${DISCORD_RPC_LIBRARY}")
        message(FATAL_ERROR
            "Failed to generate the discord-rpc import library ${DISCORD_RPC_LIBRARY} "
            "with ${DISCORD_RPC_IMPLIB_TOOL_NAME}\n"
            "${DISCORD_RPC_IMPLIB_OUTPUT}\n${DISCORD_RPC_IMPLIB_ERROR}")
    endif()

    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
        "${DISCORD_RPC_DEF}" "${DISCORD_RPC_RUNTIME}")

    set(DISCORD_RPC_BUNDLED TRUE)
    message(STATUS "Using bundled discord-rpc (${DISCORD_RPC_COMPILER}/${DISCORD_RPC_ARCH})")
else()
    # Upstream does not install a CMake package config, so search for the
    # headers and library directly. Distro packages and manual installs both
    # work, and the cache variables can be set explicitly when needed.
    find_path(DISCORD_RPC_INCLUDE_DIR NAMES discord_rpc.h)
    find_library(DISCORD_RPC_LIBRARY NAMES discord-rpc)

    if(DISCORD_RPC_INCLUDE_DIR AND NOT EXISTS "${DISCORD_RPC_INCLUDE_DIR}/discord_register.h")
        message(FATAL_ERROR
            "Found discord_rpc.h in ${DISCORD_RPC_INCLUDE_DIR}, but discord_register.h is missing.\n"
            "Install a complete discord-rpc development package or set DISCORD_RPC_INCLUDE_DIR.")
    endif()

    if(NOT DISCORD_RPC_INCLUDE_DIR OR (NOT DISCORD_RPC_LIBRARY AND NOT DISCORD_RPC_USE_DLOPEN))
        # Keep the bundled Linux copy as a fallback for existing build trees
        # and for users who prefer not to install the system package.
        if(USE_INTERNAL_DISCORD AND CMAKE_SYSTEM_NAME STREQUAL "Linux")
            if(ARCH STREQUAL "x86_64")
                set(DISCORD_RPC_ARCH x64)
            elseif(ARCH STREQUAL "x86")
                set(DISCORD_RPC_ARCH x86)
            else()
                message(FATAL_ERROR
                    "Bundled discord-rpc is not available for Linux ${ARCH}.\n"
                    "Disable USE_INTERNAL_DISCORD and provide a system discord-rpc instead.")
            endif()

            set(DISCORD_RPC_ROOT "${DEPS_DIR}/discord-rpc")
            set(DISCORD_RPC_INCLUDE_DIR "${DISCORD_RPC_ROOT}/include")
            set(DISCORD_RPC_RUNTIME "${DISCORD_RPC_ROOT}/linux/${DISCORD_RPC_ARCH}/libdiscord-rpc.so")
            set(DISCORD_RPC_LIBRARY "${DISCORD_RPC_RUNTIME}")

            if(NOT EXISTS "${DISCORD_RPC_INCLUDE_DIR}/discord_rpc.h" OR
               NOT EXISTS "${DISCORD_RPC_INCLUDE_DIR}/discord_register.h" OR
               NOT EXISTS "${DISCORD_RPC_RUNTIME}")
                message(FATAL_ERROR "Bundled discord-rpc package is incomplete: ${DISCORD_RPC_ROOT}")
            endif()

            # The bundled Linux package is only shipped as a shared object.
            # Load it at runtime so the client also searches its own directory
            # and does not need an rpath to find the deployed library.
            set(DISCORD_RPC_USE_DLOPEN ON)

            set(DISCORD_RPC_BUNDLED TRUE)
            message(STATUS "Using bundled discord-rpc (linux/${DISCORD_RPC_ARCH})")
        endif()
    endif()

    if(NOT DISCORD_RPC_BUNDLED)
        if(NOT DISCORD_RPC_INCLUDE_DIR)
            message(FATAL_ERROR
                "Discord Rich Presence was enabled (USE_DISCORD=ON), but discord_rpc.h was not found.\n"
                "Install the discord-rpc development package or set DISCORD_RPC_INCLUDE_DIR.\n"
                "On Windows and Linux, USE_INTERNAL_DISCORD can be used to bundle discord-rpc.")
        endif()

        if(NOT DISCORD_RPC_LIBRARY AND NOT DISCORD_RPC_USE_DLOPEN)
            message(FATAL_ERROR
                "Discord Rich Presence was enabled (USE_DISCORD=ON), but the discord-rpc library was not found.\n"
                "Install the discord-rpc development package or set DISCORD_RPC_LIBRARY.\n"
                "Set USE_DISCORD_DLOPEN=ON to resolve the library at runtime instead.\n"
                "On Linux, USE_INTERNAL_DISCORD=ON uses the bundled shared library.")
        endif()

        if(DISCORD_RPC_USE_DLOPEN)
            message(STATUS "Using system discord-rpc headers (library loaded at runtime)")
        else()
            message(STATUS "Using system discord-rpc: ${DISCORD_RPC_LIBRARY}")
        endif()
    endif()
endif()

list(APPEND CLIENT_DEFINITIONS USE_DISCORD)
list(APPEND CLIENT_INCLUDE_DIRS "${DISCORD_RPC_INCLUDE_DIR}")

if(DISCORD_RPC_USE_DLOPEN)
    list(APPEND CLIENT_DEFINITIONS USE_DISCORD_DLOPEN)
else()
    # discord-rpc is C++ internally. A system install built with the upstream
    # default (BUILD_SHARED_LIBS=OFF) is a static library, so its runtime and
    # thread dependencies have to be linked explicitly.
    if(DISCORD_RPC_LIBRARY MATCHES "\\.a$" AND NOT DISCORD_RPC_LIBRARY MATCHES "\\.dll\\.a$")
        find_package(Threads REQUIRED)
        list(APPEND CLIENT_LIBRARIES "${DISCORD_RPC_LIBRARY}" Threads::Threads)

        if(APPLE)
            list(APPEND CLIENT_LIBRARIES c++ "-framework" AppKit)
        elseif(CMAKE_C_COMPILER_ID STREQUAL "GNU")
            list(APPEND CLIENT_LIBRARIES stdc++)
        elseif(CMAKE_C_COMPILER_ID MATCHES "Clang")
            find_library(DISCORD_RPC_CXX_RUNTIME_LIBRARY NAMES stdc++ c++)
            if(DISCORD_RPC_CXX_RUNTIME_LIBRARY)
                list(APPEND CLIENT_LIBRARIES "${DISCORD_RPC_CXX_RUNTIME_LIBRARY}")
            endif()
        endif()
    else()
        list(APPEND CLIENT_LIBRARIES "${DISCORD_RPC_LIBRARY}")
    endif()

    # Consume the DLL import library with the correct function attributes.
    if(WIN32 AND DISCORD_RPC_RUNTIME)
        list(APPEND CLIENT_DEFINITIONS DISCORD_DYNAMIC_LIB)
    endif()
endif()

if(DISCORD_RPC_RUNTIME)
    list(APPEND CLIENT_DEPLOY_LIBRARIES "${DISCORD_RPC_RUNTIME}")
endif()
