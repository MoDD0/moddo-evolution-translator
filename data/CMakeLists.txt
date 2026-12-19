set(GSETTINGS_DIR "${CMAKE_INSTALL_DATADIR}/glib-2.0/schemas")

install(FILES
  ${CMAKE_CURRENT_SOURCE_DIR}/gschema/org.gnome.evolution.translate.gschema.xml
  DESTINATION ${GSETTINGS_DIR}
)

message(STATUS "GSettings schemas will be installed to: ${GSETTINGS_DIR}")


# Compile the schemas where they were installed; without gschemas.compiled the
# schema is invisible to GSettings (or an outdated copy elsewhere wins).
# Packaging (DESTDIR set) leaves this to the distribution's trigger.
install(CODE "
  if(\"\$ENV{DESTDIR}\" STREQUAL \"\")
    find_program(GLIB_COMPILE_SCHEMAS glib-compile-schemas)
    if(GLIB_COMPILE_SCHEMAS)
      message(STATUS \"Compiling GSettings schemas in ${CMAKE_INSTALL_FULL_DATADIR}/glib-2.0/schemas\")
      execute_process(COMMAND \${GLIB_COMPILE_SCHEMAS} \"${CMAKE_INSTALL_FULL_DATADIR}/glib-2.0/schemas\")
    endif()
  endif()
")
