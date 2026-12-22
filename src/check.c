#include "check.h"
#include "lex.h"

/* ---------------- type helpers ---------------- */

static Type *mk_type(TypeKind k) {
    Type *t = NEW(Type);
    t->kind = k;
    return t;
}

static Type *ty_void_s, *ty_int_s, *ty_float_s, *ty_bool_s, *ty_string_s, *ty_cstring_s;
static Type *ty_void(void) { return ty_void_s ? ty_void_s : (ty_void_s = mk_type(TY_VOID)); }
static Type *ty_int(void) { return ty_int_s ? ty_int_s : (ty_int_s = mk_type(TY_INT)); }
static Type *ty_float(void) { return ty_float_s ? ty_float_s : (ty_float_s = mk_type(TY_FLOAT)); }
static Type *ty_bool(void) { return ty_bool_s ? ty_bool_s : (ty_bool_s = mk_type(TY_BOOL)); }
static Type *ty_string(void) { return ty_string_s ? ty_string_s : (ty_string_s = mk_type(TY_STRING)); }
static Type *ty_cstring(void) { return ty_cstring_s ? ty_cstring_s : (ty_cstring_s = mk_type(TY_CSTRING)); }

static TypeKind norm_kind(TypeKind k) {
    if (k == TY_I64) return TY_INT;
    if (k == TY_F64) return TY_FLOAT;
    if (k == TY_U8) return TY_BYTE;
    return k;
}

bool type_identical(const Type *a, const Type *b) {
    if (norm_kind(a->kind) != norm_kind(b->kind)) return false;
    switch (a->kind) {
    case TY_ENUM: return a->edecl == b->edecl;
    case TY_STRUCT: return a->sdecl == b->sdecl;
    case TY_CLASS: return a->cdecl == b->cdecl;
    case TY_TYPARAM: return a->name == b->name;
    case TY_ARRAY: case TY_MAP: return type_identical(a->elem, b->elem);
    case TY_FN: {
        if (a->nparams != b->nparams) return false;
        if (!type_identical(a->ret, b->ret)) return false;
        for (int i = 0; i < a->nparams; i++)
            if (!type_identical(a->params[i], b->params[i])) return false;
        return true;
    }
    default: return true;
    }
}

static const char *type_str(const Type *t);

static const char *type_str_bare(const Type *t) {
    switch (t->kind) {
    case TY_VOID: return "void"; case TY_INT: return "int"; case TY_FLOAT: return "float";
    case TY_BOOL: return "bool"; case TY_BYTE: return "byte"; case TY_STRING: return "string";
    case TY_CSTRING: return "cstring"; case TY_RAWPTR: return "rawptr"; case TY_NULL: return "null";
    case TY_I8: return "i8"; case TY_I16: return "i16"; case TY_I32: return "i32"; case TY_I64: return "i64";
    case TY_U8: return "u8"; case TY_U16: return "u16"; case TY_U32: return "u32"; case TY_U64: return "u64";
    case TY_CLONG: return "clong"; case TY_CULONG: return "culong";
    case TY_F32: return "f32"; case TY_F64: return "f64";
    case TY_ENUM: return t->edecl->name;
    case TY_STRUCT: return t->sdecl->name;
    case TY_CLASS: return t->cdecl->name;
    case TY_ARRAY: return arena_printf(&g_arena, "%s[]", type_str(t->elem));
    case TY_MAP: return arena_printf(&g_arena, "Map<string, %s>", type_str(t->elem));
    case TY_FN: {
        /* Render the real signature. This used to be the literal "fn(...)", which
           made every mismatch read "expected fn(...), got fn(...)" — no
           information at all, and fn values are about to be far more common. */
        SBuf sb;
        sb_init(&sb);
        sb_puts(&sb, "fn(");
        for (int i = 0; i < t->nparams; i++)
            sb_printf(&sb, "%s%s", i ? ", " : "", type_str(t->params[i]));
        sb_puts(&sb, ")");
        if (t->ret && t->ret->kind != TY_VOID) sb_printf(&sb, ": %s", type_str(t->ret));
        const char *out = arena_strdup(&g_arena, sb.data);
        sb_free(&sb);
        return out;
    }
    case TY_NAMED: return t->name;
    case TY_TYPARAM: return t->name;
    }
    return "<unknown>";
}

/* Render a type as written, including the `?` suffix, so a diagnostic can tell
   `W` from `W?`. A weak LOAD is deliberately not marked: the value is nullable
   but the declaration says `weak W`, and require_nonnull words that case
   separately. */
static const char *type_str(const Type *t) {
    const char *s = type_str_bare(t);
    if (t->nullable && !t->from_weak) return arena_printf(&g_arena, "%s?", s);
    return s;
}

/* ---- integer width/sign rules for implicit widening ---- */

static int int_width(TypeKind k) {
    switch (norm_kind(k)) {
    case TY_BYTE: case TY_I8: return 1;
    case TY_I16: case TY_U16: return 2;
    case TY_I32: case TY_U32: return 4;
    default: return 8; /* TY_INT, TY_U64, TY_CLONG, TY_CULONG (LP64 model) */
    }
}

static bool int_is_signed(TypeKind k) {
    switch (norm_kind(k)) {
    case TY_BYTE: case TY_U16: case TY_U32: case TY_U64: case TY_CULONG: return false;
    default: return true;
    }
}

/* does the integer literal value v fit dst? u64/culong accept any 64-bit
   pattern (masks); int/i64/clong span all of int64. */
static bool int_lit_fits(int64_t v, const Type *dst) {
    switch (norm_kind(dst->kind)) {
    case TY_BYTE: return v >= 0 && v <= 255;
    case TY_I8: return v >= -128 && v <= 127;
    case TY_I16: return v >= -32768 && v <= 32767;
    case TY_U16: return v >= 0 && v <= 65535;
    case TY_I32: return v >= INT32_MIN && v <= INT32_MAX;
    case TY_U32: return v >= 0 && v <= 4294967295LL;
    default: return true;
    }
}

static void want_lit_fits(int64_t v, const Type *dst, Loc loc) {
    if (!int_lit_fits(v, dst))
        fatal_at(loc, "integer literal %lld out of range for %s", (long long)v, type_str(dst));
}

/* value-preserving implicit conversion: src fits in dst for every value */
static bool int_widens(const Type *src, const Type *dst) {
    if (!type_is_int(src) || !type_is_int(dst)) return false;
    int sw = int_width(src->kind), dw = int_width(dst->kind);
    bool ss = int_is_signed(src->kind), ds = int_is_signed(dst->kind);
    if (ss == ds) return dw > sw;
    if (!ss && ds) return dw > sw; /* unsigned fits in a strictly wider signed */
    return false;
}

/* common type of two numeric operands, or NULL if they don't mix implicitly */
static Type *num_join(Type *lt, Type *rt) {
    if (type_identical(lt, rt)) return lt;
    if (int_widens(lt, rt)) return rt;
    if (int_widens(rt, lt)) return lt;
    return NULL;
}

bool class_derives(const ClassDecl *sub, const ClassDecl *base) {
    for (const ClassDecl *c = sub; c; c = c->parent)
        if (c == base) return true;
    return false;
}

ClassDecl *class_find_field(ClassDecl *cd, const char *name, Field **out) {
    for (ClassDecl *c = cd; c; c = c->parent)
        for (int i = 0; i < c->nfields; i++)
            if (c->fields[i].name == name) {
                if (out) *out = &c->fields[i];
                return c;
            }
    return NULL;
}

FnDecl *class_find_method(ClassDecl *cd, const char *name) {
    for (ClassDecl *c = cd; c; c = c->parent)
        for (int i = 0; i < c->nmethods; i++)
            if (c->methods[i]->name == name) return c->methods[i];
    return NULL;
}

/* ---------------- module symbols ---------------- */

static Decl *mod_lookup_own(Module *m, const char *name) {
    for (int i = 0; i < m->ndecls; i++) {
        Decl *d = m->decls[i];
        switch (d->kind) {
        case D_FN: case D_STRUCT: case D_CLASS: case D_ENUM: case D_CONST: case D_EXTERN_FN:
            if (d->name == name) return d;
            break;
        default: break;
        }
    }
    return NULL;
}

static Decl *mod_lookup(Module *m, const char *name) {
    Decl *d = mod_lookup_own(m, name);
    if (d) return d;
    if (m->resolving) return NULL;   /* re-export cycle guard */
    m->resolving = true;
    for (int i = 0; i < m->ndecls; i++) {
        Decl *imp = m->decls[i];
        if (imp->kind != D_IMPORT) continue;
        for (int j = 0; j < imp->nimport_names; j++) {
            if (imp->import_names[j] == name) {
                /* follow re-exports: the target may itself import this name */
                Decl *r = mod_lookup(imp->import_module, name);
                m->resolving = false;
                return r;
            }
        }
    }
    m->resolving = false;
    return NULL;
}

/* Builtin free functions: positional-only, and never imported. Keep in sync
   with the builtin chain in check_call. */
static const char *positional_builtins[] = {
    "print", "panic", "str", "cthunk", "cthunk_last", "readfile", "readlines",
    "listdir", "isdir", "writefile", "appendfile", "bytes", "strbytes", "args",
    "is_release", "byte_comp", "file_read", "file_lines", "dir_list", NULL};

static bool is_builtin_fn(const char *n) {
    for (int i = 0; positional_builtins[i]; i++)
        if (n == intern(positional_builtins[i])) return true;
    return false;
}

/* ---------------- type resolution ---------------- */

static StructDecl *instantiate_struct(StructDecl *g, Type **args, int nargs, Loc use);
static ClassDecl *instantiate_class(ClassDecl *g, Type **args, int nargs, Loc use);

static void resolve_type(Type *t, Module *m) {
    if (!t) return;
    switch (t->kind) {
    case TY_NAMED: {
        Decl *d = mod_lookup(m, t->name);
        if (!d) fatal_at(t->loc, "unknown type '%s'", t->name);
        if (d->kind == D_STRUCT) {
            if (t->nparams > 0 || d->sd->ntyparams > 0) {
                if (d->sd->ntyparams == 0)
                    fatal_at(t->loc, "'%s' is not a generic type", t->name);
                if (t->nparams != d->sd->ntyparams)
                    fatal_at(t->loc, "generic type '%s' takes %d type argument(s), got %d",
                             t->name, d->sd->ntyparams, t->nparams);
                for (int i = 0; i < t->nparams; i++) resolve_type(t->params[i], m);
                StructDecl *inst = instantiate_struct(d->sd, t->params, t->nparams, t->loc);
                t->kind = TY_STRUCT; t->sdecl = inst;
            } else { t->kind = TY_STRUCT; t->sdecl = d->sd; }
        }
        else if (d->kind == D_CLASS) {
            if (t->nparams > 0 || d->cd->ntyparams > 0) {
                if (d->cd->ntyparams == 0)
                    fatal_at(t->loc, "'%s' is not a generic type", t->name);
                if (t->nparams != d->cd->ntyparams)
                    fatal_at(t->loc, "generic type '%s' takes %d type argument(s), got %d",
                             t->name, d->cd->ntyparams, t->nparams);
                for (int i = 0; i < t->nparams; i++) resolve_type(t->params[i], m);
                ClassDecl *inst = instantiate_class(d->cd, t->params, t->nparams, t->loc);
                t->kind = TY_CLASS; t->cdecl = inst;
            } else { t->kind = TY_CLASS; t->cdecl = d->cd; }
        }
        else if (d->kind == D_ENUM) {
            if (t->nparams > 0) fatal_at(t->loc, "'%s' is not a generic type", t->name);
            t->kind = TY_ENUM; t->edecl = d->ed;
        }
        else fatal_at(t->loc, "'%s' is not a type", t->name);
        break;
    }
    case TY_ARRAY: case TY_MAP:
        resolve_type(t->elem, m);
        break;
    case TY_FN:
        resolve_type(t->ret, m);
        for (int i = 0; i < t->nparams; i++) resolve_type(t->params[i], m);
        break;
    default: break;
    }
    if (t->weak && t->kind != TY_CLASS)
        fatal_at(t->loc, "'weak' applies only to class types");
    /* `T?` says "this may be null", so it is meaningless on a type that cannot
       hold null. Refuse it rather than accept a no-op annotation — the same
       reason `weak` is restricted above. */
    if (t->nullable && !type_is_ref(t))
        fatal_at(t->loc, "'%s' is not a nullable type — only references "
                         "(class, string, array, Map, fn) can be null",
                 type_str(t)); /* type_str renders the '?' itself */
}

static bool is_literal_default(const Expr *e) {
    switch (e->kind) {
    case EX_INT: case EX_FLOAT: case EX_BOOL: case EX_NULL: case EX_STR:
        return true;
    case EX_UN:
        return e->op == T_MINUS && (e->lhs->kind == EX_INT || e->lhs->kind == EX_FLOAT);
    default:
        return false;
    }
}

static void resolve_fn_sig(FnDecl *fd, Module *m) {
    for (int i = 0; i < fd->nparams; i++) {
        resolve_type(fd->params[i].type, m);
        if (fd->params[i].def && !is_literal_default(fd->params[i].def))
            fatal_at(fd->params[i].def->loc,
                     "default argument must be a literal (or negated literal)");
    }
    resolve_type(fd->ret, m);
}

static bool valid_extern_field(const Type *t) {
    switch (t->kind) {
    case TY_INT: case TY_FLOAT: case TY_BOOL: case TY_BYTE:
    case TY_I8: case TY_I16: case TY_I32: case TY_I64:
    case TY_U8: case TY_U16: case TY_U32: case TY_U64: case TY_F32: case TY_F64:
    case TY_CLONG: case TY_CULONG:
    case TY_CSTRING: case TY_RAWPTR:
        return true;
    case TY_STRUCT: return t->sdecl->is_extern;
    default: return false;
    }
}

/* Is this struct safe to hand to C as a raw pointer? Every field must be a
   fixed-width value with a C counterpart, checked recursively, so nothing
   refcounted (string, array, class, closure) can reach a shim through the
   cast. A struct emits as a plain C struct in declaration order
   (src/emit.c:2468), so one that passes this test already has the target's
   ABI layout -- the cast hands out a pointer to memory C can read. */
static bool struct_is_abi_safe(const StructDecl *sd) {
    for (int f = 0; f < sd->nfields; f++) {
        const Type *ft = sd->fields[f].type;
        if (ft->kind == TY_STRUCT) {
            if (!ft->sdecl->is_extern && !struct_is_abi_safe(ft->sdecl)) return false;
            continue;
        }
        if (!valid_extern_field(ft)) return false;
    }
    return true;
}

/* Can we take this expression's address? Only a named storage location has a
   lifetime the cast can borrow -- the address of a temporary would dangle the
   moment the enclosing statement ended. A field path is addressable when its
   base is, since a value struct's fields live inside it. */
static bool is_addressable(const Expr *e) {
    switch (e->kind) {
    case EX_IDENT:
        return e->ref == REF_LOCAL || e->ref == REF_PARAM;
    case EX_MEMBER:
        /* v.x on a value struct, or this.x on a class instance */
        return e->ref == REF_FIELD &&
               (e->lhs->type->kind == TY_CLASS || is_addressable(e->lhs));
    default:
        return false;
    }
}

static void resolve_enum(EnumDecl *ed, Module *m);

static void resolve_module_sigs(Module *m) {
    for (int i = 0; i < m->ndecls; i++) {
        Decl *d = m->decls[i];
        switch (d->kind) {
        case D_FN: case D_EXTERN_FN:
            if (d->fn->ntyparams > 0) break; /* template sig resolved at instantiation */
            resolve_fn_sig(d->fn, m);
            break;
        case D_CONST:
            resolve_type(d->const_type, m);
            break;
        case D_ENUM:
            resolve_enum(d->ed, m);
            break;
        case D_STRUCT: {
            StructDecl *sd = d->sd;
            if (sd->ntyparams > 0) break; /* template sig resolved at instantiation */
            for (int f = 0; f < sd->nfields; f++) {
                resolve_type(sd->fields[f].type, m);
                Type *ft = sd->fields[f].type;
                if (sd->is_extern) {
                    if (!valid_extern_field(ft))
                        fatal_at(sd->fields[f].loc, "extern struct field must have a C-compatible type");
                } else if (type_is_ref(ft) || ft->kind == TY_VOID) {
                    fatal_at(sd->fields[f].loc,
                             "struct fields must be value types in v0.1 (use a class for '%s')",
                             sd->fields[f].name);
                }
            }
            for (int mi = 0; mi < sd->nmethods; mi++) {
                resolve_fn_sig(sd->methods[mi], m);
                for (int j = 0; j < mi; j++)
                    if (sd->methods[j]->name == sd->methods[mi]->name)
                        fatal_at(sd->methods[mi]->loc, "duplicate method '%s'", sd->methods[mi]->name);
                for (int f = 0; f < sd->nfields; f++)
                    if (sd->fields[f].name == sd->methods[mi]->name)
                        fatal_at(sd->methods[mi]->loc,
                                 "method '%s' collides with a field", sd->methods[mi]->name);
            }
            break;
        }
        case D_CLASS: {
            ClassDecl *cd = d->cd;
            if (cd->ntyparams > 0) break; /* template sig resolved at instantiation */
            if (cd->parent_name) {
                Decl *pd = mod_lookup(m, cd->parent_name);
                if (!pd || pd->kind != D_CLASS)
                    fatal_at(cd->loc, "unknown base class '%s'", cd->parent_name);
                cd->parent = pd->cd;
            }
            for (int f = 0; f < cd->nfields; f++) {
                resolve_type(cd->fields[f].type, m);
                if (cd->fields[f].type->kind == TY_VOID)
                    fatal_at(cd->fields[f].loc, "field cannot be void");
                cd->fields[f].owner_class = cd;
            }
            for (int mi = 0; mi < cd->nmethods; mi++) resolve_fn_sig(cd->methods[mi], m);
            if (cd->ctor) resolve_fn_sig(cd->ctor, m);
            break;
        }
        default: break;
        }
    }
}

/* ---------------- class layout (vtable slots) ---------------- */

static bool fn_sig_identical(FnDecl *a, FnDecl *b) {
    if (a->nparams != b->nparams) return false;
    if (!type_identical(a->ret, b->ret)) return false;
    for (int i = 0; i < a->nparams; i++)
        if (!type_identical(a->params[i].type, b->params[i].type)) return false;
    return true;
}

static void layout_class(ClassDecl *cd) {
    if (cd->checked) return;
    cd->checked = true;
    if (cd->parent) {
        if (class_derives(cd->parent, cd)) fatal_at(cd->loc, "inheritance cycle");
        layout_class(cd->parent);
        cd->nvslots = cd->parent->nvslots;
        for (int i = 0; i < cd->nfields; i++) {
            Field *shadow;
            if (class_find_field(cd->parent, cd->fields[i].name, &shadow))
                fatal_at(cd->fields[i].loc, "field '%s' shadows inherited field", cd->fields[i].name);
        }
    }
    for (int i = 0; i < cd->nmethods; i++) {
        FnDecl *m = cd->methods[i];
        FnDecl *inherited = cd->parent ? class_find_method(cd->parent, m->name) : NULL;
        if (m->is_override) {
            if (!inherited || !(inherited->is_virtual || inherited->is_override))
                fatal_at(m->loc, "'%s' overrides nothing virtual", m->name);
            if (!fn_sig_identical(m, inherited))
                fatal_at(m->loc, "override '%s' has a different signature", m->name);
            m->vslot = inherited->vslot;
        } else if (m->is_virtual) {
            if (inherited) fatal_at(m->loc, "'%s' hides inherited method; use 'override'", m->name);
            m->vslot = cd->nvslots++;
        } else {
            if (inherited) fatal_at(m->loc, "'%s' hides inherited method", m->name);
        }
        if (m->is_virtual || m->is_override)
            for (int k = 0; k < m->nparams; k++)
                if (m->params[k].def)
                    fatal_at(m->params[k].def->loc,
                             "virtual/override methods cannot have default arguments");
        /* duplicate names within the class */
        for (int j = 0; j < i; j++)
            if (cd->methods[j]->name == m->name) fatal_at(m->loc, "duplicate method '%s'", m->name);
        if (class_find_field(cd, m->name, NULL))
            fatal_at(m->loc, "method '%s' collides with a field", m->name);
    }
}

/* ---------------- scopes ---------------- */

typedef struct ScopeEntry {
    const char *name;
    Local *local;
    struct ScopeEntry *next;
} ScopeEntry;

typedef struct Scope {
    ScopeEntry *entries;
    struct Scope *parent;
} Scope;

#define MAX_REGIONS 256
#define MAX_NARROW 64
typedef struct Ctx {
    Module *mod;
    FnDecl *fn;          /* function whose body is being checked */
    ClassDecl *cls;      /* enclosing class for methods */
    Scope *scope;
    Scope *outer_scope;  /* for arrows: enclosing function's scope chain */
    struct Ctx *outer;   /* enclosing fn ctx (arrows) */
    int loop_depth;
    int local_counter;
    /* arena regions (--arena). cur_region = innermost active arena (0 = heap).
       region_parent[id] gives the lexically-enclosing region, so outlives() can
       walk the ancestry. rstack is the active enclosing arenas, for resolving a
       `new@name` and reporting. Reset per function body. */
    int cur_region;
    int region_counter;                 /* monotonic id source within the fn */
    int region_parent[MAX_REGIONS];
    int rstack_id[MAX_REGIONS];
    const char *rstack_name[MAX_REGIONS];
    int rstack_loopdepth[MAX_REGIONS]; /* loop_depth when this arena was entered */
    int rstack_n;
    /* Paths proven non-null on the current control-flow path — see "weak loads
       are optional" below. A stack: entering a narrowed branch marks it,
       leaving resets to the mark. */
    const char *nn[MAX_NARROW];
    int nn_n;
} Ctx;

/* ---------------- weak loads are optional ----------------
 *
 * A weak slot reads as null once its target is gone (that is the whole point of
 * `weak`), so LOADING one yields a value that may be null. Dereferencing it
 * without a check is a null dereference in the emitted C — a segfault inside
 * whatever function happened to touch it, with nothing naming the cause.
 *
 * So a load is marked `nullable`, and member access / method call through a
 * nullable value is refused unless the checker can see it was tested.
 *
 * Indexing is NOT checked here, and does not need to be: `weak` applies only to
 * class types (see resolve_type) and a class is not indexable, so no weak load
 * can reach EX_INDEX as the indexed operand. That changes the moment `T?`
 * extends nullability to arrays and maps — EX_INDEX needs the check then.
 *
 * ── WHAT COUNTS AS A TEST ─────────────────────────────────────────────────
 *
 * A *path* — `w`, `this.win`, `this.status.win` — is narrowed to non-null by:
 *
 *     if (p != null) { ...here... }
 *     if (p == null) { return; } ...here...      (the block must exit)
 *     p != null && ...here...
 *     while (p != null) { ...here... }
 *
 * and un-narrowed by assigning to that path or to anything it is built on.
 *
 * ── THE ONE DELIBERATE HOLE ───────────────────────────────────────────────
 *
 * A narrowing on `this.win` survives a call, and a call could in principle set
 * that field to null. Invalidating on every call would reject
 * `if (this.win != null) { this.win.layout(); this.win.redraw(); }` — the shape
 * this rule exists to make safe — and would push every caller into rebinding a
 * local first. TypeScript makes the same trade for the same reason. Binding a
 * local (`let w = this.win;`) is immune, and is the pattern to reach for when a
 * called function might really clear the field.
 */

