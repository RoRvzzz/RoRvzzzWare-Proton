#include "lclass.h"

#include "lapi.h"
#include "lfunc.h"
#include "lgc.h"
#include "lmem.h"
#include "lobject.h"
#include "lstate.h"
#include "lstring.h"
#include "ltable.h"
#include "ltm.h"
#include "lualib.h"
#include "lvm.h"

#include <math.h>

LUAU_FASTFLAG(LuauLoadExplicitGcDisable)

LuauClass* luaR_newblankclass(lua_State* L, TString* name, bool isopen)
{
    LuauClass* classobject = luaM_newgco(L, LuauClass, sizeof(LuauClass), L->activememcat, LUA_TCLASS);
    luaC_init(L, classobject, LUA_TCLASS);
    classobject->name = name;

    classobject->id = L->global->lastclassid == 0 ? 0 : L->global->lastclassid++;

    classobject->super = NULL;
    classobject->staticmembers = NULL;
    classobject->privatestaticmembers = NULL;
    classobject->memberstooffset = NULL;
    classobject->offsettomember = NULL;
    classobject->metatable = NULL;
    classobject->instancemetatable = NULL;
    classobject->numberofinstancemembers = 0u;
    classobject->numberofmembers = 0u;
    classobject->numberofprivatefields = 0u;
    classobject->ownprivatefieldsstart = 0u;
    classobject->numberofprivatestaticmembers = 0u;
    classobject->isopen = isopen;
    classobject->hasuserinitinchain = false;

    return classobject;
}

static void luaR_setupconstructor(lua_State* L, LuauClass* classobject, LuaTable* env)
{
    LUAU_ASSERT(iswhite(obj2gco(classobject)));

    classobject->metatable = luaH_new(L, 0, 1);

    Closure* constructor = luaF_newCclosure(L, 0, env);
    constructor->c.f = luaR_constructobject;
    constructor->c.debugname = luaS_new(L, "luaR_constructobject");

    constructor->c.cont = NULL;

    TValue* callSlot = luaH_setstr(L, classobject->metatable, L->global->tmname[TM_CALL]);
    LUAU_ASSERT(ttisnil(callSlot));
    setclvalue(L, callSlot, constructor);

    classobject->metatable->readonly = true;

    Closure* defaultCtor = luaF_newCclosure(L, 1, env);
    defaultCtor->c.f = luaR_defaultcreateobject;
    defaultCtor->c.debugname = luaS_new(L, "luaR_defaultcreateobject");

    setclassvalue(L, &defaultCtor->c.upvals[0], classobject);

    defaultCtor->c.cont = NULL;

    TString* initKey = luaS_new(L, "__init");
    const TValue* initIndex = luaH_getstr(classobject->memberstooffset, initKey);
    const double initDouble = nvalue(initIndex);
    LUAU_ASSERT(initDouble >= classobject->numberofinstancemembers && initDouble < classobject->numberofmembers);
    const uint32_t initOffset = uint32_t(initDouble) - classobject->numberofinstancemembers;

    setclvalue(L, &classobject->staticmembers[initOffset], defaultCtor);
}

LuauClass* luaR_newclass(
    lua_State* L,
    TString* name,
    LuaTable* memberstooffset,
    TString** offsettomember,
    uint32_t numberofinstancemembers,
    uint32_t numberofstaticmembers,
    uint8_t numberofprivatefields,
    uint8_t numberofprivatemethods,
    LuaTable* envt
)
{
    LUAU_ASSERT(L->global->GCthreshold == SIZE_MAX && "GC must be paused");
    LuauClass* classobject = luaR_newblankclass(L, name, false);

    classobject->staticmembers = luaM_newarray(L, numberofstaticmembers, TValue, classobject->memcat);
    for (uint32_t i = 0; i < numberofstaticmembers; i++)
        setnilvalue(&classobject->staticmembers[i]);

    classobject->memberstooffset = memberstooffset;
    classobject->offsettomember = offsettomember;

    classobject->numberofinstancemembers = numberofinstancemembers;
    classobject->numberofmembers = numberofinstancemembers + numberofstaticmembers;

    classobject->numberofprivatefields = static_cast<uint32_t>(numberofprivatefields);
    LUAU_ASSERT(numberofprivatefields <= numberofinstancemembers);
    classobject->ownprivatefieldsstart = numberofinstancemembers - static_cast<uint32_t>(numberofprivatefields);

    LUAU_ASSERT(numberofprivatemethods <= numberofstaticmembers);
    classobject->numberofprivatestaticmembers = numberofprivatemethods;
    classobject->privatestaticmembers = classobject->staticmembers + (numberofstaticmembers - static_cast<uint32_t>(numberofprivatemethods));

    luaR_setupconstructor(L, classobject, envt);

    return classobject;
}

