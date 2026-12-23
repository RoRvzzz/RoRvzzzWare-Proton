#pragma once

#include "lobject.h"
#include "ltm.h"
#include "ludata.h"

#define registry(L) (&L->global->registry)

#define EXTRA_STACK 5

#define BASIC_CI_SIZE 8

#define BASIC_STACK_SIZE (2 * LUA_MINSTACK)

struct stringtable {
    int size;
    uint32_t saltmult;
    TString** hash;
    uint32_t nuse;
    uint8_t hashshift;
    char gap_0[0x3];
    uint32_t saltadd;
};

struct CallInfo {
    StkId base;
    StkId func;
    StkId top;
    Proto* p;
    union {
        const Instruction* savedpc;
        int errfunc;
    };
    int nresults;
    unsigned int flags;
};

#define LUA_CALLINFO_RETURN (1 << 0)
#define LUA_CALLINFO_HANDLE (1 << 1)
#define LUA_CALLINFO_NATIVE (1 << 2)
#define LUA_CALLINFO_OPYIELD (1 << 3)
#define LUA_CALLINFO_PCALL (1 << 4)

#define TAGGED_PAGESET_BASE (LUA_TSTRING)
#define TAGGED_PAGESET_SIZE (LUA_T_COUNT - TAGGED_PAGESET_BASE)

#define curr_func(L) (clvalue(L->ci->func))
#define ci_func(ci) (clvalue((ci)->func))
#define f_isLua(ci) (!ci_func(ci)->isC)
#define isLua(ci) (ttisfunction((ci)->func) && f_isLua(ci))

struct GCStats
{
    int32_t triggerterms[32] = {0};
    uint32_t triggertermpos = 0;
    int32_t triggerintegral = 0;

    size_t atomicstarttotalsizebytes = 0;
    size_t endtotalsizebytes = 0;
    size_t heapgoalsizebytes = 0;

    double starttimestamp = 0;
    double atomicstarttimestamp = 0;
    double endtimestamp = 0;
};

#ifdef LUAI_GCMETRICS
struct GCCycleMetrics
{
    size_t starttotalsizebytes = 0;
    size_t heaptriggersizebytes = 0;

    double pausetime = 0.0;

    double starttimestamp = 0.0;
    double endtimestamp = 0.0;

    double marktime = 0.0;
    double markassisttime = 0.0;
    double markmaxexplicittime = 0.0;
    size_t markexplicitsteps = 0;
    size_t markwork = 0;

    double atomicstarttimestamp = 0.0;
    size_t atomicstarttotalsizebytes = 0;
    double atomictime = 0.0;

    double atomictimeupval = 0.0;
    double atomictimeweak = 0.0;
    double atomictimegray = 0.0;
    double atomictimeembedder = 0.0;
    double atomictimeclear = 0.0;

    double sweeptime = 0.0;
    double sweepassisttime = 0.0;
    double sweepmaxexplicittime = 0.0;
    size_t sweepexplicitsteps = 0;
    size_t sweepwork = 0;

    size_t assistwork = 0;
    size_t explicitwork = 0;

    size_t propagatework = 0;
    size_t propagateagainwork = 0;

    size_t endtotalsizebytes = 0;
};

struct GCMetrics
{
    double stepexplicittimeacc = 0.0;
    double stepassisttimeacc = 0.0;

    uint64_t completedcycles = 0;

    GCCycleMetrics lastcycle;
    GCCycleMetrics currcycle;
};
#endif

struct lua_ExecutionCallbacks
{
    void* context;
    void (*close)(lua_State* L);
    void (*destroy)(lua_State* L, Proto* proto);
    int (*enter)(lua_State* L, Proto* proto);
    void (*disable)(lua_State* L, Proto* proto);
    size_t (*getmemorysize)(lua_State* L, Proto* proto);
    uint8_t (*gettypemapping)(lua_State* L, const char* str, size_t len);
    char* (*getcounterdata)(
        lua_State* L,
        Proto* proto,
        size_t* count
    );
    Proto* (*inlinefunction)(lua_State* L, Closure* caller, Closure* target, uint32_t pc);

    void (*examinefunction)(lua_State* L, Proto* proto);
    void (*commitfunctions)(lua_State* L);
};

struct lua_UdataDirectAccessData
{
    TValue indextm;
    TValue newindextm;
    TValue namecalltm;
    lua_UserdataDirectAccess index;
    lua_UserdataDirectAccess newindex;
    lua_UserdataDirectNamecall namecall;
};

struct LuauPageset
{
    struct lua_Page* freepages[LUA_SIZECLASSES];
    struct lua_Page* allpages;
    struct lua_Page* sweeppage;
};