/* A canonical key for a simple path expression: `x`, `this`, `this.a.b`.
   NULL when the expression is anything else (a call, an index, arithmetic) —
   those are not narrowable, because there is nothing stable to name. */
static const char *path_key(Expr *e) {
    switch (e->kind) {
    case EX_IDENT: return e->name;
    case EX_THIS:  return intern("this");
    case EX_MEMBER: {
        const char *b = path_key(e->lhs);
        if (!b) return NULL;
        return intern(arena_printf(&g_arena, "%s.%s", b, e->name));
    }
    default: return NULL;
    }
}

static int nn_mark(Ctx *c) { return c->nn_n; }
static void nn_reset(Ctx *c, int mark) { c->nn_n = mark; }

static bool nn_has(Ctx *c, const char *key) {
    if (!key) return false;
    for (int i = 0; i < c->nn_n; i++)
        if (c->nn[i] == key) return true;
    return false;
}

static void nn_add(Ctx *c, const char *key) {
    if (!key || nn_has(c, key)) return;
    if (c->nn_n < MAX_NARROW) c->nn[c->nn_n++] = key;
}

/* Assigning to `key` invalidates what was known about it AND about everything
   reached through it: `this.win = x` must forget `this.win.surf`. */
static void nn_clear(Ctx *c, const char *key) {
    if (!key) return;
    size_t n = strlen(key);
    int w = 0;
    for (int i = 0; i < c->nn_n; i++) {
        const char *k = c->nn[i];
        bool killed = (k == key) || (strlen(k) > n && strncmp(k, key, n) == 0 && k[n] == '.');
        if (!killed) c->nn[w++] = k;
    }
    c->nn_n = w;
}

/* Paths that are non-null when `cond` is true (want_true) or false. */
static void nn_collect(Ctx *c, Expr *cond, bool want_true) {
    if (!cond) return;
    switch (cond->kind) {
    case EX_UN:
        if (cond->op == T_NOT) nn_collect(c, cond->lhs, !want_true);
        return;
    case EX_BIN:
        if (cond->op == T_ANDAND) {
            /* both hold when the conjunction is true */
            if (want_true) { nn_collect(c, cond->lhs, true); nn_collect(c, cond->rhs, true); }
            return;
        }
        if (cond->op == T_OROR) {
            /* both fail when the disjunction is false */
            if (!want_true) { nn_collect(c, cond->lhs, false); nn_collect(c, cond->rhs, false); }
            return;
        }
        if (cond->op == T_NEQ || cond->op == T_EQ) {
            bool proves_nonnull = (cond->op == T_NEQ) == want_true;
            if (!proves_nonnull) return;
            if (cond->rhs && cond->rhs->kind == EX_NULL) nn_add(c, path_key(cond->lhs));
            else if (cond->lhs && cond->lhs->kind == EX_NULL) nn_add(c, path_key(cond->rhs));
            return;
        }
        return;
    default:
        return;
    }
}

/* Whether a block always leaves by its last statement — the shape that makes an
   early guard (`if (p == null) { return; }`) narrow everything after it. */
static bool block_exits(Stmt **body, int n) {
    if (n <= 0) return false;
    Stmt *last = body[n - 1];
    switch (last->kind) {
    case ST_RETURN: case ST_BREAK: case ST_CONTINUE:
        return true;
    case ST_IF:
        return last->els && block_exits(last->body, last->nbody)
                         && block_exits(last->els, last->nels);
    case ST_BLOCK:
        return block_exits(last->body, last->nbody);
    default:
        return false;
    }
}

/* Refuse a dereference of a value that may be null. `e` is the receiver. */
static void require_nonnull(Ctx *c, Expr *e, Type *t, const char *what) {
    if (!t || !t->nullable) return;
    if (nn_has(c, path_key(e))) return;
    const char *p = path_key(e);
    /* Same rule, two sources — name the one the reader actually wrote. The weak
       wording is byte-for-byte what tests/errors/weak_deref*.expected-error
       diff, so it must not drift. */
    if (t->from_weak) {
        if (p)
            fatal_at(e->loc,
                     "'%s' is a weak reference and may be null here — check it before "
                     "%s, e.g. `if (%s != null) { ... }`, or bind it first: "
                     "`let x = %s; if (x == null) { return; }`", p, what, p, p);
        fatal_at(e->loc, "this weak reference may be null here — check it before %s", what);
    }
    if (p)
        fatal_at(e->loc,
                 "'%s' is declared '%s' and may be null here — check it before "
                 "%s, e.g. `if (%s != null) { ... }`, or bind it first: "
                 "`let x = %s; if (x == null) { return; }`", p, type_str(t), what, p, p);
    fatal_at(e->loc, "this value is declared '%s' and may be null here — check it before %s",
             type_str(t), what);
}

/* region `a` outlives region `b` iff a is the heap (0), equals b, or lexically
   encloses b (an ancestor in the region tree). A pointer from a location in
   region b to a value in region a is safe exactly when a outlives b. */
static bool region_outlives(Ctx *c, int a, int b) {
    if (a == 0) return true;            /* heap outlives every arena */
    for (int r = b; r != 0; r = c->region_parent[r])
        if (r == a) return true;
    return false;
}

/* Region an expression's value lives in (0 = heap). A ref-typed field/element
   read inherits its base's region (an interior pointer is conservatively no
   longer-lived than its container — safe: it under-estimates the lifetime). */
static int region_of(Expr *e) {
    switch (e->kind) {
    case EX_NEW:   return e->region;
    case EX_IDENT: return e->local ? e->local->region : 0;
    case EX_MEMBER:
    case EX_INDEX:
    case EX_AS:    return region_of(e->lhs);
    default:       return 0; /* this / calls / literals / array & map literals = heap */
    }
}

/* Dangling check: storing `rhs` into a location in `loc_region` requires the
   value to outlive the location. Used for every ref store (let, assign, field,
   element, ...). Scalars copy and are always fine. */
static void region_check_store(Ctx *c, int loc_region, Expr *rhs, const char *what) {
    if (!type_is_ref(rhs->type)) return;
    if (!region_outlives(c, region_of(rhs), loc_region))
        fatal_at(rhs->loc,
                 "arena value would outlive its arena via %s "
                 "(it is freed when its arena block ends)", what);
}

/* Leak check: an arena *object* field/element is bulk-freed with no per-object
   release, so it must not hold a heap RC ref. Applies only when the container
   lives in an arena (region > 0). */
static void region_check_object_store(Ctx *c, int obj_region, Expr *rhs, const char *what) {
    (void)c;
    if (rhs->kind == EX_NULL) return; /* null holds no reference — never leaks */
    if (obj_region != 0 && type_is_ref(rhs->type) && region_of(rhs) == 0)
        fatal_at(rhs->loc,
                 "cannot store a heap reference into an arena object via %s "
                 "(it would leak when the arena is freed)", what);
}

static Scope *scope_push(Ctx *c) {
    Scope *s = NEW(Scope);
    s->parent = c->scope;
    c->scope = s;
    return s;
}

static void scope_pop(Ctx *c) { c->scope = c->scope->parent; }

static Local *scope_find(Scope *s, const char *name) {
    for (; s; s = s->parent)
        for (ScopeEntry *e = s->entries; e; e = e->next)
            if (e->name == name) return e->local;
    return NULL;
}

static Local *define_local(Ctx *c, const char *name, Type *type, bool is_param, Loc loc) {
    for (ScopeEntry *e = c->scope->entries; e; e = e->next)
        if (e->name == name) fatal_at(loc, "duplicate name '%s' in this scope", name);
    Decl *cd = mod_lookup(c->mod, name);
    if (cd && cd->kind == D_CONST)
        fatal_at(loc, "cannot shadow constant '%s'", name);
    Local *l = NEW(Local);
    l->name = name;
    l->type = type;
    l->is_param = is_param;
    l->region = 0; /* value-region; ST_LET refines ref locals from their initializer */
    l->cname = is_param ? arena_printf(&g_arena, "p_%s", name)
                        : arena_printf(&g_arena, "l_%s_%d", name, ++c->local_counter);
    l->next_in_fn = c->fn->locals;
    c->fn->locals = l;
    ScopeEntry *e = NEW(ScopeEntry);
    e->name = name;
    e->local = l;
    e->next = c->scope->entries;
    c->scope->entries = e;
    return l;
}

/* ---------------- expressions ---------------- */

static Type *check_expr(Ctx *c, Expr *e, Type *expected);
static void check_block(Ctx *c, Stmt **body, int n);
static void require_returns(FnDecl *fd);

/* Compile-time constant value: kind 0=int, 1=float, 2=bool. */
typedef struct { int kind; int64_t i; double f; bool b; } CVal;
static CVal fold_const_expr(Module *m, Expr *e);

/* What the constant folder is folding, for its two diagnostics. `const`
   initializers were the only caller until `switch` case values arrived. */
static const char *g_fold_what = "const initializer";

static Expr *strconv(Expr *e) {
    if (e->type->kind == TY_STRING) return e;
    Expr *w = NEW(Expr);
    w->kind = EX_STRCONV;
    w->loc = e->loc;
    w->lhs = e;
    w->type = ty_string();
    return w;
}

static bool str_convertible(const Type *t) {
    return t->kind == TY_STRING || type_is_num(t) || t->kind == TY_BOOL;
}

/* types that can cross the C ABI boundary in a callback signature */
static bool ffi_safe_type(const Type *t) {
    return type_is_num(t) || t->kind == TY_BOOL || t->kind == TY_CSTRING ||
           t->kind == TY_RAWPTR;
}

/* can `src` (with expr e, may be NULL) be assigned to dst? adapts literals. */
static bool assignable(Type *dst, Type *src, Expr *e) {
    if (type_identical(dst, src)) return true;
    if (src->kind == TY_NULL &&
        ((type_is_ref(dst) && dst->kind != TY_NULL) || dst->kind == TY_RAWPTR ||
         dst->kind == TY_CSTRING)) {
        if (e) e->type = dst;
        return true;
    }
    if (e && e->kind == EX_INT && type_is_num(dst)) {
        if (type_is_int(dst)) want_lit_fits(e->ival, dst, e->loc);
        e->type = dst;
        return true;
    }
    if (e && e->kind == EX_FLOAT && type_is_float(dst)) { e->type = dst; return true; }
    if (e && e->kind == EX_UN && e->op == T_MINUS && e->lhs &&
        (e->lhs->kind == EX_INT || e->lhs->kind == EX_FLOAT)) {
        if ((e->lhs->kind == EX_INT && type_is_num(dst)) ||
            (e->lhs->kind == EX_FLOAT && type_is_float(dst))) {
            if (e->lhs->kind == EX_INT && type_is_int(dst))
                want_lit_fits(-e->lhs->ival, dst, e->loc);
            e->type = e->lhs->type = dst;
            return true;
        }
    }
    if (dst->kind == TY_CLASS && src->kind == TY_CLASS && class_derives(src->cdecl, dst->cdecl))
        return true; /* implicit upcast */
    if (int_widens(src, dst)) return true; /* value-preserving integer widening */
    return false;
}

/* An integer-literal-only constant expression — a literal, a negated one, or
   arithmetic (+ - * /) over such. These are "untyped" and may fold to float in
   a float context (Go-style), at compile time with no runtime conversion. `%`
   is excluded because it has no float form. */
static bool is_int_const_expr(const Expr *e) {
    if (!e) return false;
    switch (e->kind) {
    case EX_INT: return true;
    case EX_UN: return e->op == T_MINUS && is_int_const_expr(e->lhs);
    case EX_BIN:
        switch (e->op) {
        case T_PLUS: case T_MINUS: case T_STAR: case T_SLASH:
            return is_int_const_expr(e->lhs) && is_int_const_expr(e->rhs);
        default: return false;
        }
    default: return false;
    }
}

/* Retype an int-constant subtree to float f; the emitter then folds its
   literals to C double constants (and `/` becomes float division). */
static void fold_to_float(Expr *e, Type *f) {
    e->type = f;
    if (e->kind == EX_UN) fold_to_float(e->lhs, f);
    else if (e->kind == EX_BIN) { fold_to_float(e->lhs, f); fold_to_float(e->rhs, f); }
}

static void want(Ctx *c, Expr *e, Type *dst, const char *what) {
    (void)c;
    if (!assignable(dst, e->type, e))
        fatal_at(e->loc, "type mismatch in %s: expected %s, got %s", what,
                 type_str(dst), type_str(e->type));
}

static void check_args_against(Ctx *c, Expr *e, Param *params, int nparams, const char *name) {
    /* Resolve named arguments into positional slots and fill trailing defaults.
       Rewrites e->args to a full positional array of length nparams. */
    if (e->arg_names || e->nargs < nparams) {
        Expr **slots = arena_alloc(&g_arena, sizeof(Expr *) * (size_t)(nparams ? nparams : 1));
        for (int i = 0; i < nparams; i++) slots[i] = NULL;
        bool seen_named = false;
        for (int i = 0; i < e->nargs; i++) {
            const char *label = e->arg_names ? e->arg_names[i] : NULL;
            if (label) {
                seen_named = true;
                int idx = -1;
                for (int j = 0; j < nparams; j++)
                    if (params[j].name == label) { idx = j; break; }
                if (idx < 0)
                    fatal_at(e->args[i]->loc, "'%s' has no parameter named '%s'", name, label);
                if (slots[idx])
                    fatal_at(e->args[i]->loc, "duplicate argument '%s'", label);
                slots[idx] = e->args[i];
            } else {
                if (seen_named)
                    fatal_at(e->args[i]->loc, "positional argument follows a named argument");
                if (i >= nparams)
                    fatal_at(e->loc, "'%s' expects %d argument(s), got %d", name, nparams, e->nargs);
                slots[i] = e->args[i];
            }
        }
        for (int i = 0; i < nparams; i++) {
            if (slots[i]) continue;
            if (!params[i].def)
                fatal_at(e->loc, "'%s' missing argument for '%s'", name, params[i].name);
            /* NOTE: this shares ONE Expr node across every call site that uses
               the default. Safe only while defaults are literal-only (enforced
               by is_literal_default) and each site types it against the same
               param type. Revisit before allowing non-literal defaults. */
            slots[i] = params[i].def;
        }
        e->args = slots;
        e->nargs = nparams;
        e->arg_names = NULL;
    }
    if (e->nargs != nparams)
        fatal_at(e->loc, "'%s' expects %d argument(s), got %d", name, nparams, e->nargs);
    for (int i = 0; i < nparams; i++) {
        check_expr(c, e->args[i], params[i].type);
        want(c, e->args[i], params[i].type, "argument");
        /* Conservative arena rule: passing an arena value to a function could let
           it be stored somewhere longer-lived. Rejected (safe) until per-fn
           escape summaries permit provably non-storing callees. */
        if (type_is_ref(e->args[i]->type) && region_of(e->args[i]) > 0)
            fatal_at(e->args[i]->loc,
                     "cannot pass an arena value to '%s' yet "
                     "(consume it inside the arena block)", name);
    }
}

static Type *fn_type_of(FnDecl *fd) {
    Type *t = mk_type(TY_FN);
    t->nparams = fd->nparams;
    t->params = arena_alloc(&g_arena, sizeof(Type *) * (size_t)(fd->nparams ? fd->nparams : 1));
    for (int i = 0; i < fd->nparams; i++) t->params[i] = fd->params[i].type;
    t->ret = fd->ret;
    return t;
}

/* build a fn-type hint (0/1/2 params) so arrow closures passed to higher-order
   array methods can infer their parameter and return types inline. */
static Type *mk_fn_hint(Type *p0, Type *p1, Type *ret) {
    Type *t = mk_type(TY_FN);
    int np = p1 ? 2 : (p0 ? 1 : 0);
    t->nparams = np;
    t->params = arena_alloc(&g_arena, sizeof(Type *) * (size_t)(np ? np : 1));
    if (np >= 1) t->params[0] = p0;
    if (np >= 2) t->params[1] = p1;
    t->ret = ret;
    return t;
}

/* ================= generics: monomorphization ================= */

static void check_fn_body(Module *m, FnDecl *fd, ClassDecl *cls);

/* Substitution: typaram name -> concrete type. args[i] may be NULL for a
   not-yet-inferred parameter (subst then leaves that typaram in place). */
typedef struct { const char **names; Type **args; int n; } Subst;

static Type *subst_type(Type *t, Subst *s) {
    if (!t) return NULL;
    switch (t->kind) {
    case TY_TYPARAM:
        for (int i = 0; i < s->n; i++)
            if (t->name == s->names[i]) {
                if (!s->args[i]) return t; /* unbound: leave the typaram */
                if (t->weak && s->args[i]->kind == TY_CLASS) {
                    Type *w = mk_type(TY_CLASS); *w = *s->args[i]; w->weak = true; return w;
                }
                return s->args[i];
            }
        return t;
    case TY_ARRAY: { Type *n = mk_type(TY_ARRAY); n->elem = subst_type(t->elem, s); n->weak = t->weak; n->loc = t->loc; return n; }
    case TY_MAP:   { Type *n = mk_type(TY_MAP);   n->elem = subst_type(t->elem, s); n->weak = t->weak; n->loc = t->loc; return n; }
    case TY_FN: {
        Type *n = mk_type(TY_FN);
        n->nparams = t->nparams;
        n->params = arena_alloc(&g_arena, sizeof(Type *) * (size_t)(t->nparams ? t->nparams : 1));
        for (int i = 0; i < t->nparams; i++) n->params[i] = subst_type(t->params[i], s);
        n->ret = subst_type(t->ret, s);
        n->loc = t->loc;
        return n;
    }
    case TY_NAMED:
        if (t->nparams > 0) { /* generic instantiation reference: substitute its args */
            Type *n = mk_type(TY_NAMED);
            n->name = t->name; n->nparams = t->nparams; n->loc = t->loc; n->weak = t->weak;
            n->params = arena_alloc(&g_arena, sizeof(Type *) * (size_t)t->nparams);
            for (int i = 0; i < t->nparams; i++) n->params[i] = subst_type(t->params[i], s);
            return n;
        }
        return t;
    default: return t; /* concrete types are shared */
    }
}

/* Does a (possibly substituted) type still mention any type parameter? */
static bool type_has_typaram(Type *t) {
    if (!t) return false;
    switch (t->kind) {
    case TY_TYPARAM: return true;
    case TY_ARRAY: case TY_MAP: return type_has_typaram(t->elem);
    case TY_FN:
        for (int i = 0; i < t->nparams; i++) if (type_has_typaram(t->params[i])) return true;
        return type_has_typaram(t->ret);
    case TY_NAMED:
        for (int i = 0; i < t->nparams; i++) if (type_has_typaram(t->params[i])) return true;
        return false;
    default: return false;
    }
}

/* ---- deep clone of a pristine (unchecked) template body, applying subst ---- */

static Expr *clone_expr(Expr *e, Subst *s, Module *mod);
static Stmt *clone_stmt(Stmt *st, Subst *s, Module *mod);

static Expr **clone_expr_list(Expr **a, int n, Subst *s, Module *mod) {
    if (n == 0) return NULL;
    Expr **out = arena_alloc(&g_arena, sizeof(Expr *) * (size_t)n);
    for (int i = 0; i < n; i++) out[i] = clone_expr(a[i], s, mod);
    return out;
}

static FnDecl *clone_fn_into(FnDecl *fd, Subst *s, Module *mod,
                             ClassDecl *owner, StructDecl *sowner) {
    FnDecl *n = NEW(FnDecl);
    *n = *fd;                       /* copy scalars + flags; then override */
    n->owner = owner;
    n->sowner = sowner;
    n->module = mod;
    n->locals = NULL; n->ntemps = 0; n->captures = NULL; n->ncaptures = 0;
    n->typarams = NULL; n->ntyparams = 0;
    n->generic_origin = NULL; n->type_args = NULL; n->next_inst = NULL;
    n->inst_decl = NULL; n->sig_resolved = false; n->cname = NULL;
    if (fd->name == NULL) n->arrow_id = ++mod->arrow_counter; /* fresh arrow */
    n->params = arena_alloc(&g_arena, sizeof(Param) * (size_t)(fd->nparams ? fd->nparams : 1));
    for (int i = 0; i < fd->nparams; i++) {
        n->params[i] = fd->params[i];
        n->params[i].local = NULL;
        n->params[i].type = subst_type(fd->params[i].type, s);
        n->params[i].def = fd->params[i].def ? clone_expr(fd->params[i].def, s, mod) : NULL;
    }
    n->ret = subst_type(fd->ret, s);
    n->body = NULL; n->nbody = 0;
    if (fd->nbody) {
        n->body = arena_alloc(&g_arena, sizeof(Stmt *) * (size_t)fd->nbody);
        for (int i = 0; i < fd->nbody; i++) n->body[i] = clone_stmt(fd->body[i], s, mod);
        n->nbody = fd->nbody;
    }
    return n;
}

static Expr *clone_expr(Expr *e, Subst *s, Module *mod) {
    if (!e) return NULL;
    Expr *n = NEW(Expr);
    *n = *e;                        /* copy literals/op/name/loc; reset checker fields */
    n->type = NULL; n->ref = REF_NONE; n->local = NULL; n->decl = NULL;
    n->cls = NULL; n->sd = NULL; n->method = NULL; n->builtin = 0;
    n->lhs = clone_expr(e->lhs, s, mod);
    n->rhs = clone_expr(e->rhs, s, mod);
    n->args = clone_expr_list(e->args, e->nargs, s, mod);
    n->cast_type = e->cast_type ? subst_type(e->cast_type, s) : NULL;
    n->fn_lit = e->fn_lit ? clone_fn_into(e->fn_lit, s, mod, NULL, NULL) : NULL;
    if (e->ntype_args) {
        n->type_args = arena_alloc(&g_arena, sizeof(Type *) * (size_t)e->ntype_args);
        for (int i = 0; i < e->ntype_args; i++) n->type_args[i] = subst_type(e->type_args[i], s);
    }
    return n;
}