void luaR_registerstaticmember(
    lua_State* L,
    LuauClass* classObject,
    TString* memberName,
    const TValue* val,
    uint32_t offset,
    uint32_t staticMemberOffset
)
{
    LUAU_ASSERT(iswhite(obj2gco(classObject)));
    LUAU_ASSERT(memberName != NULL);

    setobj2class(L, &classObject->staticmembers[staticMemberOffset], val);

    classObject->offsettomember[offset] = memberName;

    TValue* offsetVal = luaH_setstr(L, classObject->memberstooffset, memberName);
    setnvalue(offsetVal, offset);
}

LuauClass* luaR_inheritclass(lua_State* L, const LuauClass* child, LuauClass* parent)
{
    if (!parent->isopen)
        luaG_runerror(L, "Non-open class '%s' cannot be extended", getstr(parent->name));

    if (parent->numberofinstancemembers > 0)
    {
        for (uint32_t idx = 0; idx < parent->numberofinstancemembers; idx++)
        {
            TString* memberName = parent->offsettomember[idx];
            if (!memberName)
                continue;

            const TValue* existing = luaH_getstr(child->memberstooffset, memberName);
            if (ttisnil(existing))
                continue;

            luaG_runerror(
                L,
                "Cannot override instance member '%s' of parent class '%s' in child class '%s'",
                getstr(memberName),
                getstr(parent->name),
                getstr(child->name)
            );
        }
    }

    LuauClass* newClass = luaR_newblankclass(L, child->name, child->isopen);

    newClass->super = parent;

    uint32_t numStaticMembersToCopy = 0;

    const uint32_t parentPublicStaticsEnd = luaR_offsettomemberlength(parent);
    for (uint32_t idx = parent->numberofinstancemembers; idx < parentPublicStaticsEnd; idx++)
    {
        TString* memberName = parent->offsettomember[idx];
        LUAU_ASSERT(memberName);
        const TValue* existing = luaH_getstr(child->memberstooffset, memberName);
        if (ttisnil(existing))
            numStaticMembersToCopy++;
    }

    uint32_t numMembers = child->numberofmembers + parent->numberofinstancemembers + numStaticMembersToCopy;

    newClass->offsettomember = luaM_newarray(L, numMembers - child->numberofprivatestaticmembers, TString*, newClass->memcat);
    newClass->numberofmembers = numMembers;

    newClass->memberstooffset =
        luaH_new(L, 0, numMembers - child->numberofprivatefields - parent->numberofprivatefields - child->numberofprivatestaticmembers);

    newClass->hasuserinitinchain = parent->hasuserinitinchain;

    uint32_t offset = 0;

    if (parent->numberofinstancemembers > 0)
    {
        for (; offset < parent->numberofinstancemembers; offset++)
        {
            TString* memberName = parent->offsettomember[offset];

            newClass->offsettomember[offset] = memberName;

            if (memberName)
            {
                TValue* val = luaH_setstr(L, newClass->memberstooffset, memberName);
                setnvalue(val, offset);
            }
        }
    }

    if (child->numberofinstancemembers > 0)
    {
        for (uint32_t idx = 0; idx < child->numberofinstancemembers; idx++, offset++)
        {
            TString* memberName = child->offsettomember[idx];

            newClass->offsettomember[offset] = memberName;

            if (memberName)
            {
                TValue* val = luaH_setstr(L, newClass->memberstooffset, memberName);
                setnvalue(val, offset);
            }
        }
    }

    newClass->numberofprivatefields = child->numberofprivatefields + parent->numberofprivatefields;
    newClass->ownprivatefieldsstart = child->ownprivatefieldsstart + parent->numberofinstancemembers;

    newClass->staticmembers = luaM_newarray(L, numMembers - offset, TValue, newClass->memcat);
    uint32_t privateMethodOffset =
        child->numberofmembers - child->numberofinstancemembers - static_cast<uint32_t>(child->numberofprivatestaticmembers) + numStaticMembersToCopy;
    newClass->privatestaticmembers = newClass->staticmembers + privateMethodOffset;
    newClass->numberofprivatestaticmembers = child->numberofprivatestaticmembers;
    newClass->numberofinstancemembers = offset;

    uint32_t numStaticMembersCopied = 0;
    for (uint32_t idx = parent->numberofinstancemembers; idx < parentPublicStaticsEnd; idx++)
    {
        TString* memberName = parent->offsettomember[idx];
        LUAU_ASSERT(memberName);
        const TValue* existing = luaH_getstr(child->memberstooffset, memberName);
        if (ttisnil(existing))
        {
            const TValue* parentVal = &parent->staticmembers[idx - parent->numberofinstancemembers];

            luaR_registerstaticmember(L, newClass, memberName, parentVal, offset, numStaticMembersCopied);

            offset++;
            numStaticMembersCopied++;
        }
    }

    const uint32_t childPublicStaticsEnd = luaR_offsettomemberlength(child);
    for (uint32_t idx = child->numberofinstancemembers; idx < childPublicStaticsEnd; idx++)
    {
        TString* memberName = child->offsettomember[idx];
        const TValue* childVal = &child->staticmembers[idx - child->numberofinstancemembers];
        luaR_registerstaticmember(L, newClass, memberName, childVal, offset, numStaticMembersCopied);
        offset++;
        numStaticMembersCopied++;
    }

    for (uint32_t i = 0; i < child->numberofprivatestaticmembers; i++)
    {
        setobj2class(L, &newClass->privatestaticmembers[i], &child->privatestaticmembers[i]);
        numStaticMembersCopied++;
    }

    LUAU_ASSERT(numStaticMembersCopied == numStaticMembersToCopy + (child->numberofmembers - child->numberofinstancemembers));

    if (parent->instancemetatable)
        newClass->instancemetatable = luaH_clone(L, parent->instancemetatable);

    luaR_setupconstructor(L, newClass, getcurrenv(L));

    return newClass;
}

