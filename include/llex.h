/* llex.h — lexer token types and scanner. */
#ifndef llex_h
#define llex_h

#include <stddef.h>
#include "lcore.h"

/* token kinds */
typedef enum {
  T_NUMBER, T_NAME, T_STRING, T_OP, T_EOF,
  T_NIL, T_TRUE, T_FALSE, T_AND, T_OR, T_NOT,
  T_IF, T_THEN, T_ELSE, T_END, T_DO, T_WHILE, T_FOR, T_IN,
  T_REPEAT, T_UNTIL, T_FUNCTION, T_LOCAL, T_BREAK, T_RETURN,
  T_GO, T_AWAIT,
  /* PFK universal mode (optional syntax aliases on top of the Lua core):
   * `let` ~ `local`, `fn` ~ `function`, `match` + `=>` (Rust-style),
   * `goroutine` / `chan` (Go-style sugar mapping to OP_GOSPAWN + lcoro2). */
  T_LET, T_FN, T_MATCH, T_GOROUTINE, T_CHAN,
  T_LEQ, T_GEQ, T_CONCAT, T_DOTS,
  T_ELSEIF   /* appended at the END on purpose: inserting mid-enum would
                renumber later kinds and break any object files built
                against the old numbering (Makefile has no header deps) */
} TokKind;

/* op ids for T_OP (lexer-side operator codes, NOT VM bytecodes).
 * Named LOP_* to avoid colliding with the OpCode enum in lcore.h
 * (whose members are OP_ADD, OP_LEN, OP_CONCAT, ...).  T_OP tokens
 * carry one of these in Token.op; the compiler maps them to bytecodes. */
#define LOP_ADD    1
#define LOP_SUB    2
#define LOP_MUL    3
#define LOP_DIV    4
#define LOP_MOD    5
#define LOP_POW    6
#define LOP_LT     7
#define LOP_GT     8
#define LOP_EQ     9
#define LOP_LEN    10
#define LOP_LBRACE 1001
#define LOP_RBRACE 1002
#define LOP_LBRACK 1003
#define LOP_RBRACK 1004
#define LOP_LPAREN 1005
#define LOP_RPAREN 1006
#define LOP_COLON  1007
#define LOP_SEMI   1008
#define LOP_COMMA  1009
#define LOP_DOT    1010
#define LOP_DOTS   1011
#define LOP_CONCAT 1012
#define LOP_ASSIGN 1013
#define LOP_NEQ    1014
#define LOP_LEQ    1015
#define LOP_GEQ    1016
#define LOP_ARROW  1017  /* '=>' Rust-style match arm / lambda sugar */
#define LOP_ARRR  1018  /* '->' C-style lambda arrow alias */
#define LOP_SAYEQ 1019  /* ':=' Rust/JS local short assign */

typedef struct {
  TokKind kind;
  int op;
  char *name;          /* owned, for T_NAME */
  double num;
  T_String *str;       /* interned, for T_STRING */
} Token;

typedef struct {
  const char *src;
  int pos;
  int line;
  lua_State *L;
} Lexer;

Token lex(Lexer *lx);

#endif
