cmake_minimum_required(VERSION 3.25 FATAL_ERROR)

# Read the release version from VERSION.txt. Git supplies only build identity
# and release-tag detection, never the release number itself.
file(READ "${CMAKE_SOURCE_DIR}/VERSION.txt" version_content)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${CMAKE_SOURCE_DIR}/VERSION.txt")

string(REGEX MATCH "VERSION_MAJOR ([0-9]+)" _major_match "${version_content}")
set(VERSION_MAJOR "${CMAKE_MATCH_1}")
string(REGEX MATCH "VERSION_MINOR ([0-9]+)" _minor_match "${version_content}")
set(VERSION_MINOR "${CMAKE_MATCH_1}")
string(REGEX MATCH "VERSION_PATCH ([0-9]+)" _patch_match "${version_content}")
set(VERSION_PATCH "${CMAKE_MATCH_1}")

if(NOT VERSION_MAJOR MATCHES "^[0-9]+$" OR NOT VERSION_MINOR MATCHES "^[0-9]+$" OR NOT VERSION_PATCH MATCHES "^[0-9]+$")
    message(FATAL_ERROR "VERSION.txt must define numeric VERSION_MAJOR, VERSION_MINOR and VERSION_PATCH")
endif()

list(APPEND CMAKE_MODULE_PATH ${CMAKE_SOURCE_DIR}/cmake)
include(identity)

project(${PROJECT_NAME} VERSION "${VERSION_MAJOR}.${VERSION_MINOR}.${VERSION_PATCH}" LANGUAGES C)
set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)

include(VersionDescription)
get_version_description(ETE_BASE_VERSION)

# A build is a release only when the tree is clean at the matching v<release>
# tag. Everything else is a development build of the same release number.
if(ETE_BASE_VERSION_IS_RELEASE)
    set(ETE_RELEASE_VERSION "${ETE_BASE_VERSION}")
    set(ETE_CHANNEL "stable")
else()
    set(ETE_RELEASE_VERSION "${ETE_BASE_VERSION}-dev")
    set(ETE_CHANNEL "dev")
endif()
set(ETE_BRAND_VERSION "${PROJECT_BRAND_VERSION}")
string(TOLOWER "${PROJECT_NAME}" PROJECT_NAME_LOWER)
message(STATUS "ETe version: ${ETE_RELEASE_VERSION} (${ETE_CHANNEL}, build ${ETE_BASE_VERSION_COMMIT_HASH_SHORT})")

configure_file("${CMAKE_CURRENT_SOURCE_DIR}/cmake/ete_version.json.in"
        "${BASE_DIR_PATH}/ete_version.json" @ONLY)

set(ETE_GENERATED_DIR "${CMAKE_BINARY_DIR}/generated")
file(MAKE_DIRECTORY "${ETE_GENERATED_DIR}")
configure_file("${CMAKE_CURRENT_SOURCE_DIR}/cmake/ete_version.h.in"
        "${ETE_GENERATED_DIR}/ete_version.h" @ONLY)
list(APPEND CLIENT_INCLUDE_DIRS "${ETE_GENERATED_DIR}")
list(APPEND SERVER_INCLUDE_DIRS "${ETE_GENERATED_DIR}")

option(BUILD_SERVER "Build dedicated server" ON)
option(BUILD_CLIENT "Build client" ON)
option(BUILD_RENDERER_OPENGL "Build the Vanilla OpenGL renderer" ON)
option(BUILD_RENDERER_VULKAN "Build the Vulkan renderer" ON)

if(NOT BUILD_RENDERER_OPENGL AND RENDERER_DEFAULT STREQUAL "opengl")
    message(FATAL_ERROR "Cannot default to OpenGL renderer with OpenGL Renderer disabled")
    return()
endif()

if(NOT BUILD_RENDERER_VULKAN AND RENDERER_DEFAULT STREQUAL "vulkan")
    message(FATAL_ERROR "Cannot default to Vulkan renderer with Vulkan Renderer disabled")
    return()
endif()

#option(BUILD_STANDALONE "Build binaries for standalone games" OFF)

option(USE_ARCHLESS_FILENAMES "Don't include the architecture in binary filenames" OFF)
option(USE_RENDERER_DLOPEN "Dynamically load the renderer(s). NOTE: Requires a cache rebuild if changing on active project" ON)