static Stmt **clone_stmt_list(Stmt **a, int n, Subst *s, Module *mod) {
    if (n == 0) return NULL;
    Stmt **out = arena_alloc(&g_arena, sizeof(Stmt *) * (size_t)n);
    for (int i = 0; i < n; i++) out[i] = clone_stmt(a[i], s, mod);
    return out;
}

static Stmt *clone_stmt(Stmt *st, Subst *s, Module *mod) {
    if (!st) return NULL;
    Stmt *n = NEW(Stmt);
    *n = *st;
    n->local = NULL;
    n->decl_type = st->decl_type ? subst_type(st->decl_type, s) : NULL;
    n->init = clone_expr(st->init, s, mod);
    n->expr = clone_expr(st->expr, s, mod);
    n->range_lo = clone_expr(st->range_lo, s, mod);
    n->range_hi = clone_expr(st->range_hi, s, mod);
    n->iter = clone_expr(st->iter, s, mod);
    /* ST_FOR_ITER's desugaring is a checker output, not source: a template is
       cloned pristine and re-checked, which rebuilds these from scratch. */
    n->iter_local = NULL;
    n->index_local = NULL;
    n->len_call = NULL;
    n->at_call = NULL;
    n->body = clone_stmt_list(st->body, st->nbody, s, mod);
    n->els = clone_stmt_list(st->els, st->nels, s, mod);
    /* Arms must be deep-cloned, not shared: the checker re-annotates every Expr
       per instantiation, so two instances sharing a case value's node would
       fight over its type. */
    if (st->narms > 0) {
        n->arms = arena_alloc(&g_arena, sizeof(SwitchArm) * (size_t)st->narms);
        for (int a = 0; a < st->narms; a++) {
            n->arms[a] = st->arms[a];
            n->arms[a].values = st->arms[a].nvalues
                ? arena_alloc(&g_arena, sizeof(Expr *) * (size_t)st->arms[a].nvalues) : NULL;
            for (int j = 0; j < st->arms[a].nvalues; j++)
                n->arms[a].values[j] = clone_expr(st->arms[a].values[j], s, mod);
            n->arms[a].body = clone_stmt_list(st->arms[a].body, st->arms[a].nbody, s, mod);
        }
    }
    return n;
}

/* ---- instantiation worklist + depth guard ---- */

#define GENERIC_DEPTH_MAX 64
static int g_generic_depth;

typedef struct Pending { FnDecl *fd; ClassDecl *cls; Module *mod; struct Pending *next; } Pending;
static Pending *g_pending;

static void enqueue_body(FnDecl *fd, ClassDecl *cls, Module *mod) {
    Pending *p = NEW(Pending);
    p->fd = fd; p->cls = cls; p->mod = mod; p->next = g_pending;
    g_pending = p;
}

static void drain_pending(void) {
    while (g_pending) {
        Pending *p = g_pending;
        g_pending = p->next;
        check_fn_body(p->mod, p->fd, p->cls);
    }
}

/* ---- cross-module instantiation: what the defining module's header can spell
 *
 * A generic instance is emitted into the module that declared the generic, so
 * its header spells the instance's field and signature types. A class is always
 * a pointer in C and gets a forward typedef there (emit.c, emit_fwd_class), so
 * a class type argument from any module is fine. A *struct* is by value and
 * needs its complete definition, which the header only has if that module is
 * already reachable through the imports it includes. Otherwise there is no
 * legal include to add -- the user module includes ours, so ours including the
 * user module's header is a cycle. Reject with the reason, not a C error.
 *
 * The rule deliberately keys on what reaches the *header*, not on "any foreign
 * struct anywhere": sort_by<Point>(arr: T[], cmp) spells only pointer types in
 * its signature and works, while binary_search<Point>(arr, key: T, cmp) takes
 * T by value and cannot. */

static bool mod_reaches(Module *from, Module *target, Module **seen, int *nseen, int depth) {
    if (from == target) return true;
    if (depth > 64) return false;
    for (int i = 0; i < *nseen; i++) if (seen[i] == from) return false;
    if (*nseen < 512) seen[(*nseen)++] = from;
    for (int i = 0; i < from->ndecls; i++)
        if (from->decls[i]->kind == D_IMPORT && from->decls[i]->import_module &&
            mod_reaches(from->decls[i]->import_module, target, seen, nseen, depth + 1))
            return true;
    return false;
}

static void reject_foreign_struct(Module *decl_mod, Type *t, const char *what,
                                  const char *name, Loc use) {
    if (!t || t->kind != TY_STRUCT || !t->sdecl || t->sdecl->is_extern) return;
    if (t->sdecl->module == decl_mod) return;
    Module *seen[512];
    int nseen = 0;
    if (mod_reaches(decl_mod, t->sdecl->module, seen, &nseen, 0)) return;
    fatal_at(use,
             "generic %s '%s' is defined in module '%s' and cannot be instantiated with "
             "struct '%s' from module '%s': a struct is a value type, so '%s' would need "
             "the definition from '%s' (use a class, or move the generic into '%s')",
             what, name, decl_mod->name, t->sdecl->name, t->sdecl->module->name,
             decl_mod->name, t->sdecl->module->name, t->sdecl->module->name);
}

static void reject_foreign_sig(Module *decl_mod, FnDecl *fd, const char *what,
                               const char *name, Loc use) {
    if (!fd) return;
    for (int i = 0; i < fd->nparams; i++)
        reject_foreign_struct(decl_mod, fd->params[i].type, what, name, use);
    reject_foreign_struct(decl_mod, fd->ret, what, name, use);
}

static FnDecl *instantiate_fn(FnDecl *g, Type **args, int nargs, Loc use) {
    for (FnDecl *it = g->next_inst; it; it = it->next_inst) {
        bool same = true;
        for (int i = 0; i < nargs; i++)
            if (!type_identical(it->type_args[i], args[i])) { same = false; break; }
        if (same) return it;
    }
    if (++g_generic_depth > GENERIC_DEPTH_MAX)
        fatal_at(use, "generic instantiation nested too deeply (is '%s' self-referential?)", g->name);
    Subst s = { g->typarams, args, nargs };
    FnDecl *inst = clone_fn_into(g, &s, g->module, NULL, NULL);
    inst->generic_origin = g;
    inst->type_args = arena_alloc(&g_arena, sizeof(Type *) * (size_t)(nargs ? nargs : 1));
    for (int i = 0; i < nargs; i++) inst->type_args[i] = args[i];
    inst->first_use = use;
    inst->next_inst = g->next_inst;
    g->next_inst = inst;
    resolve_fn_sig(inst, g->module);
    reject_foreign_sig(g->module, inst, "function", g->name, use);
    Decl *d = NEW(Decl);
    d->kind = D_FN; d->loc = g->loc; d->name = g->name; d->module = g->module; d->fn = inst;
    inst->inst_decl = d;
    enqueue_body(inst, NULL, g->module);
    g_generic_depth--;
    return inst;
}

static const char *pretty_inst_name(const char *base, Type **args, int n);

static StructDecl *instantiate_struct(StructDecl *g, Type **args, int nargs, Loc use) {
    for (StructDecl *it = g->next_inst; it; it = it->next_inst) {
        bool same = true;
        for (int i = 0; i < nargs; i++)
            if (!type_identical(it->type_args[i], args[i])) { same = false; break; }
        if (same) return it;
    }
    if (++g_generic_depth > GENERIC_DEPTH_MAX)
        fatal_at(use, "generic instantiation nested too deeply (is '%s' self-referential?)", g->name);
    Subst s = { g->typarams, args, nargs };
    StructDecl *inst = NEW(StructDecl);
    *inst = *g;
    inst->typarams = NULL; inst->ntyparams = 0;
    inst->generic_origin = g;
    inst->sig_resolved = false; inst->checked = false; inst->cname = NULL;
    inst->name = pretty_inst_name(g->name, args, nargs);
    inst->type_args = arena_alloc(&g_arena, sizeof(Type *) * (size_t)(nargs ? nargs : 1));
    for (int i = 0; i < nargs; i++) inst->type_args[i] = args[i];
    inst->fields = arena_alloc(&g_arena, sizeof(Field) * (size_t)(g->nfields ? g->nfields : 1));
    for (int f = 0; f < g->nfields; f++) {
        inst->fields[f] = g->fields[f];
        inst->fields[f].owner_class = NULL;
        inst->fields[f].type = subst_type(g->fields[f].type, &s);
    }
    inst->methods = arena_alloc(&g_arena, sizeof(FnDecl *) * (size_t)(g->nmethods ? g->nmethods : 1));
    for (int mi = 0; mi < g->nmethods; mi++)
        inst->methods[mi] = clone_fn_into(g->methods[mi], &s, g->module, NULL, inst);
    /* link into cache before resolving fields (self-reference safe) */
    inst->next_inst = g->next_inst;
    g->next_inst = inst;
    /* resolve substituted field types + apply the value-type field rule honestly */
    for (int f = 0; f < inst->nfields; f++) {
        resolve_type(inst->fields[f].type, g->module);
        Type *ft = inst->fields[f].type;
        if (type_is_ref(ft) || ft->kind == TY_VOID)
            fatal_at(use, "field '%s' of '%s' is a reference type; struct fields must be "
                          "value types (use a class)", inst->fields[f].name, inst->name);
        reject_foreign_struct(g->module, ft, "struct", g->name, use);
    }
    for (int mi = 0; mi < inst->nmethods; mi++) {
        resolve_fn_sig(inst->methods[mi], g->module);
        reject_foreign_sig(g->module, inst->methods[mi], "struct", g->name, use);
        enqueue_body(inst->methods[mi], NULL, g->module);
    }
    g_generic_depth--;
    return inst;
}

static ClassDecl *instantiate_class(ClassDecl *g, Type **args, int nargs, Loc use) {
    for (ClassDecl *it = g->next_inst; it; it = it->next_inst) {
        bool same = true;
        for (int i = 0; i < nargs; i++)
            if (!type_identical(it->type_args[i], args[i])) { same = false; break; }
        if (same) return it;
    }
    if (++g_generic_depth > GENERIC_DEPTH_MAX)
        fatal_at(use, "generic instantiation nested too deeply (is '%s' self-referential?)", g->name);
    Subst s = { g->typarams, args, nargs };
    ClassDecl *inst = NEW(ClassDecl);
    *inst = *g;
    inst->typarams = NULL; inst->ntyparams = 0;
    inst->generic_origin = g;
    inst->sig_resolved = false; inst->checked = false; inst->cname = NULL;
    inst->nvslots = 0;
    inst->name = pretty_inst_name(g->name, args, nargs);
    inst->type_args = arena_alloc(&g_arena, sizeof(Type *) * (size_t)(nargs ? nargs : 1));
    for (int i = 0; i < nargs; i++) inst->type_args[i] = args[i];
    /* base class (non-generic, per the v1 restriction) */
    if (g->parent_name) {
        Decl *pd = mod_lookup(g->module, g->parent_name);
        if (!pd || pd->kind != D_CLASS)
            fatal_at(g->loc, "unknown base class '%s'", g->parent_name);
        if (pd->cd->ntyparams > 0)
            fatal_at(g->loc, "generic base classes are not supported yet");
        inst->parent = pd->cd;
    }
    inst->fields = arena_alloc(&g_arena, sizeof(Field) * (size_t)(g->nfields ? g->nfields : 1));
    for (int f = 0; f < g->nfields; f++) {
        inst->fields[f] = g->fields[f];
        inst->fields[f].type = subst_type(g->fields[f].type, &s);
        inst->fields[f].owner_class = inst;
    }
    inst->methods = arena_alloc(&g_arena, sizeof(FnDecl *) * (size_t)(g->nmethods ? g->nmethods : 1));
    for (int mi = 0; mi < g->nmethods; mi++)
        inst->methods[mi] = clone_fn_into(g->methods[mi], &s, g->module, inst, NULL);
    inst->ctor = g->ctor ? clone_fn_into(g->ctor, &s, g->module, inst, NULL) : NULL;
    if (g->deinit_body) {
        inst->deinit_body = arena_alloc(&g_arena, sizeof(Stmt *) * (size_t)g->ndeinit);
        for (int i = 0; i < g->ndeinit; i++) inst->deinit_body[i] = clone_stmt(g->deinit_body[i], &s, g->module);
    }
    inst->next_inst = g->next_inst;
    g->next_inst = inst;
    /* resolve substituted field/method sigs (classes allow ref fields) */
    for (int f = 0; f < inst->nfields; f++) {
        resolve_type(inst->fields[f].type, g->module);
        if (inst->fields[f].type->kind == TY_VOID)
            fatal_at(inst->fields[f].loc, "field cannot be void");
        reject_foreign_struct(g->module, inst->fields[f].type, "class", g->name, use);
    }
    for (int mi = 0; mi < inst->nmethods; mi++) {
        resolve_fn_sig(inst->methods[mi], g->module);
        reject_foreign_sig(g->module, inst->methods[mi], "class", g->name, use);
    }
    if (inst->ctor) {
        resolve_fn_sig(inst->ctor, g->module);
        reject_foreign_sig(g->module, inst->ctor, "class", g->name, use);
    }
    layout_class(inst);
    /* enqueue instance bodies (methods, ctor, synthetic deinit) */
    for (int mi = 0; mi < inst->nmethods; mi++) enqueue_body(inst->methods[mi], inst, g->module);
    if (inst->ctor) enqueue_body(inst->ctor, inst, g->module);
    if (inst->deinit_body) {
        FnDecl *dd = NEW(FnDecl);
        dd->name = intern("deinit");
        dd->loc = inst->loc; dd->module = g->module; dd->owner = inst;
        dd->ret = ty_void(); dd->vslot = -1;
        dd->body = inst->deinit_body; dd->nbody = inst->ndeinit;
        enqueue_body(dd, inst, g->module);
    }
    g_generic_depth--;
    return inst;
}

/* pretty "Name<int, string>" for diagnostics/emit-name base */
static const char *pretty_inst_name(const char *base, Type **args, int n) {
    SBuf sb; sb_init(&sb);
    sb_printf(&sb, "%s<", base);
    for (int i = 0; i < n; i++) sb_printf(&sb, "%s%s", i ? ", " : "", type_str(args[i]));
    sb_printf(&sb, ">");
    return arena_strdup(&g_arena, sb.data);
}

/* ---- call-site inference (unification-lite) ---- */

static int typaram_index(const char **names, int nn, const char *name) {
    for (int i = 0; i < nn; i++) if (names[i] == name) return i;
    return -1;
}

/* Bind type parameters by matching a template param type against a concrete
   argument type. `arg` is fully concrete; `param` may mention typarams. */
static void unify(const char **names, int nn, Type *param, Type *arg, Type **bind, Loc loc) {
    if (!param || !arg) return;
    if (param->kind == TY_TYPARAM) {
        int idx = typaram_index(names, nn, param->name);
        if (idx < 0) return;
        if (bind[idx]) {
            if (!type_identical(bind[idx], arg))
                fatal_at(loc, "conflicting types for '%s': %s vs %s",
                         param->name, type_str(bind[idx]), type_str(arg));
        } else bind[idx] = arg;
        return;
    }
    switch (param->kind) {
    case TY_ARRAY: if (arg->kind == TY_ARRAY) unify(names, nn, param->elem, arg->elem, bind, loc); return;
    case TY_MAP:   if (arg->kind == TY_MAP)   unify(names, nn, param->elem, arg->elem, bind, loc); return;
    case TY_FN:
        if (arg->kind == TY_FN && arg->nparams == param->nparams) {
            for (int i = 0; i < param->nparams; i++) unify(names, nn, param->params[i], arg->params[i], bind, loc);
            unify(names, nn, param->ret, arg->ret, bind, loc);
        }
        return;
    case TY_NAMED: /* generic struct/class reference Foo<...> vs a concrete instance */
        if (arg->kind == TY_STRUCT && arg->sdecl->generic_origin &&
            arg->sdecl->generic_origin->name == param->name &&
            param->nparams == arg->sdecl->generic_origin->ntyparams) {
            for (int i = 0; i < param->nparams; i++)
                unify(names, nn, param->params[i], arg->sdecl->type_args[i], bind, loc);
        } else if (arg->kind == TY_CLASS && arg->cdecl->generic_origin &&
                   arg->cdecl->generic_origin->name == param->name &&
                   param->nparams == arg->cdecl->generic_origin->ntyparams) {
            for (int i = 0; i < param->nparams; i++)
                unify(names, nn, param->params[i], arg->cdecl->type_args[i], bind, loc);
        }
        return;
    default: return;
    }
}

/* Resolve a generic function call: bind type args (explicit or inferred),
   instantiate, and return the concrete instance. */
static FnDecl *infer_generic_fn(Ctx *c, Expr *e, FnDecl *g, Type *expected) {
    int ntp = g->ntyparams;
    Type **bind = arena_alloc(&g_arena, sizeof(Type *) * (size_t)ntp);
    for (int i = 0; i < ntp; i++) bind[i] = NULL;
    if (e->ntype_args) {
        if (e->ntype_args != ntp)
            fatal_at(e->loc, "generic function '%s' takes %d type argument(s), got %d",
                     g->name, ntp, e->ntype_args);
        for (int i = 0; i < ntp; i++) { resolve_type(e->type_args[i], c->mod); bind[i] = e->type_args[i]; }
    } else {
        if (expected && type_has_typaram(g->ret)) unify(g->typarams, g->ntyparams, g->ret, expected, bind, e->loc);
        if (e->arg_names) {
            bool all = true;
            for (int i = 0; i < ntp; i++) if (!bind[i]) all = false;
            if (!all)
                fatal_at(e->loc, "cannot infer type arguments of '%s' with named arguments; "
                                 "pass them explicitly as %s<...>(...)", g->name, g->name);
        } else {
            Subst partial = { g->typarams, bind, ntp };
            for (int i = 0; i < g->nparams && i < e->nargs; i++) {
                bool done = true;
                for (int j = 0; j < ntp; j++) if (!bind[j]) done = false;
                if (done) break;
                Type *pt = subst_type(g->params[i].type, &partial);
                if (!type_has_typaram(pt)) continue; /* not helpful for inference */
                if (e->args[i]->kind == EX_ARROW)
                    fatal_at(e->args[i]->loc,
                             "cannot infer a type parameter from a closure literal; "
                             "pass type arguments explicitly");
                check_expr(c, e->args[i], NULL);
                unify(g->typarams, g->ntyparams, g->params[i].type, e->args[i]->type, bind, e->loc);
            }
        }
        for (int i = 0; i < ntp; i++)
            if (!bind[i])
                fatal_at(e->loc, "cannot infer type parameter '%s' of '%s'; use %s<...>(...)",
                         g->typarams[i], g->name, g->name);
    }
    return instantiate_fn(g, bind, ntp, e->loc);
}

/* Resolve a generic struct construction Name(...) / Name<...>(...): bind type
   args (explicit or inferred from field args), and return the instance. */
static StructDecl *infer_generic_struct(Ctx *c, Expr *e, StructDecl *g) {
    int ntp = g->ntyparams;
    Type **bind = arena_alloc(&g_arena, sizeof(Type *) * (size_t)ntp);
    for (int i = 0; i < ntp; i++) bind[i] = NULL;
    if (e->ntype_args) {
        if (e->ntype_args != ntp)
            fatal_at(e->loc, "generic struct '%s' takes %d type argument(s), got %d",
                     g->name, ntp, e->ntype_args);
        for (int i = 0; i < ntp; i++) { resolve_type(e->type_args[i], c->mod); bind[i] = e->type_args[i]; }
    } else {
        if (e->nargs == 0)
            fatal_at(e->loc, "cannot infer type arguments for '%s'; use %s<...>(...)", g->name, g->name);
        if (e->nargs != g->nfields)
            fatal_at(e->loc, "struct %s takes 0 or %d arguments", g->name, g->nfields);
        Subst partial = { g->typarams, bind, ntp };
        for (int i = 0; i < g->nfields; i++) {
            bool done = true;
            for (int j = 0; j < ntp; j++) if (!bind[j]) done = false;
            if (done) break;
            Type *ft = subst_type(g->fields[i].type, &partial);
            if (!type_has_typaram(ft)) continue;
            if (e->args[i]->kind == EX_ARROW)
                fatal_at(e->args[i]->loc, "cannot infer a type parameter from a closure literal; "
                                          "pass type arguments explicitly");
            check_expr(c, e->args[i], NULL);
            unify(g->typarams, g->ntyparams, g->fields[i].type, e->args[i]->type, bind, e->loc);
        }
        for (int i = 0; i < ntp; i++)
            if (!bind[i])
                fatal_at(e->loc, "cannot infer type parameter '%s' of '%s'; use %s<...>(...)",
                         g->typarams[i], g->name, g->name);
    }
    return instantiate_struct(g, bind, ntp, e->loc);
}

/* Resolve `new Name(...)` / `new Name<...>(...)` for a generic class: bind type
   args (explicit or inferred from ctor arguments), return the instance. */
static ClassDecl *infer_generic_class(Ctx *c, Expr *e, ClassDecl *g) {
    int ntp = g->ntyparams;
    Type **bind = arena_alloc(&g_arena, sizeof(Type *) * (size_t)ntp);
    for (int i = 0; i < ntp; i++) bind[i] = NULL;
    if (e->ntype_args) {
        if (e->ntype_args != ntp)
            fatal_at(e->loc, "generic class '%s' takes %d type argument(s), got %d",
                     g->name, ntp, e->ntype_args);
        for (int i = 0; i < ntp; i++) { resolve_type(e->type_args[i], c->mod); bind[i] = e->type_args[i]; }
    } else {
        FnDecl *ctor = g->ctor;
        if (!ctor || e->arg_names)
            fatal_at(e->loc, "cannot infer type arguments for '%s'; use new %s<...>(...)", g->name, g->name);
        Subst partial = { g->typarams, bind, ntp };
        for (int i = 0; i < ctor->nparams && i < e->nargs; i++) {
            bool done = true;
            for (int j = 0; j < ntp; j++) if (!bind[j]) done = false;
            if (done) break;
            Type *pt = subst_type(ctor->params[i].type, &partial);
            if (!type_has_typaram(pt)) continue;
            if (e->args[i]->kind == EX_ARROW)
                fatal_at(e->args[i]->loc, "cannot infer a type parameter from a closure literal; "
                                          "pass type arguments explicitly");
            check_expr(c, e->args[i], NULL);
            unify(g->typarams, g->ntyparams, ctor->params[i].type, e->args[i]->type, bind, e->loc);
        }
        for (int i = 0; i < ntp; i++)
            if (!bind[i])
                fatal_at(e->loc, "cannot infer type parameter '%s' of '%s'; use new %s<...>(...)",
                         g->typarams[i], g->name, g->name);
    }
    return instantiate_class(g, bind, ntp, e->loc);
}

