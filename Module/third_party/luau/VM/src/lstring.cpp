#include "lstring.h"

#include "lgc.h"
#include "lmem.h"

#include <string.h>

LUAU_FASTFLAGVARIABLE(LuauSaltedInterningTable)

constexpr uint16_t kStringLowBitsInit = 0xFFFF;

#define salthash(hash, saltmult, saltadd) uint32_t((saltmult) * (hash) + (saltadd))
#define tobucket(hash, hashshift) int((hash) >> (hashshift))

unsigned int luaS_hash(const char* str, size_t len)
{
    unsigned int a = 0, b = 0;
    unsigned int h = unsigned(len);

    while (len >= 32)
    {
#define rol(x, s) ((x >> s) | (x << (32 - s)))
#define mix(u, v, w) a ^= h, a -= rol(h, u), b ^= a, b -= rol(a, v), h ^= b, h -= rol(b, w)

        uint32_t block[3];
        memcpy(block, str, 12);

        a += block[0];
        b += block[1];
        h += block[2];
        mix(14, 11, 25);
        str += 12;
        len -= 12;

#undef mix
#undef rol
    }

    for (size_t i = len; i > 0; --i)
        h ^= (h << 5) + (h >> 2) + (uint8_t)str[i - 1];

    return h;
}

static void luaS_rehash(lua_State* L, int newsize, uint32_t saltmult, uint32_t saltadd)
{
    global_State* g = L->global;
    TString** newhash = luaM_newarray(L, newsize, TString*, 0);
    stringtable* tb = &g->strt;
    uint8_t hashshift = uint8_t(32 - luaO_log2(unsigned(newsize)));
    for (int i = 0; i < newsize; i++)
        newhash[i] = NULL;
    for (int i = 0; i < tb->size; i++)
    {
        TString* p = tb->hash[i];
        while (p)
        {
            TString* next = p->next;
            unsigned int h = p->hash;
            unsigned int saltedh = salthash(h, saltmult, saltadd);
            int h1 = tobucket(saltedh, hashshift);
            LUAU_ASSERT(unsigned(h1) < unsigned(newsize));
            p->next = newhash[h1];
            newhash[h1] = p;
            p = next;
        }
    }
    luaM_freearray(L, tb->hash, tb->size, TString*, 0);
    tb->size = newsize;
    tb->hash = newhash;
    tb->saltmult = saltmult;
    tb->saltadd = saltadd;
    tb->hashshift = hashshift;
}

void luaS_resize(lua_State* L, int newsize)
{
    if (FFlag::LuauSaltedInterningTable)
    {
        stringtable* tb = &L->global->strt;
        luaS_rehash(L, newsize, tb->saltmult, tb->saltadd);
    }
    else
    {
        TString** newhash = luaM_newarray(L, newsize, TString*, 0);
        stringtable* tb = &L->global->strt;
        for (int i = 0; i < newsize; i++)
            newhash[i] = NULL;
        for (int i = 0; i < tb->size; i++)
        {
            TString* p = tb->hash[i];
            while (p)
            {
                TString* next = p->next;
                unsigned int h = p->hash;
                int h1 = lmod(h, newsize);
                LUAU_ASSERT(cast_int(h % newsize) == lmod(h, newsize));
                p->next = newhash[h1];
                newhash[h1] = p;
                p = next;
            }
        }
        luaM_freearray(L, tb->hash, tb->size, TString*, 0);
        tb->size = newsize;
        tb->hash = newhash;
    }
}

void luaS_sethashsalt(lua_State* L, uint32_t saltmult, uint32_t saltadd)
{
    LUAU_ASSERT(FFlag::LuauSaltedInterningTable);

    saltmult |= 1;

    stringtable* tb = &L->global->strt;

    if (tb->saltmult == saltmult && tb->saltadd == saltadd)
        return;

    luaS_rehash(L, tb->size, saltmult, saltadd);
}

static TString* newlstr(lua_State* L, const char* str, size_t l, unsigned int h, unsigned int saltedh)
{
    if (l > MAXSSIZE)
        luaM_toobig(L);

    TString* ts = luaM_newgco(L, TString, sizestring(l), L->activememcat, LUA_TSTRING);
    luaC_init(L, ts, LUA_TSTRING);
    ts->lowBits = kStringLowBitsInit;
    ts->atom = ATOM_UNDEF;
    ts->hash = h;
    ts->len = unsigned(l);

    memcpy(ts->data, str, l);
    ts->data[l] = '\0';

    stringtable* tb = &L->global->strt;

    if (FFlag::LuauSaltedInterningTable)
    {
        saltedh = tobucket(saltedh, tb->hashshift);
        ts->next = tb->hash[saltedh];
        tb->hash[saltedh] = ts;
    }
    else
    {
        h = lmod(h, tb->size);
        ts->next = tb->hash[h];
        tb->hash[h] = ts;
    }

    tb->nuse++;
    if (tb->nuse > cast_to(uint32_t, tb->size) && tb->size <= INT_MAX / 2)
        luaS_resize(L, tb->size * 2);

    return ts;
}

