if(NOT USE_MONGOOSE)
    return()
endif()

include(FetchContent)
FetchContent_Declare(mongoose
    GIT_REPOSITORY https://github.com/cesanta/mongoose.git
    GIT_TAG 7.24
    DOWNLOAD_EXTRACT_TIMESTAMP true
    #OVERRIDE_FIND_PACKAGE
)
FetchContent_MakeAvailable(mongoose) 
add_library(MongooseStatic STATIC ${mongoose_SOURCE_DIR}/mongoose.c)
target_include_directories(MongooseStatic PRIVATE ${mongoose_SOURCE_DIR})
#target_compile_definitions(MongooseStatic PRIVATE $<$<C_COMPILER_ID:MSVC>:WIN32_LEAN_AND_MEAN>)
target_link_libraries(MongooseStatic PRIVATE c_compiler_opts_w0)
list(APPEND CLIENT_LIBRARIES MongooseStatic)
list(APPEND CLIENT_DEFINITIONS USE_MONGOOSE)
list(APPEND CLIENT_INCLUDE_DIRS ${mongoose_SOURCE_DIR})
list(APPEND SERVER_LIBRARIES MongooseStatic)
list(APPEND SERVER_DEFINITIONS USE_MONGOOSE)
list(APPEND SERVER_INCLUDE_DIRS ${mongoose_SOURCE_DIR})
set_target_properties(MongooseStatic PROPERTIES FOLDER ${BUNDLED_TARGETS_FOLDER} PREFIX "")