static Local *lookup_value(Ctx *c, Expr *e, const char *name) {
    Local *l = scope_find(c->scope, name);
    if (l) {
        e->ref = l->is_param ? REF_PARAM : REF_LOCAL;
        e->local = l;
        return l;
    }
    /* capture from enclosing function (arrows only, one level) */
    if (c->outer_scope) {
        l = scope_find(c->outer_scope, name);
        if (l) {
            /* `this` never reaches here: it is T_THIS -> EX_THIS, which does not
               route through lookup_value. The message that used to live here was
               unreachable; it now fires from the EX_THIS case instead. */
            if (l->region > 0)
                fatal_at(e->loc, "cannot capture arena value '%s' in a closure "
                                 "(the closure may outlive the arena)", name);
            FnDecl *fd = c->fn;
            for (int i = 0; i < fd->ncaptures; i++)
                if (fd->captures[i].src == l) { e->ref = REF_CAPTURE; e->local = l; return l; }
            Capture *nc = arena_alloc(&g_arena, sizeof(Capture) * (size_t)(fd->ncaptures + 1));
            memcpy(nc, fd->captures, sizeof(Capture) * (size_t)fd->ncaptures);
            nc[fd->ncaptures].src = l;
            nc[fd->ncaptures].name = name;
            nc[fd->ncaptures].type = l->type;
            fd->captures = nc;
            fd->ncaptures++;
            e->ref = REF_CAPTURE;
            e->local = l;
            return l;
        }
    }
    return NULL;
}

static void check_closure_call(Ctx *c, Expr *e, Type *fnty) {
    if (e->arg_names)
        fatal_at(e->loc, "named arguments are not supported on closure calls");
    if (e->nargs != fnty->nparams)
        fatal_at(e->loc, "closure expects %d argument(s), got %d", fnty->nparams, e->nargs);
    for (int i = 0; i < fnty->nparams; i++) {
        check_expr(c, e->args[i], fnty->params[i]);
        want(c, e->args[i], fnty->params[i], "argument");
    }
    e->ref = REF_NONE;
    e->type = fnty->ret;
}

/* Find a static method on cd or any ancestor. Statics are not dispatched, so
   this is plain lexical lookup up the parent chain. */
static FnDecl *class_find_static(ClassDecl *cd, const char *name) {
    for (ClassDecl *k = cd; k; k = k->parent)
        for (int i = 0; i < k->nmethods; i++)
            if (k->methods[i]->name == name && k->methods[i]->is_static)
                return k->methods[i];
    return NULL;
}

/* Likewise for a class constant. */
static Decl *class_find_const(ClassDecl *cd, const char *name) {
    for (ClassDecl *k = cd; k; k = k->parent)
        for (int i = 0; i < k->nconsts; i++)
            if (k->consts[i]->name == name) return k->consts[i];
    return NULL;
}