TString* luaS_bufstart(lua_State* L, size_t size)
{
    if (size > MAXSSIZE)
        luaM_toobig(L);

    TString* ts = luaM_newgco(L, TString, sizestring(size), L->activememcat, LUA_TSTRING);
    luaC_init(L, ts, LUA_TSTRING);
    ts->lowBits = kStringLowBitsInit;
    ts->atom = ATOM_UNDEF;
    ts->hash = 0;
    ts->len = unsigned(size);

    ts->next = NULL;

    return ts;
}

TString* luaS_buffinish(lua_State* L, TString* ts)
{
    unsigned int h = luaS_hash(ts->data, ts->len);
    stringtable* tb = &L->global->strt;
    unsigned int saltedh = FFlag::LuauSaltedInterningTable ? salthash(h, tb->saltmult, tb->saltadd) : 0;
    int bucket = FFlag::LuauSaltedInterningTable ? int(tobucket(saltedh, tb->hashshift)) : lmod(h, tb->size);

    for (TString* el = tb->hash[bucket]; el != NULL; el = el->next)
    {
        if (el->len == ts->len && memcmp(el->data, ts->data, ts->len) == 0)
        {
            if (isdead(L->global, obj2gco(el)))
                changewhite(obj2gco(el));

            return el;
        }
    }

    LUAU_ASSERT(ts->next == NULL);

    ts->hash = h;
    ts->data[ts->len] = '\0';
    ts->atom = ATOM_UNDEF;
    ts->next = tb->hash[bucket];
    tb->hash[bucket] = ts;

    tb->nuse++;
    if (tb->nuse > cast_to(uint32_t, tb->size) && tb->size <= INT_MAX / 2)
        luaS_resize(L, tb->size * 2);

    return ts;
}

TString* luaS_newlstr(lua_State* L, const char* str, size_t l)
{
    if (FFlag::LuauSaltedInterningTable)
    {
        global_State* g = L->global;
        unsigned int h = luaS_hash(str, l);
        unsigned int saltedh = salthash(h, g->strt.saltmult, g->strt.saltadd);

        for (TString* el = g->strt.hash[tobucket(saltedh, g->strt.hashshift)]; el != NULL; el = el->next)
        {
            if (el->len == l && (memcmp(str, getstr(el), l) == 0))
            {
                if (isdead(g, obj2gco(el)))
                    changewhite(obj2gco(el));
                return el;
            }
        }

        return newlstr(L, str, l, h, saltedh);
    }
    else
    {
        unsigned int h = luaS_hash(str, l);
        for (TString* el = L->global->strt.hash[lmod(h, L->global->strt.size)]; el != NULL; el = el->next)
        {
            if (el->len == l && (memcmp(str, getstr(el), l) == 0))
            {
                if (isdead(L->global, obj2gco(el)))
                    changewhite(obj2gco(el));
                return el;
            }
        }
        return newlstr(L, str, l, h, 0);
    }
}

static bool unlinkstr(lua_State* L, TString* ts)
{
    if (FFlag::LuauSaltedInterningTable)
    {
        global_State* g = L->global;
        unsigned int saltedh = salthash(ts->hash, g->strt.saltmult, g->strt.saltadd);

        TString** p = &g->strt.hash[tobucket(saltedh, g->strt.hashshift)];

        while (TString* curr = *p)
        {
            if (curr == ts)
            {
                *p = curr->next;
                return true;
            }
            else
            {
                p = &curr->next;
            }
        }
    }
    else
    {
        global_State* g = L->global;

        TString** p = &g->strt.hash[lmod(ts->hash, g->strt.size)];

        while (TString* curr = *p)
        {
            if (curr == ts)
            {
                *p = curr->next;
                return true;
            }
            else
            {
                p = &curr->next;
            }
        }
    }

    return false;
}

void luaS_free(lua_State* L, TString* ts, lua_Page* page)
{
    if (unlinkstr(L, ts))
        L->global->strt.nuse--;
    else
        LUAU_ASSERT(ts->next == NULL);

    luaM_freegco(L, ts, sizestring(ts->len), ts->memcat, page);
}
