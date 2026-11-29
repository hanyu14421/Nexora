# Remove only Nexora-owned shutdown aliases. A symlink to any other target or
# a regular file is reported and left untouched: uninstall must never delete
# an administrator replacement.
if(NOT DEFINED ALIAS_DIR OR ALIAS_DIR STREQUAL "")
    message(FATAL_ERROR "ALIAS_DIR is required")
endif()

foreach(alias poweroff reboot halt shutdown)
    set(alias_path "${ALIAS_DIR}/${alias}")
    if(IS_SYMLINK "${alias_path}")
        file(READ_SYMLINK "${alias_path}" existing_target)
        if(existing_target STREQUAL "nx")
            file(REMOVE "${alias_path}")
            message(STATUS "removed ${alias_path}")
        else()
            message(STATUS "kept ${alias_path}: symlink target is ${existing_target}")
        endif()
    elseif(EXISTS "${alias_path}")
        message(STATUS "kept ${alias_path}: not a Nexora symlink")
    endif()
endforeach()
