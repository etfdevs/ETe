find_package(Git QUIET)

# Populate <VAR> with the release version from VERSION.txt and <VAR>_* with
# build identity. Git is only used for the build ID and release detection, not
# for the release number itself; a tag must match VERSION.txt to be a release.
macro(get_version_description VAR)
	set("${VAR}" "${VERSION_MAJOR}.${VERSION_MINOR}.${VERSION_PATCH}")
	set("${VAR}_MAJOR" "${VERSION_MAJOR}")
	set("${VAR}_MINOR" "${VERSION_MINOR}")
	set("${VAR}_PATCH" "${VERSION_PATCH}")
	set("${VAR}_COMMIT" "0")
	set("${VAR}_COMMIT_HASH" "n/a")
	set("${VAR}_COMMIT_HASH_SHORT" "n/a")
	set("${VAR}_IS_RELEASE" "0")

	if(Git_FOUND)
		execute_process(
			COMMAND ${GIT_EXECUTABLE} rev-parse --verify HEAD
			WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
			RESULT_VARIABLE GIT_HASH_RESULT
			OUTPUT_VARIABLE GIT_HASH
			OUTPUT_STRIP_TRAILING_WHITESPACE
			ERROR_QUIET
		)
		if(GIT_HASH_RESULT EQUAL 0)
			set("${VAR}_COMMIT_HASH" "${GIT_HASH}")

			execute_process(
				COMMAND ${GIT_EXECUTABLE} rev-parse --short HEAD
				WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
				RESULT_VARIABLE GIT_SHORT_HASH_RESULT
				OUTPUT_VARIABLE GIT_SHORT_HASH
				OUTPUT_STRIP_TRAILING_WHITESPACE
				ERROR_QUIET
			)
			if(GIT_SHORT_HASH_RESULT EQUAL 0)
				execute_process(
					COMMAND ${GIT_EXECUTABLE} status --porcelain --untracked-files=no
					WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
					RESULT_VARIABLE GIT_STATUS_RESULT
					OUTPUT_VARIABLE GIT_STATUS
					OUTPUT_STRIP_TRAILING_WHITESPACE
					ERROR_QUIET
				)

				set(GIT_DIRTY "")
				if(GIT_STATUS_RESULT EQUAL 0 AND NOT "${GIT_STATUS}" STREQUAL "")
					set(GIT_DIRTY "-dirty")
				endif()
				set("${VAR}_COMMIT_HASH_SHORT" "${GIT_SHORT_HASH}${GIT_DIRTY}")

				execute_process(
					COMMAND ${GIT_EXECUTABLE} describe --exact-match --match "v[0-9]*" HEAD
					WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
					RESULT_VARIABLE GIT_TAG_RESULT
					OUTPUT_VARIABLE GIT_TAG
					OUTPUT_STRIP_TRAILING_WHITESPACE
					ERROR_QUIET
				)
				if(GIT_TAG_RESULT EQUAL 0 AND "${GIT_TAG}" STREQUAL "v${VERSION_MAJOR}.${VERSION_MINOR}.${VERSION_PATCH}" AND "${GIT_DIRTY}" STREQUAL "")
					set("${VAR}_IS_RELEASE" "1")
				endif()
			endif()
		endif()
	endif()
endmacro()
