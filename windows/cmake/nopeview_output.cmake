# Output layout for the NopeView build tree.
#
# Every runtime artefact lands in <build>/bin and every import library in
# <build>/lib, so the build tree itself already has the layout of the shipped
# zip: the executable finds its DLLs next to itself without any copy step.

include_guard(GLOBAL)

function(nopeview_set_output_dirs target)
    set_target_properties(${target} PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${NOPEVIEW_BIN_DIR}"
        LIBRARY_OUTPUT_DIRECTORY "${NOPEVIEW_BIN_DIR}"
        ARCHIVE_OUTPUT_DIRECTORY "${NOPEVIEW_LIB_DIR}"
        PDB_OUTPUT_DIRECTORY "${NOPEVIEW_LIB_DIR}"
    )
endfunction()