static Type *check_call(Ctx *c, Expr *e, Type *expected) {
    if (e->is_super_call && e->name != intern("init")) {
        /* super.<method>(...): call the base implementation directly, so an
           override can extend it instead of copying its body. Emitted as a
           non-virtual call (emit_call), which is what stops it recursing back
           into the override. */
        if (c->outer_scope)
            fatal_at(e->loc, "closures cannot use 'super' in v0.1 "
                             "(call the base method outside the closure)");
        if (!c->cls) fatal_at(e->loc, "'super' outside a method");
        if (!c->cls->parent) fatal_at(e->loc, "class has no base class");
        FnDecl *m = class_find_method(c->cls->parent, e->name);
        if (!m) fatal_at(e->loc, "base class has no method '%s'", e->name);
        e->ref = REF_METHOD;
        e->method = m;
        e->cls = m->owner;
        check_args_against(c, e, m->params, m->nparams, e->name);
        /* a builder returns the receiver, so super.b() has this class's type */
        if (m->is_builder) {
            Type *t = mk_type(TY_CLASS);
            t->cdecl = c->cls;
            return e->type = t;
        }
        return e->type = m->ret;
    }
    if (e->is_super_call) {
        if (!c->cls || !c->fn || c->fn != c->cls->ctor)
            fatal_at(e->loc, "super.init() is only allowed inside init");
        if (!c->cls->parent) fatal_at(e->loc, "class has no base class");
        FnDecl *pc = c->cls->parent->ctor;
        e->cls = c->cls->parent;
        if (!pc) {
            if (e->nargs != 0) fatal_at(e->loc, "base class has no init taking arguments");
        } else {
            check_args_against(c, e, pc->params, pc->nparams, "super.init");
        }
        return e->type = ty_void();
    }

    Expr *callee = e->lhs;

    if (callee->kind == EX_IDENT) {
        const char *n = callee->name;
        /* builtin free functions are positional-only; without this guard a
           label would be silently ignored. Keep in sync with the chain below
           (user fns resolved via mod_lookup DO support named arguments). */
        if (e->arg_names) {
            for (int i = 0; positional_builtins[i]; i++)
                if (n == intern(positional_builtins[i]))
                    fatal_at(e->loc, "named arguments are not supported on builtin calls");
        }
        if (n == intern("print") || n == intern("panic")) {
            if (e->nargs != 1) fatal_at(e->loc, "%s takes 1 argument", n);
            check_expr(c, e->args[0], ty_string());
            if (!str_convertible(e->args[0]->type))
                fatal_at(e->args[0]->loc, "%s expects a string", n);
            e->args[0] = strconv(e->args[0]);
            e->ref = REF_BUILTIN;
            e->builtin = n == intern("print") ? B_PRINT : B_PANIC;
            return e->type = ty_void();
        }
        if (n == intern("cthunk") || n == intern("cthunk_last")) {
            if (e->nargs != 1) fatal_at(e->loc, "%s takes 1 argument", n);
            Type *t = check_expr(c, e->args[0], NULL);
            if (t->kind != TY_FN) fatal_at(e->args[0]->loc, "%s expects a closure", n);
            for (int i = 0; i < t->nparams; i++)
                if (!ffi_safe_type(t->params[i]))
                    fatal_at(e->args[0]->loc,
                             "closure parameter %d is not C-compatible (use numeric, cstring, or rawptr types)",
                             i + 1);
            if (t->ret->kind != TY_VOID && !ffi_safe_type(t->ret))
                fatal_at(e->args[0]->loc, "closure return type is not C-compatible");
            e->ref = REF_BUILTIN;
            e->builtin = n == intern("cthunk") ? B_CTHUNK : B_CTHUNK_LAST;
            Type *r = mk_type(TY_RAWPTR);
            return e->type = r;
        }
        if (n == intern("str")) {
            if (e->nargs != 1) fatal_at(e->loc, "str takes 1 argument");
            check_expr(c, e->args[0], NULL);
            if (!str_convertible(e->args[0]->type) && e->args[0]->type->kind != TY_CSTRING)
                fatal_at(e->args[0]->loc, "str() expects int, float, bool, or cstring");
            e->ref = REF_BUILTIN;
            e->builtin = B_STR;
            return e->type = ty_string();
        }
        if (n == intern("readfile") || n == intern("readlines")) {
            if (e->nargs != 1) fatal_at(e->loc, "%s takes 1 argument", n);
            check_expr(c, e->args[0], ty_string());
            want(c, e->args[0], ty_string(), "path");
            e->ref = REF_BUILTIN;
            if (n == intern("readfile")) { e->builtin = B_READFILE; return e->type = ty_string(); }
            e->builtin = B_READLINES;
            Type *t = mk_type(TY_ARRAY);
            t->elem = ty_string();
            return e->type = t;
        }
        /* The checked readers: null where readfile/readlines/listdir panic
           (a missing path, a directory, no permission). The result is
           optional, so the checker makes the caller test it before use. */
        if (n == intern("file_read") || n == intern("file_lines") || n == intern("dir_list")) {
            if (e->nargs != 1) fatal_at(e->loc, "%s takes 1 argument", n);
            check_expr(c, e->args[0], ty_string());
            want(c, e->args[0], ty_string(), "path");
            e->ref = REF_BUILTIN;
            Type *t;
            if (n == intern("file_read")) {
                e->builtin = B_FILE_READ;
                t = mk_type(TY_STRING);
            } else {
                e->builtin = n == intern("file_lines") ? B_FILE_LINES : B_DIR_LIST;
                t = mk_type(TY_ARRAY);
                t->elem = ty_string();
            }
            t->nullable = true;
            return e->type = t;
        }
        if (n == intern("listdir")) {
            if (e->nargs != 1) fatal_at(e->loc, "listdir takes 1 argument");
            check_expr(c, e->args[0], ty_string());
            want(c, e->args[0], ty_string(), "path");
            e->ref = REF_BUILTIN;
            e->builtin = B_LISTDIR;
            Type *t = mk_type(TY_ARRAY);
            t->elem = ty_string();
            return e->type = t;
        }
        if (n == intern("args")) {
            if (e->nargs != 0) fatal_at(e->loc, "args takes no arguments");
            e->ref = REF_BUILTIN;
            e->builtin = B_ARGS;
            Type *t = mk_type(TY_ARRAY);
            t->elem = ty_string();
            return e->type = t;
        }
        if (n == intern("is_release")) {
            if (e->nargs != 0) fatal_at(e->loc, "is_release takes no arguments");
            e->ref = REF_BUILTIN;
            e->builtin = B_IS_RELEASE;
            return e->type = ty_bool();
        }
        if (n == intern("isdir")) {
            if (e->nargs != 1) fatal_at(e->loc, "isdir takes 1 argument");
            check_expr(c, e->args[0], ty_string());
            want(c, e->args[0], ty_string(), "path");
            e->ref = REF_BUILTIN;
            e->builtin = B_ISDIR;
            return e->type = ty_bool();
        }
        if (n == intern("writefile") || n == intern("appendfile")) {
            if (e->nargs != 2) fatal_at(e->loc, "%s takes 2 arguments (path, data)", n);
            for (int i = 0; i < 2; i++) {
                check_expr(c, e->args[i], ty_string());
                want(c, e->args[i], ty_string(), i == 0 ? "path" : "data");
            }
            e->ref = REF_BUILTIN;
            e->builtin = n == intern("writefile") ? B_WRITEFILE : B_APPENDFILE;
            return e->type = ty_bool();
        }
        /* byte_comp(a, alo, ahi, b, blo, bhi): compare two byte ranges
           lexicographically without materialising either. Vyto has no ordering
           operator on strings at all, so this is also the only way to sort
           them; and inside a sort, slicing to compare would allocate twice per
           comparison. Ranges are half-open [lo, hi) and clamped at runtime. */
        if (n == intern("byte_comp")) {
            if (e->nargs != 6)
                fatal_at(e->loc, "byte_comp takes 6 arguments (a, alo, ahi, b, blo, bhi)");
            check_expr(c, e->args[0], ty_string());
            want(c, e->args[0], ty_string(), "byte_comp haystack");
            check_expr(c, e->args[3], ty_string());
            want(c, e->args[3], ty_string(), "byte_comp haystack");
            static const int off_args[4] = {1, 2, 4, 5};
            for (int i = 0; i < 4; i++) {
                check_expr(c, e->args[off_args[i]], ty_int());
                want(c, e->args[off_args[i]], ty_int(), "byte_comp offset");
            }
            e->ref = REF_BUILTIN;
            e->builtin = B_BYTE_COMP;
            return e->type = ty_int();
        }
        if (n == intern("bytes")) {
            if (e->nargs != 1) fatal_at(e->loc, "bytes takes 1 argument");
            check_expr(c, e->args[0], NULL);
            want(c, e->args[0], ty_int(), "size");
            e->ref = REF_BUILTIN;
            e->builtin = B_BYTES;
            Type *t = mk_type(TY_ARRAY);
            t->elem = mk_type(TY_BYTE);
            return e->type = t;
        }
        /* strbytes(b, n): make a string from the first n bytes of a byte[], with
           no strlen scan — a length-aware alternative to str(b as cstring).
           strbytes(b, lo, hi): the bytes [lo, hi), with no slice in between. */
        if (n == intern("strbytes")) {
            if (e->nargs != 2 && e->nargs != 3)
                fatal_at(e->loc, "strbytes takes 2 arguments (b, n) or 3 (b, lo, hi)");
            check_expr(c, e->args[0], NULL);
            if (e->args[0]->type->kind != TY_ARRAY ||
                norm_kind(e->args[0]->type->elem->kind) != TY_BYTE)
                fatal_at(e->loc, "strbytes expects a byte[] as its first argument");
            check_expr(c, e->args[1], ty_int());
            want(c, e->args[1], ty_int(), e->nargs == 2 ? "length" : "start");
            if (e->nargs == 3) {
                check_expr(c, e->args[2], ty_int());
                want(c, e->args[2], ty_int(), "end");
            }
            e->ref = REF_BUILTIN;
            e->builtin = B_STRBYTES;
            return e->type = ty_string();
        }
        /* local closure variable? */
        Local *l = lookup_value(c, callee, n);
        if (l) {
            if (l->type->kind != TY_FN)
                fatal_at(e->loc, "'%s' is not callable", n);
            callee->type = l->type;
            check_closure_call(c, e, l->type);
            return e->type;
        }
        Decl *d = mod_lookup(c->mod, n);
        if (!d) fatal_at(e->loc, "unknown function '%s'", n);
        switch (d->kind) {
        case D_FN:
            if (d->fn->ntyparams > 0) {
                FnDecl *inst = infer_generic_fn(c, e, d->fn, expected);
                e->ref = REF_GLOBAL_FN;
                e->decl = inst->inst_decl;
                check_args_against(c, e, inst->params, inst->nparams, n);
                return e->type = inst->ret;
            }
            e->ref = REF_GLOBAL_FN;
            e->decl = d;
            check_args_against(c, e, d->fn->params, d->fn->nparams, n);
            return e->type = d->fn->ret;
        case D_EXTERN_FN:
            e->ref = REF_EXTERN_FN;
            e->decl = d;
            check_args_against(c, e, d->fn->params, d->fn->nparams, n);
            return e->type = d->fn->ret;
        case D_STRUCT: {
            StructDecl *sd = d->sd;
            if (e->arg_names)
                fatal_at(e->loc, "named arguments are not supported on struct construction");
            if (sd->ntyparams > 0) sd = infer_generic_struct(c, e, sd);
            if (e->nargs != 0 && e->nargs != sd->nfields)
                fatal_at(e->loc, "struct %s takes 0 or %d arguments", n, sd->nfields);
            for (int i = 0; i < e->nargs; i++) {
                check_expr(c, e->args[i], sd->fields[i].type);
                want(c, e->args[i], sd->fields[i].type, "struct field");
            }
            e->sd = sd;
            Type *t = mk_type(TY_STRUCT);
            t->sdecl = sd;
            return e->type = t;
        }
        case D_CLASS:
            fatal_at(e->loc, "use 'new %s(...)' to create a class instance", n);
        default:
            fatal_at(e->loc, "'%s' is not callable", n);
        }
    }

    if (callee->kind == EX_MEMBER) {
        /* `MyClass.staticFn(...)` — the base names a class, not a value, so this
           runs before the receiver below would be evaluated as one. */
        if (callee->lhs->kind == EX_IDENT && !lookup_value(c, callee->lhs, callee->lhs->name)) {
            Decl *td = mod_lookup(c->mod, callee->lhs->name);
            if (td && td->kind == D_ENUM) {
                EnumDecl *ed = td->ed;
                /* Color.count() — how many variants. A compile-time literal;
                   the enum itself never reaches runtime. */
                if (callee->name == intern("count")) {
                    if (e->nargs != 0) fatal_at(e->loc, "count() takes no arguments");
                    e->kind = EX_INT;
                    e->ival = ed->nvariants;
                    return e->type = ty_int();
                }
                /* Color.parse(s) / Color.has(s) — the inverse of .name(), over
                   the same variant-name table. Both are asked of the *type*, so
                   the enum travels on e->edecl rather than on a receiver.

                   parse() panics on a name that matches nothing, the way an
                   out-of-range `as Color` does: the result is an enum, and an
                   enum is a bare int with no room for a "missing" value. Test
                   with has() first when the input is untrusted. */
                bool is_parse = callee->name == intern("parse");
                if (is_parse || callee->name == intern("has")) {
                    if (e->nargs != 1)
                        fatal_at(e->loc, "%s() takes 1 argument, the name to look up",
                                 callee->name);
                    Type *at = check_expr(c, e->args[0], ty_string());
                    want(c, e->args[0], ty_string(), callee->name);
                    (void)at;
                    e->ref = REF_BUILTIN;
                    e->builtin = is_parse ? B_ENUM_PARSE : B_ENUM_HAS;
                    e->edecl = ed;
                    if (!is_parse) return e->type = ty_bool();
                    Type *t = mk_type(TY_ENUM);
                    t->edecl = ed;
                    return e->type = t;
                }
                fatal_at(e->loc, "enum '%s' has no static method '%s' "
                                 "(only count(), parse() and has(); "
                                 ".name() is called on a value)",
                         ed->name, callee->name);
            }
            if (td && td->kind == D_CLASS) {
                FnDecl *sm = class_find_static(td->cd, callee->name);
                if (sm) {
                    e->ref = REF_STATIC_FN;
                    e->method = sm;
                    e->cls = td->cd;
                    check_args_against(c, e, sm->params, sm->nparams, callee->name);
                    return e->type = sm->ret;
                }
                if (class_find_method(td->cd, callee->name))
                    fatal_at(e->loc, "'%s' is an instance method of '%s'; "
                                     "call it on a value, or declare it 'static'",
                             callee->name, td->cd->name);
                fatal_at(e->loc, "class '%s' has no static method '%s'",
                         td->cd->name, callee->name);
            }
        }
        Type *recv = check_expr(c, callee->lhs, NULL);
        require_nonnull(c, callee->lhs, recv, "calling a method on it");
        if (recv->kind == TY_ENUM) {
            if (callee->name != intern("name"))
                fatal_at(e->loc, "enum '%s' has no method '%s' (only .name())",
                         recv->edecl->name, callee->name);
            if (e->nargs != 0) fatal_at(e->loc, "name() takes no arguments");
            e->ref = REF_BUILTIN;
            e->builtin = B_ENUM_NAME;
            return e->type = ty_string();
        }
        const char *n = callee->name;
        /* builtin methods are positional-only; class/struct methods below keep
           named-argument support via check_args_against */
        if (e->arg_names &&
            (recv->kind == TY_ARRAY || recv->kind == TY_MAP || recv->kind == TY_STRING ||
             recv->kind == TY_INT || recv->kind == TY_FLOAT))
            fatal_at(e->loc, "named arguments are not supported on builtin methods");
        if (recv->kind == TY_ARRAY) {
            if (n == intern("push")) {
                if (e->nargs != 1) fatal_at(e->loc, "push takes 1 argument");
                check_expr(c, e->args[0], recv->elem);
                want(c, e->args[0], recv->elem, "push");
                region_check_store(c, region_of(callee->lhs), e->args[0], "an array push");
                e->ref = REF_BUILTIN; e->builtin = B_PUSH;
                return e->type = ty_void();
            }
            if (n == intern("pop")) {
                if (e->nargs != 0) fatal_at(e->loc, "pop takes no arguments");
                e->ref = REF_BUILTIN; e->builtin = B_POP;
                return e->type = recv->elem;
            }
            if (n == intern("first") || n == intern("last")) {
                if (e->nargs != 0) fatal_at(e->loc, "%s takes no arguments", n);
                e->ref = REF_BUILTIN;
                e->builtin = n == intern("first") ? B_ARR_FIRST : B_ARR_LAST;
                return e->type = recv->elem;
            }
            if (n == intern("nth")) {
                if (e->nargs != 1) fatal_at(e->loc, "nth takes 1 argument");
                check_expr(c, e->args[0], ty_int());
                want(c, e->args[0], ty_int(), "nth index");
                e->ref = REF_BUILTIN; e->builtin = B_ARR_NTH;
                return e->type = recv->elem;
            }
            if (n == intern("is_empty")) {
                if (e->nargs != 0) fatal_at(e->loc, "is_empty takes no arguments");
                e->ref = REF_BUILTIN; e->builtin = B_ARR_IS_EMPTY;
                return e->type = ty_bool();
            }
            if (n == intern("contains") || n == intern("index_of")) {
                /* struct padding bytes make a byte-wise compare unreliable */
                if (recv->elem->kind == TY_STRUCT)
                    fatal_at(e->loc, "%s is not supported on struct-element arrays", n);
                if (e->nargs != 1) fatal_at(e->loc, "%s takes 1 argument", n);
                check_expr(c, e->args[0], recv->elem);
                want(c, e->args[0], recv->elem, "array element");
                e->ref = REF_BUILTIN;
                e->builtin = n == intern("contains") ? B_ARR_CONTAINS : B_ARR_INDEX_OF;
                return e->type = n == intern("contains") ? ty_bool() : ty_int();
            }
            if (n == intern("reverse") || n == intern("clear")) {
                if (e->nargs != 0) fatal_at(e->loc, "%s takes no arguments", n);
                e->ref = REF_BUILTIN;
                e->builtin = n == intern("reverse") ? B_ARR_REVERSE : B_ARR_CLEAR;
                return e->type = ty_void();
            }
            if (n == intern("reserve")) {
                if (e->nargs != 1) fatal_at(e->loc, "reserve takes 1 argument");
                check_expr(c, e->args[0], ty_int());
                want(c, e->args[0], ty_int(), "reserve capacity");
                e->ref = REF_BUILTIN; e->builtin = B_ARR_RESERVE;
                return e->type = ty_void();
            }
            if (n == intern("insert")) {
                if (e->nargs != 2) fatal_at(e->loc, "insert takes 2 arguments");
                check_expr(c, e->args[0], ty_int());
                want(c, e->args[0], ty_int(), "insert index");
                check_expr(c, e->args[1], recv->elem);
                want(c, e->args[1], recv->elem, "insert element");
                region_check_store(c, region_of(callee->lhs), e->args[1], "an array insert");
                e->ref = REF_BUILTIN; e->builtin = B_ARR_INSERT;
                return e->type = ty_void();
            }
            if (n == intern("remove_at")) {
                if (e->nargs != 1) fatal_at(e->loc, "remove_at takes 1 argument");
                check_expr(c, e->args[0], ty_int());
                want(c, e->args[0], ty_int(), "remove_at index");
                e->ref = REF_BUILTIN; e->builtin = B_ARR_REMOVE_AT;
                return e->type = recv->elem;
            }
            if (n == intern("extend") || n == intern("concat")) {
                if (e->nargs != 1) fatal_at(e->loc, "%s takes 1 argument", n);
                check_expr(c, e->args[0], recv);
                want(c, e->args[0], recv, "array");
                e->ref = REF_BUILTIN;
                if (n == intern("extend")) { e->builtin = B_ARR_EXTEND; return e->type = ty_void(); }
                e->builtin = B_ARR_CONCAT;
                return e->type = recv;
            }
            if (n == intern("slice")) {
                if (e->nargs != 2) fatal_at(e->loc, "slice takes 2 arguments");
                for (int i = 0; i < 2; i++) {
                    check_expr(c, e->args[i], ty_int());
                    want(c, e->args[i], ty_int(), "slice bound");
                }
                e->ref = REF_BUILTIN; e->builtin = B_ARR_SLICE;
                return e->type = recv;
            }
            if (n == intern("fill")) {
                if (e->nargs != 1) fatal_at(e->loc, "fill takes 1 argument");
                check_expr(c, e->args[0], recv->elem);
                want(c, e->args[0], recv->elem, "fill element");
                region_check_store(c, region_of(callee->lhs), e->args[0], "an array fill");
                e->ref = REF_BUILTIN; e->builtin = B_ARR_FILL;
                return e->type = ty_void();
            }
            if (n == intern("join")) {
                if (recv->elem->kind != TY_STRING)
                    fatal_at(e->loc, "join requires a string[] (got %s[])", type_str(recv->elem));
                if (e->nargs != 1) fatal_at(e->loc, "join takes 1 argument");
                check_expr(c, e->args[0], ty_string());
                want(c, e->args[0], ty_string(), "join separator");
                e->ref = REF_BUILTIN; e->builtin = B_ARR_JOIN;
                return e->type = ty_string();
            }
            /* ---- higher-order (closure) methods ---- */
            if (n == intern("map")) {
                if (e->nargs != 1) fatal_at(e->loc, "map takes 1 argument");
                Type *ft = check_expr(c, e->args[0], NULL);
                if (ft->kind != TY_FN || ft->nparams != 1 ||
                    !type_identical(ft->params[0], recv->elem) || ft->ret->kind == TY_VOID)
                    fatal_at(e->loc, "map expects fn(%s): U with a non-void result "
                             "(assign an arrow to a typed value first)", type_str(recv->elem));
                e->ref = REF_BUILTIN; e->builtin = B_ARR_MAP;
                Type *t = mk_type(TY_ARRAY); t->elem = ft->ret;
                return e->type = t;
            }
            if (n == intern("filter") || n == intern("each") ||
                n == intern("find_index") || n == intern("any") || n == intern("all")) {
                if (e->nargs != 1) fatal_at(e->loc, "%s takes 1 argument", n);
                bool is_each = n == intern("each");
                Type *want_ret = is_each ? ty_void() : ty_bool();
                check_expr(c, e->args[0], mk_fn_hint(recv->elem, NULL, want_ret));
                Type *ft = e->args[0]->type;
                if (ft->kind != TY_FN || ft->nparams != 1 ||
                    !type_identical(ft->params[0], recv->elem) ||
                    !type_identical(ft->ret, want_ret))
                    fatal_at(e->loc, "%s expects fn(%s): %s", n, type_str(recv->elem),
                             type_str(want_ret));
                e->ref = REF_BUILTIN;
                if (n == intern("filter")) { e->builtin = B_ARR_FILTER; return e->type = recv; }
                if (is_each) { e->builtin = B_ARR_EACH; return e->type = ty_void(); }
                if (n == intern("find_index")) { e->builtin = B_ARR_FIND_INDEX; return e->type = ty_int(); }
                e->builtin = n == intern("any") ? B_ARR_ANY : B_ARR_ALL;
                return e->type = ty_bool();
            }
            if (n == intern("reduce")) {
                if (e->nargs != 2) fatal_at(e->loc, "reduce takes 2 arguments (init, fn)");
                Type *ut = check_expr(c, e->args[0], NULL);
                check_expr(c, e->args[1], mk_fn_hint(ut, recv->elem, ut));
                Type *ft = e->args[1]->type;
                if (ft->kind != TY_FN || ft->nparams != 2 || !type_identical(ft->params[0], ut) ||
                    !type_identical(ft->params[1], recv->elem) || !type_identical(ft->ret, ut))
                    fatal_at(e->loc, "reduce expects fn(acc, %s): acc", type_str(recv->elem));
                e->ref = REF_BUILTIN; e->builtin = B_ARR_REDUCE;
                return e->type = ut;
            }
            if (n == intern("sort")) {
                if (e->nargs != 1) fatal_at(e->loc, "sort takes 1 argument (comparator)");
                check_expr(c, e->args[0], mk_fn_hint(recv->elem, recv->elem, ty_int()));
                Type *ft = e->args[0]->type;
                if (ft->kind != TY_FN || ft->nparams != 2 ||
                    !type_identical(ft->params[0], recv->elem) ||
                    !type_identical(ft->params[1], recv->elem) || ft->ret->kind != TY_INT)
                    fatal_at(e->loc, "sort expects fn(%s, %s): int", type_str(recv->elem),
                             type_str(recv->elem));
                e->ref = REF_BUILTIN; e->builtin = B_ARR_SORT;
                return e->type = ty_void();
            }
            fatal_at(e->loc, "arrays have no method '%s'", n);
        }
        if (recv->kind == TY_MAP) {
            if (n == intern("set")) {
                if (e->nargs != 2) fatal_at(e->loc, "set takes 2 arguments");
                check_expr(c, e->args[0], ty_string());
                want(c, e->args[0], ty_string(), "map key");
                check_expr(c, e->args[1], recv->elem);
                want(c, e->args[1], recv->elem, "map value");
                region_check_store(c, region_of(callee->lhs), e->args[1], "a map insert");
                e->ref = REF_BUILTIN; e->builtin = B_MAP_SET;
                return e->type = ty_void();
            }
            if (n == intern("get") || n == intern("has") || n == intern("remove")) {
                if (e->nargs != 1) fatal_at(e->loc, "%s takes 1 argument", n);
                check_expr(c, e->args[0], ty_string());
                want(c, e->args[0], ty_string(), "map key");
                e->ref = REF_BUILTIN;
                if (n == intern("get")) { e->builtin = B_MAP_GET; return e->type = recv->elem; }
                if (n == intern("has")) { e->builtin = B_MAP_HAS; return e->type = ty_bool(); }
                e->builtin = B_MAP_REMOVE;
                return e->type = ty_void();
            }
            if (n == intern("keys")) {
                if (e->nargs != 0) fatal_at(e->loc, "keys takes no arguments");
                e->ref = REF_BUILTIN; e->builtin = B_MAP_KEYS;
                Type *t = mk_type(TY_ARRAY); t->elem = ty_string();
                return e->type = t;
            }
            if (n == intern("values")) {
                if (e->nargs != 0) fatal_at(e->loc, "values takes no arguments");
                e->ref = REF_BUILTIN; e->builtin = B_MAP_VALUES;
                Type *t = mk_type(TY_ARRAY); t->elem = recv->elem;
                return e->type = t;
            }
            if (n == intern("get_or")) {
                if (e->nargs != 2) fatal_at(e->loc, "get_or takes 2 arguments");
                check_expr(c, e->args[0], ty_string());
                want(c, e->args[0], ty_string(), "map key");
                check_expr(c, e->args[1], recv->elem);
                want(c, e->args[1], recv->elem, "map default value");
                e->ref = REF_BUILTIN; e->builtin = B_MAP_GET_OR;
                return e->type = recv->elem;
            }
            if (n == intern("is_empty")) {
                if (e->nargs != 0) fatal_at(e->loc, "is_empty takes no arguments");
                e->ref = REF_BUILTIN; e->builtin = B_MAP_IS_EMPTY;
                return e->type = ty_bool();
            }
            if (n == intern("clear")) {
                if (e->nargs != 0) fatal_at(e->loc, "clear takes no arguments");
                e->ref = REF_BUILTIN; e->builtin = B_MAP_CLEAR;
                return e->type = ty_void();
            }
            if (n == intern("merge")) {
                if (e->nargs != 1) fatal_at(e->loc, "merge takes 1 argument");
                check_expr(c, e->args[0], recv);
                want(c, e->args[0], recv, "map");
                e->ref = REF_BUILTIN; e->builtin = B_MAP_MERGE;
                return e->type = ty_void();
            }
            fatal_at(e->loc, "maps have no method '%s'", n);
        }
        if (recv->kind == TY_STRING) {
            if (n == intern("cstr")) {
                if (e->nargs != 0) fatal_at(e->loc, "cstr takes no arguments");
                e->ref = REF_BUILTIN; e->builtin = B_CSTR;
                return e->type = ty_cstring();
            }
            if (n == intern("slice")) {
                if (e->nargs != 2) fatal_at(e->loc, "slice takes 2 arguments");
                for (int i = 0; i < 2; i++) {
                    check_expr(c, e->args[i], NULL);
                    want(c, e->args[i], ty_int(), "slice bound");
                }
                e->ref = REF_BUILTIN; e->builtin = B_SLICE;
                return e->type = ty_string();
            }
            /* no-arg -> string */
            if (n == intern("to_upper") || n == intern("to_lower") || n == intern("trim") ||
                n == intern("trim_start") || n == intern("trim_end") || n == intern("reverse")) {
                if (e->nargs != 0) fatal_at(e->loc, "%s takes no arguments", n);
                e->ref = REF_BUILTIN;
                e->builtin = n == intern("to_upper") ? B_STR_TO_UPPER
                             : n == intern("to_lower") ? B_STR_TO_LOWER
                             : n == intern("trim") ? B_STR_TRIM
                             : n == intern("trim_start") ? B_STR_TRIM_START
                             : n == intern("trim_end") ? B_STR_TRIM_END : B_STR_REVERSE;
                return e->type = ty_string();
            }
            if (n == intern("is_empty")) {
                if (e->nargs != 0) fatal_at(e->loc, "is_empty takes no arguments");
                e->ref = REF_BUILTIN; e->builtin = B_STR_IS_EMPTY;
                return e->type = ty_bool();
            }
            if (n == intern("to_int")) {
                if (e->nargs != 0) fatal_at(e->loc, "to_int takes no arguments");
                e->ref = REF_BUILTIN; e->builtin = B_STR_TO_INT;
                return e->type = ty_int();
            }
            if (n == intern("to_float")) {
                if (e->nargs != 0) fatal_at(e->loc, "to_float takes no arguments");
                e->ref = REF_BUILTIN; e->builtin = B_STR_TO_FLOAT;
                return e->type = ty_float();
            }
            /* The checked forms: is_int()/is_float() say whether the whole
               string is a number in the strict grammar (no whitespace, no
               overflow), so a true answer means to_int()/to_float() cannot
               panic; to_int_or(d)/to_float_or(d) return d instead of
               panicking. */
            if (n == intern("is_int") || n == intern("is_float")) {
                if (e->nargs != 0) fatal_at(e->loc, "%s takes no arguments", n);
                e->ref = REF_BUILTIN;
                e->builtin = n == intern("is_int") ? B_STR_IS_INT : B_STR_IS_FLOAT;
                return e->type = ty_bool();
            }
            if (n == intern("to_int_or") || n == intern("to_float_or")) {
                bool isf = n == intern("to_float_or");
                if (e->nargs != 1)
                    fatal_at(e->loc, "%s takes 1 argument: the value to use when the string "
                                     "is not a number, e.g. s.%s(%s)", n, n, isf ? "0.0" : "0");
                Type *want_t = isf ? ty_float() : ty_int();
                check_expr(c, e->args[0], want_t);
                want(c, e->args[0], want_t, isf ? "to_float_or default" : "to_int_or default");
                e->ref = REF_BUILTIN;
                e->builtin = isf ? B_STR_TO_FLOAT_OR : B_STR_TO_INT_OR;
                return e->type = want_t;
            }
            /* to_float_at(lo, hi): parse a float from the byte range [lo, hi)
               in place, no substring allocation. */
            if (n == intern("to_float_at")) {
                if (e->nargs != 2) fatal_at(e->loc, "to_float_at takes 2 arguments");
                check_expr(c, e->args[0], ty_int());
                want(c, e->args[0], ty_int(), "to_float_at argument");
                check_expr(c, e->args[1], ty_int());
                want(c, e->args[1], ty_int(), "to_float_at argument");
                e->ref = REF_BUILTIN; e->builtin = B_STR_TO_FLOAT_AT;
                return e->type = ty_float();
            }
            if (n == intern("lines")) {
                if (e->nargs != 0) fatal_at(e->loc, "lines takes no arguments");
                e->ref = REF_BUILTIN; e->builtin = B_STR_LINES;
                Type *t = mk_type(TY_ARRAY); t->elem = ty_string();
                return e->type = t;
            }
            /* ordering: strings have no < or >, so these say which order */
            if (n == intern("compare") || n == intern("is_bytes_less_than") ||
                n == intern("is_bytes_greater_than") || n == intern("is_char_less_than") ||
                n == intern("is_char_greater_than")) {
                if (e->nargs != 1) fatal_at(e->loc, "%s takes 1 argument", n);
                check_expr(c, e->args[0], ty_string());
                want(c, e->args[0], ty_string(), "string method argument");
                e->ref = REF_BUILTIN;
                if (n == intern("compare")) { e->builtin = B_STR_COMPARE; return e->type = ty_int(); }
                if (n == intern("is_bytes_less_than")) e->builtin = B_STR_BYTES_LT;
                else if (n == intern("is_bytes_greater_than")) e->builtin = B_STR_BYTES_GT;
                else if (n == intern("is_char_less_than")) e->builtin = B_STR_CHAR_LT;
                else e->builtin = B_STR_CHAR_GT;
                return e->type = ty_bool();
            }
            /* 1 string arg -> bool / int / string[] */
            if (n == intern("contains") || n == intern("starts_with") ||
                n == intern("ends_with") || n == intern("index_of") ||
                n == intern("last_index_of") || n == intern("count") || n == intern("split")) {
                if (e->nargs != 1) fatal_at(e->loc, "%s takes 1 argument", n);
                check_expr(c, e->args[0], ty_string());
                want(c, e->args[0], ty_string(), "string method argument");
                e->ref = REF_BUILTIN;
                if (n == intern("contains")) { e->builtin = B_STR_CONTAINS; return e->type = ty_bool(); }
                if (n == intern("starts_with")) { e->builtin = B_STR_STARTS_WITH; return e->type = ty_bool(); }
                if (n == intern("ends_with")) { e->builtin = B_STR_ENDS_WITH; return e->type = ty_bool(); }
                if (n == intern("index_of")) { e->builtin = B_STR_INDEX_OF; return e->type = ty_int(); }
                if (n == intern("last_index_of")) { e->builtin = B_STR_LAST_INDEX_OF; return e->type = ty_int(); }
                if (n == intern("count")) { e->builtin = B_STR_COUNT; return e->type = ty_int(); }
                e->builtin = B_STR_SPLIT;
                Type *t = mk_type(TY_ARRAY); t->elem = ty_string();
                return e->type = t;
            }
            /* 1 int arg -> string */
            if (n == intern("char_at") || n == intern("repeat")) {
                if (e->nargs != 1) fatal_at(e->loc, "%s takes 1 argument", n);
                check_expr(c, e->args[0], ty_int());
                want(c, e->args[0], ty_int(), "string method argument");
                e->ref = REF_BUILTIN;
                e->builtin = n == intern("char_at") ? B_STR_CHAR_AT : B_STR_REPEAT;
                return e->type = ty_string();
            }
            /* (int width, string fill) -> string */
            if (n == intern("pad_start") || n == intern("pad_end")) {
                if (e->nargs != 2) fatal_at(e->loc, "%s takes 2 arguments", n);
                check_expr(c, e->args[0], ty_int());
                want(c, e->args[0], ty_int(), "pad width");
                check_expr(c, e->args[1], ty_string());
                want(c, e->args[1], ty_string(), "pad fill");
                e->ref = REF_BUILTIN;
                e->builtin = n == intern("pad_start") ? B_STR_PAD_START : B_STR_PAD_END;
                return e->type = ty_string();
            }
            /* (string old, string new) -> string */
            if (n == intern("replace")) {
                if (e->nargs != 2) fatal_at(e->loc, "replace takes 2 arguments");
                for (int i = 0; i < 2; i++) {
                    check_expr(c, e->args[i], ty_string());
                    want(c, e->args[i], ty_string(), "replace argument");
                }
                e->ref = REF_BUILTIN; e->builtin = B_STR_REPLACE;
                return e->type = ty_string();
            }
            fatal_at(e->loc, "strings have no method '%s'", n);
        }
        if (recv->kind == TY_INT) {
            if (n == intern("abs") || n == intern("sign")) {
                if (e->nargs != 0) fatal_at(e->loc, "%s takes no arguments", n);
                e->ref = REF_BUILTIN;
                e->builtin = n == intern("abs") ? B_INT_ABS : B_INT_SIGN;
                return e->type = ty_int();
            }
            if (n == intern("min") || n == intern("max") ||
                n == intern("pow") || n == intern("gcd")) {
                if (e->nargs != 1) fatal_at(e->loc, "%s takes 1 argument", n);
                check_expr(c, e->args[0], ty_int());
                want(c, e->args[0], ty_int(), "int method argument");
                e->ref = REF_BUILTIN;
                e->builtin = n == intern("min") ? B_INT_MIN : n == intern("max") ? B_INT_MAX
                             : n == intern("pow") ? B_INT_POW : B_INT_GCD;
                return e->type = ty_int();
            }
            if (n == intern("clamp")) {
                if (e->nargs != 2) fatal_at(e->loc, "clamp takes 2 arguments");
                for (int i = 0; i < 2; i++) {
                    check_expr(c, e->args[i], ty_int());
                    want(c, e->args[i], ty_int(), "clamp bound");
                }
                e->ref = REF_BUILTIN; e->builtin = B_INT_CLAMP;
                return e->type = ty_int();
            }
            if (n == intern("to_float")) {
                if (e->nargs != 0) fatal_at(e->loc, "to_float takes no arguments");
                e->ref = REF_BUILTIN; e->builtin = B_INT_TO_FLOAT;
                return e->type = ty_float();
            }
            if (n == intern("to_string")) {
                if (e->nargs != 0) fatal_at(e->loc, "to_string takes no arguments");
                e->ref = REF_BUILTIN; e->builtin = B_INT_TO_STRING;
                return e->type = ty_string();
            }
            fatal_at(e->loc, "int has no method '%s'", n);
        }
        if (recv->kind == TY_FLOAT) {
            if (n == intern("abs") || n == intern("floor") || n == intern("ceil") ||
                n == intern("round") || n == intern("trunc") || n == intern("sqrt")) {
                if (e->nargs != 0) fatal_at(e->loc, "%s takes no arguments", n);
                e->ref = REF_BUILTIN;
                e->builtin = n == intern("abs") ? B_FLT_ABS : n == intern("floor") ? B_FLT_FLOOR
                             : n == intern("ceil") ? B_FLT_CEIL : n == intern("round") ? B_FLT_ROUND
                             : n == intern("trunc") ? B_FLT_TRUNC : B_FLT_SQRT;
                return e->type = ty_float();
            }
            if (n == intern("min") || n == intern("max") || n == intern("pow")) {
                if (e->nargs != 1) fatal_at(e->loc, "%s takes 1 argument", n);
                check_expr(c, e->args[0], ty_float());
                want(c, e->args[0], ty_float(), "float method argument");
                e->ref = REF_BUILTIN;
                e->builtin = n == intern("min") ? B_FLT_MIN : n == intern("max") ? B_FLT_MAX
                             : B_FLT_POW;
                return e->type = ty_float();
            }
            if (n == intern("clamp")) {
                if (e->nargs != 2) fatal_at(e->loc, "clamp takes 2 arguments");
                for (int i = 0; i < 2; i++) {
                    check_expr(c, e->args[i], ty_float());
                    want(c, e->args[i], ty_float(), "clamp bound");
                }
                e->ref = REF_BUILTIN; e->builtin = B_FLT_CLAMP;
                return e->type = ty_float();
            }
            if (n == intern("to_int")) {
                if (e->nargs != 0) fatal_at(e->loc, "to_int takes no arguments");
                e->ref = REF_BUILTIN; e->builtin = B_FLT_TO_INT;
                return e->type = ty_int();
            }
            if (n == intern("is_nan")) {
                if (e->nargs != 0) fatal_at(e->loc, "is_nan takes no arguments");
                e->ref = REF_BUILTIN; e->builtin = B_FLT_IS_NAN;
                return e->type = ty_bool();
            }
            fatal_at(e->loc, "float has no method '%s'", n);
        }
        if (recv->kind == TY_CLASS) {
            if (n == intern("init")) fatal_at(e->loc, "init is called via 'new' or 'super.init'");
            FnDecl *m = class_find_method(recv->cdecl, n);
            if (m) {
                /* Conservative arena rule (step B): a method could store `this`,
                   so calling a method on an arena receiver is rejected until
                   escape summaries prove `this` non-escaping. */
                if (region_of(callee->lhs) > 0)
                    fatal_at(e->loc, "cannot call method '%s' on an arena value yet "
                                     "(read its fields directly inside the block)", n);
                e->ref = REF_METHOD;
                e->method = m;
                e->cls = m->owner;
                check_args_against(c, e, m->params, m->nparams, n);
                /* a builder returns the receiver, so the call has the receiver's
                   static type, not the declaring class's type */
                return e->type = m->is_builder ? recv : m->ret;
            }
            Field *f;
            ClassDecl *owner = class_find_field(recv->cdecl, n, &f);
            if (owner && f->type->kind == TY_FN) {
                callee->ref = REF_FIELD;
                callee->cls = owner;
                callee->type = f->type;
                check_closure_call(c, e, f->type);
                return e->type;
            }
            fatal_at(e->loc, "class %s has no method '%s'", recv->cdecl->name, n);
        }
        if (recv->kind == TY_STRUCT) {
            StructDecl *sd = recv->sdecl;
            for (int i = 0; i < sd->nmethods; i++) {
                if (sd->methods[i]->name != n) continue;
                FnDecl *m = sd->methods[i];
                e->ref = REF_METHOD;
                e->method = m;
                check_args_against(c, e, m->params, m->nparams, n);
                return e->type = m->ret;
            }
            fatal_at(e->loc, "struct %s has no method '%s'", sd->name, n);
        }
        fatal_at(e->loc, "%s has no methods", type_str(recv));
    }

    /* arbitrary closure-typed expression */
    Type *t = check_expr(c, callee, NULL);
    if (t->kind != TY_FN) fatal_at(e->loc, "expression is not callable");
    check_closure_call(c, e, t);
    return e->type;
}

