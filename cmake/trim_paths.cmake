# Keeps the folder of the building machine out of the binaries: __FILE__ and
# the like lose the repository's folder, and the exe names its .pdb without a
# folder. Included by CMakeLists.txt, and by build.ps1 -Dist into the
# libraries it builds (CMAKE_PROJECT_INCLUDE).
if(MSVC)
    get_filename_component(_trim_root "${CMAKE_CURRENT_LIST_DIR}/.." ABSOLUTE)
    file(TO_NATIVE_PATH "${_trim_root}/" _trim_native)
    # cl compares the text, and both kinds of slash reach it.
    add_compile_options("$<$<COMPILE_LANGUAGE:C,CXX>:/d1trimfile:${_trim_native}>"
                        "$<$<COMPILE_LANGUAGE:C,CXX>:/d1trimfile:${_trim_root}/>")
    add_link_options("/PDBALTPATH:%_PDB%")
endif()
