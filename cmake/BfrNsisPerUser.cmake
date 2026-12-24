# Turns CPack's stock NSIS installer into a per-user ("just me") installer.
#
# CPack's NSIS template always asks for administrator rights and installs for all users.
# This module copies the template that ships with the CMake in use, changes the few lines
# that decide that, and puts the copy first on CMAKE_MODULE_PATH, where CPack looks for it.
# Nothing in the stock PATH, shortcut or uninstall code is replaced.
#
# Every edit is checked. If CMake's template differs from what is expected (a different
# CMake version), the stock all-users installer is kept and a warning says so: a silently
# half-patched installer would be worse than an unpatched one.
#
#   bfr_nsis_per_user(<output-dir>)

# Replace a literal string in the variable named <var> (in the caller's scope). A missing
# string clears _ok there.
function(_swap var from to)
    string(FIND "${${var}}" "${from}" _pos)
    if(_pos EQUAL -1)
        message(STATUS "NSIS per-user install: expected text not found: ${from}")
        set(_ok FALSE PARENT_SCOPE)
    else()
        string(REPLACE "${from}" "${to}" _out "${${var}}")
        set(${var} "${_out}" PARENT_SCOPE)
    endif()
endfunction()

function(bfr_nsis_per_user out_dir)
    find_file(_tpl NSIS.template.in
        PATHS "${CMAKE_ROOT}/Modules/Internal/CPack" "${CMAKE_ROOT}/Modules"
        NO_DEFAULT_PATH)
    find_file(_ini NSIS.InstallOptions.ini.in
        PATHS "${CMAKE_ROOT}/Modules/Internal/CPack" "${CMAKE_ROOT}/Modules"
        NO_DEFAULT_PATH)
    if(NOT _tpl OR NOT _ini)
        message(WARNING "NSIS per-user install: CMake's NSIS templates were not found; keeping the stock all-users installer.")
        return()
    endif()

    file(READ "${_tpl}" T)
    file(READ "${_ini}" I)
    set(_ok TRUE)

    _swap(T "RequestExecutionLevel admin" "RequestExecutionLevel user")
    _swap(T [=[HKLM "Software\Microsoft\Windows\CurrentVersion\Uninstall]=] [=[HKCU "Software\Microsoft\Windows\CurrentVersion\Uninstall]=])
    _swap(T "SetShellVarContext all" "SetShellVarContext current")
    _swap(T "StrCpy $SV_ALLUSERS \"AllUsers\"" "StrCpy $SV_ALLUSERS \"JustMe\"")
    _swap(T [=[StrCpy $INSTDIR "$DOCUMENTS\@CPACK_PACKAGE_INSTALL_DIRECTORY@"]=] [=[StrCpy $INSTDIR "$LOCALAPPDATA\Programs\@CPACK_PACKAGE_INSTALL_DIRECTORY@"]=])

    # PATH page: "current user" is the default answer; "all users" is greyed out.
    _swap(I "By default @CPACK_PACKAGE_INSTALL_DIRECTORY@ does not add its directory to the system PATH."
            "Add bfr-cli to your PATH so it works from any terminal (applies to your account only).")
    _swap(I "Text=Do not add @CPACK_PACKAGE_NAME@ to the system PATH\nLeft=0\nRight=-1\nTop=30\nBottom=40\nState=1"
            "Text=Do not add bfr-cli to the PATH\nLeft=0\nRight=-1\nTop=30\nBottom=40\nState=0")
    _swap(I "Text=Add @CPACK_PACKAGE_NAME@ to the system PATH for all users\nLeft=0"
            "Text=Add @CPACK_PACKAGE_NAME@ to the system PATH for all users (needs administrator rights)\nFlags=DISABLED\nLeft=0")
    _swap(I "Text=Add @CPACK_PACKAGE_NAME@ to the system PATH for current user\nLeft=0\nRight=-1\nTop=50\nBottom=60\nState=0"
            "Text=Add @CPACK_PACKAGE_NAME@ to the PATH for my account\nLeft=0\nRight=-1\nTop=50\nBottom=60\nState=1")
    _swap(I "Text=Create @CPACK_PACKAGE_NAME@ Desktop Icon\nLeft=0\nRight=-1\nTop=80\nBottom=90\nState=0"
            "Text=Create @CPACK_PACKAGE_NAME@ Desktop Icon\nLeft=0\nRight=-1\nTop=80\nBottom=90\nState=1")

    string(REPLACE "@CPACK_PACKAGE_NAME@" "Btrfs Retriever" I "${I}")

    if(NOT _ok)
        message(WARNING "NSIS per-user install: this CMake (${CMAKE_VERSION}) has a different NSIS template than expected; keeping the stock all-users installer. Pass -DBTRFS_RETRIEVER_NSIS_PER_USER=OFF to silence this.")
        return()
    endif()

    file(MAKE_DIRECTORY "${out_dir}")
    file(WRITE "${out_dir}/NSIS.template.in" "${T}")
    file(WRITE "${out_dir}/NSIS.InstallOptions.ini.in" "${I}")
    list(PREPEND CMAKE_MODULE_PATH "${out_dir}")
    set(CMAKE_MODULE_PATH "${CMAKE_MODULE_PATH}" PARENT_SCOPE)
    set(BFR_NSIS_PER_USER_ACTIVE TRUE PARENT_SCOPE)
    message(STATUS "NSIS installer: per-user (no administrator rights needed)")
endfunction()
