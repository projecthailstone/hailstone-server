# hsctl: hs-control's command line (docs/server/management.md, "hsctl").

set(hsctl_sources
	main.cpp
	../hs-control/control_config.cpp
)

add_executable(hsctl ${hsctl_sources})

install(TARGETS hsctl RUNTIME DESTINATION ${CMAKE_INSTALL_PREFIX}/bin)

target_link_libraries(hsctl common)

set(EXECUTABLE_OUTPUT_PATH ${PROJECT_BINARY_DIR}/bin)
set_property(TARGET hsctl PROPERTY FOLDER executables/tools)
