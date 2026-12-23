#pragma once

#include "lua.h"
#include "lcommon.h"
#include <Roblox/Offsets.hpp>
#include <Roblox/Encryptions.hpp>
#include "lbytecode.h"

typedef union GCObject GCObject;

#define CommonHeader \
    uint8_t tt; \
    uint8_t memcat; \
    uint8_t marked

typedef struct GCheader
{
    CommonHeader;
} GCheader;

typedef union
{
    GCObject* gc;
    void* p;
    double n;
    int b;
    float v[2];
} Value;

typedef struct lua_TValue
{
    Value value;
    int extra[LUA_EXTRA_SIZE];
    int tt;
} TValue;

#if LUA_VECTOR_SIZE == 4
#define condvector4(vec4expr, vec3expr) vec4expr
#else
#define condvector4(vec4expr, vec3expr) vec3expr
#endif

#if LUA_VECTOR_DOUBLE == 1
#define condvectordouble(vecdoubleexpr, vecfloatexpr) vecdoubleexpr
#else
#define condvectordouble(vecdoubleexpr, vecfloatexpr) vecfloatexpr
#endif

#define ttisnil(o) (ttype(o) == LUA_TNIL)
#define ttisnumber(o) (ttype(o) == LUA_TNUMBER)
#define ttisstring(o) (ttype(o) == LUA_TSTRING)
#define ttistable(o) (ttype(o) == LUA_TTABLE)
#define ttisfunction(o) (ttype(o) == LUA_TFUNCTION)
#define ttisboolean(o) (ttype(o) == LUA_TBOOLEAN)
#define ttisuserdata(o) (ttype(o) == LUA_TUSERDATA)
#define ttisthread(o) (ttype(o) == LUA_TTHREAD)
#define ttisbuffer(o) (ttype(o) == LUA_TBUFFER)
#define ttislightuserdata(o) (ttype(o) == LUA_TLIGHTUSERDATA)
#define ttisvector(o) (ttype(o) == LUA_TVECTOR)
#define ttisupval(o) (ttype(o) == LUA_TUPVAL)
#define ttisclass(o) (ttype(o) == LUA_TCLASS)
#define ttisobject(o) (ttype(o) == LUA_TOBJECT)

#define ttype(o) ((o)->tt)
#define gcvalue(o) check_exp(iscollectable(o), (o)->value.gc)
#define pvalue(o) check_exp(ttislightuserdata(o), (o)->value.p)
#define nvalue(o) check_exp(ttisnumber(o), (o)->value.n)
#define vvalue(o) check_exp(ttisvector(o), condvectordouble((o)->value.gc->vec.v, (o)->value.v))
#define tsvalue(o) check_exp(ttisstring(o), &(o)->value.gc->ts)
#define uvalue(o) check_exp(ttisuserdata(o), &(o)->value.gc->u)
#define clvalue(o) check_exp(ttisfunction(o), &(o)->value.gc->cl)
#define hvalue(o) check_exp(ttistable(o), &(o)->value.gc->h)
#define bvalue(o) check_exp(ttisboolean(o), (o)->value.b)
#define thvalue(o) check_exp(ttisthread(o), &(o)->value.gc->th)
#define bufvalue(o) check_exp(ttisbuffer(o), &(o)->value.gc->buf)
#define upvalue(o) check_exp(ttisupval(o), &(o)->value.gc->uv)
#define classvalue(o) check_exp(ttisclass(o), &(o)->value.gc->lclass)
#define objectvalue(o) check_exp(ttisobject(o), &(o)->value.gc->lobject)

#define l_isfalse(o) (ttisnil(o) || (ttisboolean(o) && bvalue(o) == 0))

#define lightuserdatatag(o) check_exp(ttislightuserdata(o), (o)->extra[0])

#define LU_TAG_ITERATOR LUA_UTAG_LIMIT

#define checkconsistency(obj) LUAU_ASSERT(!iscollectable(obj) || (ttype(obj) == (obj)->value.gc->gch.tt))

#define checkliveness(g, obj) LUAU_ASSERT(!iscollectable(obj) || ((ttype(obj) == (obj)->value.gc->gch.tt) && !isdead(g, (obj)->value.gc)))

#define setnilvalue(obj) ((obj)->tt = LUA_TNIL)

#define setnvalue(obj, x) \
    { \
        TValue* i_o = (obj); \
        i_o->value.n = (x); \
        i_o->tt = LUA_TNUMBER; \
    }

