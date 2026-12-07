/* lprefix.h — PFK build-time configuration macros.
 *
 * This is the *internal* prefix header for the PFK runtime.  It exists
 * to centralise version + compatibility flags so the other headers
 * (lcore.h, lvm.h-style blocks) can stay focused on data structures.
 *
 * Embedding applications should NOT include this file directly: they
 * use include/lua.h (the public API) instead.
 */
#ifndef L_PREFIX_H
#define L_PREFIX_H

/* PFK is a clean-room, Lua-5.4-flavoured implementation.  The version
 * numbers follow the Lua 5.4 ABI so that embedding code written
 * against the public lua_* API keeps working as PFK's feature set
 * grows. */
#define LUA_VERSION     "PFK 1.0"
#define LUA_VERSION_NUM  504

/* PFK is public domain (see README.md -> License). */
#define LUA_COPYRIGHT   "PFK — public domain"

/* Compatibility switches.  Kept enabled for now so the lua_* public
 * API surface (luaL_*, debug hooks, upvalues, ...) stays stable for
 * embedders.  They can be dropped in a future major release without
 * breaking scripts. */
#define LUA_COMPAT_MODULE
#define LUA_COMPAT_LAUXLIB
#define LUA_COMPAT_DEBUG
#define LUA_COMPAT_UPVALUE

#endif /* L_PREFIX_H */