void luaR_addpublicstaticmember(lua_State* L, LuauClass* classobject, TString* name, TValue* value)
{
    LUAU_ASSERT(classobject->staticmembers != nullptr);
    const TValue* offset = luaH_getstr(classobject->memberstooffset, name);
    const uint32_t offsetint = uint32_t(nvalue(offset));
    LUAU_ASSERT(offsetint >= classobject->numberofinstancemembers && offsetint < classobject->numberofmembers);
    LUAU_ASSERT(ttisfunction(value) && value->value.gc->gch.tt == LUA_TFUNCTION);
    setobj2class(L, &classobject->staticmembers[offsetint - classobject->numberofinstancemembers], value);
    luaC_barrier(L, classobject, value);

    classobject->hasuserinitinchain |= (name == luaS_newlstr(L, "__init", 6));

    bool isMetamethod = (name == luaS_newlstr(L, "__tostring", 10));
    for (int i = 0; i < TM_N && !isMetamethod; i++)
        isMetamethod = (name == L->global->tmname[i]);

    if (isMetamethod)
    {
        if (!classobject->instancemetatable)
        {
            classobject->instancemetatable = luaH_new(L, 0, 1);
            luaC_objbarrier(L, classobject, classobject->instancemetatable);
        }
        else
        {
            global_State* g = L->global;
            bool isComparisonMetamethod = (name == g->tmname[TM_EQ]) || (name == g->tmname[TM_LT]) || (name == g->tmname[TM_LE]);

            if (isComparisonMetamethod)
            {
                const TValue* existing = luaH_getstr(classobject->instancemetatable, name);
                if (!ttisnil(existing))
                    luaG_runerror(
                        L, "Overriding comparison metamethods is not allowed ('%s' in class '%s')", getstr(name), getstr(classobject->name)
                    );
            }
        }
        TValue* dest = luaH_setstr(L, classobject->instancemetatable, name);
        setobj2t(L, dest, value);
        luaC_barrier(L, classobject->instancemetatable, value);
    }
}