#if LUA_VECTOR_DOUBLE == 1
#define setvvalue(L, obj, x, y, z, w) \
    { \
        TValue* i_o = (obj); \
        LuauVector* i_vec = luaVec_newvector((L), double(x), double(y), double(z), condvector4(double(w), 0)); \
        i_o->value.gc = cast_to(GCObject*, i_vec); \
        i_o->tt = LUA_TVECTOR; \
        checkliveness((L)->global, i_o); \
    }
#else
#define setvvalue(L, obj, x, y, z, w) \
    { \
        TValue* i_o = (obj); \
        float* i_v = i_o->value.v; \
        i_v[0] = float(x); \
        i_v[1] = float(y); \
        i_v[2] = float(z); \
        condvector4(i_v[3] = float(w), (void)(w)); \
        i_o->tt = LUA_TVECTOR; \
    }
#endif

#define setpvalue(obj, x, tag) \
    { \
        TValue* i_o = (obj); \
        i_o->value.p = (x); \
        i_o->extra[0] = (tag); \
        i_o->tt = LUA_TLIGHTUSERDATA; \
    }

#define setbvalue(obj, x) \
    { \
        TValue* i_o = (obj); \
        i_o->value.b = (x); \
        i_o->tt = LUA_TBOOLEAN; \
    }

#define setsvalue(L, obj, x) \
    { \
        TValue* i_o = (obj); \
        i_o->value.gc = cast_to(GCObject*, (x)); \
        i_o->tt = LUA_TSTRING; \
        checkliveness(L->global, i_o); \
    }

#define setuvalue(L, obj, x) \
    { \
        TValue* i_o = (obj); \
        i_o->value.gc = cast_to(GCObject*, (x)); \
        i_o->tt = LUA_TUSERDATA; \
        checkliveness(L->global, i_o); \
    }

#define setthvalue(L, obj, x) \
    { \
        TValue* i_o = (obj); \
        i_o->value.gc = cast_to(GCObject*, (x)); \
        i_o->tt = LUA_TTHREAD; \
        checkliveness(L->global, i_o); \
    }

#define setbufvalue(L, obj, x) \
    { \
        TValue* i_o = (obj); \
        i_o->value.gc = cast_to(GCObject*, (x)); \
        i_o->tt = LUA_TBUFFER; \
        checkliveness(L->global, i_o); \
    }

#define setclvalue(L, obj, x) \
    { \
        TValue* i_o = (obj); \
        i_o->value.gc = cast_to(GCObject*, (x)); \
        i_o->tt = LUA_TFUNCTION; \
        checkliveness(L->global, i_o); \
    }

#define sethvalue(L, obj, x) \
    { \
        TValue* i_o = (obj); \
        i_o->value.gc = cast_to(GCObject*, (x)); \
        i_o->tt = LUA_TTABLE; \
        checkliveness(L->global, i_o); \
    }

#define setptvalue(L, obj, x) \
    { \
        TValue* i_o = (obj); \
        i_o->value.gc = cast_to(GCObject*, (x)); \
        i_o->tt = LUA_TPROTO; \
        checkliveness(L->global, i_o); \
    }

#define setupvalue(L, obj, x) \
    { \
        TValue* i_o = (obj); \
        i_o->value.gc = cast_to(GCObject*, (x)); \
        i_o->tt = LUA_TUPVAL; \
        checkliveness(L->global, i_o); \
    }

#define setobj(L, obj1, obj2) \
    { \
        const TValue* o2 = (obj2); \
        TValue* o1 = (obj1); \
        *o1 = *o2; \
        checkliveness(L->global, o1); \
    }

#define setclassvalue(L, obj, x) \
    { \
        TValue* i_o = (obj); \
        i_o->value.gc = cast_to(GCObject*, (x)); \
        i_o->tt = LUA_TCLASS; \
        checkliveness(L->global, i_o); \
    }

#define setobjectvalue(L, obj, x) \
    { \
        TValue* i_o = (obj); \
        i_o->value.gc = cast_to(GCObject*, (x)); \
        i_o->tt = LUA_TOBJECT; \
        checkliveness(L->global, i_o); \
    }

#define setobj2s setobj
#define setobjt2t setobj
#define setobj2t setobj
#define setobj2n setobj
#define setobj2class setobj

