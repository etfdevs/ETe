if(NOT BUILD_CLIENT)
    return()
endif()

add_library(NuklearStatic STATIC "${DEPS_DIR}/nuklear/nuklear_impl.c")
target_include_directories(NuklearStatic PUBLIC "${DEPS_DIR}/nuklear")
target_link_libraries(NuklearStatic PRIVATE c_compiler_opts_w0)
set_target_properties(NuklearStatic PROPERTIES FOLDER ${BUNDLED_TARGETS_FOLDER} PREFIX "")

list(APPEND CLIENT_LIBRARIES NuklearStatic)
list(APPEND CLIENT_INCLUDE_DIRS "${DEPS_DIR}/nuklear")