LuauObject* luaR_newblankobject(lua_State* L, LuauClass* classobject)
{
    LuauObject* object = luaM_newgco(L, LuauObject, sizeof(LuauObject), L->activememcat, LUA_TOBJECT);
    memset(object, 0, sizeof(LuauObject));
    luaC_init(L, object, LUA_TOBJECT);
    object->lclass = classobject;
    object->members = luaM_newarray(L, classobject->numberofinstancemembers, TValue, L->activememcat);
    object->numberofmembers = classobject->numberofinstancemembers;

    return object;
}

void luaR_addprivatestaticmember(lua_State* L, LuauClass* classobject, uint8_t pindex, TValue* value)
{
    LUAU_ASSERT(classobject->staticmembers != nullptr);
    TValue* slot = luaR_privatestaticmember(classobject, pindex);
    setobj2class(L, slot, value);
    luaC_barrier(L, classobject, value);
}

int luaR_constructobject(lua_State* L)
{
    LuauClass* classobject = classvalue(L->base);

    LuauObject* self = luaR_newblankobject(L, classobject);

    for (uint32_t idx = 0; idx < self->numberofmembers; idx++)
        setnilvalue(&self->members[idx]);

    TString* initKey = luaS_new(L, "__init");
    const TValue* initIndex = luaH_getstr(classobject->memberstooffset, initKey);
    const uint32_t initOffset = uint32_t(nvalue(initIndex)) - classobject->numberofinstancemembers;

    const TValue* initFunction = &classobject->staticmembers[initOffset];

    int numargs = int(L->top - L->base) - 1;

    setobjectvalue(L, L->top, self);
    L->top++;

    luaD_checkstack(L, 2 + numargs);

    StkId argsBase = L->top;
    setobj2s(L, L->top++, initFunction);

    setobjectvalue(L, L->top++, self);

    for (int i = 1; i < numargs + 1; i++)
        setobj2s(L, L->top++, L->base + i);

    luaD_call(L, argsBase, 0);

    return 1;
}

int luaR_defaultcreateobject(lua_State* L)
{
    Closure* cl = clvalue(L->ci->func);
    LuauClass* classobject = classvalue(&cl->c.upvals[0]);

    if (classobject->hasuserinitinchain)
        luaL_error(L, "Class %s must define a constructor because it is derived from a class that defines one", getstr(classobject->name));
    else if (classobject->numberofprivatefields != 0)
    {
        if (classobject->super)
            luaL_error(L, "Class %s must define a constructor because it or a class it inherits from has private fields", getstr(classobject->name));
        else
            luaL_error(L, "Class %s must define a constructor because it has private fields", getstr(classobject->name));
    }

    int numargs = lua_gettop(L);
    if (numargs != 2)
        luaL_error(L, "The constructor of %s must be called with 2 arguments.  Got %d", getstr(classobject->name), numargs);

    if (!ttisobject(L->base))
        luaL_error(L, "%s.__init must be called with an instance of the class as its first argument", getstr(classobject->name));

    LuauObject* classinst = objectvalue(L->base);
    LUAU_ASSERT(classinst);

    if (classinst->lclass != classobject)
        luaL_errorL(L, "Cannot call %s.__init on an instance of class %s", getstr(classobject->name), getstr(classinst->lclass->name));

    constexpr int propSlot = 1;

    setnilvalue(L->top);
    L->top++;

    for (uint32_t idx = 0; idx < classobject->numberofinstancemembers; idx++)
    {
        if (classobject->offsettomember[idx] == NULL)
            continue;

        TValue key;
        setsvalue(L, &key, classobject->offsettomember[idx]);
        luaV_gettable(L, L->base + propSlot, &key, L->top - 1);
        setobj(L, &classinst->members[idx], L->top - 1);
        luaC_barrier(L, classinst, &classinst->members[idx]);
    }

    L->top--;

    return 0;
}

