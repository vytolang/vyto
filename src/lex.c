#include "lex.h"

#include <errno.h>

static const struct { const char *name; TokKind kind; } keywords[] = {
    {"fn", T_FN}, {"let", T_LET}, {"const", T_CONST}, {"struct", T_STRUCT},
    {"class", T_CLASS}, {"extends", T_EXTENDS}, {"virtual", T_VIRTUAL},
    {"override", T_OVERRIDE}, {"init", T_INIT}, {"deinit", T_DEINIT},
    {"new", T_NEW}, {"weak", T_WEAK}, {"import", T_IMPORT}, {"export", T_EXPORT},
    {"from", T_FROM}, {"extern", T_EXTERN}, {"if", T_IF}, {"else", T_ELSE},
    {"while", T_WHILE}, {"for", T_FOR}, {"in", T_IN}, {"return", T_RETURN},
    {"break", T_BREAK}, {"continue", T_CONTINUE}, {"true", T_TRUE},
    {"false", T_FALSE}, {"null", T_NULL}, {"this", T_THIS}, {"as", T_AS},
    {"super", T_SUPER}, {"Map", T_MAP}, {"builder", T_BUILDER}, {"arena", T_ARENA},
    {"switch", T_SWITCH}, {"case", T_CASE}, {"default", T_DEFAULT},
    {"enum", T_ENUM}, {"static", T_STATIC},
};

void lex_init(Lexer *lx, const char *file, const char *src) {
    memset(lx, 0, sizeof *lx);
    lx->src = src;
    lx->p = src;
    lx->file = intern(file);
    lx->line = 1;
    lx->col = 1;
    lex_next(lx);
}

static int lx_getc(Lexer *lx) {
    int c = (unsigned char)*lx->p;
    if (!c) return 0;
    lx->p++;
    if (c == '\n') { lx->line++; lx->col = 1; } else lx->col++;
    return c;
}

static int lx_look(Lexer *lx) { return (unsigned char)*lx->p; }
static int lx_look2(Lexer *lx) { return lx->p[0] ? (unsigned char)lx->p[1] : 0; }

static void skip_ws(Lexer *lx) {
    for (;;) {
        int c = lx_look(lx);
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n') { lx_getc(lx); continue; }
        if (c == '/' && lx_look2(lx) == '/') {
            while (lx_look(lx) && lx_look(lx) != '\n') lx_getc(lx);
            continue;
        }
        if (c == '/' && lx_look2(lx) == '*') {
            Loc start = {lx->file, lx->line, lx->col};
            lx_getc(lx); lx_getc(lx);
            for (;;) {
                if (!lx_look(lx)) fatal_at(start, "unterminated block comment");
                if (lx_look(lx) == '*' && lx_look2(lx) == '/') { lx_getc(lx); lx_getc(lx); break; }
                lx_getc(lx);
            }
            continue;
        }
        break;
    }
}

