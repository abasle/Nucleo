# nucleo_add_screens: a program's Qt Creator .ui files as MFF screens (docs/ui-screens.md §2).
#
#   nucleo_add_screens(<target>
#       APP <app> VERSION <program version>
#       REGISTRATION <the program's registration .json>   # quick_requests and file_roots are checked against it
#       BINDINGS <folder of <screen>.bind.json>             # <screen> is the .ui file's base name
#       UI <.ui files...>
#       [TASKS_DIR <folder of task .json>] [QRC <.qrc files...>]
#       [COMMANDS <commands.json>] [INSTRUMENT]               # instrument programs
#       [DESTINATION <install folder>] [NO_INSTALL])          # default: <datadir>/<app>/screens
#
# Builds <target> (part of ALL): nucleo-uic converts every .ui, checks every binding, and writes the screens with
# their icons to ${CMAKE_CURRENT_BINARY_DIR}/<target>. A failed check fails the build. Installs them to DESTINATION;
# the registration's "screens_dir" names that folder.
function(nucleo_add_screens target)
    cmake_parse_arguments(S "INSTRUMENT;NO_INSTALL" "APP;VERSION;REGISTRATION;BINDINGS;TASKS_DIR;COMMANDS;DESTINATION" "UI;QRC" ${ARGN})
    foreach(_req APP VERSION REGISTRATION BINDINGS UI)
        if(NOT S_${_req})
            message(FATAL_ERROR "nucleo_add_screens(${target}): ${_req} is required")
        endif()
    endforeach()
    if(NOT S_DESTINATION)
        set(S_DESTINATION "${CMAKE_INSTALL_DATADIR}/${S_APP}/screens")
    endif()
    set(_out "${CMAKE_CURRENT_BINARY_DIR}/${target}")
    set(_args --app "${S_APP}" --version "${S_VERSION}" --registration "${S_REGISTRATION}" --bindings "${S_BINDINGS}" --out "${_out}")
    set(_deps ${S_UI} ${S_QRC} "${S_REGISTRATION}")
    file(GLOB _bindings CONFIGURE_DEPENDS "${S_BINDINGS}/*.bind.json")
    list(APPEND _deps ${_bindings})
    if(S_TASKS_DIR)
        list(APPEND _args --tasks-dir "${S_TASKS_DIR}")
        file(GLOB _tasks CONFIGURE_DEPENDS "${S_TASKS_DIR}/*.json")
        list(APPEND _deps ${_tasks})
    endif()
    if(S_COMMANDS)
        list(APPEND _args --commands "${S_COMMANDS}")
        list(APPEND _deps "${S_COMMANDS}")
    endif()
    if(S_INSTRUMENT)
        list(APPEND _args --instrument)
    endif()
    foreach(_q ${S_QRC})
        list(APPEND _args --qrc "${_q}")
    endforeach()
    add_custom_command(OUTPUT "${_out}/.built"
        COMMAND Nucleo::uic ${_args} ${S_UI}
        COMMAND ${CMAKE_COMMAND} -E touch "${_out}/.built"
        DEPENDS ${_deps} Nucleo::uic
        COMMENT "nucleo-uic: screens of ${S_APP}"
        VERBATIM)
    add_custom_target(${target} ALL DEPENDS "${_out}/.built")
    if(NOT S_NO_INSTALL)
        install(DIRECTORY "${_out}/" DESTINATION "${S_DESTINATION}" PATTERN ".built" EXCLUDE)
    endif()
endfunction()