static LuauClassConstructMatch luaR_classmatchesshape(LuauClass* klass, LuaTable* shape)
{
    if (klass->hasuserinitinchain || klass->numberofprivatefields > 0)
        return LCM_MISMATCH;

    uint32_t membercount = 0;
    bool defaultinit = true;

    for (int i = 0; i < sizenode(shape); i++)
    {
        LuaNode* node = gnode(shape, i);
        const TKey* key = gkey(node);
        const TValue* val = gval(node);

        if (ttisnil(key))
            continue;

        if (!ttisstring(key))
            return LCM_MISMATCH;

        const TValue* offset = luaH_getstr(klass->memberstooffset, tsvalue(key));
        if (!ttisnumber(offset))
            return LCM_MISMATCH;

        if (uint32_t(nvalue(offset)) >= klass->numberofinstancemembers)
            return LCM_MISMATCH;

        membercount++;

        if (!(ttisnumber(val) && nvalue(val) == 0.0 && signbit(nvalue(val)) == false))
            defaultinit = false;
    }

    return defaultinit && membercount == klass->numberofinstancemembers ? LCM_MATCH_ZEROED : LCM_MATCH;
}

static void luaR_constructobjectpartial(lua_State* L, StkId target, LuauClass* klass, LuaTable* shape, LuauClassConstructMatch match)
{
    LuauObject* self = luaR_newblankobject(L, klass);

    if (match == LCM_MATCH_ZEROED)
    {
        for (uint32_t i = 0; i < klass->numberofinstancemembers; i++)
            setnvalue(&self->members[i], 0.0);
    }
    else
    {
        for (uint32_t i = 0; i < klass->numberofinstancemembers; i++)
            setobj2n(L, &self->members[i], luaH_getstr(shape, klass->offsettomember[i]));
    }

    setobjectvalue(L, target, self);
}

void luaR_tryconstructobject(lua_State* L, StkId target, StkId maybeclass, uint32_t slotid)
{
    Proto* p = L->ci->p;

    LUAU_ASSERT(slotid < p->feedbackvecsize);
    FeedbackVectorSlot& slot = p->feedbackvec[slotid];
    LUAU_ASSERT(slot.kind == FeedbackVectorSlotKind::CONSTRUCT);

    LUAU_ASSERT(slot.construct.shape < uint32_t(p->sizek));
    TValue* shape = &p->k[slot.construct.shape];
    LUAU_ASSERT(ttistable(shape));
    LuaTable* shapeTable = hvalue(shape);

    if (!ttisclass(maybeclass))
    {
        sethvalue(L, target, luaH_clone(L, shapeTable));
        return;
    }

    LuauClass* klass = classvalue(maybeclass);

    if (slot.construct.classid != klass->id)
    {
        if (klass->id == 0)
        {
            slot.construct.match = LCM_MISMATCH;
            slot.construct.classid = 0;
        }
        else
        {
            slot.construct.match = luaR_classmatchesshape(klass, shapeTable);
            slot.construct.classid = klass->id;
        }
    }

    if (slot.construct.match != LCM_MISMATCH)
        luaR_constructobjectpartial(L, target, klass, shapeTable, slot.construct.match);
    else
        sethvalue(L, target, luaH_clone(L, shapeTable));
}

bool luaR_isinstance(const LuauObject* inst, const LuauClass* cls)
{
    for (LuauClass* objClass = inst->lclass; objClass != NULL; objClass = objClass->super)
    {
        if (objClass == cls)
            return true;
    }

    return false;
}

bool luaR_issubclass(const LuauClass* child, const LuauClass* ancestor)
{
    for (const LuauClass* objClass = child; objClass != NULL; objClass = objClass->super)
    {
        if (objClass == ancestor)
            return true;
    }

    return false;
}

void luaR_freeclass(lua_State* L, LuauClass* classobject, lua_Page* page)
{
    if (classobject->staticmembers)
    {
        luaM_freearray(
            L, classobject->staticmembers, classobject->numberofmembers - classobject->numberofinstancemembers, TValue, classobject->memcat
        );
    }

    if (classobject->offsettomember)
        luaM_freearray(L, classobject->offsettomember, luaR_offsettomemberlength(classobject), TString*, classobject->memcat);

    luaM_freegco(L, classobject, sizeof(LuauClass), classobject->memcat, page);
}

void luaR_freeobject(lua_State* L, LuauObject* classinstance, lua_Page* page)
{
    if (classinstance->members)
        luaM_freearray(L, classinstance->members, classinstance->numberofmembers, TValue, classinstance->memcat);

    luaM_freegco(L, classinstance, sizeof(LuauObject), classinstance->memcat, page);
}
