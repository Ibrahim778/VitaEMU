# Run by FetchContent's patch step, in Unicorn's checkout: puts the tree back to the
# pinned commit, then applies every *.patch beside this file in name order. Running it
# again gives the same tree.
file(GLOB patches "${CMAKE_CURRENT_LIST_DIR}/*.patch")
list(SORT patches)

find_package(Git REQUIRED)

function(run_git)
    execute_process(COMMAND "${GIT_EXECUTABLE}" ${ARGN} RESULT_VARIABLE result)
    if(NOT result EQUAL 0)
        message(FATAL_ERROR "unicorn patches: git ${ARGN} failed (${result})")
    endif()
endfunction()

# HEAD is the commit CMakeLists.txt pins (FetchContent checked it out).
run_git(reset --hard --quiet HEAD)
foreach(patch IN LISTS patches)
    message(STATUS "unicorn: applying ${patch}")
    run_git(apply --whitespace=nowarn "${patch}")
endforeach()
