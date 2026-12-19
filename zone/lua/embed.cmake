# Writes a C++ header holding a Lua file's text (zone/lua/*.lua built into the zone): embed.cmake -DIN= -DOUT= -DNAME=
file(READ "${IN}" body)
file(WRITE "${OUT}" "// generated from ${IN}\n#pragma once\nstatic const char ${NAME}[] = R\"hs_lua(${body})hs_lua\";\n")