#define setttype(obj, tt) (ttype(obj) = (tt))

#define iscollectable(o) (ttype(o) >= LUA_TSTRING)

struct DirectFieldResult
{
    lua_State* L;
    TValue* slot;
};

typedef TValue* StkId;

struct TString {
    CommonHeader;
    uint16_t lowBits;
    int16_t atom;
    TString* next;
    TSTRING_HASH_ENC<unsigned int> hash;
    unsigned int len;
    char data[1];
};

#define getstr(ts) (ts)->data
#define svalue(o) getstr(tsvalue(o))

struct Udata {
    CommonHeader;
    unsigned char tag;
    int len;
    UDATA_META_ENC<struct LuaTable*> metatable;
    char data[1];
};

typedef struct LuauBuffer
{
    CommonHeader;

    unsigned int len;

    alignas(8) char data[1];
} Buffer;

typedef struct LuauVector
{
    CommonHeader;

    LUA_VECTOR_TYPE v[LUA_VECTOR_SIZE];
} LuauVector;

enum FeedbackVectorSlotKind
{
    CALL_TARGET,
    CONSTRUCT,
};

enum LuauClassConstructMatch
{
    LCM_MISMATCH,
    LCM_MATCH,
    LCM_MATCH_ZEROED,
};

struct FeedbackVectorSlot
{
    FeedbackVectorSlotKind kind;

    union
    {
        struct
        {
            uint32_t pc;
            uint32_t proto;
            uint32_t hits;
        } call_target;

        struct
        {
            uint32_t shape;
            uint32_t classid;
            LuauClassConstructMatch match;
        } construct;
    };
};

enum ProtoExecFlag
{
    PEF_EXECLOCKED = 1 << 0,
    PEF_DEBUGLOCKED = 1 << 1,
};

struct Proto {
    CommonHeader;
    uint8_t is_vararg;
    uint8_t maxstacksize;
    uint8_t nups;
    uint8_t flags;
    uint8_t numparams;
    void* execdata;
    uintptr_t exectarget;
    struct Proto** p;
    PROTO_LINEINFO_ENC<uint8_t*> lineinfo;
    uint32_t execcount;
    char gap_1[0x4];
    PROTO_ABSLINEINFO_ENC<int*> abslineinfo;
    GCObject* gclist;
    PROTO_DEBUGNAME_ENC<TString*> debugname;
    TValue* k;
    Instruction* code;
    const Instruction* codeentry;
    uint8_t execflags;
    char gap_0[0x7];
    PROTO_SOURCE_ENC<TString*> source;
    PROTO_USERDATA_ENC<uint64_t*> userdata;
    PROTO_LOCVARS_ENC<struct LocVar*> locvars;
    PROTO_TYPEINFO_ENC<uint8_t*> typeinfo;
    PROTO_UPVALUES_ENC<TString**> upvalues;
    PROTO_DEBUGINSN_ENC<uint8_t*> debuginsn;
    int sizetypeinfo;
    int sizelocvars;
    int linedefined;
    int sizek;
    int sizelineinfo;
    int bytecodeid;
    int sizecode;
    int sizep;
    int sizeupvalues;
    int linegaplog2;
    FeedbackVectorSlot* feedbackvec;
    uint32_t feedbackvecsize;
    uint32_t funid;
    Proto* optimized;
    Proto* deoptimized;
    uint64_t cost;
    struct LuauLazyChunk* lazychunk;
};

static const uint32_t userdataTypeLimit = LBC_TYPE_TAGGED_USERDATA_END - LBC_TYPE_TAGGED_USERDATA_BASE;

typedef struct LuauLazyChunk
{
    const char* data;
    size_t size;
    void* owner;
    void (*release)(void* owner);

    uint32_t refs;

    struct LuaTable* envt;
    struct LuaTable* importenv;

    uint8_t memcat;
    uint8_t version;
    uint8_t typesversion;
    uint8_t userdataRemapping[userdataTypeLimit];

    uint32_t* stringOffsets;
    uint32_t stringCount;
    uint32_t* protoOffsets;
    uint32_t protoCount;
} LuauLazyChunk;

typedef struct LocVar
{
    TString* varname;
    int startpc;
    int endpc;
    uint8_t reg;
} LocVar;

struct UpVal {
    CommonHeader;
    uint8_t markedopen;
    TValue* v;
    struct {
        union {
            struct {
                UpVal* prev;
                UpVal* next;
                UpVal* threadnext;
            } open;
            TValue value;
        };
    } u;
};