option(USE_SDL2 "SDL2 for client binary" OFF)
option(USE_SDL3 "SDL3 for client binary" ON)
#option(USE_OPENAL "OpenAL audio" OFF)
#option(USE_OPENAL_DLOPEN "Dynamically load OpenAL" OFF)
option(USE_DISCORD "Add Discord Rich Presence support" OFF)
option(USE_DISCORD_DLOPEN "Load discord-rpc at runtime instead of linking it" OFF)

option(USE_INTERNAL_LIBS "Use internally packaged libraries" ON)
option(USE_INTERNAL_SDL "Use internal SDL 2 or 3 binary (if available)" ${USE_INTERNAL_LIBS})
option(USE_INTERNAL_JPEG "Use internal copy of libjpeg" ${USE_INTERNAL_LIBS})

if(WIN32)
    set(USE_INTERNAL_DISCORD_DEFAULT ${USE_INTERNAL_LIBS})
else()
    set(USE_INTERNAL_DISCORD_DEFAULT OFF)
endif()
option(USE_INTERNAL_DISCORD "Use bundled discord-rpc binaries (Windows; Linux fallback)" ${USE_INTERNAL_DISCORD_DEFAULT})

# provide individual options too in case a compiler only supports some sanitizers
option(USE_SANITIZERS "Enable address, leak and undefined behavior sanitizers on supported compilers" OFF)
option(USE_ASAN "Enable address sanitizer on supported compilers" OFF)
option(USE_LSAN "Enable leak sanitizer on supported compilers" OFF)
option(USE_UBSAN "Enable undefined behavior sanitizer on supported compilers" OFF)
option(USE_MONGOOSE "Mongoose webserver on dedicated and client downloader on client" ON)
option(BUILD_PARSER_TESTS "Build internal parser/lexer test harness" OFF)

# Release build by default, set externally if you want something else
if(NOT CMAKE_CONFIGURATION_TYPES AND NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

set(SOURCE_DIR ${CMAKE_SOURCE_DIR}/src)
set(DEPS_DIR ${CMAKE_SOURCE_DIR}/deps)

include(compilers/all)
include(platforms/all)

include(utils/source_group)
include(utils/setup_sanitizers)

create_compiler_opts(c_compiler_opts WARN 3)
create_compiler_opts(c_compiler_opts_w0 WARN 0)

include(libraries/all)

include(server)
include(renderer_opengl)
include(renderer_vulkan)
include(client)

if (BUILD_PARSER_TESTS)
	enable_testing()
	add_executable(parser_tests
		"${CMAKE_CURRENT_SOURCE_DIR}/tests/parser_tests.c"
		"${SOURCE_DIR}/qcommon/parser.c"
		"${SOURCE_DIR}/qcommon/parser.h"
		"${SOURCE_DIR}/qcommon/lexer.c"
		"${SOURCE_DIR}/qcommon/lexer.h"
	)
	target_include_directories(parser_tests PRIVATE
		"${SOURCE_DIR}/qcommon"
		"${SOURCE_DIR}/renderercommon"
	)
	target_link_libraries(parser_tests PRIVATE c_compiler_opts)
	set_target_properties(parser_tests PROPERTIES
		FOLDER Tests
		RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/tests"
		RUNTIME_OUTPUT_DIRECTORY_DEBUG "${CMAKE_BINARY_DIR}/tests"
		RUNTIME_OUTPUT_DIRECTORY_RELEASE "${CMAKE_BINARY_DIR}/tests"
	)
	add_test(NAME parser_tests COMMAND parser_tests)
endif()

if (USE_SANITIZERS)
	set(USE_ASAN ON CACHE BOOL "Enable address sanitizer" FORCE)

	# don't enable these on MSVC as they are not supported
	if (NOT CMAKE_C_COMPILER_ID MATCHES "MSVC")
		set(USE_LSAN ON CACHE BOOL "Enable leak sanitizer" FORCE)
		set(USE_UBSAN ON CACHE BOOL "Enable undefined behavior sanitizer" FORCE)
	endif ()
endif ()

if (USE_ASAN OR USE_LSAN OR USE_UBSAN)
	setup_sanitizers()
endif ()
