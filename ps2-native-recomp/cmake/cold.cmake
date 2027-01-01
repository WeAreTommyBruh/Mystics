# Code that hardly runs while a game is played, compiled quickly: -O1 and without the counts from real play (-fprofile-use). A generated unit
# takes about 3 s that way in place of 9, and the counts are what makes the compiler slow. Changes nothing for the files that do the work.
#
# ps2_cold(<source>...): these files. PS2_COLD_UNITS=<file>: the generated units named there, one per line (# starts a comment). Mystics makes
# its list, port/legaia2.cold, together with the counts (port/make-profile.sh). -DPS2_COLD_CODE=OFF turns both off.
set(PS2_COLD_UNITS "" CACHE FILEPATH "List of generated units that hardly run: compiled with -O1, without the profile")
option(PS2_COLD_CODE "Compile code that hardly runs with -O1" ON)
set(PS2_COLD_FLAGS -O1)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang" AND CMAKE_CXX_FLAGS MATCHES "-fprofile-use")
    list(APPEND PS2_COLD_FLAGS -fno-profile-use)
endif()

function(ps2_cold)
    if(PS2_COLD_CODE AND CMAKE_BUILD_TYPE STREQUAL "Release")
        set_property(SOURCE ${ARGN} APPEND PROPERTY COMPILE_OPTIONS ${PS2_COLD_FLAGS})
    endif()
endfunction()

# The units of `folder` that the list names (one that is not there is left out: another translation may have other units). `sources` is the name of
# the list of all units: these are moved to its end, because the linker keeps the first copy it meets of an inline function that several files
# carry, and that should not be a quickly compiled one.
function(ps2_cold_units folder sources)
    if(NOT PS2_COLD_UNITS OR NOT EXISTS "${PS2_COLD_UNITS}")
        return()
    endif()
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${PS2_COLD_UNITS}")
    file(STRINGS "${PS2_COLD_UNITS}" names REGEX "^[A-Za-z0-9_]+$")
    set(count 0)
    foreach(name IN LISTS names)
        if(EXISTS "${folder}/${name}.cpp")
            ps2_cold("${folder}/${name}.cpp")
            list(REMOVE_ITEM ${sources} "${folder}/${name}.cpp")
            list(APPEND ${sources} "${folder}/${name}.cpp")
            math(EXPR count "${count} + 1")
        endif()
    endforeach()
    message(STATUS "cold units: ${count} compiled with ${PS2_COLD_FLAGS}")
    set(${sources} "${${sources}}" PARENT_SCOPE)
endfunction()
