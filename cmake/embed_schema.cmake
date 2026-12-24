# Generates <out>/generated/schema_embed.h from schema.sql so the SQL exists in one place only.
# usage: cmake -DSCHEMA=... -DOUT=... -P embed_schema.cmake
file(READ "${SCHEMA}" _sql)
if(_sql MATCHES "\\)bfrsql\"")
  message(FATAL_ERROR "schema.sql contains the raw-string terminator")
endif()
file(WRITE "${OUT}" "#pragma once\n// Generated from schema.sql. Do not edit.\nnamespace bfr::catalog::schema_embed {\ninline constexpr const char* kSchemaSql = R\"bfrsql(\n${_sql}\n)bfrsql\";\n}\n")
