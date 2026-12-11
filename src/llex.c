/* llex.c — lexer for the clean C Lua compiler.
 *
 * A small, well-tested scanner that turns source text into a stream of
 * tokens.  Strings are interned into the state's string pool so that
 * equality and table keys use stable identity.
 */
#include "lcore.h"
#include "llex.h"
#include <stdlib.h>
#include <string.h>
#include <ctype.h>

Token lex(Lexer *lx) {
  Token t; memset(&t, 0, sizeof(t));
  t.kind = T_EOF;
  t.name = NULL;
  const char *s = lx->src + lx->pos;

  /* skip whitespace and line comments */
  for (;;) {
    while (*s && isspace((unsigned char)*s)) s++;
    if (*s == '-' && s[1] == '-') {
      s += 2;
      while (*s && *s != '\n') s++;
      if (*s == '\n') s++;
      continue;
    }
    break;
  }
  lx->pos += (int)(s - (lx->src + lx->pos));
  char c = *s;

  if (!c) return t; /* EOF */

  /* number */
  if (isdigit((unsigned char)c) || (c == '.' && isdigit((unsigned char)s[1]))) {
    char *end;
    t.num = strtod(s, &end);
    lx->pos = (int)(end - lx->src);
    t.kind = T_NUMBER;
    return t;
  }

  /* name / keyword */
  if (isalpha((unsigned char)c) || c == '_') {
    const char *start = s;
    while (isalnum((unsigned char)*s) || *s == '_') s++;
    int len = (int)(s - start);
    char *name = (char *)malloc(len + 1);
    memcpy(name, start, (size_t)len);
    name[len] = 0;
    t.name = name;
    if      (len==3 && !strcmp(name,"nil"))      t.kind = T_NIL;
    else if (len==4 && !strcmp(name,"true"))     t.kind = T_TRUE;
    else if (len==5 && !strcmp(name,"false"))    t.kind = T_FALSE;
    else if (len==3 && !strcmp(name,"and"))      t.kind = T_AND;
    else if (len==2 && !strcmp(name,"or"))       t.kind = T_OR;
    else if (len==3 && !strcmp(name,"not"))      t.kind = T_NOT;
    else if (len==2 && !strcmp(name,"if"))       t.kind = T_IF;
    else if (len==4 && !strcmp(name,"then"))     t.kind = T_THEN;
    else if (len==4 && !strcmp(name,"else"))     t.kind = T_ELSE;
    else if (len==6 && !strcmp(name,"elseif"))   t.kind = T_ELSEIF;
    else if (len==4 && !strcmp(name,"elif"))       t.kind = T_ELSEIF;
    else if (len==3 && !strcmp(name,"end"))      t.kind = T_END;
    else if (len==2 && !strcmp(name,"do"))       t.kind = T_DO;
    else if (len==5 && !strcmp(name,"while"))    t.kind = T_WHILE;
    else if (len==3 && !strcmp(name,"for"))      t.kind = T_FOR;
    else if (len==2 && !strcmp(name,"in"))       t.kind = T_IN;
    else if (len==6 && !strcmp(name,"repeat"))   t.kind = T_REPEAT;
    else if (len==5 && !strcmp(name,"until"))    t.kind = T_UNTIL;
    else if (len==8 && !strcmp(name,"function")) t.kind = T_FUNCTION;
    else if (len==2 && !strcmp(name,"go"))       t.kind = T_GO;
    else if (len==5 && !strcmp(name,"await"))    t.kind = T_AWAIT;
    else if (len==5 && !strcmp(name,"local"))    t.kind = T_LOCAL;
    /* universal-mode aliases (optional, alongside the Lua keywords):
     * `let` ~= `local`, `fn` ~= `function`, `match` (Rust-style),
     * `goroutine`/`chan` (Go-style sugar over OP_GOSPAWN + lcoro2). */
    else if (len==3 && !strcmp(name,"let"))      t.kind = T_LET;
    else if (len==2 && !strcmp(name,"fn"))       t.kind = T_FN;
    else if (len==5 && !strcmp(name,"match"))    t.kind = T_MATCH;
    else if (len==9 && !strcmp(name,"goroutine")) t.kind = T_GOROUTINE;
    else if (len==4 && !strcmp(name,"chan"))     t.kind = T_CHAN;
    else if (len==5 && !strcmp(name,"break"))    t.kind = T_BREAK;
    else if (len==6 && !strcmp(name,"return"))   t.kind = T_RETURN;
    else                                          t.kind = T_NAME;
    lx->pos = (int)(s - lx->src);
    return t;
  }

  /* string (with C-style escape sequences: \n \t \r \0 \" \' \\) */
  if (c == '"' || c == '\'') {
    char q = c; s++;
    const char *start = s;
    /* Build a decoded copy so escapes like \n / \t / \\ are interpreted
       before interning; raw characters are copied verbatim. */
    int raw = 0;
    while (s[raw] && s[raw] != q) raw++;
    char *buf = (char *)malloc((size_t)raw + 1);
    int w = 0;
    for (int i = 0; i < raw; i++) {
      char ch = s[i];
      if (ch == '\\' && i + 1 < raw) {
        char e = s[++i];
        switch (e) {
          case 'n':  buf[w++] = '\n'; break;
          case 't':  buf[w++] = '\t'; break;
          case 'r':  buf[w++] = '\r'; break;
          case '0':  buf[w++] = '\0'; break;
          case 'a':  buf[w++] = '\a'; break;
          case 'b':  buf[w++] = '\b'; break;
          case 'f':  buf[w++] = '\f'; break;
          case 'v':  buf[w++] = '\v'; break;
          case '\\': buf[w++] = '\\'; break;
          case '"':  buf[w++] = '"';  break;
          case '\'': buf[w++] = '\''; break;
          default:   buf[w++] = e;    break; /* unknown: keep literal char */
        }
      } else {
        buf[w++] = ch;
      }
    }
    buf[w] = 0;
    T_String *st = intern_string(lx->L, buf, (unsigned int)w);
    free(buf);
    t.str = st;
    s += raw + 1; /* skip closing quote */
    lx->pos = (int)(s - lx->src);
    t.kind = T_STRING;
    return t;
  }

  /* two-character operators */
  if (s[0] == '<' && s[1] == '=') { t.kind = T_LEQ; lx->pos += 2; return t; }
  if (s[0] == '>' && s[1] == '=') { t.kind = T_GEQ; lx->pos += 2; return t; }
  if (s[0] == '=' && s[1] == '=') { t.kind = T_OP; t.op = LOP_EQ;   lx->pos += 2; return t; }
  if (s[0] == '=' && s[1] == '>') { t.kind = T_OP; t.op = LOP_ARROW; lx->pos += 2; return t; }
  if (s[0] == '-' && s[1] == '>') { t.kind = T_OP; t.op = LOP_ARRR;  lx->pos += 2; return t; }
  if (s[0] == ':' && s[1] == '=') { t.kind = T_OP; t.op = LOP_SAYEQ; lx->pos += 2; return t; }
  if (s[0] == '!' && s[1] == '=') { t.kind = T_OP; t.op = LOP_NEQ;  lx->pos += 2; return t; }
  /* Lua's not-equal operator is `~=` (tilde).  Also accept `!=` above as a
   * convenient alias.  Without this, `3 ~= 10` was lexed as `~` (skipped)
   * followed by `=` (LOP_ASSIGN), which broke any not-equal comparison and
   * made `local ne = 3 ~= 10` mis-parse. */
  if (s[0] == '~' && s[1] == '=') { t.kind = T_OP; t.op = LOP_NEQ;  lx->pos += 2; return t; }
  if (s[0] == '.' && s[1] == '.' && s[2] == '.') {
    t.kind = T_DOTS; t.op = LOP_DOTS; lx->pos += 3; return t;
  }
  if (s[0] == '.' && s[1] == '.') {
    t.kind = T_CONCAT; t.op = LOP_CONCAT; lx->pos += 2; return t;
  }

  /* single-character operators */
  switch (c) {
    case '+': t.op = LOP_ADD;    break;
    case '-': t.op = LOP_SUB;    break;
    case '*': t.op = LOP_MUL;    break;
    case '/': t.op = LOP_DIV;    break;
    case '%': t.op = LOP_MOD;    break;
    case '^': t.op = LOP_POW;    break;
    case '<': t.op = LOP_LT;     break;
    case '>': t.op = LOP_GT;     break;
    case '=': t.op = LOP_ASSIGN; break;
    case '#': t.op = LOP_LEN;    break;
    case '{': t.op = LOP_LBRACE; break;
    case '}': t.op = LOP_RBRACE; break;
    case '[': t.op = LOP_LBRACK; break;
    case ']': t.op = LOP_RBRACK; break;
    case '(': t.op = LOP_LPAREN; break;
    case ')': t.op = LOP_RPAREN; break;
    case ':': t.op = LOP_COLON;  break;
    case ';': t.op = LOP_SEMI;   break;
    case ',': t.op = LOP_COMMA;  break;
    case '.': t.op = LOP_DOT;    break;
    default:  t.op = 0;
  }
  t.kind = T_OP;
  lx->pos += 1;
  return t;
}
