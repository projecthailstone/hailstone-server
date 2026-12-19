add_subdirectory(monocypher)

if(EQEMU_BUILD_LUA)
    add_subdirectory(lua)
    add_subdirectory(luabind)
endif()

