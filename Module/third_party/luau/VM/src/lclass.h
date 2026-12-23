#pragma once

#include "lmem.h"
#include "lobject.h"

LUAI_FUNC LuauClass* luaR_newclass(
    lua_State* L,
    TString* name,
    LuaTable* memberstooffset,
    TString** offsettomember,
    uint32_t numberofinstancemembers,
    uint32_t numberofstaticmembers,
    uint8_t numberofprivatefields,
    uint8_t numberofprivatemethods,
    LuaTable* envt
);

LUAI_FUNC LuauClass* luaR_inheritclass(lua_State* L, const LuauClass* child, LuauClass* parent);

LUAI_FUNC void luaR_addpublicstaticmember(lua_State* L, LuauClass* classobject, TString* name, TValue* value);

LUAI_FUNC void luaR_addprivatestaticmember(lua_State* L, LuauClass* classobject, uint8_t pindex, TValue* value);

LUAI_FUNC void luaR_freeclass(lua_State* L, LuauClass* classobject, lua_Page* page);

LUAI_FUNC int luaR_defaultcreateobject(lua_State* L);

LUAI_FUNC int luaR_constructobject(lua_State* L);

LUAI_FUNC void luaR_tryconstructobject(lua_State* L, StkId target, StkId maybeclass, uint32_t slotid);

LUAI_FUNC void luaR_freeobject(lua_State* L, LuauObject* classinstance, lua_Page* page);

LUAI_FUNC bool luaR_isinstance(const LuauObject* inst, const LuauClass* cls);

LUAI_FUNC bool luaR_issubclass(const LuauClass* child, const LuauClass* ancestor);

#define luaR_offsettomemberlength(cls) ((cls)->numberofmembers - static_cast<uint32_t>((cls)->numberofprivatestaticmembers))

#define luaR_checkpublicmemberoffset(inst, offset) \
    (offset < luaR_offsettomemberlength((inst)->lclass) && (inst)->lclass->offsettomember[offset] != NULL)

#define luaR_numstaticmembers(cls) ((cls)->numberofmembers - (cls)->numberofinstancemembers)

#define luaR_privatestaticmember(cls, pindex) (LUAU_ASSERT((pindex) < (cls)->numberofprivatestaticmembers), &(cls)->privatestaticmembers[pindex])

#define luaR_lookupmemberatoffset(inst, offset) \
    (LUAU_ASSERT(luaR_checkpublicmemberoffset(inst, offset)), \
     offset < (inst)->lclass->numberofinstancemembers ? &(inst)->members[offset] \
                                                      : &(inst)->lclass->staticmembers[offset - inst->lclass->numberofinstancemembers])