static bool is_ident_start(int c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_'; }
static bool is_ident(int c) { return is_ident_start(c) || (c >= '0' && c <= '9'); }
static int hexval(int c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

/* One escape, the backslash already consumed: the same set in "..." strings
   and templates, so `a\r\n` and "a\r\n" are the same bytes. A template also
   takes \` for a backtick. Anything else is an error rather than a backslash
   kept as is, so a regex or a Windows path written in a template says so at
   compile time instead of losing its backslashes. */
static void scan_escape(Lexer *lx, SBuf *sb, bool tmpl) {
    Loc at = {lx->file, lx->line, lx->col - 1};
    int e = lx_getc(lx);
    switch (e) {
    case 'n': sb_putc(sb, '\n'); break;
    case 't': sb_putc(sb, '\t'); break;
    case 'r': sb_putc(sb, '\r'); break;
    case '\\': sb_putc(sb, '\\'); break;
    case '"': sb_putc(sb, '"'); break;
    case '0': sb_putc(sb, '\0'); break;
    case 'x': {
        int h1 = hexval(lx_getc(lx)), h2 = hexval(lx_getc(lx));
        if (h1 < 0 || h2 < 0) fatal_at(at, "bad \\x escape: write two hex digits, as in \\x1b");
        sb_putc(sb, (char)(h1 * 16 + h2));
        break;
    }
    case '`':
        if (tmpl) { sb_putc(sb, '`'); break; }
        /* fallthrough */
    default:
        if (tmpl && (e == '{' || e == '}'))
            fatal_at(at, "unknown escape '\\%c': a template writes a brace as '%c%c'", e, e, e);
        if (e >= 0x21 && e < 0x7f)
            fatal_at(at, "unknown escape '\\%c': write '\\\\%c' for a backslash and '%c' "
                         "(%s escapes \\n \\t \\r \\\\ \\\" \\0 \\xHH%s)",
                     e, e, e, tmpl ? "a template" : "a string", tmpl ? " \\`" : "");
        fatal_at(at, "unknown escape: a backslash must be followed by n t r \\\\ \" 0 x%s; "
                     "write '\\\\' for a backslash", tmpl ? " `" : "");
    }
}

/* Scan the literal text of a template literal up to the next hole or the
   closing backtick. `opening` is true when the caller just consumed the opening
   '`', false when it consumed the '}' that ended a hole.

   A newline is kept verbatim, which is what makes SQL and multi-line text
   pleasant. Backslash escapes are those of a "..." string (scan_escape), and
   '{{' and '}}' write a brace. A bare '}' is an error so the two stay
   symmetric and a typo does not pass silently. */
static void scan_tstr_chunk(Lexer *lx, Token *t, bool opening) {
    SBuf sb;
    sb_init(&sb);
    for (;;) {
        int ch = lx_getc(lx);
        if (!ch) fatal_at(t->loc, "unterminated template literal");
        if (ch == '{') {
            if (lx_look(lx) == '{') { lx_getc(lx); sb_putc(&sb, '{'); continue; }
            if (opening) {
                if (lx->tdepth >= VT_MAX_TEMPLATE_DEPTH)
                    fatal_at(t->loc, "template literals nested too deeply (max %d)",
                             VT_MAX_TEMPLATE_DEPTH);
                lx->tbrace[lx->tdepth] = 0;
                lx->tdepth++;
            }
            t->kind = opening ? T_TSTR_START : T_TSTR_MID;
            break;
        }
        if (ch == '}') {
            if (lx_look(lx) == '}') { lx_getc(lx); sb_putc(&sb, '}'); continue; }
            /* Point at the '}' itself, not the backtick: when the template was
               never closed this is the first brace of the enclosing block, and
               the column is the only clue to which of the two it is. */
            Loc at = {lx->file, lx->line, lx->col - 1};
            fatal_at(at, "unmatched '}' in template literal — write '}}' for a "
                         "literal '}', or close the template with a backtick");
        }
        if (ch == '\\') { scan_escape(lx, &sb, true); continue; }
        if (ch == '`') {
            /* An opening backtick that reaches its close without ever opening a
               hole is a plain literal; it never touched tdepth, so don't pop. */
            if (opening) t->kind = T_TSTR_WHOLE;
            else { t->kind = T_TSTR_END; lx->tdepth--; }
            break;
        }
        sb_putc(&sb, (char)ch);
    }
    t->sval = arena_strndup(&g_arena, sb.data, sb.len);
    t->slen = sb.len;
    sb_free(&sb);
}

static void scan(Lexer *lx, Token *t) {
    skip_ws(lx);
    t->loc.file = lx->file;
    t->loc.line = lx->line;
    t->loc.col = lx->col;

    int c = lx_look(lx);
    if (!c) { t->kind = T_EOF; return; }

    if (is_ident_start(c)) {
        const char *start = lx->p;
        while (is_ident(lx_look(lx))) lx_getc(lx);
        size_t n = (size_t)(lx->p - start);
        t->ident = intern_n(start, n);
        t->kind = T_IDENT;
        for (size_t i = 0; i < sizeof keywords / sizeof keywords[0]; i++)
            if (t->ident == intern(keywords[i].name)) { t->kind = keywords[i].kind; break; }
        return;
    }

    if (c >= '0' && c <= '9') {
        const char *start = lx->p;
        if (c == '0' && (lx_look2(lx) == 'x' || lx_look2(lx) == 'X')) {
            lx_getc(lx); lx_getc(lx);
            if (hexval(lx_look(lx)) < 0)
                fatal_at(t->loc, "hex literal needs at least one digit");
            /* accumulate in uint64 so all 64-bit masks work; error past that */
            uint64_t v = 0;
            while (hexval(lx_look(lx)) >= 0) {
                int h = hexval(lx_getc(lx));
                if (v > (UINT64_MAX - (uint64_t)h) / 16)
                    fatal_at(t->loc, "hex literal too large for 64 bits");
                v = v * 16 + (uint64_t)h;
            }
            t->kind = T_INT;
            t->ival = (int64_t)v;
            return;
        }
        while (lx_look(lx) >= '0' && lx_look(lx) <= '9') lx_getc(lx);
        bool isfloat = false;
        if (lx_look(lx) == '.' && lx_look2(lx) >= '0' && lx_look2(lx) <= '9') {
            isfloat = true;
            lx_getc(lx);
            while (lx_look(lx) >= '0' && lx_look(lx) <= '9') lx_getc(lx);
        }
        if (lx_look(lx) == 'e' || lx_look(lx) == 'E') {
            isfloat = true;
            lx_getc(lx);
            if (lx_look(lx) == '+' || lx_look(lx) == '-') lx_getc(lx);
            while (lx_look(lx) >= '0' && lx_look(lx) <= '9') lx_getc(lx);
        }
        char buf[64];
        size_t n = (size_t)(lx->p - start);
        if (n >= sizeof buf) fatal_at(t->loc, "number literal too long");
        memcpy(buf, start, n);
        buf[n] = 0;
        if (isfloat) { t->kind = T_FLOAT; t->fval = strtod(buf, NULL); }
        else {
            errno = 0;
            t->kind = T_INT;
            t->ival = strtoll(buf, NULL, 10);
            if (errno == ERANGE) fatal_at(t->loc, "integer literal too large");
        }
        return;
    }

    if (c == '"') {
        lx_getc(lx);
        SBuf sb;
        sb_init(&sb);
        for (;;) {
            int ch = lx_getc(lx);
            if (!ch || ch == '\n') fatal_at(t->loc, "unterminated string literal");
            if (ch == '"') break;
            if (ch == '\\') scan_escape(lx, &sb, false);
            else sb_putc(&sb, (char)ch);
        }
        t->kind = T_STRING;
        t->sval = arena_strndup(&g_arena, sb.data, sb.len);
        t->slen = sb.len;
        sb_free(&sb);
        return;
    }

    if (c == '`') {
        lx_getc(lx);
        scan_tstr_chunk(lx, t, true);
        return;
    }

    lx_getc(lx);
    switch (c) {
    case '(': t->kind = T_LPAREN; return;
    case ')': t->kind = T_RPAREN; return;
    /* Inside a template hole, braces are counted so that a block or a nested
       template does not end the hole early; only the unmatched '}' does, and it
       resumes chunk scanning. Outside a template (tdepth == 0) both are exactly
       as they were — this path carries every block in the language. */
    case '{':
        if (lx->tdepth > 0) lx->tbrace[lx->tdepth - 1]++;
        t->kind = T_LBRACE; return;
    case '}':
        if (lx->tdepth > 0) {
            if (lx->tbrace[lx->tdepth - 1] > 0) {
                lx->tbrace[lx->tdepth - 1]--;
                t->kind = T_RBRACE; return;
            }
            scan_tstr_chunk(lx, t, false); /* the '}' is already consumed */
            return;
        }
        t->kind = T_RBRACE; return;
    case '[': t->kind = T_LBRACKET; return;
    case ']': t->kind = T_RBRACKET; return;
    case ',': t->kind = T_COMMA; return;
    case ';': t->kind = T_SEMI; return;
    case ':': t->kind = T_COLON; return;
    case '#': t->kind = T_HASH; return;
    case '@': t->kind = T_AT; return;
    /* Single character on purpose: '??' (the deferred default operator) is not
       lexed as a digraph, so adding it later stays source-compatible. */
    case '?': t->kind = T_QUESTION; return;
    case '.':
        if (lx_look(lx) == '.') { lx_getc(lx); t->kind = T_DOTDOT; return; }
        t->kind = T_DOT; return;
    case '=':
        if (lx_look(lx) == '=') { lx_getc(lx); t->kind = T_EQ; return; }
        if (lx_look(lx) == '>') { lx_getc(lx); t->kind = T_ARROW; return; }
        t->kind = T_ASSIGN; return;
    case '!':
        if (lx_look(lx) == '=') { lx_getc(lx); t->kind = T_NEQ; return; }
        t->kind = T_NOT; return;
    case '<':
        if (lx_look(lx) == '=') { lx_getc(lx); t->kind = T_LE; return; }
        if (lx_look(lx) == '<') {
            lx_getc(lx);
            if (lx_look(lx) == '=') { lx_getc(lx); t->kind = T_SHLEQ; return; }
            t->kind = T_SHL; return;
        }
        t->kind = T_LT; return;
    case '>':
        if (lx_look(lx) == '=') { lx_getc(lx); t->kind = T_GE; return; }
        if (lx_look(lx) == '>') {
            lx_getc(lx);
            if (lx_look(lx) == '=') { lx_getc(lx); t->kind = T_SHREQ; return; }
            t->kind = T_SHR; return;
        }
        t->kind = T_GT; return;
    case '+':
        if (lx_look(lx) == '=') { lx_getc(lx); t->kind = T_PLUSEQ; return; }
        t->kind = T_PLUS; return;
    case '-':
        if (lx_look(lx) == '=') { lx_getc(lx); t->kind = T_MINUSEQ; return; }
        t->kind = T_MINUS; return;
    case '*':
        if (lx_look(lx) == '=') { lx_getc(lx); t->kind = T_STAREQ; return; }
        t->kind = T_STAR; return;
    case '/':
        if (lx_look(lx) == '=') { lx_getc(lx); t->kind = T_SLASHEQ; return; }
        t->kind = T_SLASH; return;
    case '%':
        if (lx_look(lx) == '=') { lx_getc(lx); t->kind = T_PERCENTEQ; return; }
        t->kind = T_PERCENT; return;
    case '&':
        if (lx_look(lx) == '&') { lx_getc(lx); t->kind = T_ANDAND; return; }
        if (lx_look(lx) == '=') { lx_getc(lx); t->kind = T_AMPEQ; return; }
        t->kind = T_AMP; return;
    case '|':
        if (lx_look(lx) == '|') { lx_getc(lx); t->kind = T_OROR; return; }
        if (lx_look(lx) == '=') { lx_getc(lx); t->kind = T_PIPEEQ; return; }
        t->kind = T_PIPE; return;
    case '^':
        if (lx_look(lx) == '=') { lx_getc(lx); t->kind = T_CARETEQ; return; }
        t->kind = T_CARET; return;
    case '~':
        t->kind = T_TILDE; return;
    }
    fatal_at(t->loc, "unexpected character '%c'", c);
}

void lex_next(Lexer *lx) {
    if (lx->has_ahead) {
        lx->tok = lx->ahead;
        lx->has_ahead = false;
        return;
    }
    scan(lx, &lx->tok);
}

Token *lex_peek(Lexer *lx) {
    if (!lx->has_ahead) {
        scan(lx, &lx->ahead);
        lx->has_ahead = true;
    }
    return &lx->ahead;
}

/* Reverse the keywords table: the spelling for a keyword token, else NULL.
   Reads the same table the lexer matches against, so a keyword added there can
   never go missing from a diagnostic. */
const char *tok_keyword(TokKind k) {
    for (size_t i = 0; i < sizeof keywords / sizeof *keywords; i++)
        if (keywords[i].kind == k) return keywords[i].name;
    return NULL;
}

const char *tok_desc(TokKind k) {
    switch (k) {
    case T_EOF: return "end of file";
    case T_IDENT: return "identifier";
    case T_INT: return "integer literal";
    case T_FLOAT: return "float literal";
    case T_STRING: return "string literal";
    case T_TSTR_START: case T_TSTR_MID: case T_TSTR_END: case T_TSTR_WHOLE:
        return "template literal";
    case T_LPAREN: return "'('"; case T_RPAREN: return "')'";
    case T_LBRACE: return "'{'"; case T_RBRACE: return "'}'";
    case T_LBRACKET: return "'['"; case T_RBRACKET: return "']'";
    case T_COMMA: return "','"; case T_SEMI: return "';'";
    case T_COLON: return "':'"; case T_DOT: return "'.'";
    case T_DOTDOT: return "'..'"; case T_ARROW: return "'=>'";
    case T_ASSIGN: return "'='"; case T_EQ: return "'=='";
    case T_FN: return "'fn'"; case T_LET: return "'let'";
    default: break;
    }
    /* Every other keyword describes itself. Without this the fallback below
       reported a bare "token", which told the reader nothing about what the
       parser actually choked on. */
    const char *kw = tok_keyword(k);
    if (kw) return arena_printf(&g_arena, "'%s'", kw);
    return "token";
}