static Type *check_member(Ctx *c, Expr *e) {
    /* `Type.member` — an enum variant, a class static or a class constant. The
       base names a *declaration*, not a value, so this has to run before
       check_expr below, which would report "unknown name 'Color'". Mirrors how
       the D_CONST paths resolve a name to its decl rather than evaluating it. */
    if (e->lhs->kind == EX_IDENT && !lookup_value(c, e->lhs, e->lhs->name)) {
        Decl *td = mod_lookup(c->mod, e->lhs->name);
        if (td && td->kind == D_ENUM) {
            EnumDecl *ed = td->ed;
            for (int i = 0; i < ed->nvariants; i++)
                if (ed->variants[i].name == e->name) {
                    /* fold to the ordinal: an enum is an int at runtime */
                    e->kind = EX_INT;
                    e->ival = ed->variants[i].value;
                    Type *t = mk_type(TY_ENUM);
                    t->edecl = ed;
                    return e->type = t;
                }
            fatal_at(e->loc, "enum '%s' has no variant '%s'", ed->name, e->name);
        }
        if (td && td->kind == D_CLASS) {
            ClassDecl *cd = td->cd;
            Decl *kd = class_find_const(cd, e->name);
            if (kd) {
                /* Substitute the initializer in place, the way an enum variant
                   folds to its ordinal. A class const is pure namespacing, so
                   nothing about it needs to reach the emitter. */
                resolve_type(kd->const_type, c->mod);
                Expr *lit = kd->const_init;
                if (lit->kind == EX_INT || lit->kind == EX_FLOAT || lit->kind == EX_STR ||
                    lit->kind == EX_BOOL) {
                    e->kind = lit->kind;
                    e->ival = lit->ival; e->fval = lit->fval;
                    e->sval = lit->sval; e->slen = lit->slen;
                    return e->type = kd->const_type;
                }
                const char *save = g_fold_what;
                g_fold_what = "class constant";
                CVal cv = fold_const_expr(c->mod, lit);
                g_fold_what = save;
                if (cv.kind == 0) { e->kind = EX_INT; e->ival = cv.i; }
                else if (cv.kind == 1) { e->kind = EX_FLOAT; e->fval = cv.f; }
                else { e->kind = EX_BOOL; e->ival = cv.i != 0; }
                return e->type = kd->const_type;
            }
            FnDecl *sm = class_find_static(cd, e->name);
            if (sm) {
                e->ref = REF_STATIC_FN;
                e->method = sm;
                e->cls = cd;
                return e->type = fn_type_of(sm);
            }
            fatal_at(e->loc, "class '%s' has no static member '%s' "
                             "(instance members are reached through a value)",
                     cd->name, e->name);
        }
    }
    Type *recv = check_expr(c, e->lhs, NULL);
    require_nonnull(c, e->lhs, recv, "reading a member");
    const char *n = e->name;
    if (n == intern("len") &&
        (recv->kind == TY_STRING || recv->kind == TY_ARRAY || recv->kind == TY_MAP)) {
        e->ref = REF_BUILTIN;
        e->builtin = B_LEN;
        return e->type = ty_int();
    }
    if (recv->kind == TY_STRUCT) {
        StructDecl *sd = recv->sdecl;
        for (int i = 0; i < sd->nfields; i++)
            if (sd->fields[i].name == n) {
                e->ref = REF_FIELD;
                e->sd = sd;
                return e->type = sd->fields[i].type;
            }
        /* not a field: a method name in a value position binds the receiver */
        for (int i = 0; i < sd->nmethods; i++)
            if (sd->methods[i]->name == n) {
                e->ref = REF_METHOD_VAL;
                e->method = sd->methods[i];
                e->sd = sd;
                return e->type = fn_type_of(sd->methods[i]);
            }
        fatal_at(e->loc, "struct %s has no field or method '%s'", sd->name, n);
    }
    if (recv->kind == TY_CLASS) {
        Field *f;
        ClassDecl *owner = class_find_field(recv->cdecl, n, &f);
        if (!owner) {
            /* Not a field: a method name here is a bound method — a closure
               carrying the receiver. The receiver is retained into the closure's
               env, so this is a real reference, and a bound method stored on the
               receiver itself is a cycle that refcounting will not collect. */
            FnDecl *m = class_find_method(recv->cdecl, n);
            if (m) {
                if (n == intern("init"))
                    fatal_at(e->loc, "'init' cannot be used as a value (it is called via 'new')");
                if (region_of(e->lhs) > 0)
                    fatal_at(e->loc, "cannot bind method '%s' of an arena value "
                                     "(the closure would outlive the arena)", n);
                e->ref = REF_METHOD_VAL;
                e->method = m;
                e->cls = m->owner;
                return e->type = fn_type_of(m);
            }
            fatal_at(e->loc, "class %s has no field or method '%s'", recv->cdecl->name, n);
        }
        e->ref = REF_FIELD;
        e->cls = owner;
        Type *t = f->type;
        if (t->weak) {
            /* Loading a weak field yields a borrowed reference — and one that
               may be null, because that is what a weak slot does once its
               target is gone. Carrying that in the type is what lets the
               dereference sites below refuse an unchecked use. */
            Type *s = NEW(Type);
            *s = *t;
            s->weak = false;
            s->nullable = true;
            s->from_weak = true;
            t = s;
        }
        return e->type = t;
    }
    fatal_at(e->loc, "%s has no member '%s'", type_str(recv), n);
    return NULL;
}

static void check_arrow(Ctx *c, Expr *e, Type *expected) {
    if (!expected || expected->kind != TY_FN)
        fatal_at(e->loc, "cannot infer closure type here; assign to a typed target");
    FnDecl *fd = e->fn_lit;
    if (fd->nparams != expected->nparams)
        fatal_at(e->loc, "closure has %d parameter(s), expected %d", fd->nparams, expected->nparams);
    for (int i = 0; i < fd->nparams; i++) fd->params[i].type = expected->params[i];
    fd->ret = expected->ret;
    fd->parent_fn = c->fn;
    if (c->outer_scope) fatal_at(e->loc, "nested closures are not supported in v0.1");

    Ctx ac = {0};
    ac.mod = c->mod;
    ac.fn = fd;
    ac.cls = NULL;
    ac.outer_scope = c->scope;
    ac.outer = c;
    scope_push(&ac);
    for (int i = 0; i < fd->nparams; i++)
        fd->params[i].local = define_local(&ac, fd->params[i].name, fd->params[i].type, true,
                                           fd->params[i].loc);
    /* expression-sugar body returning into a void closure becomes a plain statement */
    if (fd->ret->kind == TY_VOID && fd->nbody == 1 && fd->body[0]->kind == ST_RETURN &&
        fd->body[0]->expr)
        fd->body[0]->kind = ST_EXPR;
    check_block(&ac, fd->body, fd->nbody);
    scope_pop(&ac);
    require_returns(fd);
    e->type = expected;
}

static Type *check_expr(Ctx *c, Expr *e, Type *expected) {
    switch (e->kind) {
    case EX_INT:
        if (expected && type_is_num(expected)) {
            if (type_is_int(expected)) want_lit_fits(e->ival, expected, e->loc);
            return e->type = expected;
        }
        return e->type = ty_int();
    case EX_FLOAT:
        if (expected && type_is_float(expected)) return e->type = expected;
        return e->type = ty_float();
    case EX_STR: return e->type = ty_string();
    case EX_BOOL: return e->type = ty_bool();
    case EX_NULL:
        if (expected && (type_is_ref(expected) || expected->kind == TY_RAWPTR ||
                         expected->kind == TY_CSTRING))
            return e->type = expected;
        e->type = mk_type(TY_NULL);
        return e->type;
    case EX_THIS: {
        /* Inside a closure body first: `this` is not in scope there, and the
           generic "outside a method" message is actively misleading when the
           closure sits in a method. c->outer_scope is non-NULL only in a ctx
           built by check_arrow. */
        if (c->outer_scope)
            fatal_at(e->loc, "closures cannot capture 'this' in v0.1 "
                             "(bind it first: `let self = this;` outside the closure, "
                             "then use `self`)");
        if (c->fn && c->fn->is_static)
            fatal_at(e->loc, "'this' in a static method (a static has no receiver) "
                             "— take the value as a parameter instead");
        if (!c->cls && !(c->fn && c->fn->sowner))
            fatal_at(e->loc, "'this' outside a method");
        Local *l = scope_find(c->scope, intern("this"));
        e->ref = REF_PARAM;
        e->local = l;
        return e->type = l->type;
    }
    case EX_IDENT: {
        Local *l = lookup_value(c, e, e->name);
        if (l) return e->type = l->type;
        Decl *d = mod_lookup(c->mod, e->name);
        if (!d && e->name == intern("_"))
            fatal_at(e->loc, "'_' only discards a value (`let _ = f();`): it cannot be read");
        if (!d) fatal_at(e->loc, "unknown name '%s'", e->name);
        if (d->kind == D_CONST) {
            e->ref = REF_CONST;
            e->decl = d;
            return e->type = d->const_type;
        }
        if (d->kind == D_FN) { /* function used as a closure value */
            FnDecl *g = d->fn;
            if (g->ntyparams > 0) {
                /* A generic fn as a value has to name one instantiation, and the
                   only thing that can say which is the target type. Unify the
                   whole signature against it, then monomorphize as a call site
                   would — after which this is an ordinary REF_GLOBAL_FN and emit
                   needs to know nothing about generics. */
                if (!expected || expected->kind != TY_FN)
                    fatal_at(e->loc, "cannot infer type arguments for generic function '%s' "
                                     "used as a value; assign it to a typed target", e->name);
                if (expected->nparams != g->nparams)
                    fatal_at(e->loc, "generic function '%s' takes %d parameter(s), "
                                     "but the target type expects %d",
                             e->name, g->nparams, expected->nparams);
                int ntp = g->ntyparams;
                Type **bind = arena_alloc(&g_arena, sizeof(Type *) * (size_t)ntp);
                for (int i = 0; i < ntp; i++) bind[i] = NULL;
                for (int i = 0; i < g->nparams; i++)
                    unify(g->typarams, ntp, g->params[i].type, expected->params[i], bind, e->loc);
                unify(g->typarams, ntp, g->ret, expected->ret, bind, e->loc);
                for (int i = 0; i < ntp; i++)
                    if (!bind[i])
                        fatal_at(e->loc, "cannot infer type parameter '%s' of '%s' from the "
                                         "target type %s", g->typarams[i], e->name,
                                 type_str(expected));
                FnDecl *inst = instantiate_fn(g, bind, ntp, e->loc);
                e->ref = REF_GLOBAL_FN;
                e->decl = inst->inst_decl;
                e->decl->as_value = true;
                return e->type = fn_type_of(inst);
            }
            e->ref = REF_GLOBAL_FN;
            e->decl = d;
            d->as_value = true;
            return e->type = fn_type_of(g);
        }
        fatal_at(e->loc, "'%s' cannot be used as a value", e->name);
    }
    case EX_UN: {
        /* negated integer literal: range-check the negative value directly,
           so `let x: i8 = -128;` works even though +128 doesn't fit i8 */
        if (e->op == T_MINUS && e->lhs->kind == EX_INT && expected && type_is_int(expected)) {
            want_lit_fits(-e->lhs->ival, expected, e->loc);
            e->lhs->type = expected;
            return e->type = expected;
        }
        check_expr(c, e->lhs,
                   expected && (e->op == T_MINUS || e->op == T_TILDE) ? expected : NULL);
        if (e->op == T_NOT) {
            if (e->lhs->type->kind != TY_BOOL) fatal_at(e->loc, "'!' needs a bool");
            return e->type = ty_bool();
        }
        if (e->op == T_TILDE) {
            if (!type_is_int(e->lhs->type)) fatal_at(e->loc, "'~' needs an integer");
            return e->type = e->lhs->type;
        }
        if (e->op == T_AMP) {
            if (e->lhs->kind != EX_IDENT ||
                (e->lhs->ref != REF_LOCAL && e->lhs->ref != REF_PARAM))
                fatal_at(e->loc, "'&' needs a local variable or parameter");
            if (type_is_ref(e->lhs->type))
                fatal_at(e->loc, "cannot take the address of a ref-counted value (%s)",
                         type_str(e->lhs->type));
            return e->type = mk_type(TY_RAWPTR);
        }
        if (!type_is_num(e->lhs->type)) fatal_at(e->loc, "unary '-' needs a number");
        return e->type = e->lhs->type;
    }
    case EX_BIN: {
        Type *lt = check_expr(c, e->lhs, NULL);
        /* `p != null && p.f` — the right operand only runs when the left held,
           so it is checked under that knowledge (and the mirror for `||`). */
        int nn_bin_mark = nn_mark(c);
        if (e->op == T_ANDAND) nn_collect(c, e->lhs, true);
        else if (e->op == T_OROR) nn_collect(c, e->lhs, false);
        Type *rt = check_expr(c, e->rhs, lt->kind == TY_NULL ? NULL : lt);
        nn_reset(c, nn_bin_mark);
        if (lt->kind == TY_NULL) { lt = check_expr(c, e->lhs, rt); }
        /* Fold an untyped integer constant to the float operand (Go-style). */
        if (type_is_float(lt) && !type_is_float(rt) && is_int_const_expr(e->rhs)) {
            fold_to_float(e->rhs, lt); rt = lt;
        } else if (type_is_float(rt) && !type_is_float(lt) && is_int_const_expr(e->lhs)) {
            fold_to_float(e->lhs, rt); lt = rt;
        }
        switch (e->op) {
        case T_PLUS:
            if (lt->kind == TY_STRING || rt->kind == TY_STRING) {
                if (!str_convertible(lt) || !str_convertible(rt))
                    fatal_at(e->loc, "cannot concatenate %s and %s", type_str(lt), type_str(rt));
                e->lhs = strconv(e->lhs);
                e->rhs = strconv(e->rhs);
                return e->type = ty_string();
            }
            /* fall through */
        case T_MINUS: case T_STAR: case T_SLASH: case T_PERCENT: {
            Type *jt = type_is_num(lt) ? num_join(lt, rt) : NULL;
            if (!jt)
                fatal_at(e->loc, "arithmetic needs matching numeric types (%s vs %s)",
                         type_str(lt), type_str(rt));
            if (e->op == T_PERCENT && type_is_float(jt))
                fatal_at(e->loc, "'%%' is integer-only");
            return e->type = jt;
        }
        case T_AMP: case T_PIPE: case T_CARET: {
            Type *jt = type_is_int(lt) ? num_join(lt, rt) : NULL;
            if (!jt)
                fatal_at(e->loc, "bitwise ops need matching integer types (%s vs %s)",
                         type_str(lt), type_str(rt));
            return e->type = jt;
        }
        case T_SHL: case T_SHR:
            if (!type_is_int(lt)) fatal_at(e->loc, "shift needs an integer, got %s", type_str(lt));
            if (!type_is_int(rt)) fatal_at(e->loc, "shift amount must be an integer");
            return e->type = lt;
        case T_LT: case T_LE: case T_GT: case T_GE:
            if (lt->kind == TY_STRING && rt->kind == TY_STRING) {
                /* no ordering operator on strings: name the method to write */
                const char *o = e->op == T_LT ? "<" : e->op == T_LE ? "<=" : e->op == T_GT ? ">" : ">=";
                const char *bytes = e->op == T_LT ? "a.is_bytes_less_than(b)"
                                  : e->op == T_LE ? "a.compare(b) <= 0"
                                  : e->op == T_GT ? "a.is_bytes_greater_than(b)" : "a.compare(b) >= 0";
                const char *nocase = e->op == T_LT ? "a.is_char_less_than(b)"
                                   : e->op == T_LE ? "!a.is_char_greater_than(b)"
                                   : e->op == T_GT ? "a.is_char_greater_than(b)" : "!a.is_char_less_than(b)";
                fatal_at(e->loc, "strings have no '%s': write %s, or %s to ignore case "
                         "(a Collator from vyto/intl orders by language)", o, bytes, nocase);
            }
            if (!type_is_num(lt) || !num_join(lt, rt))
                fatal_at(e->loc, "comparison needs matching numeric types (%s vs %s)",
                         type_str(lt), type_str(rt));
            return e->type = ty_bool();
        case T_EQ: case T_NEQ: {
            bool ok = false;
            if (type_is_int(lt) && type_is_int(rt) && num_join(lt, rt)) ok = true;
            if (type_identical(lt, rt) &&
                (type_is_num(lt) || lt->kind == TY_BOOL || lt->kind == TY_STRING ||
                 lt->kind == TY_CLASS || lt->kind == TY_CSTRING || lt->kind == TY_RAWPTR ||
                 lt->kind == TY_FN || lt->kind == TY_ARRAY || lt->kind == TY_MAP ||
                 lt->kind == TY_ENUM))   /* same enum only; type_identical compares edecl */
                ok = true;
            if (lt->kind == TY_NULL || rt->kind == TY_NULL) {
                Type *other = lt->kind == TY_NULL ? rt : lt;
                if (type_is_ref(other) || other->kind == TY_NULL ||
                    other->kind == TY_RAWPTR || other->kind == TY_CSTRING)
                    ok = true;
            }
            if (lt->kind == TY_CLASS && rt->kind == TY_CLASS &&
                (class_derives(lt->cdecl, rt->cdecl) || class_derives(rt->cdecl, lt->cdecl)))
                ok = true;
            if (!ok) fatal_at(e->loc, "cannot compare %s and %s", type_str(lt), type_str(rt));
            return e->type = ty_bool();
        }
        case T_ANDAND: case T_OROR:
            if (lt->kind != TY_BOOL || rt->kind != TY_BOOL)
                fatal_at(e->loc, "'&&'/'||' need bools");
            return e->type = ty_bool();
        }
        fatal_at(e->loc, "bad binary operator");
    }
    case EX_ASSIGN: {
        Expr *lhs = e->lhs;
        Type *lt;
        /* Whatever was known about this path (and anything reached through it)
           stops being true the moment it is written to. */
        nn_clear(c, path_key(lhs));
        if (lhs->kind == EX_IDENT) {
            Local *l = lookup_value(c, lhs, lhs->name);
            if (!l) {
                Decl *cd = mod_lookup(c->mod, lhs->name);
                if (cd && cd->kind == D_CONST)
                    fatal_at(lhs->loc, "cannot assign to constant '%s'", lhs->name);
                fatal_at(lhs->loc, "unknown variable '%s'", lhs->name);
            }
            if (lhs->ref == REF_CAPTURE)
                fatal_at(lhs->loc, "cannot assign to captured variable (captures are by value)");
            l->assigned = true;
            lt = lhs->type = l->type;
        } else if (lhs->kind == EX_MEMBER) {
            lt = check_member(c, lhs);
            if (lhs->ref != REF_FIELD) fatal_at(lhs->loc, "not assignable");
            if (c->fn && c->fn->sowner) {
                Expr *base = lhs->lhs;
                while (base->kind == EX_MEMBER) base = base->lhs;
                if (base->kind == EX_THIS)
                    fatal_at(lhs->loc, "struct methods receive 'this' by value; "
                                       "assigning to a field has no effect (return a new struct)");
            }
        } else if (lhs->kind == EX_INDEX) {
            Type *at = check_expr(c, lhs->lhs, NULL);
            if (at->kind != TY_ARRAY) fatal_at(lhs->loc, "only array elements are assignable");
            check_expr(c, lhs->rhs, NULL);
            want(c, lhs->rhs, ty_int(), "index");
            lt = lhs->type = at->elem;
        } else {
            fatal_at(lhs->loc, "not assignable");
            return NULL;
        }
        check_expr(c, e->rhs, lt);
        if (e->op == T_ASSIGN) {
            want(c, e->rhs, lt, "assignment");
        } else if (e->op == T_PLUSEQ && lt->kind == TY_STRING) {
            if (!str_convertible(e->rhs->type)) fatal_at(e->loc, "cannot append %s to string", type_str(e->rhs->type));
            e->rhs = strconv(e->rhs);
        } else {
            bool bitop = e->op == T_AMPEQ || e->op == T_PIPEEQ || e->op == T_CARETEQ ||
                         e->op == T_SHLEQ || e->op == T_SHREQ;
            if (bitop) {
                if (!type_is_int(lt)) fatal_at(e->loc, "bitwise assignment needs an integer");
            } else if (!type_is_num(lt)) {
                fatal_at(e->loc, "compound assignment needs numbers");
            }
            want(c, e->rhs, lt, "assignment");
            if (e->op == T_PERCENTEQ && type_is_float(lt)) fatal_at(e->loc, "'%%=' is integer-only");
        }
        /* arena escape checks on the store target */
        if (e->op == T_ASSIGN && type_is_ref(lt)) {
            if (lhs->kind == EX_IDENT && lhs->local)
                region_check_store(c, lhs->local->region, e->rhs, "assignment");
            else if (lhs->kind == EX_MEMBER) {
                region_check_store(c, region_of(lhs->lhs), e->rhs, "a field store");
                region_check_object_store(c, region_of(lhs->lhs), e->rhs, "a field store");
            } else if (lhs->kind == EX_INDEX) {
                region_check_store(c, region_of(lhs->lhs), e->rhs, "an array store");
                region_check_object_store(c, region_of(lhs->lhs), e->rhs, "an array store");
            }
        }
        return e->type = ty_void();
    }
    case EX_CALL: return check_call(c, e, expected);
    case EX_INDEX: {
        Type *t = check_expr(c, e->lhs, NULL);
        check_expr(c, e->rhs, NULL);
        want(c, e->rhs, ty_int(), "index");
        if (t->kind == TY_ARRAY) return e->type = t->elem;
        if (t->kind == TY_STRING) return e->type = ty_int();
        fatal_at(e->loc, "%s is not indexable", type_str(t));
    }
    case EX_MEMBER: return check_member(c, e);
    case EX_NEW: {
        if (e->cast_type) { /* new Map<string, T>() */
            resolve_type(e->cast_type, c->mod);
            Type *vt = e->cast_type->elem;
            if (vt->kind == TY_STRUCT)
                fatal_at(e->loc, "struct map values are not supported in v0.1");
            return e->type = e->cast_type;
        }
        Decl *d = mod_lookup(c->mod, e->name);
        if (!d || d->kind != D_CLASS) fatal_at(e->loc, "unknown class '%s'", e->name);
        ClassDecl *cd = d->cd;
        if (cd->ntyparams > 0) cd = infer_generic_class(c, e, cd);
        e->cls = cd;
        FnDecl *ctor = NULL;
        for (ClassDecl *k = cd; k && !ctor; k = k->parent) ctor = k->ctor;
        if (ctor) {
            check_args_against(c, e, ctor->params, ctor->nparams, e->name);
        } else if (e->nargs != 0) {
            fatal_at(e->loc, "class %s has no init taking arguments", e->name);
        }
        /* resolve the arena this `new` targets: `new@name` → a named enclosing
           arena; bare `new` → the innermost active arena (0 = heap). */
        int region = 0;
        if (e->region_name) {
            for (int i = c->rstack_n - 1; i >= 0; i--)
                if (c->rstack_name[i] == e->region_name) { region = c->rstack_id[i]; break; }
            if (!region)
                fatal_at(e->loc, "no enclosing arena named '%s' in scope", e->region_name);
        } else {
            region = c->cur_region;
        }
        if (region > 0) {
            /* MVP arena-safety: an arena object is bulk-freed with no per-object
               deinit, so it must hold no heap-managed refs and run no custom init
               that could store one. Scalar + class-ref fields only; class refs
               are store-checked to stay in-region. */
            if (ctor)
                fatal_at(e->loc, "arena class '%s' cannot have a custom init yet", e->name);
            for (ClassDecl *k = cd; k; k = k->parent)
                for (int fi = 0; fi < k->nfields; fi++) {
                    Type *ft = k->fields[fi].type;
                    if (ft->kind == TY_STRING || ft->kind == TY_ARRAY ||
                        ft->kind == TY_MAP || ft->kind == TY_FN)
                        fatal_at(e->loc,
                                 "arena class '%s' has a heap-managed field '%s'; "
                                 "not arena-safe yet", e->name, k->fields[fi].name);
                }
            e->region = region;
            e->region_local = true;
        }
        Type *t = mk_type(TY_CLASS);
        t->cdecl = cd;
        return e->type = t;
    }
    case EX_ARROW:
        check_arrow(c, e, expected);
        return e->type;
    case EX_ARRAYLIT: {
        Type *elem = NULL;
        if (expected && expected->kind == TY_ARRAY) elem = expected->elem;
        if (!elem && e->nargs == 0)
            fatal_at(e->loc, "cannot infer element type of empty array literal");
        for (int i = 0; i < e->nargs; i++) {
            check_expr(c, e->args[i], elem);
            if (!elem) elem = e->args[i]->type;
            else want(c, e->args[i], elem, "array element");
        }
        if (elem->kind == TY_NULL) fatal_at(e->loc, "cannot infer array element type from null");
        Type *t = mk_type(TY_ARRAY);
        t->elem = elem;
        return e->type = t;
    }
    case EX_TSTR: {
        /* Even indices are the literal chunks; odd ones are the holes. A hole
           converts to string exactly as `+` does, so this reuses strconv and
           adds no new type rules. */
        for (int i = 0; i < e->nargs; i++) {
            Type *ht = check_expr(c, e->args[i], NULL);
            if ((i & 1) == 0) continue;
            if (!str_convertible(ht)) {
                if (ht->kind == TY_CSTRING)
                    fatal_at(e->args[i]->loc,
                             "cannot interpolate cstring into a string — wrap it: str(x)");
                fatal_at(e->args[i]->loc, "cannot interpolate %s into a string", type_str(ht));
            }
            e->args[i] = strconv(e->args[i]);
        }
        return e->type = ty_string();
    }
    case EX_AS: {
        Type *src = check_expr(c, e->lhs, NULL);
        resolve_type(e->cast_type, c->mod);
        Type *dst = e->cast_type;
        if (type_is_num(src) && type_is_num(dst)) return e->type = dst;
        if (src->kind == TY_CLASS && dst->kind == TY_CLASS) {
            if (!class_derives(src->cdecl, dst->cdecl) && !class_derives(dst->cdecl, src->cdecl))
                fatal_at(e->loc, "unrelated classes %s and %s", type_str(src), type_str(dst));
            return e->type = dst;
        }
        /* An enum is an int underneath, so both directions are legal but must
           be explicit: outbound for FFI and array indexing, inbound because the
           value may come from C or a file and is not trusted to be a variant.
           The inbound direction is range-checked in debug builds (see emit). */
        if (src->kind == TY_ENUM && type_is_num(dst)) return e->type = dst;
        if (type_is_int(src) && dst->kind == TY_ENUM) return e->type = dst;
        if (src->kind == TY_ENUM && dst->kind == TY_ENUM)
            fatal_at(e->loc, "cannot cast between enums (%s and %s are distinct); "
                             "go through int if that is really intended",
                     type_str(src), type_str(dst));
        if ((src->kind == TY_CSTRING && dst->kind == TY_RAWPTR) ||
            (src->kind == TY_RAWPTR && dst->kind == TY_CSTRING))
            return e->type = dst;
        if (src->kind == TY_ARRAY && dst->kind == TY_RAWPTR)
            return e->type = dst; /* borrowed pointer to the array's element buffer */
        if (src->kind == TY_ARRAY && dst->kind == TY_CSTRING &&
            (norm_kind(src->elem->kind) == TY_BYTE || norm_kind(src->elem->kind) == TY_I8))
            return e->type = dst; /* byte[]/i8[] as a borrowed C string view */
        if (src->kind == TY_FN && dst->kind == TY_RAWPTR)
            return e->type = dst; /* closure as userdata for cthunk callbacks (borrowed) */
        if (src->kind == TY_CLASS && dst->kind == TY_RAWPTR)
            return e->type = dst; /* instance as the VtObj* it already is: lets a
                                     shim or the runtime retain it as an owner
                                     (vt_arr_view). Borrowed — the cast itself
                                     transfers nothing. */
        /* A value struct as a pointer to itself, for a syscall or an ioctl that
           reads or fills a kernel ABI struct. Two guards: every field must be a
           C-shaped value (so nothing refcounted is exposed to C), and the
           operand must be a named location (so the pointer cannot outlive a
           temporary). Borrowed and non-owning, like the array and class cases
           above — C must not hold it past the call. */
        if (src->kind == TY_STRUCT && dst->kind == TY_RAWPTR) {
            if (!struct_is_abi_safe(src->sdecl))
                fatal_at(e->loc,
                         "cannot cast %s to rawptr: every field must be a "
                         "C-compatible value type",
                         type_str(src));
            if (!is_addressable(e->lhs)) {
                /* A captured struct lives in the closure's heap environment,
                   not the frame, so it is addressable C but not a lifetime the
                   cast should hand out. Name it separately -- "temporary" would
                   send the reader looking for one that is not there. */
                if (e->lhs->kind == EX_IDENT && e->lhs->ref == REF_CAPTURE)
                    fatal_at(e->loc,
                             "cannot cast the captured %s to rawptr: copy it to "
                             "a local inside the closure and cast that",
                             type_str(src));
                fatal_at(e->loc,
                         "cannot cast a temporary %s to rawptr: bind it to a "
                         "local first, so the pointer has something to point at",
                         type_str(src));
            }
            return e->type = dst;
        }
        fatal_at(e->loc, "cannot cast %s to %s", type_str(src), type_str(dst));
    }
    case EX_STRCONV:
        return e->type; /* checker-inserted, already typed */
    }
    fatal_at(e->loc, "internal: unchecked expression kind");
    return NULL;
}