struct global_State {
    size_t GCthreshold;
    size_t totalbytes;
    uint8_t gcdisabled;
    uint8_t gcstate;
    uint8_t currentwhite;
    char gap_0[0x5];
    GCObject* gray;
    GCObject* weak;
    GCObject* grayagain;
    lua_Alloc frealloc;
    void* ud;
    stringtable strt;
    int gcgoal;
    int gcstepmul;
    int gcstepsize;
    char gap_1[0x4];
    struct lua_Page* sweepgcopage;
    struct lua_Page* freegcopages[LUA_SIZECLASSES];
    struct lua_Page* allgcopages;
    UpVal uvhead;
    struct lua_State* mainthread;
    struct lua_Page* allpages;
    struct lua_Page* freepages[LUA_SIZECLASSES];
    struct LuaTable* mt[LUA_T_COUNT];
    TString* tmname[TM_N];
    TString* ttname[LUA_T_COUNT];
    struct lua_Page* allgcopages_cage;
    void* cageud;
    lua_CageAlloc cagealloc;
    struct lua_Page* freegcopages_cage[LUA_SIZECLASSES];
    struct lua_Page* sweepgcopage_cage;
    TValue pseudotemp;
    TValue registry;
    int registryfree : 28;
    struct lua_jmpbuf* errorjmp;
    uint64_t ptrenckey[4];
    uint64_t rngstate;
    lua_Callbacks cb;
    lua_ExecutionCallbacks ecb;
    alignas(16) uint8_t ecbdata[LUA_EXECUTION_CALLBACK_STORAGE];
    lua_UdataDirectAccessData udatadirect[UTAG_INTERNAL_LIMIT];
    LuauPageset taggedpageset[TAGGED_PAGESET_SIZE];
    int sweeppageset;
    size_t memcatbytes[LUA_MEMORY_CATEGORIES];
    void (*udatagc[LUA_UTAG_LIMIT])(struct lua_State*, void*);
    lua_UserdataMark udatamark[LUA_UTAG_LIMIT];
    LuaTable* udatamt[LUA_UTAG_LIMIT];
    TValue weakregistry;
    int weakregistryfree;
    int weakregistrytop;
    lua_EmbedderGc embeddergc;
    TString* lightuserdataname[LUA_LUTAG_LIMIT];
    struct LuaTable* udatadirectfields[UTAG_INTERNAL_LIMIT];
    struct Closure* builtinPcall;
    struct Closure* builtinXpcall;
    uint64_t ptrenckeynew[8];
    bool ptrencactive;
    char gap_3[0x7];
    struct GCStats gcstats;
    uint32_t lastprotoid;
    uint32_t lastclassid;
#ifdef LUAI_GCMETRICS
    GCMetrics gcmetrics;
#endif
};

struct lua_State {
    CommonHeader;
    uint8_t status;
    uint8_t activememcat;
    bool singlestep;
    bool isactive;
    char gap_0[0x1];
    UpVal* openupval;
    struct RobloxExtraSpace* userdata;
    StkId top;
    global_State* global;
    StkId stack_last;
    StkId base;
    StkId stack;
    CallInfo* ci;
    LSTATE_STACKSIZE_ENC<int> stacksize;
    int size_ci;
    LuaTable* finalizers;
    unsigned short nCcalls;
    unsigned short baseCcalls;
    int cachedslot;
    GCObject* gclist;
    TString* namecall;
    LuaTable* gt;
    CallInfo* end_ci;
    CallInfo* base_ci;
};

union GCObject
{
    GCheader gch;
    struct TString ts;
    struct Udata u;
    struct Closure cl;
    struct LuaTable h;
    struct Proto p;
    struct UpVal uv;
    struct lua_State th;
    struct LuauBuffer buf;
    struct LuauClass lclass;
    struct LuauObject lobject;
    struct LuauVector vec;
};

#define gco2ts(o) check_exp((o)->gch.tt == LUA_TSTRING, &((o)->ts))
#define gco2u(o) check_exp((o)->gch.tt == LUA_TUSERDATA, &((o)->u))
#define gco2cl(o) check_exp((o)->gch.tt == LUA_TFUNCTION, &((o)->cl))
#define gco2h(o) check_exp((o)->gch.tt == LUA_TTABLE, &((o)->h))
#define gco2p(o) check_exp((o)->gch.tt == LUA_TPROTO, &((o)->p))
#define gco2uv(o) check_exp((o)->gch.tt == LUA_TUPVAL, &((o)->uv))
#define gco2th(o) check_exp((o)->gch.tt == LUA_TTHREAD, &((o)->th))
#define gco2buf(o) check_exp((o)->gch.tt == LUA_TBUFFER, &((o)->buf))
#define gco2class(o) check_exp((o)->gch.tt == LUA_TCLASS, &((o)->lclass))
#define gco2object(o) check_exp((o)->gch.tt == LUA_TOBJECT, &((o)->lobject))
#define gco2vec(o) check_exp((o)->gch.tt == LUA_TVECTOR, &((o)->vec))

#define obj2gco(v) check_exp(iscollectable(v), cast_to(GCObject*, (v) + 0))

LUAI_FUNC lua_State* luaE_newthread(lua_State* L);
LUAI_FUNC void luaE_freethread(lua_State* L, lua_State* L1, struct lua_Page* page);
