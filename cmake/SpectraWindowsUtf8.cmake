# Paths and arguments are UTF-8 strings everywhere in Spectra (file dialogs, dropped
# files, text fields).  Windows reads them in the system's code page unless the
# program's manifest asks for UTF-8 (Windows 10 1903 and later).
set(_SPECTRA_UTF8_MANIFEST "${CMAKE_CURRENT_LIST_DIR}/windows_utf8.manifest")

function(spectra_windows_utf8)
    if(MSVC)
        foreach(_target IN LISTS ARGN)
            if(TARGET ${_target})
                target_sources(${_target} PRIVATE "${_SPECTRA_UTF8_MANIFEST}")
            endif()
        endforeach()
    endif()
endfunction()
