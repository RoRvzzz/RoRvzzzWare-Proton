#pragma once

#include "lobject.h"
#include "lstate.h"

LUAI_FUNC const TValue* luaA_toobject(lua_State* L, int idx);
LUAI_FUNC void luaA_pushvalue(lua_State* L, const TValue* o);
inline void luaA_pushobject(lua_State* L, const TValue* o) { luaA_pushvalue(L, o); }
LUAI_FUNC void luaA_pushclass(lua_State* L, LuauClass* lclass);
LuaTable* getcurrenv(lua_State* L);
