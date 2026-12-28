# Run by FetchContent's patch step, in Unicorn's checkout: puts the tree back to the
# pinned commit, then applies every *.patch beside this file in name order. Running it
# again gives the same tree.
file(GLOB patches "${CMAKE_CURRENT_LIST_DIR}/*.patch")
list(SORT patches)

# The reset below throws away uncommitted changes in whatever repository holds the current
# directory, and git looks upwards for one. So this runs only at the root of a Unicorn
# checkout, never in VitaEMU's own tree.
if(NOT EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/.git" OR
   NOT EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/include/unicorn/unicorn.h")
    message(FATAL_ERROR "unicorn patches: ${CMAKE_CURRENT_SOURCE_DIR} is not the root of a Unicorn checkout")
endif()

find_package(Git REQUIRED)

function(run_git)
    execute_process(COMMAND "${GIT_EXECUTABLE}" ${ARGN} RESULT_VARIABLE result)
    if(NOT result EQUAL 0)
        message(FATAL_ERROR "unicorn patches: git ${ARGN} failed (${result})")
    endif()
endfunction()

# HEAD is the commit CMakeLists.txt pins (FetchContent checked it out).
run_git(reset --hard --quiet HEAD)
run_git(clean -d --force --quiet qemu)  # the files that a patch adds
foreach(patch IN LISTS patches)
    message(STATUS "unicorn: applying ${patch}")
    run_git(apply --whitespace=nowarn "${patch}")
endforeach()