/* ---------------- statements ---------------- */

/* ---- for-in over a user container ---------------------------------------
 *
 * `for (let x in c)` where c is a class with `fn len(): int` and
 * `fn at(i: int): T` desugars to the index loop you would have written:
 *
 *     for (let $i in 0..$c.len()) { let x = $c.at($i); ... }
 *
 * Name-based, like `init` and `deinit` -- there is no iterator interface to
 * declare and nothing new at runtime. The methods may be plain (the C compiler
 * inlines them at -O2) or virtual (one indirect call, which the author opted
 * into by writing `virtual`).
 *
 * The positional accessor is `at`, not `get`, deliberately: `get` is the
 * natural name for an associative lookup, and a HashMap<int, V> would then
 * match this shape structurally and silently iterate get(0)..get(len-1) as if
 * those were keys. `at` cannot be mistaken for that, and matches vt_arr_at.
 *
 * Rather than hand-rolling method-call emission, this builds real AST for the
 * two calls and runs the ordinary checker over it: resolution, arena rules and
 * virtual dispatch all fall out unchanged. */

static Local *hidden_local(Ctx *c, const char *name, Type *t, const char *prefix, Loc loc) {
    Local *l = define_local(c, intern(name), t, false, loc);
    /* define_local would build `l_$c_1`, which is not a C identifier. The
       interned Vyto-side name keeps the `$` so no source can collide with it --
       lex.c rejects `$` outright. */
    l->cname = arena_printf(&g_arena, "%s%d", prefix, ++c->local_counter);
    return l;
}

static Expr *mk_expr(ExprKind k, Loc loc) {
    Expr *e = NEW(Expr);
    e->kind = k;
    e->loc = loc;
    return e;
}

/* `<recv>.<name>(<args...>)` */
static Expr *mk_method_call(const char *recv, const char *name, Expr **args, int nargs, Loc loc) {
    Expr *r = mk_expr(EX_IDENT, loc);
    r->name = intern(recv);
    Expr *m = mk_expr(EX_MEMBER, loc);
    m->lhs = r;
    m->name = intern(name);
    Expr *call = mk_expr(EX_CALL, loc);
    call->lhs = m;
    call->args = args;
    call->nargs = nargs;
    return call;
}

static void check_for_iter(Ctx *c, Stmt *s, Type *t) {
    ClassDecl *cd = t->cdecl;
    FnDecl *len = class_find_method(cd, intern("len"));
    FnDecl *at = class_find_method(cd, intern("at"));
    if (!len && !at)
        fatal_at(s->iter->loc, "class %s cannot be iterated: for-in needs both "
                               "'fn len(): int' and 'fn at(i: int): T'", cd->name);
    if (!at)
        fatal_at(s->iter->loc, "class %s has 'len' but no 'at': for-in needs "
                               "'fn at(i: int): T'", cd->name);
    if (!len)
        fatal_at(s->iter->loc, "class %s has 'at' but no 'len': for-in needs "
                               "'fn len(): int'", cd->name);
    if (len->nparams != 0 || len->is_builder || norm_kind(len->ret->kind) != TY_INT)
        fatal_at(s->iter->loc, "class %s cannot be iterated: 'len' must take no "
                               "arguments and return int", cd->name);
    if (at->nparams != 1 || at->is_builder || norm_kind(at->params[0].type->kind) != TY_INT ||
        at->ret->kind == TY_VOID)
        fatal_at(s->iter->loc, "class %s cannot be iterated: 'at' must take one int "
                               "argument and return a value", cd->name);

    c->loop_depth++;
    scope_push(c);
    /* The container is evaluated once and held for the whole loop. */
    s->iter_local = hidden_local(c, "$c", t, "_fc", s->loc);
    s->iter_local->region = region_of(s->iter);
    s->index_local = hidden_local(c, "$i", ty_int(), "_fi", s->loc);

    s->len_call = mk_method_call("$c", "len", NULL, 0, s->loc);
    check_expr(c, s->len_call, ty_int());

    Expr **args = arena_alloc(&g_arena, sizeof(Expr *));
    args[0] = mk_expr(EX_IDENT, s->loc);
    args[0]->name = intern("$i");
    s->at_call = mk_method_call("$c", "at", args, 1, s->loc);
    Type *et = check_expr(c, s->at_call, NULL);

    s->local = define_local(c, s->name, et, false, s->loc);
    s->kind = ST_FOR_ITER;
    check_block(c, s->body, s->nbody);
    scope_pop(c);
    c->loop_depth--;
}

/* ---- switch ---------------------------------------------------------------
 *
 * `switch (e) { case A: {…} case B, C: {…} default: {…} }` over an int-family
 * or string subject. No fallthrough, no arm-terminating break, no
 * exhaustiveness check, no binding — this is a jump table for the `kind: int`
 * tagged-class idiom that vyto/util/json, xml and markdown all hand-roll as
 * if/else-if chains, not pattern matching.
 *
 * Case values must be compile-time constants, which is what lets the int form
 * emit a real C switch. */

/* The string literal behind a case value: an EX_STR, or a const that folds to
   one. String consts are deliberately never folded (they stay EX_IDENT), so
   this reaches through by hand. Returns false when it is neither. */
static bool case_str(Ctx *c, Expr *e, const char **sval, size_t *slen) {
    if (e->kind == EX_STR) { *sval = e->sval; *slen = e->slen; return true; }
    if (e->kind == EX_IDENT && e->ref == REF_CONST) {
        Decl *d = mod_lookup(c->mod, e->name);
        if (d && d->kind == D_CONST && d->const_init && d->const_init->kind == EX_STR) {
            *sval = d->const_init->sval;
            *slen = d->const_init->slen;
            return true;
        }
    }
    return false;
}

static void check_switch(Ctx *c, Stmt *s) {
    Type *t = check_expr(c, s->expr, NULL);
    bool is_str = t->kind == TY_STRING;
    bool is_enum = t->kind == TY_ENUM;
    if (t->kind == TY_BOOL) fatal_at(s->expr->loc, "switch on a bool: use if/else");
    if (!is_str && !is_enum && !type_is_int(t))
        fatal_at(s->expr->loc, "switch needs an int, a string or an enum (got %s)",
                 type_str(t));
    if (s->narms == 0) fatal_at(s->loc, "switch has no arms");

    /* Values are folded and recorded here so duplicates can be compared and the
       emitter can spell a label without re-deriving anything. */
    int total = 0;
    for (int a = 0; a < s->narms; a++) total += s->arms[a].nvalues;
    int64_t *ints = arena_alloc(&g_arena, sizeof(int64_t) * (size_t)(total ? total : 1));
    const char **strs = arena_alloc(&g_arena, sizeof(char *) * (size_t)(total ? total : 1));
    size_t *slens = arena_alloc(&g_arena, sizeof(size_t) * (size_t)(total ? total : 1));
    int nseen = 0;
    bool seen_default = false;

    for (int a = 0; a < s->narms; a++) {
        SwitchArm *arm = &s->arms[a];
        if (arm->is_default) {
            if (seen_default) fatal_at(arm->loc, "switch already has a default arm");
            seen_default = true;
        }
        for (int j = 0; j < arm->nvalues; j++) {
            Expr *v = arm->values[j];
            check_expr(c, v, t);
            want(c, v, t, "case");
            if (is_str) {
                const char *sv; size_t sl;
                if (!case_str(c, v, &sv, &sl))
                    fatal_at(v->loc, "case value must be a string literal or a string constant");
                for (int k = 0; k < nseen; k++)
                    if (slens[k] == sl && memcmp(strs[k], sv, sl) == 0)
                        fatal_at(v->loc, "duplicate case value \"%.*s\"", (int)sl, sv);
                strs[nseen] = sv; slens[nseen] = sl; nseen++;
            } else {
                const char *save = g_fold_what;
                g_fold_what = "case value";
                CVal cv = fold_const_expr(c->mod, v);
                g_fold_what = save;
                if (cv.kind != 0) fatal_at(v->loc, "case value must be an integer constant");
                for (int k = 0; k < nseen; k++)
                    if (ints[k] == cv.i)
                        fatal_at(v->loc, "duplicate case value %lld", (long long)cv.i);
                ints[nseen++] = cv.i;
                /* Rewrite to a bare literal so the emitter spells the C label
                   straight from the node, exactly as fold_const_decl does. */
                v->kind = EX_INT;
                v->ival = cv.i;
            }
        }
        /* Each arm is its own scope; `break` still targets the enclosing loop,
           so loop_depth is deliberately untouched. */
        scope_push(c);
        check_block(c, arm->body, arm->nbody);
        scope_pop(c);
    }

    /* Exhaustiveness, the reason enums exist: a variant added later must break
       every switch that does not handle it. `default` opts out — without that a
       catch-all would be unwritable. Values (not positions) are compared, so a
       sparse or explicitly-valued enum works unchanged. */
    if (is_enum && !seen_default) {
        EnumDecl *ed = t->edecl;
        s->switch_total = true;   /* cleared below if a variant turns out missing */
        const char *missing[8];
        int nmissing = 0, total_missing = 0;
        for (int vi = 0; vi < ed->nvariants; vi++) {
            bool covered = false;
            for (int k = 0; k < nseen && !covered; k++)
                if (ints[k] == ed->variants[vi].value) covered = true;
            if (covered) continue;
            total_missing++;
            if (nmissing < 8) missing[nmissing++] = ed->variants[vi].name;
        }
        if (total_missing > 0) {
            SBuf sb;
            sb_init(&sb);
            for (int k = 0; k < nmissing; k++)
                sb_printf(&sb, "%s%s.%s", k ? ", " : "", ed->name, missing[k]);
            if (total_missing > nmissing)
                sb_printf(&sb, ", and %d more", total_missing - nmissing);
            char *list = arena_strdup(&g_arena, sb.data);
            sb_free(&sb);
            s->switch_total = false;
            fatal_at(s->loc, "switch on enum '%s' does not handle %s "
                             "— add the arm(s), or a 'default'", ed->name, list);
        }
    }
}

static void check_stmt(Ctx *c, Stmt *s) {
    switch (s->kind) {
    case ST_LET: {
        if (s->decl_type) resolve_type(s->decl_type, c->mod);
        if (s->name == intern("_")) {
            /* `let _ = e;` evaluates e and drops the value on purpose: it binds
               nothing, may repeat, and is the way to say a result such as
               writefile's is not wanted (see must_use below). */
            Type *dt = check_expr(c, s->init, s->decl_type);
            if (s->decl_type) want(c, s->init, s->decl_type, "let");
            if (dt->kind == TY_VOID) fatal_at(s->loc, "'let _' discards a value, and this has none: "
                                                      "write the call as a statement");
            s->kind = ST_EXPR;
            s->expr = s->init;
            s->discard = true;
            return;
        }
        Type *t = check_expr(c, s->init, s->decl_type);
        if (s->decl_type) {
            want(c, s->init, s->decl_type, "let");
            t = s->decl_type;
        }
        if (t->kind == TY_VOID) fatal_at(s->loc, "cannot store void");
        if (t->kind == TY_NULL) fatal_at(s->loc, "cannot infer type from null; annotate the let");
        s->local = define_local(c, s->name, t, false, s->loc);
        /* Copying a value that is already known to be non-null gives a binding
           that is known to be non-null: `let w = this.win;` inside a guarded
           branch needs no second check. Outside one, `w` stays an optional and
           has to be checked — which is the whole point of binding it. */
        if (t->nullable && nn_has(c, path_key(s->init))) nn_add(c, s->name);
        /* value-region of the binding: where the object it holds actually lives.
           null is region-polymorphic — a null accumulator declared in an arena
           takes that arena (so it can later hold arena values); at heap scope it
           stays heap. Non-ref locals keep region 0 (irrelevant). */
        if (type_is_ref(t))
            s->local->region = (s->init->kind == EX_NULL) ? c->cur_region : region_of(s->init);
        return;
    }
    case ST_EXPR:
        check_expr(c, s->expr, NULL);
        /* A write that failed and was never looked at loses data silently, so
           its result has to be used or dropped on purpose. */
        if (!s->discard && s->expr->kind == EX_CALL && s->expr->ref == REF_BUILTIN &&
            (s->expr->builtin == B_WRITEFILE || s->expr->builtin == B_APPENDFILE)) {
            const char *n = s->expr->builtin == B_WRITEFILE ? "writefile" : "appendfile";
            fatal_at(s->loc, "%s's result says whether the write happened: test it "
                             "(`if (!%s(path, data)) { ... }`), or drop it on purpose "
                             "with `let _ = %s(...);`", n, n, n);
        }
        return;
    case ST_IF: {
        check_expr(c, s->expr, NULL);
        if (s->expr->type->kind != TY_BOOL) fatal_at(s->expr->loc, "if condition must be bool");
        int mark = nn_mark(c);
        nn_collect(c, s->expr, true);       /* the then-branch knows the test held */
        scope_push(c);
        check_block(c, s->body, s->nbody);
        scope_pop(c);
        nn_reset(c, mark);
        if (s->els) {
            nn_collect(c, s->expr, false);  /* and the else-branch knows it did not */
            scope_push(c);
            check_block(c, s->els, s->nels);
            scope_pop(c);
            nn_reset(c, mark);
        }
        /* `if (p == null) { return; }` — past an exiting branch, the other side
           of the test holds for the rest of the enclosing block. */
        if (block_exits(s->body, s->nbody)) nn_collect(c, s->expr, false);
        else if (s->els && block_exits(s->els, s->nels)) nn_collect(c, s->expr, true);
        return;
    }
    case ST_WHILE: {
        check_expr(c, s->expr, NULL);
        if (s->expr->type->kind != TY_BOOL) fatal_at(s->expr->loc, "while condition must be bool");
        c->loop_depth++;
        int mark = nn_mark(c);
        nn_collect(c, s->expr, true);
        scope_push(c);
        check_block(c, s->body, s->nbody);
        scope_pop(c);
        nn_reset(c, mark);
        c->loop_depth--;
        return;
    }
    case ST_FOR_RANGE:
        check_expr(c, s->range_lo, NULL);
        want(c, s->range_lo, ty_int(), "range");
        check_expr(c, s->range_hi, NULL);
        want(c, s->range_hi, ty_int(), "range");
        c->loop_depth++;
        scope_push(c);
        s->local = define_local(c, s->name, ty_int(), false, s->loc);
        check_block(c, s->body, s->nbody);
        scope_pop(c);
        c->loop_depth--;
        return;
    case ST_FOR_EACH: {
        /* `for (let v in Color)` — the iterator names a *declaration*, not a
           value, so this runs before check_expr below would report "'Color'
           cannot be used as a value". Same intercept shape as Color.Red in
           check_member. The variants are already resolved (resolve_enum runs
           during signature resolution), so the loop needs nothing at runtime
           beyond a static table of their values. */
        if (s->iter->kind == EX_IDENT && !lookup_value(c, s->iter, s->iter->name)) {
            Decl *td = mod_lookup(c->mod, s->iter->name);
            if (td && td->kind == D_ENUM) {
                s->kind = ST_FOR_ENUM;
                s->iter_enum = td->ed;
                Type *vt = mk_type(TY_ENUM);
                vt->edecl = td->ed;
                c->loop_depth++;
                scope_push(c);
                s->local = define_local(c, s->name, vt, false, s->loc);
                check_block(c, s->body, s->nbody);
                scope_pop(c);
                c->loop_depth--;
                return;
            }
        }
        Type *t = check_expr(c, s->iter, NULL);
        if (t->kind == TY_CLASS) { check_for_iter(c, s, t); return; }
        if (t->kind != TY_ARRAY)
            fatal_at(s->iter->loc, "for-in needs an array, or a class with "
                                   "'fn len(): int' and 'fn at(i: int): T'");
        c->loop_depth++;
        scope_push(c);
        s->local = define_local(c, s->name, t->elem, false, s->loc);
        check_block(c, s->body, s->nbody);
        scope_pop(c);
        c->loop_depth--;
        return;
    }
    case ST_RETURN:
        if (c->cur_region > 0)
            fatal_at(s->loc, "return inside an arena block is not supported yet; "
                             "compute a result and return after the block");
        if (c->fn->is_builder) {
            if (!s->expr || s->expr->kind != EX_THIS)
                fatal_at(s->loc, "a builder method may only 'return this;'");
            check_expr(c, s->expr, c->fn->ret);
            return;
        }
        if (s->expr) {
            if (c->fn->ret->kind == TY_VOID) fatal_at(s->loc, "void function returns a value");
            check_expr(c, s->expr, c->fn->ret);
            want(c, s->expr, c->fn->ret, "return");
            if (type_is_ref(s->expr->type) && region_of(s->expr) != 0)
                fatal_at(s->loc, "cannot return an arena value (it is freed when its "
                                 "arena block ends); copy it out instead");
        } else if (c->fn->ret->kind != TY_VOID) {
            fatal_at(s->loc, "missing return value");
        }
        return;
    case ST_FOR_ITER:
        /* Never reached: check_for_iter rewrites ST_FOR_EACH into this after
           checking the whole loop, and a statement is checked exactly once. */
        return;
    case ST_FOR_ENUM:
        /* Never reached, same reason: the ST_FOR_EACH case rewrites the
           statement into this once the enum iterator is recognized. */
        return;
    case ST_SWITCH: check_switch(c, s); return;
    case ST_BREAK: case ST_CONTINUE:
        if (!c->loop_depth) fatal_at(s->loc, "break/continue outside a loop");
        /* a break/continue that would jump out of an arena block (the loop it
           targets encloses the arena) isn't wired for region cleanup yet */
        if (c->rstack_n > 0 && c->loop_depth <= c->rstack_loopdepth[c->rstack_n - 1])
            fatal_at(s->loc, "break/continue out of an arena block is not supported yet");
        return;
    case ST_BLOCK:
        scope_push(c);
        check_block(c, s->body, s->nbody);
        scope_pop(c);
        return;
    case ST_ARENA: {
        if (c->region_counter + 1 >= MAX_REGIONS)
            fatal_at(s->loc, "too many nested/sequential arenas in one function");
        int id = ++c->region_counter;
        c->region_parent[id] = c->cur_region;
        /* an arena name must be unique among the enclosing arenas (so `new@name`
           is unambiguous) */
        if (s->name)
            for (int i = 0; i < c->rstack_n; i++)
                if (c->rstack_name[i] == s->name)
                    fatal_at(s->loc, "arena name '%s' shadows an enclosing arena", s->name);
        c->rstack_id[c->rstack_n] = id;
        c->rstack_name[c->rstack_n] = s->name; /* may be NULL */
        c->rstack_loopdepth[c->rstack_n] = c->loop_depth;
        c->rstack_n++;
        s->region = id; /* emitter names the region local _rgn<id> */
        int saved = c->cur_region;
        c->cur_region = id;
        scope_push(c);
        check_block(c, s->body, s->nbody);
        scope_pop(c);
        c->cur_region = saved;
        c->rstack_n--;
        return;
    }
    }
}