#define upisopen(up) ((up)->v != &(up)->u.value)

struct Closure {
    CommonHeader;
    uint8_t stacksize;
    uint8_t preload;
    uint8_t isC;
    uint8_t nupvalues;
    char gap_0[0x1];
    GCObject* gclist;
    LuaTable* env;
    union {
        struct {
            TString* debugname;
            CLOSURE_CONT_ENC<lua_Continuation> cont;
            lua_CFunction f;
            TValue upvals[1];
        } c;
        struct {
            Proto* p;
            TValue uprefs[1];
        } l;
    };
};

#define iscfunction(o) (ttype(o) == LUA_TFUNCTION && clvalue(o)->isC)
#define isLfunction(o) (ttype(o) == LUA_TFUNCTION && !clvalue(o)->isC)

typedef struct TKey
{
    ::Value value;
    int extra[LUA_EXTRA_SIZE];
    unsigned tt : 4;
    int next : 28;
} TKey;

typedef struct LuaNode
{
    TValue val;
    TKey key;
} LuaNode;

#define setnodekey(L, node, obj) \
    { \
        LuaNode* n_ = (node); \
        const TValue* i_o = (obj); \
        n_->key.value = i_o->value; \
        memcpy(n_->key.extra, i_o->extra, sizeof(n_->key.extra)); \
        n_->key.tt = i_o->tt; \
        checkliveness(L->global, i_o); \
    }

#define getnodekey(L, obj, node) \
    { \
        TValue* i_o = (obj); \
        const LuaNode* n_ = (node); \
        i_o->value = n_->key.value; \
        memcpy(i_o->extra, n_->key.extra, sizeof(i_o->extra)); \
        i_o->tt = n_->key.tt; \
        checkliveness(L->global, i_o); \
    }

struct LuaTable {
    CommonHeader;
    uint8_t safeenv;
    uint8_t lsizenode;
    uint8_t nodemask8;
    uint8_t readonly;
    uint8_t tmcache;
    int sizearray;
    union {
        int lastfree;
        int aboundary;
    };
    LuaTable* metatable;
    GCObject* gclist;
    LuaNode* node;
    TValue* array;
};

typedef struct LuauClass
{
    CommonHeader;

    GCObject* gclist;

    TString* name;

    uint32_t id;

    LuauClass* super;

    TValue* staticmembers;
    TValue* privatestaticmembers;

    LuaTable* memberstooffset;

    TString** offsettomember;

    LuaTable* metatable;

    LuaTable* instancemetatable;

    uint32_t numberofinstancemembers;

    uint32_t numberofmembers;

    uint32_t numberofprivatefields;
    uint32_t ownprivatefieldsstart;

    uint8_t numberofprivatestaticmembers;

    bool isopen;

    bool hasuserinitinchain;
} LuauClass;

typedef struct LuauObject
{
    CommonHeader;

    GCObject* gclist;

    LuauClass* lclass;

    uint32_t numberofmembers;

    TValue* members;
} LuauObject;

#define lmod(s, size) (check_exp((size & (size - 1)) == 0, (cast_to(int, (s) & ((size) - 1)))))

#define twoto(x) ((int)(1 << (x)))
#define sizenode(t) (twoto((t)->lsizenode))
#define hasmetacache(t) (((t)->readonly & 2) != 0)
#define getmetacache(t, event) ((t)->array - (1 + (event)))

#define luaO_nilobject reinterpret_cast<TValue*>(Offsets::Luau::LuaO_NilObject)

LUAI_DATA const TValue luaO_nilobject_;

#define ceillog2(x) (luaO_log2((x) - 1) + 1)

LUAI_FUNC int luaO_log2(unsigned int x);
LUAI_FUNC int luaO_rawequalObj(const TValue* t1, const TValue* t2);
LUAI_FUNC int luaO_rawequalKey(const TKey* t1, const TValue* t2);
LUAI_FUNC int luaO_str2d(const char* s, double* result);
LUAI_FUNC const char* luaO_pushvfstring(lua_State* L, const char* fmt, va_list argp);
LUAI_FUNC const char* luaO_pushfstring(lua_State* L, const char* fmt, ...);
LUAI_FUNC const char* luaO_chunkid(char* buf, size_t buflen, const char* source, size_t srclen);
