// Hailstorm: integral conversions for Lua 5.3 and later (see lua_to_integral).

#ifndef LUABIND_LUA_INTEGRAL_HPP
#define LUABIND_LUA_INTEGRAL_HPP

#include <luabind/lua_include.hpp>

namespace luabind {

// An integral parameter from Lua. Lua 5.1 (LuaJIT) truncated a number with a fraction toward zero; Lua 5.3 and later
// return 0 for it from lua_tointeger. Quests were written for 5.1, so the fraction is cut as it was.
template <class T>
T lua_to_integral(lua_State* L, int index)
{
    int is_integer = 0;
    lua_Integer i = lua_tointegerx(L, index, &is_integer);
    if (is_integer)
        return static_cast<T>(i);
    lua_Number n = lua_tonumber(L, index);
    if (!(n == n))
        return 0;
    if (n >= 9223372036854775807.0)
        return static_cast<T>(LUA_MAXINTEGER);
    if (n <= -9223372036854775808.0)
        return static_cast<T>(LUA_MININTEGER);
    return static_cast<T>(static_cast<lua_Integer>(n));
}

} // namespace luabind

#endif