static void check_block(Ctx *c, Stmt **body, int n) {
    for (int i = 0; i < n; i++) check_stmt(c, body[i]);
}

/* ---------------- return-path analysis ---------------- */

static bool stmts_return(Stmt **body, int n);

/* a break that would exit THIS loop (doesn't descend into nested loops) */
static bool block_has_break(Stmt **body, int n) {
    for (int i = 0; i < n; i++) {
        Stmt *s = body[i];
        switch (s->kind) {
        case ST_BREAK: return true;
        case ST_IF:
            if (block_has_break(s->body, s->nbody)) return true;
            if (s->els && block_has_break(s->els, s->nels)) return true;
            break;
        case ST_BLOCK:
        case ST_ARENA:
            if (block_has_break(s->body, s->nbody)) return true;
            break;
        case ST_SWITCH:
            /* A `break` in an arm targets the enclosing *loop* — a switch is
               not a break target in Vyto. Missing this would let
               `while (true) { switch (x) { case 1: { break; } } }` look like an
               infinite loop and silently accept a function with no return. */
            for (int a = 0; a < s->narms; a++)
                if (block_has_break(s->arms[a].body, s->arms[a].nbody)) return true;
            break;
        default: break; /* nested loops own their breaks */
        }
    }
    return false;
}

/* does this statement guarantee the function returns (or diverges)? */
static bool stmt_returns(Stmt *s) {
    switch (s->kind) {
    case ST_RETURN: return true;
    case ST_EXPR: /* panic() diverges */
        return s->expr->kind == EX_CALL && s->expr->ref == REF_BUILTIN &&
               s->expr->builtin == B_PANIC;
    case ST_IF:
        return s->els && stmts_return(s->body, s->nbody) && stmts_return(s->els, s->nels);
    case ST_BLOCK:
    case ST_ARENA:
        return stmts_return(s->body, s->nbody);
    case ST_WHILE: /* while(true) with no break never falls through */
        return s->expr->kind == EX_BOOL && s->expr->ival &&
               !block_has_break(s->body, s->nbody);
    case ST_SWITCH: {
        /* A switch guarantees a return when every arm returns AND the subject
           cannot escape it: either a default arm catches the rest, or it is an
           enum switch the checker proved covers every variant. */
        bool has_default = false;
        for (int a = 0; a < s->narms; a++) {
            if (s->arms[a].is_default) has_default = true;
            if (!stmts_return(s->arms[a].body, s->arms[a].nbody)) return false;
        }
        return has_default || s->switch_total;
    }
    default: return false;
    }
}

static bool stmts_return(Stmt **body, int n) {
    for (int i = 0; i < n; i++)
        if (stmt_returns(body[i])) return true; /* rest is unreachable */
    return false;
}

static void require_returns(FnDecl *fd) {
    if (fd->ret->kind == TY_VOID) return;
    if (!stmts_return(fd->body, fd->nbody))
        fatal_at(fd->loc, "function '%s' must return a value on every path",
                 fd->name ? fd->name : "(closure)");
}

/* ---------------- functions & modules ---------------- */

static void check_fn_body(Module *m, FnDecl *fd, ClassDecl *cls) {
    Ctx c = {0};
    c.mod = m;
    c.fn = fd;
    c.cls = cls;
    scope_push(&c);
    if (cls) {
        Type *t = mk_type(TY_CLASS);
        t->cdecl = cls;
        Local *self = define_local(&c, intern("this"), t, true, fd->loc);
        self->cname = "self";
        self->is_this = true;
    } else if (fd->sowner) {
        Type *t = mk_type(TY_STRUCT);
        t->sdecl = fd->sowner;
        Local *self = define_local(&c, intern("this"), t, true, fd->loc);
        self->cname = "self";
        self->is_this = true;
    }
    for (int i = 0; i < fd->nparams; i++)
        fd->params[i].local =
            define_local(&c, fd->params[i].name, fd->params[i].type, true, fd->params[i].loc);
    check_block(&c, fd->body, fd->nbody);
    scope_pop(&c);
    require_returns(fd);
}

static CVal fold_const_decl(Decl *d);

static CVal fold_const_expr(Module *m, Expr *e) {
    switch (e->kind) {
    case EX_INT:   return (CVal){0, e->ival, 0, false};
    case EX_FLOAT: return (CVal){1, 0, e->fval, false};
    case EX_BOOL:  return (CVal){2, 0, 0, e->ival != 0};
    case EX_IDENT: {
        Decl *d = mod_lookup(m, e->name);
        if (!d || d->kind != D_CONST)
            fatal_at(e->loc, "%s may only reference constants", g_fold_what);
        return fold_const_decl(d);
    }
    case EX_UN: {
        CVal v = fold_const_expr(m, e->lhs);
        if (e->op == T_MINUS) {
            if (v.kind == 1) return (CVal){1, 0, -v.f, false};
            if (v.kind == 0) return (CVal){0, (int64_t)(-(uint64_t)v.i), 0, false};
            fatal_at(e->loc, "cannot negate a boolean constant");
        }
        if (e->op == T_TILDE) {
            if (v.kind != 0) fatal_at(e->loc, "'~' requires an integer constant");
            return (CVal){0, ~v.i, 0, false};
        }
        if (e->op == T_NOT) {
            if (v.kind != 2) fatal_at(e->loc, "'!' requires a boolean constant");
            return (CVal){2, 0, 0, !v.b};
        }
        fatal_at(e->loc, "unsupported operator in constant expression");
    }
    case EX_BIN: {
        CVal a = fold_const_expr(m, e->lhs);
        CVal b = fold_const_expr(m, e->rhs);
        int op = e->op;
        if (op == T_AMP || op == T_PIPE || op == T_CARET || op == T_SHL ||
            op == T_SHR || op == T_PERCENT) {
            if (a.kind != 0 || b.kind != 0)
                fatal_at(e->loc, "this operator requires integer constants");
            int64_t x = a.i, y = b.i, r = 0;
            switch (op) {
            case T_AMP: r = x & y; break;
            case T_PIPE: r = x | y; break;
            case T_CARET: r = x ^ y; break;
            case T_PERCENT:
                if (y == 0) fatal_at(e->loc, "modulo by zero in constant expression");
                if (x == INT64_MIN && y == -1) /* the one x%y that traps in C */
                    fatal_at(e->loc, "integer overflow in constant expression");
                r = x % y; break;
            case T_SHL: case T_SHR:
                if (y < 0 || y >= 64) fatal_at(e->loc, "shift amount out of range in constant");
                r = op == T_SHL ? (int64_t)((uint64_t)x << y) : (x >> y);
                break;
            }
            return (CVal){0, r, 0, false};
        }
        if (a.kind == 2 || b.kind == 2)
            fatal_at(e->loc, "arithmetic on a boolean constant");
        if (a.kind == 1 || b.kind == 1) {
            double x = a.kind == 1 ? a.f : (double)a.i;
            double y = b.kind == 1 ? b.f : (double)b.i;
            double r = 0;
            switch (op) {
            case T_PLUS: r = x + y; break;
            case T_MINUS: r = x - y; break;
            case T_STAR: r = x * y; break;
            case T_SLASH:
                if (y == 0) fatal_at(e->loc, "division by zero in constant expression");
                r = x / y; break;
            default: fatal_at(e->loc, "unsupported operator in constant expression");
            }
            return (CVal){1, 0, r, false};
        }
        int64_t x = a.i, y = b.i, r = 0;
        switch (op) {
        case T_PLUS: r = (int64_t)((uint64_t)x + (uint64_t)y); break;
        case T_MINUS: r = (int64_t)((uint64_t)x - (uint64_t)y); break;
        case T_STAR: r = (int64_t)((uint64_t)x * (uint64_t)y); break;
        case T_SLASH:
            if (y == 0) fatal_at(e->loc, "division by zero in constant expression");
            if (x == INT64_MIN && y == -1) /* the one x/y that traps in C */
                fatal_at(e->loc, "integer overflow in constant expression");
            r = x / y; break;
        default: fatal_at(e->loc, "unsupported operator in constant expression");
        }
        return (CVal){0, r, 0, false};
    }
    default:
        fatal_at(e->loc, "%s must be a constant expression", g_fold_what);
    }
}

/* Fold d's initializer to a value and rewrite it in place to a bare literal, so
   the type check and the emitter (which switch on literal kinds) are unchanged. */
static CVal fold_const_decl(Decl *d) {
    Expr *e = d->const_init;
    if (d->fold_state == 2) return fold_const_expr(d->module, e); /* now a literal */
    if (d->fold_state == 1)
        fatal_at(e->loc, "constant '%s' has a cyclic definition", d->name);
    d->fold_state = 1;
    CVal v = fold_const_expr(d->module, e);
    if (v.kind == 0) { e->kind = EX_INT; e->ival = v.i; }
    else if (v.kind == 1) { e->kind = EX_FLOAT; e->fval = v.f; }
    else { e->kind = EX_BOOL; e->ival = v.b ? 1 : 0; }
    e->lhs = e->rhs = NULL;
    d->fold_state = 2;
    return v;
}

/* Give every variant its value. Runs during signature resolution, before any
   body is checked, because a switch arm may name a variant and case values are
   folded during body checking. */
static void resolve_enum(EnumDecl *ed, Module *m) {
    int64_t next = 0;
    /* `= "text"` and `= 7` answer different questions — the spelling and the
       number — so an enum picks one. Mixing them would make an unvalued variant
       ambiguous: continue the ordinals, or take its own name as text? */
    bool any_text = false, any_num = false;
    for (int i = 0; i < ed->nvariants; i++) {
        EnumVariant *v = &ed->variants[i];
        if (v->init && v->init->kind == EX_STR) {
            /* Metadata: the ordinal stays positional, so reordering a
               string-tagged enum still renumbers it — the wire value here is
               the string, which does not move. */
            v->text = v->init->sval;
            v->textlen = (int)v->init->slen;
            if (v->textlen == 0)
                fatal_at(v->loc, "enum variant '%s' has an empty string — "
                                 "parse(\"\") could never name it", v->name);
            v->value = next;
            any_text = true;
        } else if (v->init) {
            const char *save = g_fold_what;
            g_fold_what = "enum variant value";
            CVal cv = fold_const_expr(m, v->init);
            g_fold_what = save;
            if (cv.kind != 0)
                fatal_at(v->loc, "enum variant value must be an integer constant "
                                 "or a string literal");
            v->value = cv.i;
            any_num = true;
        } else {
            v->value = next;
        }
        if (any_text && any_num)
            fatal_at(v->loc, "enum '%s' mixes string and integer variant values; "
                             "a string names the variant and an integer numbers it, "
                             "so an enum uses one or the other", ed->name);
        next = v->value + 1;
        for (int k = 0; k < i; k++) {
            if (ed->variants[k].name == v->name)
                fatal_at(v->loc, "duplicate variant '%s' in enum '%s'", v->name, ed->name);
            if (ed->variants[k].value == v->value)
                fatal_at(v->loc, "duplicate value %lld in enum '%s' (variant '%s' has it)",
                         (long long)v->value, ed->name, ed->variants[k].name);
            /* Two variants with one spelling would make parse() ambiguous and
               .name() lossy, so it is rejected the way a duplicate value is. */
            if (v->text && ed->variants[k].text &&
                ed->variants[k].textlen == v->textlen &&
                memcmp(ed->variants[k].text, v->text, (size_t)v->textlen) == 0)
                fatal_at(v->loc, "duplicate string \"%s\" in enum '%s' (variant '%s' has it)",
                         v->text, ed->name, ed->variants[k].name);
        }
    }
    /* Tagging is all-or-nothing, checked after the fact so an untagged variant
       is caught wherever it sits — including before the first tagged one. An
       untagged variant here would serialize as its identifier while its
       siblings use their strings: a wire format half in each convention, and
       almost always a variant someone forgot to tag. */
    if (any_text)
        for (int i = 0; i < ed->nvariants; i++)
            if (!ed->variants[i].text)
                fatal_at(ed->variants[i].loc,
                         "enum variant '%s' needs a string like its siblings — "
                         "otherwise it serializes as \"%s\" while the rest of "
                         "'%s' use their own spellings",
                         ed->variants[i].name, ed->variants[i].name, ed->name);
}

static void check_const(Module *m, Decl *d) {
    Expr *e = d->const_init;
    /* null stays as-is (rawptr/cstring consts); string literals stay as-is (emitted as
       immortal strings); everything else folds to a numeric/bool literal. */
    if (e->kind == EX_TSTR)
        fatal_at(e->loc, "a const initializer must be a constant; "
                         "a template literal with holes is not");
    if (e->kind != EX_NULL && e->kind != EX_STR) fold_const_decl(d);
    e = d->const_init;
    Ctx c = {0};
    c.mod = m;
    FnDecl dummy = {0};
    c.fn = &dummy;
    Scope sc = {0};
    c.scope = &sc;
    check_expr(&c, e, d->const_type);
    if (!assignable(d->const_type, e->type, e))
        fatal_at(e->loc, "const initializer type mismatch");
}

/* Edit distance, capped: enough to tell a typo from a different name. */
static int name_distance(const char *a, const char *b) {
    int la = (int)strlen(a), lb = (int)strlen(b);
    if (la > 63 || lb > 63) return 99;
    int row[64];
    for (int j = 0; j <= lb; j++) row[j] = j;
    for (int i = 1; i <= la; i++) {
        int prev = row[0];
        row[0] = i;
        for (int j = 1; j <= lb; j++) {
            int cur = row[j];
            int ca = a[i - 1], cb = b[j - 1];
            if (ca >= 'A' && ca <= 'Z') ca += 32;   /* case alone counts as close */
            if (cb >= 'A' && cb <= 'Z') cb += 32;
            int sub = prev + (ca == cb ? 0 : 1);
            int del = row[j] + 1, ins = row[j - 1] + 1;
            row[j] = sub < del ? (sub < ins ? sub : ins) : (del < ins ? del : ins);
            prev = cur;
        }
    }
    return row[lb];
}

/* The module's own name, or one it imports, closest to `want`; NULL when
   nothing is within a couple of edits (or a third of the name). */
static const char *nearest_name(Module *m, const char *want) {
    const char *best = NULL;
    int bestd = 99, limit = (int)strlen(want) / 3;
    if (limit < 2) limit = 2;
    for (int i = 0; i < m->ndecls; i++) {
        Decl *d = m->decls[i];
        const char **names = &d->name;
        int nn = 1;
        if (d->kind == D_IMPORT) { names = d->import_names; nn = d->nimport_names; }
        else if (d->kind == D_LINK || !d->name) continue;
        for (int k = 0; k < nn; k++) {
            int dist = name_distance(want, names[k]);
            if (dist < bestd) { bestd = dist; best = names[k]; }
        }
    }
    return bestd <= limit ? best : NULL;
}

void check_all(Module *mods, Module *entry) {
    /* duplicate top-level names within each module */
    for (Module *m = mods; m; m = m->next) {
        for (int i = 0; i < m->ndecls; i++) {
            Decl *a = m->decls[i];
            if (a->kind == D_IMPORT || a->kind == D_LINK) continue;
            for (int j = 0; j < i; j++) {
                Decl *b = m->decls[j];
                if (b->kind == D_IMPORT || b->kind == D_LINK) continue;
                if (a->name == b->name)
                    fatal_at(a->loc, "duplicate top-level name '%s'", a->name);
            }
        }
        /* Every imported name has to exist in its module (declared there or
           re-exported by it). Before this check a missing one was reported
           only where it was used, and an unused one never: a typo or a
           rename upstream sat in the import list unnoticed. */
        for (int i = 0; i < m->ndecls; i++) {
            Decl *imp = m->decls[i];
            if (imp->kind != D_IMPORT) continue;
            for (int j = 0; j < imp->nimport_names; j++) {
                const char *n = imp->import_names[j];
                if (mod_lookup(imp->import_module, n)) continue;
                if (is_builtin_fn(n))
                    fatal_at(imp->loc, "'%s' is a builtin and needs no import: drop it from "
                             "this list (\"%s\" has no '%s')", n, imp->import_path, n);
                const char *near = nearest_name(imp->import_module, n);
                if (near)
                    fatal_at(imp->loc, "\"%s\" has no '%s' — did you mean '%s'?",
                             imp->import_path, n, near);
                fatal_at(imp->loc, "\"%s\" has no '%s'", imp->import_path, n);
            }
        }
        /* An imported name is a top-level name too. Before this check the
           module's own declaration silently won, so the import did nothing
           and the call went somewhere the reader did not expect. */
        for (int i = 0; i < m->ndecls; i++) {
            Decl *imp = m->decls[i];
            if (imp->kind != D_IMPORT) continue;
            for (int j = 0; j < imp->nimport_names; j++) {
                const char *n = imp->import_names[j];
                Decl *own = mod_lookup_own(m, n);
                if (own)
                    fatal_at(own->loc, "'%s' is declared here and also imported from \"%s\" "
                             "(line %d): rename this one, or drop the import",
                             n, imp->import_path, imp->loc.line);
                for (int k = 0; k <= i; k++) {
                    Decl *other = m->decls[k];
                    if (other->kind != D_IMPORT) continue;
                    int upto = k == i ? j : other->nimport_names;
                    for (int q = 0; q < upto; q++) {
                        if (other->import_names[q] != n) continue;
                        /* The same declaration twice (a repeat, or a re-export
                           reached two ways) cannot mislead: generated code such as
                           vytoweb's merged views repeats imports, so it is allowed. */
                        if (other->import_module == imp->import_module ||
                            mod_lookup(other->import_module, n) ==
                            mod_lookup(imp->import_module, n))
                            continue;
                        fatal_at(imp->loc, "'%s' is imported twice (from \"%s\" and \"%s\"): "
                                 "drop one", n, other->import_path, imp->import_path);
                    }
                }
            }
        }
    }
    for (Module *m = mods; m; m = m->next) resolve_module_sigs(m);
    for (Module *m = mods; m; m = m->next)
        for (int i = 0; i < m->ndecls; i++)
            if (m->decls[i]->kind == D_CLASS && m->decls[i]->cd->ntyparams == 0)
                layout_class(m->decls[i]->cd);
    for (Module *m = mods; m; m = m->next) {
        for (int i = 0; i < m->ndecls; i++) {
            Decl *d = m->decls[i];
            switch (d->kind) {
            case D_CONST: check_const(m, d); break;
            case D_FN:
                if (d->fn->ntyparams > 0) break; /* templates checked as instances */
                check_fn_body(m, d->fn, NULL);
                break;
            case D_STRUCT:
                if (d->sd->ntyparams > 0) break; /* templates checked as instances */
                for (int mi = 0; mi < d->sd->nmethods; mi++)
                    check_fn_body(m, d->sd->methods[mi], NULL);
                break;
            case D_CLASS: {
                ClassDecl *cd = d->cd;
                if (cd->ntyparams > 0) break; /* templates checked as instances */
                for (int mi = 0; mi < cd->nmethods; mi++)
                    check_fn_body(m, cd->methods[mi], cd);
                if (cd->ctor) check_fn_body(m, cd->ctor, cd);
                if (cd->deinit_body) {
                    FnDecl *dd = NEW(FnDecl);
                    dd->name = intern("deinit");
                    dd->loc = cd->loc;
                    dd->module = m;
                    dd->owner = cd;
                    dd->ret = ty_void();
                    dd->vslot = -1;
                    dd->body = cd->deinit_body;
                    dd->nbody = cd->ndeinit;
                    check_fn_body(m, dd, cd);
                }
                break;
            }
            default: break;
            }
        }
    }
    drain_pending(); /* check all generic instance bodies (may enqueue more) */
    Decl *maind = mod_lookup_own(entry, intern("main"));
    if (!maind || maind->kind != D_FN)
        fatal("entry module '%s' must define fn main()", entry->name);
    if (maind->fn->ntyparams > 0)
        fatal_at(maind->loc, "fn main cannot be generic");
    if (maind->fn->nparams != 0 || maind->fn->ret->kind != TY_VOID)
        fatal_at(maind->loc, "fn main must take no parameters and return nothing");
}
