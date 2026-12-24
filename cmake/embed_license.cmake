# Generates <OUT> (a header) holding the LICENSE text, so the About dialog never depends on a resource.
# usage: cmake -DLICENSE=... -DOUT=... -P embed_license.cmake
file(READ "${LICENSE}" _text)
if(NOT _text MATCHES "Permission is hereby granted, free of charge")
  message(FATAL_ERROR "LICENSE is not the MIT License text; the About dialog shows it verbatim")
endif()
if(_text MATCHES "\\)bfrlicense\"")
  message(FATAL_ERROR "LICENSE contains the raw-string terminator")
endif()
file(WRITE "${OUT}" "#pragma once\n// Generated from LICENSE. Do not edit.\nnamespace bfr::gui {\ninline constexpr const char* kLicenseText = R\"bfrlicense(${_text})bfrlicense\";\n}\n")
