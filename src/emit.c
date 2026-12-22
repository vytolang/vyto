#include "emit.h"
#include "check.h"
#include "lex.h"

/* ---------------- names & types ---------------- */

/* Overflow-checked arithmetic on/off (on for debug, off for --release). */
static bool g_checks = false;

/* Signed integer types that get overflow checks, with their C range macros.
   Unsigned types wrap by definition; clong/culong are FFI target-width. */
static bool int_bounds(const Type *t, const char **lo, const char **hi) {
    switch (t->kind) {
    case TY_INT: case TY_I64: *lo = "INT64_MIN"; *hi = "INT64_MAX"; return true;
    case TY_I32: *lo = "INT32_MIN"; *hi = "INT32_MAX"; return true;
    case TY_I16: *lo = "INT16_MIN"; *hi = "INT16_MAX"; return true;
    case TY_I8:  *lo = "INT8_MIN";  *hi = "INT8_MAX";  return true;
    default: return false;
    }
}

static int type_bits(const Type *t) {
    switch (t->kind) {
    case TY_BYTE: case TY_U8: case TY_I8: return 8;
    case TY_I16: case TY_U16: return 16;
    case TY_I32: case TY_U32: return 32;
    default: return 64; /* int, i64, u64, clong, culong */
    }
}

static bool type_unsigned_int(const Type *t) {
    switch (t->kind) {
    case TY_BYTE: case TY_U8: case TY_U16: case TY_U32: case TY_U64: case TY_CULONG:
        return true;
    default: return false;
    }
}

/* Injective, C-safe mangling of a concrete type, for generic-instance names. */
static void mangle_into(SBuf *sb, Type *t) {
    switch (t->kind) {
    case TY_VOID: sb_printf(sb, "void"); return;
    case TY_INT: case TY_I64: sb_printf(sb, "int"); return;
    case TY_FLOAT: case TY_F64: sb_printf(sb, "flt"); return;
    case TY_BOOL: sb_printf(sb, "bool"); return;
    case TY_BYTE: case TY_U8: sb_printf(sb, "byte"); return;
    case TY_I8: sb_printf(sb, "i8"); return;
    case TY_I16: sb_printf(sb, "i16"); return;
    case TY_I32: sb_printf(sb, "i32"); return;
    case TY_U16: sb_printf(sb, "u16"); return;
    case TY_U32: sb_printf(sb, "u32"); return;
    case TY_U64: sb_printf(sb, "u64"); return;
    case TY_CLONG: sb_printf(sb, "cl"); return;
    case TY_CULONG: sb_printf(sb, "cul"); return;
    case TY_F32: sb_printf(sb, "f32"); return;
    case TY_STRING: sb_printf(sb, "str"); return;
    case TY_CSTRING: sb_printf(sb, "cstr"); return;
    case TY_RAWPTR: case TY_NULL: sb_printf(sb, "ptr"); return;
    case TY_ARRAY: sb_printf(sb, "arr_"); mangle_into(sb, t->elem); sb_printf(sb, "_E"); return;
    case TY_MAP: sb_printf(sb, "map_"); mangle_into(sb, t->elem); sb_printf(sb, "_E"); return;
    case TY_FN:
        sb_printf(sb, "fn%d", t->nparams);
        for (int i = 0; i < t->nparams; i++) { sb_printf(sb, "_"); mangle_into(sb, t->params[i]); }
        sb_printf(sb, "_r_"); mangle_into(sb, t->ret); sb_printf(sb, "_E");
        return;
    case TY_ENUM: sb_printf(sb, "e_%s", t->edecl->name); return;
    case TY_STRUCT: {
        StructDecl *sd = t->sdecl;
        if (sd->generic_origin) {
            sb_printf(sb, "%s_%s_I", sd->generic_origin->module->name, sd->generic_origin->name);
            for (int i = 0; i < sd->generic_origin->ntyparams; i++) { sb_printf(sb, "_"); mangle_into(sb, sd->type_args[i]); }
            sb_printf(sb, "_E");
        } else sb_printf(sb, "%s_%s", sd->module->name, sd->name);
        return;
    }
    case TY_CLASS: {
        ClassDecl *cd = t->cdecl;
        if (cd->generic_origin) {
            sb_printf(sb, "%s_%s_I", cd->generic_origin->module->name, cd->generic_origin->name);
            for (int i = 0; i < cd->generic_origin->ntyparams; i++) { sb_printf(sb, "_"); mangle_into(sb, cd->type_args[i]); }
            sb_printf(sb, "_E");
        } else sb_printf(sb, "%s_%s", cd->module->name, cd->name);
        return;
    }
    case TY_NAMED: case TY_TYPARAM: break;
    }
    fatal("internal: cannot mangle unresolved type");
}

/* "__<argmangle>_<argmangle>..." suffix for a generic instance. */
static const char *inst_suffix(Type **args, int n) {
    SBuf sb; sb_init(&sb);
    sb_printf(&sb, "__");
    for (int i = 0; i < n; i++) { if (i) sb_printf(&sb, "_"); mangle_into(&sb, args[i]); }
    return arena_strdup(&g_arena, sb.data);
}

static const char *struct_cname(StructDecl *sd) {
    if (sd->is_extern) return sd->name;
    if (sd->generic_origin) {
        if (!sd->cname)
            sd->cname = arena_printf(&g_arena, "v_%s_%s%s", sd->generic_origin->module->name,
                                     sd->generic_origin->name,
                                     inst_suffix(sd->type_args, sd->generic_origin->ntyparams));
        return sd->cname;
    }
    return arena_printf(&g_arena, "v_%s_%s", sd->module->name, sd->name);
}

static const char *class_cname(ClassDecl *cd) {
    if (cd->generic_origin) {
        if (!cd->cname)
            cd->cname = arena_printf(&g_arena, "v_%s_%s%s", cd->generic_origin->module->name,
                                     cd->generic_origin->name,
                                     inst_suffix(cd->type_args, cd->generic_origin->ntyparams));
        return cd->cname;
    }
    return arena_printf(&g_arena, "v_%s_%s", cd->module->name, cd->name);
}

static const char *c_type(Type *t) {
    switch (t->kind) {
    case TY_VOID: return "void";
    case TY_INT: case TY_I64: return "int64_t";
    case TY_FLOAT: case TY_F64: return "double";
    case TY_BOOL: return "bool";
    case TY_BYTE: case TY_U8: return "uint8_t";
    case TY_I8: return "int8_t";
    case TY_I16: return "int16_t";
    case TY_I32: return "int32_t";
    case TY_U16: return "uint16_t";
    case TY_U32: return "uint32_t";
    case TY_U64: return "uint64_t";
    case TY_CLONG: return "long";
    case TY_CULONG: return "unsigned long";
    case TY_F32: return "float";
    case TY_STRING: return "VtString*";
    case TY_CSTRING: return "const char*";
    case TY_RAWPTR: case TY_NULL: return "void*";
    case TY_ARRAY: return "VtArray*";
    case TY_MAP: return "VtMap*";
    case TY_FN: return "VtClosure*";
    case TY_ENUM: return "int64_t";   /* an enum is an int at runtime */
    case TY_STRUCT: return struct_cname(t->sdecl);
    case TY_CLASS: return arena_printf(&g_arena, "%s*", class_cname(t->cdecl));
    case TY_NAMED: case TY_TYPARAM: break;
    }
    fatal("internal: unresolved type in emitter");
    return NULL;
}

static const char *fn_cname(FnDecl *fd) {
    /* extern fns get a private C identifier aliased to the real symbol via
       __asm__, so system headers can never clash with our declaration */
    if (fd->is_extern) return arena_printf(&g_arena, "vx_%s", fd->name);
    /* Use the owner's cname (instance-aware) so methods of a generic instance
       get its unique mangled prefix; identical output for non-generic owners. */
    if (fd->owner)
        return arena_printf(&g_arena, "%s_%s", class_cname(fd->owner), fd->name);
    if (fd->sowner)
        return arena_printf(&g_arena, "%s_%s", struct_cname(fd->sowner), fd->name);
    if (fd->generic_origin)
        return arena_printf(&g_arena, "v_%s_%s%s", fd->generic_origin->module->name,
                            fd->generic_origin->name,
                            inst_suffix(fd->type_args, fd->generic_origin->ntyparams));
    return arena_printf(&g_arena, "v_%s_%s", fd->module->name, fd->name);
}

static const char *c_escape(const char *s, size_t n) {
    SBuf sb;
    sb_init(&sb);
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c == '"' || c == '\\') sb_printf(&sb, "\\%c", c);
        else if (c >= 32 && c < 127) sb_putc(&sb, (char)c);
        else sb_printf(&sb, "\\%03o", c);
    }
    char *out = arena_strdup(&g_arena, sb.data);
    sb_free(&sb);
    return out;
}

/* ---------------- emitter state ---------------- */

typedef struct EScope {
    const char **names;
    int n, cap;
    bool is_loop;
    /* A C `switch` captures `break`, but in Vyto `break` always means the
       enclosing loop. When a break has to cross a switch scope it becomes a
       goto, and the loop it targets grows a label. */
    bool is_switch;
    int loop_id;
    bool needs_label;
    struct EScope *parent;
} EScope;

typedef struct Em {
    Module *mod;
    char *argseq;   /* a call's arguments stored in order, "t0 = a(), t1 = b()": wraps the call (args_list) */
    SBuf *out;      /* function body */
    SBuf *pre;      /* declarations at top of function */
    SBuf *aux;      /* module-level helpers (arrows, wrappers), shared */
    FnDecl *fn;
    ClassDecl *cls;
    int tempc;
    int indent;
    const char **stmt_temps; /* owned temps awaiting release at stmt end */
    int nstmt, stmtcap;
    int loopc;      /* ids for break-target labels */
    EScope *scope;
} Em;

static void ind(Em *em);
static void epush(Em *em, bool is_loop);

/* A loop scope carries an id so a `break` that has to cross a switch can jump
   to a label after the loop. The label is only emitted if something asked. */
static EScope *loop_begin(Em *em) {
    epush(em, true);
    em->scope->loop_id = ++em->loopc;
    return em->scope;
}

/* The scope is arena-allocated, so it is still readable after epop. */
static void loop_end(Em *em, EScope *ls) {
    if (ls->needs_label) { ind(em); sb_printf(em->out, "_lb%d: ;\n", ls->loop_id); }
}

static void ind(Em *em) {
    for (int i = 0; i < em->indent; i++) sb_puts(em->out, "    ");
}

static void epush(Em *em, bool is_loop) {
    EScope *s = NEW(EScope);
    s->parent = em->scope;
    s->is_loop = is_loop;
    em->scope = s;
}

static void ereg(Em *em, const char *cname, Type *t) {
    if (!type_is_ref(t)) return;
    EScope *s = em->scope;
    if (s->n == s->cap) {
        int nc = s->cap ? s->cap * 2 : 4;
        const char **nn = arena_alloc(&g_arena, sizeof(char *) * (size_t)nc);
        memcpy(nn, s->names, sizeof(char *) * (size_t)s->n);
        s->names = nn;
        s->cap = nc;
    }
    s->names[s->n++] = cname;
}

static void escope_release(Em *em, EScope *s) {
    for (int i = s->n - 1; i >= 0; i--) {
        ind(em);
        sb_printf(em->out, "VT_RELEASE(%s);\n", s->names[i]);
    }
}

static void epop(Em *em) {
    escope_release(em, em->scope);
    em->scope = em->scope->parent;
}

static const char *newtemp(Em *em, Type *t, bool owned) {
    const char *name = arena_printf(&g_arena, "_t%d", em->tempc++);
    if (type_is_ref(t) || t->kind == TY_CSTRING || t->kind == TY_RAWPTR)
        sb_printf(em->pre, "    %s %s = 0;\n", c_type(t), name);
    else
        sb_printf(em->pre, "    %s %s;\n", c_type(t), name);
    if (owned) {
        if (em->nstmt == em->stmtcap) {
            int nc = em->stmtcap ? em->stmtcap * 2 : 8;
            const char **nn = arena_alloc(&g_arena, sizeof(char *) * (size_t)nc);
            memcpy(nn, em->stmt_temps, sizeof(char *) * (size_t)em->nstmt);
            em->stmt_temps = nn;
            em->stmtcap = nc;
        }
        em->stmt_temps[em->nstmt++] = name;
    }
    return name;
}

static void flush_temps(Em *em, int wm, bool emit_code) {
    if (emit_code)
        for (int i = em->nstmt - 1; i >= wm; i--) {
            ind(em);
            sb_printf(em->out, "VT_RELEASE(%s);\n", em->stmt_temps[i]);
        }
    em->nstmt = wm;
}

/* Ref-typed params arrive borrowed from the caller. If the body assigns to
   one, the assignment releases the old value — so take a defensive +1 on
   entry and register it for release on every exit path. Without this,
   assigning to a ref param frees the caller's reference (use-after-free). */
static void retain_assigned_params(Em *em, FnDecl *fd) {
    for (int i = 0; i < fd->nparams; i++) {
        Local *l = fd->params[i].local;
        if (l && l->assigned && type_is_ref(l->type)) {
            ind(em);
            sb_printf(em->out, "vt_retain(%s);\n", l->cname);
            ereg(em, l->cname, l->type);
        }
    }
}

/* ---------------- expressions ---------------- */

static char *ex(Em *em, Expr *e, bool *fresh);

/* Can evaluating `e` run code: a call (a function, a method, a closure, a
   constructor), an assignment, or a to-string of an object? */
static bool ex_runs_code(Expr *e) {
    if (!e) return false;
    switch (e->kind) {
    case EX_CALL: case EX_NEW: case EX_ASSIGN: return true;
    case EX_ARROW: return false;
    case EX_STRCONV:
        if (e->lhs && e->lhs->type && type_is_ref(e->lhs->type) && e->lhs->type->kind != TY_STRING) return true;
        break;
    default: break;
    }
    if (ex_runs_code(e->lhs) || ex_runs_code(e->rhs)) return true;
    for (int i = 0; i < e->nargs; i++)
        if (ex_runs_code(e->args[i])) return true;
    return false;
}

/* Is `e` a value no call can change: a literal, `this`, or a local read
   (a closure captures by value, so a callee cannot reach the caller's local). */
static bool ex_settled(Expr *e) {
    switch (e->kind) {
    case EX_INT: case EX_FLOAT: case EX_STR: case EX_BOOL: case EX_NULL: case EX_THIS: return true;
    case EX_IDENT: return e->local != NULL || e->ref == REF_CONST || e->ref == REF_GLOBAL_FN;
    default: return false;
    }
}

/* An expression that reads temp `t`, holding a value of type `t`: what a
   builtin reads in place of an argument stored first (builtin_in_order). */
static Expr *temp_ref(const char *t, Type *ty, Loc loc) {
    Local *l = NEW(Local);
    l->name = t;
    l->cname = t;
    l->type = ty;
    Expr *x = NEW(Expr);
    x->kind = EX_IDENT;
    x->ref = REF_LOCAL;
    x->local = l;
    x->type = ty;
    x->loc = loc;
    return x;
}

/* A builtin's receiver and arguments, left to right. Each builtin case
   emits its own C call, whose argument order C leaves open, so when the
   order could show (one of them runs code and another is not settled), the
   receiver when it runs code, then each argument that is not settled, is
   stored in a temp in order through em->argseq (the call is wrapped in it,
   see EX_CALL), and the case reads the temps. A closure literal stays in
   place: some builtins inline it. Returns the arguments to use; `*recv` may
   be replaced too. */
static Expr **builtin_in_order(Em *em, Expr *e, Expr **recv);

/* Would C's choice of operand order change what `e` computes? */
static bool bin_order_shows(Expr *e) {
    return (ex_runs_code(e->rhs) && !ex_settled(e->lhs)) ||
           (ex_runs_code(e->lhs) && !ex_settled(e->rhs));
}
static void emit_arrow_defs(Em *em, Expr *e);
static void emit_stmt(Em *em, Stmt *s);
static void emit_stmts(Em *em, Stmt **body, int n);

/* borrowed value: fresh results are spilled to an owned temp released at stmt end */
static char *ex_b(Em *em, Expr *e) {
    bool fresh = false;
    char *f = ex(em, e, &fresh);
    if (fresh && type_is_ref(e->type)) {
        const char *t = newtemp(em, e->type, true);
        return arena_printf(&g_arena, "(%s = %s)", t, f);
    }
    return f;
}

/* Wrap a reference in a debug-build null check before it is dereferenced.
   Compiled away under --release, exactly like the arithmetic and bounds checks.
   `what` names the operation for the panic message. */
static char *guard_ptr(char *frag, Type *t, const char *what, Loc loc) {
    if (!g_checks || !t || !type_is_ref(t)) return frag;
    return arena_printf(&g_arena, "vt_ck_ptr(%s, \"%s\", \"%s\", %d)", frag, what,
                        c_escape(loc.file, strlen(loc.file)), loc.line);
}

/* Null-check the receiver of a builtin method. The runtime helpers dereference
   it immediately, so without this a null receiver faults inside the runtime
   with nothing naming the call site. Unlike guard_ptr this is NOT gated on
   g_checks: a null receiver is a program bug at any optimisation level, and the
   check is one predicted-not-taken compare on an already-loaded pointer. */
static char *guard_recv(Em *em, Expr *recv, const char *what, Loc loc) {
    char *f = ex_b(em, recv);
    if (!recv->type || !type_is_ref(recv->type)) return f;
    /* cast back: vt_ck_recv is typeless so one helper covers every receiver */
    return arena_printf(&g_arena, "((%s)vt_ck_recv(%s, \"%s\", \"%s\", %d))",
                        c_type(recv->type), f, what,
                        c_escape(loc.file, strlen(loc.file)), loc.line);
}

static char *cast_to(char *frag, Type *from, Type *to) {
    if (!to || !from) return frag;
    if (from->kind == TY_CLASS && to->kind == TY_CLASS && from->cdecl != to->cdecl)
        return arena_printf(&g_arena, "((%s)(%s))", c_type(to), frag);
    return frag;
}

/* borrowed value cast to destination type (args, reads into typed slots) */
static char *ex_v(Em *em, Expr *e, Type *target) {
    return cast_to(ex_b(em, e), e->type, target);
}

/* owned (+1) value, NOT registered for release: caller consumes it */
static char *ex_o(Em *em, Expr *e, Type *target) {
    if (!type_is_ref(e->type)) return ex_v(em, e, target);
    bool fresh = false;
    char *f = ex(em, e, &fresh);
    if (!fresh)
        f = arena_printf(&g_arena, "((%s)vt_retain(%s))", c_type(e->type), f);
    return cast_to(f, e->type, target);
}

static char *args_list(Em *em, Expr **args, int n, Param *params, Type **ptypes) {
    SBuf sb;
    sb_init(&sb);
    /* Arguments evaluate left to right. C leaves their order unspecified (gcc
       goes right to left, clang left to right), so when it could show, each
       is stored in a temp in order, and the call is wrapped in the comma
       expression held in em->argseq (call_in_order). */
    bool ordered = false;
    for (int i = 0; i < n && !ordered; i++) {
        if (!ex_runs_code(args[i])) continue;
        for (int j = 0; j < n; j++)
            if (j != i && !ex_settled(args[j])) ordered = true;
    }
    for (int i = 0; i < n; i++) {
        if (i) sb_puts(&sb, ", ");
        Type *pt = params ? params[i].type : (ptypes ? ptypes[i] : NULL);
        char *v = ex_v(em, args[i], pt);
        if (ordered) {
            const char *t = newtemp(em, pt ? pt : args[i]->type, false);
            char *set = arena_printf(&g_arena, "%s = %s", t, v);
            em->argseq = em->argseq ? arena_printf(&g_arena, "%s, %s", em->argseq, set) : set;
            v = (char *)t;
        }
        sb_puts(&sb, v);
    }
    char *out = arena_strdup(&g_arena, sb.data);
    sb_free(&sb);
    return out;
}

static char *fnptr_sig(Type *ret, const char *self_ct, Type **params, int nparams,
                       Param *pparams) {
    SBuf sb;
    sb_init(&sb);
    sb_printf(&sb, "%s (*)(%s", c_type(ret), self_ct);
    for (int i = 0; i < nparams; i++)
        sb_printf(&sb, ", %s", c_type(pparams ? pparams[i].type : params[i]));
    sb_puts(&sb, ")");
    char *out = arena_strdup(&g_arena, sb.data);
    sb_free(&sb);
    return out;
}

static char *bits_of(Em *em, Expr *e, Type *t) {
    char *v = ex_v(em, e, t);
    if (type_is_ref(t)) return arena_printf(&g_arena, "((uint64_t)(uintptr_t)%s)", v);
    /* f32 stores raw float bits in the low 32, so vt_map_values (elem_size 4)
       copies a valid float; double bits truncated to 4 bytes would be garbage */
    if (t->kind == TY_F32) return arena_printf(&g_arena, "vt_f32bits(%s)", v);
    if (type_is_float(t)) return arena_printf(&g_arena, "vt_f64bits(%s)", v);
    return arena_printf(&g_arena, "((uint64_t)(%s))", v);
}

static char *unbits(char *frag, Type *t) {
    if (type_is_ref(t))
        return arena_printf(&g_arena, "((%s)(uintptr_t)%s)", c_type(t), frag);
    if (t->kind == TY_F32) return arena_printf(&g_arena, "vt_bits2f32(%s)", frag);
    if (type_is_float(t)) return arena_printf(&g_arena, "vt_bits2f64(%s)", frag);
    return arena_printf(&g_arena, "((%s)%s)", c_type(t), frag);
}

static char *strconv_frag(Em *em, Expr *inner) {
    Type *t = inner->type;
    if (t->kind == TY_STRING) return ex_b(em, inner); /* callers wrap only non-strings */
    char *v = ex_v(em, inner, NULL);
    if (t->kind == TY_CSTRING) return arena_printf(&g_arena, "vt_str_from_cstr(%s)", v);
    if (type_is_float(t)) return arena_printf(&g_arena, "vt_str_from_float(%s)", v);
    if (t->kind == TY_BOOL) return arena_printf(&g_arena, "vt_str_from_bool(%s)", v);
    return arena_printf(&g_arena, "vt_str_from_int((int64_t)(%s))", v);
}

/* Higher-order array methods: emit a monomorphized static helper into em->aux
   (one per call site, types T/U baked in) that loops and applies the closure,
   then return a call to it. Mirrors the cthunk aux pattern. */
static char *emit_hof(Em *em, Expr *e, Expr *recv, bool *fresh) {
    Expr **a = e->args;
    Type *et = recv->type->elem;
    const char *T = c_type(et);
    int id = ++em->mod->arrow_counter;
    SBuf *ax = em->aux;
    const char *esc = c_escape(e->loc.file, strlen(e->loc.file));
    int line = e->loc.line;
    Expr *fn = e->builtin == B_ARR_REDUCE ? a[1] : a[0];
    Type *ft = fn->type;
    char *sig = fnptr_sig(ft->ret, "VtObj*", ft->params, ft->nparams, NULL);
    /* the emitted loops deref src->len, so null-check the receiver at the call
       site (panics with a source location, like push/pop) */
    char *rv = arena_printf(&g_arena, "vt_arr_nn(%s, \"%s\", %d)", ex_b(em, recv), esc, line);

    /* Every loop below is `for (i = 0; i < src->len; i++)` with the element
       load immediately after the condition, so i is in bounds by construction
       and the element read needs no per-iteration bounds check — the same
       argument ST_FOR_EACH already makes (see the raw-slot read there).
       src->data and src->len are re-read every iteration, so a closure that
       grows or clears the array underneath the loop stays correct: the loop
       simply sees the new length. Verified for both directions.
       vt_arr_nn above has already rejected a null receiver. */

    switch ((BuiltinKind)e->builtin) {
    case B_ARR_MAP: {
        const char *U = c_type(ft->ret);
        bool uref = type_is_ref(ft->ret);
        sb_printf(ax,
            "static VtArray* __vt_hof%d(VtArray* src, VtClosure* f) {\n"
            "    VtArray* dst = vt_arr_new((int32_t)sizeof(%s), %s);\n"
            "    for (int64_t i = 0; i < src->len; i++) {\n"
            "        %s e = ((%s*)src->data)[i];\n"
            "        %s r = ((%s)f->fn)(f->env, e);\n"
            "        vt_arr_push(dst, &r);\n%s"
            "    }\n    return dst;\n}\n",
            id, U, uref ? "true" : "false", T, T, U, sig,
            uref ? "        vt_release(r);\n" : "");
        *fresh = true;
        return arena_printf(&g_arena, "__vt_hof%d(%s, %s)", id, rv, ex_b(em, fn));
    }
    case B_ARR_FILTER: {
        bool tref = type_is_ref(et);
        sb_printf(ax,
            "static VtArray* __vt_hof%d(VtArray* src, VtClosure* f) {\n"
            "    VtArray* dst = vt_arr_new((int32_t)sizeof(%s), %s);\n"
            "    for (int64_t i = 0; i < src->len; i++) {\n"
            "        %s e = ((%s*)src->data)[i];\n"
            "        if (((%s)f->fn)(f->env, e)) vt_arr_push(dst, &e);\n"
            "    }\n    return dst;\n}\n",
            id, T, tref ? "true" : "false", T, T, sig);
        *fresh = true;
        return arena_printf(&g_arena, "__vt_hof%d(%s, %s)", id, rv, ex_b(em, fn));
    }
    case B_ARR_REDUCE: {
        const char *U = c_type(ft->ret);
        bool uref = type_is_ref(ft->ret);
        sb_printf(ax,
            "static %s __vt_hof%d(VtArray* src, %s acc, VtClosure* f) {\n%s"
            "    for (int64_t i = 0; i < src->len; i++) {\n"
            "        %s e = ((%s*)src->data)[i];\n"
            "        %s nv = ((%s)f->fn)(f->env, acc, e);\n%s"
            "        acc = nv;\n"
            "    }\n    return acc;\n}\n",
            U, id, U, uref ? arena_printf(&g_arena, "    acc = (%s)vt_retain(acc);\n", U) : "",
            T, T, U, sig, uref ? "        vt_release(acc);\n" : "");
        *fresh = uref;
        return arena_printf(&g_arena, "__vt_hof%d(%s, %s, %s)", id, rv,
                            ex_v(em, a[0], ft->ret), ex_b(em, fn));
    }
    case B_ARR_EACH:
        sb_printf(ax,
            "static void __vt_hof%d(VtArray* src, VtClosure* f) {\n"
            "    for (int64_t i = 0; i < src->len; i++) {\n"
            "        %s e = ((%s*)src->data)[i];\n"
            "        ((%s)f->fn)(f->env, e);\n"
            "    }\n}\n",
            id, T, T, sig);
        *fresh = false;
        return arena_printf(&g_arena, "__vt_hof%d(%s, %s)", id, rv, ex_b(em, fn));
    case B_ARR_FIND_INDEX:
    case B_ARR_ANY:
    case B_ARR_ALL: {
        const char *ret_t = e->builtin == B_ARR_FIND_INDEX ? "int64_t" : "bool";
        const char *test = e->builtin == B_ARR_FIND_INDEX ? "if (((%s)f->fn)(f->env, e)) return i;\n"
                           : e->builtin == B_ARR_ANY ? "if (((%s)f->fn)(f->env, e)) return true;\n"
                           : "if (!((%s)f->fn)(f->env, e)) return false;\n";
        const char *dflt = e->builtin == B_ARR_FIND_INDEX ? "    return -1;\n"
                           : e->builtin == B_ARR_ANY ? "    return false;\n" : "    return true;\n";
        char *testln = arena_printf(&g_arena, test, sig);
        sb_printf(ax,
            "static %s __vt_hof%d(VtArray* src, VtClosure* f) {\n"
            "    for (int64_t i = 0; i < src->len; i++) {\n"
            "        %s e = ((%s*)src->data)[i];\n"
            "        %s"
            "    }\n%s}\n",
            ret_t, id, T, T, testln, dflt);
        *fresh = false;
        return arena_printf(&g_arena, "__vt_hof%d(%s, %s)", id, rv, ex_b(em, fn));
    }
    case B_ARR_SORT:
        /* Stable O(n log n), via vt_arr_msort in the runtime. This used to be an
           inline insertion sort — stable and correct, but O(n^2), which made
           `arr.sort` unusable past a few thousand elements. The comparator is
           wrapped in a shim that types the two raw element pointers, so the
           runtime stays generic over elem_size. */
        sb_printf(ax,
            "static int64_t __vt_cmp%d(void* env, const void* x, const void* y) {\n"
            "    VtClosure* f = (VtClosure*)env;\n"
            "    return (int64_t)((%s)f->fn)(f->env, *(%s*)x, *(%s*)y);\n"
            "}\n"
            "static void __vt_hof%d(VtArray* src, VtClosure* f) {\n"
            "    vt_arr_msort(src, __vt_cmp%d, f);\n"
            "}\n",
            id, sig, T, T, id, id);
        *fresh = false;
        return arena_printf(&g_arena, "__vt_hof%d(%s, %s)", id, rv, ex_b(em, fn));
    default:
        fatal_at(e->loc, "internal: bad hof builtin");
        return NULL;
    }
}

static bool order_keeps(Expr *x) { return ex_settled(x) || x->kind == EX_ARROW; }

static Expr **builtin_in_order(Em *em, Expr *e, Expr **recv) {
    int n = e->nargs;
    Expr *r = *recv;
    /* the operands in order: the receiver (if any), then the arguments */
    Expr *ops[64];
    int k = 0;
    if (r) ops[k++] = r;
    for (int i = 0; i < n && k < 64; i++) ops[k++] = e->args[i];
    bool shows = false;
    for (int i = 0; i < k && !shows; i++) {
        if (!ex_runs_code(ops[i])) continue;
        for (int j = 0; j < k; j++)
            if (j != i && !order_keeps(ops[j])) shows = true;
    }
    if (!shows) return e->args;
    bool code = r && ex_runs_code(r);
    if (r && code) {
        const char *t = newtemp(em, r->type, false);
        char *set = arena_printf(&g_arena, "%s = %s", t, ex_b(em, r));
        em->argseq = em->argseq ? arena_printf(&g_arena, "%s, %s", em->argseq, set) : set;
        *recv = temp_ref(t, r->type, r->loc);
    }
    Expr **out = arena_alloc(&g_arena, sizeof(Expr *) * (size_t)(n ? n : 1));
    for (int i = 0; i < n; i++) {
        Expr *x = e->args[i];
        out[i] = x;
        if (order_keeps(x)) continue;
        const char *t = newtemp(em, x->type, false);
        char *set = arena_printf(&g_arena, "%s = %s", t, ex_b(em, x));
        em->argseq = em->argseq ? arena_printf(&g_arena, "%s, %s", em->argseq, set) : set;
        out[i] = temp_ref(t, x->type, x->loc);
    }
    return out;
}

static char *emit_call(Em *em, Expr *e, bool *fresh) {
    *fresh = type_is_ref(e->type);

    if (e->is_super_call && e->method) {
        /* super.<method>(...): a direct call to the base implementation, never
           through the vtable — dispatching virtually here would land back in
           the override that is asking for it. The checker resolved which one. */
        FnDecl *m = e->method;
        return arena_printf(&g_arena, "%s((%s*)self%s%s)", fn_cname(m), class_cname(m->owner),
                            e->nargs ? ", " : "", args_list(em, e->args, e->nargs, m->params, NULL));
    }

    if (e->is_super_call) {
        FnDecl *pc = NULL;
        for (ClassDecl *k = e->cls; k && !pc; k = k->parent) pc = k->ctor;
        *fresh = false;
        if (!pc) return arena_strdup(&g_arena, "(void)0");
        return arena_printf(&g_arena, "%s((%s*)self%s%s)", fn_cname(pc), class_cname(pc->owner),
                            e->nargs ? ", " : "", args_list(em, e->args, e->nargs, pc->params, NULL));
    }

    if (e->ref == REF_BUILTIN) {
        Expr *recv = e->lhs && e->lhs->kind == EX_MEMBER ? e->lhs->lhs : NULL;
        Expr **a = builtin_in_order(em, e, &recv);
        switch ((BuiltinKind)e->builtin) {
        case B_ENUM_NAME: {
            /* One lookup function per enum, written into aux on first use, so an
               enum whose name is never asked for costs nothing in the binary.
               The strings are immortal (rc = -1), so the result is borrowed and
               there is nothing to release. */
            EnumDecl *ed = recv->type->edecl;
            if (!ed->name_tbl_emitted) {
                ed->name_tbl_emitted = true;
                SBuf *ax = em->aux;
                sb_printf(ax, "static VtString* v_enm_%s_%s_name(int64_t v) {\n",
                          ed->module->name, ed->name);
                sb_printf(ax, "    static VtString* _n[%d];\n", ed->nvariants);
                sb_printf(ax, "    switch (v) {\n");
                for (int i = 0; i < ed->nvariants; i++) {
                    /* a `= "text"` variant serializes as its string, not its
                       identifier; parse() reads the same table back */
                    const char *vn = ed->variants[i].text ? ed->variants[i].text
                                                          : ed->variants[i].name;
                    int vl = ed->variants[i].text ? ed->variants[i].textlen
                                                  : (int)strlen(ed->variants[i].name);
                    sb_printf(ax, "    case %lldLL: return _n[%d] ? _n[%d] "
                                  ": (_n[%d] = vt_str_immortal(\"%s\", %d));\n",
                              (long long)ed->variants[i].value, i, i, i,
                              c_escape(vn, (size_t)vl), vl);
                }
                sb_printf(ax, "    }\n");
                /* Unreachable for a value that came from a variant; a value cast
                   in from an int in a release build can land here. */
                sb_printf(ax, "    return vt_str_immortal(\"?\", 1);\n}\n");
            }
            *fresh = false;   /* immortal: borrowed, nothing to release */
            return arena_printf(&g_arena, "v_enm_%s_%s_name(%s)",
                                ed->module->name, ed->name, ex_b(em, recv));
        }
        case B_ENUM_PARSE:
        case B_ENUM_HAS: {
            /* The reverse of the name table, and emitted on the same terms: one
               function per enum, written into aux on first use, shared by every
               parse() and has() site. Returns the variant's value, or `found`
               = 0 when the name matches nothing — the value cannot itself carry
               "missing", since a sparse enum may legitimately contain -1. */
            EnumDecl *ed = e->edecl;
            if (!ed->find_tbl_emitted) {
                ed->find_tbl_emitted = true;
                SBuf *ax = em->aux;
                sb_printf(ax, "static int64_t v_enm_%s_%s_find(VtString* s, int64_t* found) {\n",
                          ed->module->name, ed->name);
                sb_printf(ax, "    const char* d = s ? s->data : \"\";\n");
                sb_printf(ax, "    int64_t n = s ? s->len : 0;\n");
                sb_printf(ax, "    *found = 1;\n");
                for (int i = 0; i < ed->nvariants; i++) {
                    /* matches whatever .name() produced: the string if the
                       variant declared one, else its identifier */
                    const char *vn = ed->variants[i].text ? ed->variants[i].text
                                                          : ed->variants[i].name;
                    int vl = ed->variants[i].text ? ed->variants[i].textlen
                                                  : (int)strlen(ed->variants[i].name);
                    /* Length first, so the memcmp only runs on a real candidate. */
                    sb_printf(ax, "    if (n == %d && !memcmp(d, \"%s\", %d)) return %lldLL;\n",
                              vl, c_escape(vn, (size_t)vl), vl,
                              (long long)ed->variants[i].value);
                }
                sb_printf(ax, "    *found = 0;\n    return 0;\n}\n");
            }
            *fresh = false;   /* an int either way; nothing to release */
            const char *sarg = ex_b(em, a[0]);
            /* The found flag has no Vyto type to hand newtemp, so declare it
               directly in the same statement prologue newtemp writes to. */
            const char *fv = arena_printf(&g_arena, "_t%d", em->tempc++);
            sb_printf(em->pre, "    int64_t %s;\n", fv);
            if (e->builtin == B_ENUM_HAS)
                return arena_printf(&g_arena,
                                    "(v_enm_%s_%s_find(%s, &%s), %s != 0)",
                                    ed->module->name, ed->name, sarg, fv, fv);
            /* parse(): a miss panics — see vt_enum_parse_fail. The argument is
               named twice (the lookup, then the message), so bind it to a temp
               first rather than evaluating a call expression twice. Borrowed:
               the argument outlives this expression at its own site. */
            const char *sv = newtemp(em, a[0]->type, false);
            const char *rv = newtemp(em, e->type, false);
            return arena_printf(&g_arena,
                                "(%s = %s, %s = v_enm_%s_%s_find(%s, &%s), %s ? %s "
                                ": vt_enum_parse_fail(%s, \"%s\", \"%s\", %d))",
                                sv, sarg, rv, ed->module->name, ed->name, sv, fv, fv, rv,
                                sv, ed->name,
                                c_escape(e->loc.file, strlen(e->loc.file)), e->loc.line);
        }
        case B_PRINT:
            *fresh = false;
            return arena_printf(&g_arena, "vt_print(%s)", ex_b(em, a[0]));
        case B_PANIC:
            *fresh = false;
            return arena_printf(&g_arena, "vt_panic(\"%s\", %d, %s)",
                                c_escape(e->loc.file, strlen(e->loc.file)), e->loc.line,
                                ex_b(em, a[0]));
        case B_STR:
            /* str() on something already a string is a no-op conversion that
               hands back the *same* pointer. Claiming it fresh makes the caller
               release a reference it never took — a borrowed field read then
               dies while its owner still points at it. Propagate the inner
               freshness instead, exactly as the implicit EX_STRCONV does. */
            if (a[0]->type->kind == TY_STRING) return ex(em, a[0], fresh);
            *fresh = true;
            return strconv_frag(em, a[0]);
        case B_PUSH: {
            Type *et = recv->type->elem;
            const char *tv = newtemp(em, et, false); /* not released: the array owns it */
            *fresh = false;
            /* Inline fast path: vt_arr_push_slot returns the new element's
               slot (len already bumped) and the typed store happens here, so
               the scale is a constant and the common case makes no call. The
               value is still spilled to `tv` FIRST, before the receiver is
               evaluated (so a value expression that reads the array sees its
               old length). A
               ref element is retained on store, exactly as vt_arr_push did. */
            const char *ct = c_type(et);
            /* A ref element is taken OWNED (ex_o): a fresh value -- `new X()`,
               a concat, a call result -- moves straight into the slot, where
               it used to be retained by the store and then released at the
               end of the statement, two RC operations that cancel. A borrowed
               value is retained once by ex_o, as before. */
            if (type_is_ref(et))
                return arena_printf(&g_arena,
                                    "(%s = %s, (void)(*(%s*)vt_arr_push_slot(%s, sizeof(%s), \"%s\", %d) = %s))",
                                    tv, ex_o(em, a[0], et), ct, ex_b(em, recv), ct,
                                    c_escape(e->loc.file, strlen(e->loc.file)), e->loc.line, tv);
            return arena_printf(&g_arena,
                                "(%s = %s, (void)(*(%s*)vt_arr_push_slot(%s, sizeof(%s), \"%s\", %d) = %s))",
                                tv, ex_v(em, a[0], et), ct, ex_b(em, recv), ct,
                                c_escape(e->loc.file, strlen(e->loc.file)), e->loc.line, tv);
        }
        case B_POP: {
            Type *et = recv->type->elem;
            const char *tv = newtemp(em, et, false); /* ownership transfers to consumer */
            *fresh = type_is_ref(et);
            return arena_printf(&g_arena, "(vt_arr_pop(%s, &%s, \"%s\", %d), %s)", ex_b(em, recv),
                                tv, c_escape(e->loc.file, strlen(e->loc.file)), e->loc.line, tv);
        }
        case B_MAP_SET:
            *fresh = false;
            return arena_printf(&g_arena, "vt_map_set(%s, %s, %s, \"%s\", %d)", ex_b(em, recv),
                                ex_b(em, a[0]), bits_of(em, a[1], recv->type->elem),
                                c_escape(e->loc.file, strlen(e->loc.file)), e->loc.line);
        case B_MAP_GET:
            *fresh = false; /* borrowed */
            return unbits(arena_printf(&g_arena, "vt_map_get(%s, %s, \"%s\", %d)", ex_b(em, recv),
                                       ex_b(em, a[0]), c_escape(e->loc.file, strlen(e->loc.file)),
                                       e->loc.line),
                          recv->type->elem);
        case B_MAP_HAS:
            *fresh = false;
            return arena_printf(&g_arena, "vt_map_has(%s, %s, \"%s\", %d)", ex_b(em, recv),
                                ex_b(em, a[0]), c_escape(e->loc.file, strlen(e->loc.file)),
                                e->loc.line);
        case B_MAP_REMOVE:
            *fresh = false;
            return arena_printf(&g_arena, "vt_map_remove(%s, %s, \"%s\", %d)", ex_b(em, recv),
                                ex_b(em, a[0]), c_escape(e->loc.file, strlen(e->loc.file)),
                                e->loc.line);
        case B_CSTR:
            *fresh = false;
            return arena_printf(&g_arena, "vt_str_cstr(%s)", ex_b(em, recv));
        case B_CTHUNK:
        case B_CTHUNK_LAST: {
            bool ud_first = e->builtin == B_CTHUNK;
            Type *ft = a[0]->type;
            int id = ++em->mod->arrow_counter;
            SBuf *ax = em->aux;
            sb_printf(ax, "static %s __vt_cthunk%d(", c_type(ft->ret), id);
            if (ud_first) sb_puts(ax, "void* _ud");
            for (int i = 0; i < ft->nparams; i++)
                sb_printf(ax, "%s%s a%d", (i || ud_first) ? ", " : "", c_type(ft->params[i]), i);
            if (!ud_first) sb_printf(ax, "%svoid* _ud", ft->nparams ? ", " : "");
            if (ud_first && ft->nparams == 0) { /* nothing more */ }
            sb_puts(ax, ") {\n    VtClosure* _c = (VtClosure*)_ud;\n    ");
            if (ft->ret->kind != TY_VOID) sb_puts(ax, "return ");
            sb_printf(ax, "((%s)_c->fn)(_c->env", fnptr_sig(ft->ret, "VtObj*", ft->params,
                                                            ft->nparams, NULL));
            for (int i = 0; i < ft->nparams; i++) sb_printf(ax, ", a%d", i);
            sb_puts(ax, ");\n}\n");
            *fresh = false;
            /* evaluate the closure expression for effect/validity, discard the value */
            char *cv = ex_b(em, a[0]);
            return arena_printf(&g_arena, "((void)(%s), (void*)__vt_cthunk%d)", cv, id);
        }
        case B_SLICE:
            *fresh = true;
            return arena_printf(&g_arena, "vt_str_slice(%s, %s, %s, \"%s\", %d)", ex_b(em, recv),
                                ex_b(em, a[0]), ex_b(em, a[1]),
                                c_escape(e->loc.file, strlen(e->loc.file)), e->loc.line);
        case B_READFILE:
            *fresh = true;
            return arena_printf(&g_arena, "vt_file_read(%s, \"%s\", %d)", ex_b(em, a[0]),
                                c_escape(e->loc.file, strlen(e->loc.file)), e->loc.line);
        case B_READLINES:
            *fresh = true;
            return arena_printf(&g_arena, "vt_file_lines(%s, \"%s\", %d)", ex_b(em, a[0]),
                                c_escape(e->loc.file, strlen(e->loc.file)), e->loc.line);
        case B_FILE_READ:
            *fresh = true;
            return arena_printf(&g_arena, "vt_file_read_soft(%s)", ex_b(em, a[0]));
        case B_FILE_LINES:
            *fresh = true;
            return arena_printf(&g_arena, "vt_file_lines_soft(%s)", ex_b(em, a[0]));
        case B_DIR_LIST:
            *fresh = true;
            return arena_printf(&g_arena, "vt_dir_list_soft(%s)", ex_b(em, a[0]));
        case B_LISTDIR:
            *fresh = true;
            return arena_printf(&g_arena, "vt_dir_list(%s, \"%s\", %d)", ex_b(em, a[0]),
                                c_escape(e->loc.file, strlen(e->loc.file)), e->loc.line);
        case B_ARGS:
            *fresh = true;
            return arena_printf(&g_arena, "vt_args()");
        case B_IS_RELEASE:
            /* a macro, not a constant: one emitted .c serves both modes, and
               the C compile line (-DVT_BUILD_RELEASE) says which it is */
            *fresh = false;
            return arena_printf(&g_arena, "VT_IS_RELEASE");
        case B_ISDIR:
            *fresh = false;
            return arena_printf(&g_arena, "vt_is_dir(%s)", ex_b(em, a[0]));
        case B_BYTE_COMP:
            *fresh = false;
            return arena_printf(&g_arena, "vt_byte_comp(%s, %s, %s, %s, %s, %s)",
                                ex_b(em, a[0]), ex_b(em, a[1]), ex_b(em, a[2]),
                                ex_b(em, a[3]), ex_b(em, a[4]), ex_b(em, a[5]));
        case B_WRITEFILE:
        case B_APPENDFILE:
            *fresh = false;
            return arena_printf(&g_arena, "vt_file_write(%s, %s, %s)", ex_b(em, a[0]),
                                ex_b(em, a[1]), e->builtin == B_APPENDFILE ? "true" : "false");
        case B_BYTES:
            *fresh = true;
            return arena_printf(&g_arena, "vt_arr_bytes(%s)", ex_b(em, a[0]));
        case B_STRBYTES:
            *fresh = true;
            if (e->nargs == 3)
                return arena_printf(&g_arena, "vt_strbytes(%s, %s, %s, \"%s\", %d)",
                                    ex_b(em, a[0]), ex_v(em, a[1], NULL), ex_v(em, a[2], NULL),
                                    c_escape(e->loc.file, strlen(e->loc.file)), e->loc.line);
            return arena_printf(&g_arena, "vt_strbytes(%s, 0, %s, \"%s\", %d)",
                                ex_b(em, a[0]), ex_v(em, a[1], NULL),
                                c_escape(e->loc.file, strlen(e->loc.file)), e->loc.line);
        /* ---- int methods ---- */
        case B_INT_ABS:
            return arena_printf(&g_arena, "vt_int_abs(%s, \"%s\", %d)", ex_b(em, recv),
                                c_escape(e->loc.file, strlen(e->loc.file)), e->loc.line);
        case B_INT_SIGN:
            return arena_printf(&g_arena, "vt_int_sign(%s)", ex_b(em, recv));
        case B_INT_MIN:
            return arena_printf(&g_arena, "vt_int_min(%s, %s)", ex_b(em, recv), ex_b(em, a[0]));
        case B_INT_MAX:
            return arena_printf(&g_arena, "vt_int_max(%s, %s)", ex_b(em, recv), ex_b(em, a[0]));
        case B_INT_POW:
            return arena_printf(&g_arena, "vt_int_pow(%s, %s, \"%s\", %d)", ex_b(em, recv),
                                ex_b(em, a[0]), c_escape(e->loc.file, strlen(e->loc.file)),
                                e->loc.line);
        case B_INT_GCD:
            return arena_printf(&g_arena, "vt_int_gcd(%s, %s, \"%s\", %d)", ex_b(em, recv),
                                ex_b(em, a[0]), c_escape(e->loc.file, strlen(e->loc.file)),
                                e->loc.line);
        case B_INT_CLAMP:
            return arena_printf(&g_arena, "vt_int_clamp(%s, %s, %s)", ex_b(em, recv),
                                ex_b(em, a[0]), ex_b(em, a[1]));
        case B_INT_TO_FLOAT:
            return arena_printf(&g_arena, "((double)(%s))", ex_b(em, recv));
        case B_INT_TO_STRING:
            *fresh = true;
            return arena_printf(&g_arena, "vt_str_from_int(%s)", ex_b(em, recv));
        /* ---- float methods ---- */
        case B_FLT_ABS:
            return arena_printf(&g_arena, "vt_flt_abs(%s)", ex_b(em, recv));
        case B_FLT_FLOOR:
            return arena_printf(&g_arena, "vt_flt_floor(%s)", ex_b(em, recv));
        case B_FLT_CEIL:
            return arena_printf(&g_arena, "vt_flt_ceil(%s)", ex_b(em, recv));
        case B_FLT_ROUND:
            return arena_printf(&g_arena, "vt_flt_round(%s)", ex_b(em, recv));
        case B_FLT_TRUNC:
            return arena_printf(&g_arena, "vt_flt_trunc(%s)", ex_b(em, recv));
        case B_FLT_SQRT:
            return arena_printf(&g_arena, "vt_flt_sqrt(%s)", ex_b(em, recv));
        case B_FLT_MIN:
            return arena_printf(&g_arena, "vt_flt_min(%s, %s)", ex_b(em, recv), ex_b(em, a[0]));
        case B_FLT_MAX:
            return arena_printf(&g_arena, "vt_flt_max(%s, %s)", ex_b(em, recv), ex_b(em, a[0]));
        case B_FLT_POW:
            return arena_printf(&g_arena, "vt_flt_pow(%s, %s)", ex_b(em, recv), ex_b(em, a[0]));
        case B_FLT_CLAMP:
            return arena_printf(&g_arena, "vt_flt_clamp(%s, %s, %s)", ex_b(em, recv),
                                ex_b(em, a[0]), ex_b(em, a[1]));
        case B_FLT_TO_INT:
            return arena_printf(&g_arena, "((int64_t)(%s))", ex_b(em, recv));
        case B_FLT_IS_NAN:
            return arena_printf(&g_arena, "vt_flt_is_nan(%s)", ex_b(em, recv));
        /* ---- string methods ---- */
        case B_STR_IS_EMPTY:
            return arena_printf(&g_arena, "(vt_len(%s, \"%s\", %d) == 0)", ex_b(em, recv),
                                c_escape(e->loc.file, strlen(e->loc.file)), e->loc.line);
        case B_STR_CONTAINS:
            return arena_printf(&g_arena, "vt_str_contains(%s, %s)", guard_recv(em, recv, "contains()", e->loc), ex_b(em, a[0]));
        case B_STR_COMPARE:
            return arena_printf(&g_arena, "vt_str_compare(%s, %s)", guard_recv(em, recv, "compare()", e->loc), ex_b(em, a[0]));
        case B_STR_BYTES_LT: case B_STR_BYTES_GT: case B_STR_CHAR_LT: case B_STR_CHAR_GT: {
            bool nocase = e->builtin == B_STR_CHAR_LT || e->builtin == B_STR_CHAR_GT;
            bool lt = e->builtin == B_STR_BYTES_LT || e->builtin == B_STR_CHAR_LT;
            return arena_printf(&g_arena, "(%s(%s, %s) %s 0)", nocase ? "vt_str_compare_nocase" : "vt_str_compare",
                                guard_recv(em, recv, "a string comparison", e->loc), ex_b(em, a[0]), lt ? "<" : ">");
        }
        case B_STR_STARTS_WITH:
            return arena_printf(&g_arena, "vt_str_starts_with(%s, %s)", guard_recv(em, recv, "starts_with()", e->loc), ex_b(em, a[0]));
        case B_STR_ENDS_WITH:
            return arena_printf(&g_arena, "vt_str_ends_with(%s, %s)", guard_recv(em, recv, "ends_with()", e->loc), ex_b(em, a[0]));
        case B_STR_INDEX_OF:
            return arena_printf(&g_arena, "vt_str_index_of(%s, %s)", guard_recv(em, recv, "index_of()", e->loc), ex_b(em, a[0]));
        case B_STR_LAST_INDEX_OF:
            return arena_printf(&g_arena, "vt_str_last_index_of(%s, %s)", guard_recv(em, recv, "last_index_of()", e->loc), ex_b(em, a[0]));
        case B_STR_COUNT:
            return arena_printf(&g_arena, "vt_str_count(%s, %s)", guard_recv(em, recv, "count()", e->loc), ex_b(em, a[0]));
        case B_STR_CHAR_AT:
            return arena_printf(&g_arena, "vt_str_char_at(%s, %s, \"%s\", %d)", guard_recv(em, recv, "char_at()", e->loc),
                                ex_b(em, a[0]), c_escape(e->loc.file, strlen(e->loc.file)), e->loc.line);
        case B_STR_TO_UPPER:
            return arena_printf(&g_arena, "vt_str_to_upper(%s)", guard_recv(em, recv, "to_upper()", e->loc));
        case B_STR_TO_LOWER:
            return arena_printf(&g_arena, "vt_str_to_lower(%s)", guard_recv(em, recv, "to_lower()", e->loc));
        case B_STR_TRIM:
            return arena_printf(&g_arena, "vt_str_trim(%s)", guard_recv(em, recv, "trim()", e->loc));
        case B_STR_TRIM_START:
            return arena_printf(&g_arena, "vt_str_trim_start(%s)", guard_recv(em, recv, "trim_start()", e->loc));
        case B_STR_TRIM_END:
            return arena_printf(&g_arena, "vt_str_trim_end(%s)", guard_recv(em, recv, "trim_end()", e->loc));
        case B_STR_REVERSE:
            return arena_printf(&g_arena, "vt_str_reverse(%s)", guard_recv(em, recv, "reverse()", e->loc));
        case B_STR_REPEAT:
            return arena_printf(&g_arena, "vt_str_repeat(%s, %s, \"%s\", %d)", guard_recv(em, recv, "repeat()", e->loc),
                                ex_b(em, a[0]), c_escape(e->loc.file, strlen(e->loc.file)),
                                e->loc.line);
        case B_STR_PAD_START:
            return arena_printf(&g_arena, "vt_str_pad_start(%s, %s, %s)", guard_recv(em, recv, "pad_start()", e->loc),
                                ex_b(em, a[0]), ex_b(em, a[1]));
        case B_STR_PAD_END:
            return arena_printf(&g_arena, "vt_str_pad_end(%s, %s, %s)", guard_recv(em, recv, "pad_end()", e->loc),
                                ex_b(em, a[0]), ex_b(em, a[1]));
        case B_STR_REPLACE:
            return arena_printf(&g_arena, "vt_str_replace(%s, %s, %s)", guard_recv(em, recv, "replace()", e->loc),
                                ex_b(em, a[0]), ex_b(em, a[1]));
        case B_STR_SPLIT:
            return arena_printf(&g_arena, "vt_str_split(%s, %s)", guard_recv(em, recv, "split()", e->loc), ex_b(em, a[0]));
        case B_STR_LINES:
            return arena_printf(&g_arena, "vt_str_lines(%s)", guard_recv(em, recv, "lines()", e->loc));
        case B_STR_TO_INT:
            return arena_printf(&g_arena, "vt_str_to_int(%s, \"%s\", %d)", guard_recv(em, recv, "to_int()", e->loc),
                                c_escape(e->loc.file, strlen(e->loc.file)), e->loc.line);
        case B_STR_TO_FLOAT:
            return arena_printf(&g_arena, "vt_str_to_float(%s, \"%s\", %d)", guard_recv(em, recv, "to_float()", e->loc),
                                c_escape(e->loc.file, strlen(e->loc.file)), e->loc.line);
        case B_STR_IS_INT:
            return arena_printf(&g_arena, "vt_str_is_int(%s)", guard_recv(em, recv, "is_int()", e->loc));
        case B_STR_IS_FLOAT:
            return arena_printf(&g_arena, "vt_str_is_float(%s)", guard_recv(em, recv, "is_float()", e->loc));
        case B_STR_TO_INT_OR:
            return arena_printf(&g_arena, "vt_str_to_int_or(%s, %s)",
                                guard_recv(em, recv, "to_int_or()", e->loc), ex_v(em, a[0], NULL));
        case B_STR_TO_FLOAT_OR:
            return arena_printf(&g_arena, "vt_str_to_float_or(%s, %s)",
                                guard_recv(em, recv, "to_float_or()", e->loc), ex_v(em, a[0], NULL));
        case B_STR_TO_FLOAT_AT:
            return arena_printf(&g_arena, "vt_str_to_float_at(%s, %s, %s, \"%s\", %d)",
                                ex_b(em, recv), ex_v(em, e->args[0], NULL), ex_v(em, e->args[1], NULL),
                                c_escape(e->loc.file, strlen(e->loc.file)), e->loc.line);
        /* ---- array methods ---- */
        case B_ARR_FIRST:
        case B_ARR_LAST:
        case B_ARR_NTH: {
            Type *et = recv->type->elem;
            char *idx = e->builtin == B_ARR_FIRST ? "0"
                        : e->builtin == B_ARR_LAST ? "-1" : ex_b(em, a[0]);
            *fresh = false; /* borrowed element, like a[i] and map.get */
            return arena_printf(&g_arena, "(*(%s*)vt_arr_nth(%s, %s, \"%s\", %d))", c_type(et),
                                ex_b(em, recv), idx, c_escape(e->loc.file, strlen(e->loc.file)),
                                e->loc.line);
        }
        case B_ARR_IS_EMPTY:
            return arena_printf(&g_arena, "(vt_len(%s, \"%s\", %d) == 0)", ex_b(em, recv),
                                c_escape(e->loc.file, strlen(e->loc.file)), e->loc.line);
        case B_ARR_CONTAINS:
        case B_ARR_INDEX_OF: {
            Type *et = recv->type->elem;
            const char *tv = newtemp(em, et, false);
            const char *eq = et->kind == TY_STRING ? "VT_EQ_STR"
                             : (et->kind == TY_FLOAT || et->kind == TY_F64) ? "VT_EQ_F64"
                             : et->kind == TY_F32 ? "VT_EQ_F32" : "VT_EQ_BITS";
            const char *fn = e->builtin == B_ARR_CONTAINS ? "vt_arr_contains" : "vt_arr_index_of";
            *fresh = false;
            return arena_printf(&g_arena, "(%s = %s, %s(%s, &%s, %s, \"%s\", %d))", tv,
                                ex_v(em, a[0], et), fn, ex_b(em, recv), tv, eq,
                                c_escape(e->loc.file, strlen(e->loc.file)), e->loc.line);
        }
        case B_ARR_REVERSE:
            *fresh = false;
            return arena_printf(&g_arena, "vt_arr_reverse(%s, \"%s\", %d)", ex_b(em, recv),
                                c_escape(e->loc.file, strlen(e->loc.file)), e->loc.line);
        case B_ARR_CLEAR:
            *fresh = false;
            return arena_printf(&g_arena, "vt_arr_clear(%s, \"%s\", %d)", ex_b(em, recv),
                                c_escape(e->loc.file, strlen(e->loc.file)), e->loc.line);
        case B_ARR_RESERVE:
            *fresh = false;
            return arena_printf(&g_arena, "vt_arr_reserve(%s, %s, \"%s\", %d)", ex_b(em, recv),
                                ex_b(em, a[0]), c_escape(e->loc.file, strlen(e->loc.file)),
                                e->loc.line);
        case B_ARR_INSERT: {
            Type *et = recv->type->elem;
            const char *tv = newtemp(em, et, false); /* borrowed; insert retains internally */
            *fresh = false;
            return arena_printf(&g_arena, "(%s = %s, vt_arr_insert(%s, %s, &%s, \"%s\", %d))", tv,
                                ex_v(em, a[1], et), ex_b(em, recv), ex_b(em, a[0]), tv,
                                c_escape(e->loc.file, strlen(e->loc.file)), e->loc.line);
        }
        case B_ARR_REMOVE_AT: {
            Type *et = recv->type->elem;
            const char *tv = newtemp(em, et, false); /* ownership transfers to consumer */
            *fresh = type_is_ref(et);
            return arena_printf(&g_arena, "(vt_arr_remove_at(%s, %s, &%s, \"%s\", %d), %s)",
                                ex_b(em, recv), ex_b(em, a[0]), tv,
                                c_escape(e->loc.file, strlen(e->loc.file)), e->loc.line, tv);
        }
        case B_ARR_EXTEND:
            *fresh = false;
            return arena_printf(&g_arena, "vt_arr_extend(%s, %s, \"%s\", %d)", ex_b(em, recv),
                                ex_b(em, a[0]), c_escape(e->loc.file, strlen(e->loc.file)),
                                e->loc.line);
        case B_ARR_CONCAT:
            *fresh = true;
            return arena_printf(&g_arena, "vt_arr_concat(%s, %s, \"%s\", %d)", ex_b(em, recv),
                                ex_b(em, a[0]), c_escape(e->loc.file, strlen(e->loc.file)),
                                e->loc.line);
        case B_ARR_SLICE:
            *fresh = true;
            return arena_printf(&g_arena, "vt_arr_slice(%s, %s, %s, \"%s\", %d)", ex_b(em, recv),
                                ex_b(em, a[0]), ex_b(em, a[1]),
                                c_escape(e->loc.file, strlen(e->loc.file)), e->loc.line);
        case B_ARR_FILL: {
            Type *et = recv->type->elem;
            const char *tv = newtemp(em, et, false); /* borrowed; fill retains internally */
            *fresh = false;
            return arena_printf(&g_arena, "(%s = %s, vt_arr_fill(%s, &%s, \"%s\", %d))", tv,
                                ex_v(em, a[0], et), ex_b(em, recv), tv,
                                c_escape(e->loc.file, strlen(e->loc.file)), e->loc.line);
        }
        case B_ARR_JOIN:
            *fresh = true;
            return arena_printf(&g_arena, "vt_arr_join(%s, %s, \"%s\", %d)", ex_b(em, recv),
                                ex_b(em, a[0]), c_escape(e->loc.file, strlen(e->loc.file)),
                                e->loc.line);
        /* ---- map methods ---- */
        case B_MAP_KEYS:
            *fresh = true;
            return arena_printf(&g_arena, "vt_map_keys(%s, \"%s\", %d)", ex_b(em, recv),
                                c_escape(e->loc.file, strlen(e->loc.file)), e->loc.line);
        case B_MAP_VALUES: {
            Type *et = recv->type->elem;
            *fresh = true;
            return arena_printf(&g_arena, "vt_map_values(%s, sizeof(%s), %s, \"%s\", %d)",
                                ex_b(em, recv), c_type(et), type_is_ref(et) ? "true" : "false",
                                c_escape(e->loc.file, strlen(e->loc.file)), e->loc.line);
        }
        case B_MAP_GET_OR: {
            Type *et = recv->type->elem;
            *fresh = false; /* borrowed, like map.get */
            return unbits(arena_printf(&g_arena, "vt_map_get_or(%s, %s, %s, \"%s\", %d)",
                                       ex_b(em, recv), ex_b(em, a[0]), bits_of(em, a[1], et),
                                       c_escape(e->loc.file, strlen(e->loc.file)), e->loc.line),
                          et);
        }
        case B_MAP_IS_EMPTY:
            return arena_printf(&g_arena, "(vt_len(%s, \"%s\", %d) == 0)", ex_b(em, recv),
                                c_escape(e->loc.file, strlen(e->loc.file)), e->loc.line);
        case B_MAP_CLEAR:
            *fresh = false;
            return arena_printf(&g_arena, "vt_map_clear(%s, \"%s\", %d)", ex_b(em, recv),
                                c_escape(e->loc.file, strlen(e->loc.file)), e->loc.line);
        case B_MAP_MERGE:
            *fresh = false;
            return arena_printf(&g_arena, "vt_map_merge(%s, %s, \"%s\", %d)", ex_b(em, recv),
                                ex_b(em, a[0]), c_escape(e->loc.file, strlen(e->loc.file)),
                                e->loc.line);
        /* ---- array higher-order methods ---- */
        case B_ARR_MAP:
        case B_ARR_FILTER:
        case B_ARR_REDUCE:
        case B_ARR_EACH:
        case B_ARR_FIND_INDEX:
        case B_ARR_ANY:
        case B_ARR_ALL:
        case B_ARR_SORT:
            return emit_hof(em, e, recv, fresh);
        default: break;
        }
        fatal_at(e->loc, "internal: bad builtin");
    }

    if (e->ref == REF_GLOBAL_FN || e->ref == REF_EXTERN_FN) {
        FnDecl *fd = e->decl->fn;
        return arena_printf(&g_arena, "%s(%s)", fn_cname(fd),
                            args_list(em, e->args, e->nargs, fd->params, NULL));
    }

    /* A class static has no receiver and cannot be virtual, so it is a plain
       direct call — the same C a module-level fn produces. */
    if (e->ref == REF_STATIC_FN) {
        FnDecl *sm = e->method;
        return arena_printf(&g_arena, "%s(%s)", fn_cname(sm),
                            args_list(em, e->args, e->nargs, sm->params, NULL));
    }

    if (e->ref == REF_METHOD) {
        FnDecl *m = e->method;
        Expr *recv = e->lhs->lhs;
        if (m->sowner) {
            /* struct method: receiver passed by value, no vtable, no retain */
            char *rv = ex_v(em, recv, recv->type);
            char *args = args_list(em, e->args, e->nargs, m->params, NULL);
            return arena_printf(&g_arena, "%s(%s%s%s)", fn_cname(m), rv,
                                e->nargs ? ", " : "", args);
        }
        const char *owner_ct = arena_printf(&g_arena, "%s*", class_cname(m->owner));
        if (m->vslot >= 0) {
            const char *tr = newtemp(em, recv->type, false);
            char *rv = ex_b(em, recv);
            char *sig = fnptr_sig(m->ret, owner_ct, NULL, m->nparams, m->params);
            char *args = args_list(em, e->args, e->nargs, m->params, NULL);
            /* Guard the temp, not rv: it is read three times below, and the
               vtable load through a null receiver is the bare 0x8 segfault. */
            char *g = guard_ptr((char *)tr, recv->type, "calling a method on it", e->loc);
            return arena_printf(&g_arena,
                                "(%s = %s, ((%s)((VtObj*)%s)->type->vtbl[%d])((%s)%s%s%s))", tr, rv,
                                sig, g, m->vslot, owner_ct, tr, e->nargs ? ", " : "", args);
        }
        char *rv = guard_ptr(ex_b(em, recv), recv->type, "calling a method on it", e->loc);
        char *call = arena_printf(&g_arena, "%s((%s)%s%s%s)", fn_cname(m), owner_ct, rv,
                                  e->nargs ? ", " : "", args_list(em, e->args, e->nargs, m->params, NULL));
        /* a builder returns the declaring class's pointer; re-cast to the
           receiver's static type so a chained call keeps its concrete type */
        if (m->is_builder)
            return arena_printf(&g_arena, "((%s)%s)", c_type(e->type), call);
        return call;
    }

    if (e->sd) { /* struct constructor */
        if (e->nargs == 0)
            return arena_printf(&g_arena, "((%s){0})", struct_cname(e->sd));
        SBuf sb;
        sb_init(&sb);
        sb_printf(&sb, "((%s){", struct_cname(e->sd));
        for (int i = 0; i < e->nargs; i++) {
            if (i) sb_puts(&sb, ", ");
            const char *fname = e->sd->is_extern ? e->sd->fields[i].name
                                                 : arena_printf(&g_arena, "f_%s", e->sd->fields[i].name);
            sb_printf(&sb, ".%s = %s", fname, ex_v(em, e->args[i], e->sd->fields[i].type));
        }
        sb_puts(&sb, "})");
        char *out = arena_strdup(&g_arena, sb.data);
        sb_free(&sb);
        *fresh = false;
        return out;
    }

    /* closure call */
    Type *ft = e->lhs->type;
    /* The closure must outlive its own call. Read from a field or an element
       it is only borrowed, and the call can drop the last other reference:
       a click handler that releases its widget nulls `onClick`, the closure
       that is running. Its env (and every capture) was then freed under it
       — a use-after-free that reads fine until the pool reuses the memory.
       So such a closure is retained into an owned temp, released at the end
       of the statement. A local, a parameter or a capture needs no retain:
       nothing the callee does can reassign it. A fresh value is already
       owned. examples/121_closure_self_release.vt */
    bool cfresh = false;
    char *cv0 = ex(em, e->lhs, &cfresh);
    bool stable = !cfresh && e->lhs->kind == EX_IDENT &&
                  (e->lhs->ref == REF_LOCAL || e->lhs->ref == REF_PARAM || e->lhs->ref == REF_CAPTURE);
    const char *tc = newtemp(em, ft, !stable);
    char *cv = cv0;
    if (!stable && !cfresh)
        cv = arena_printf(&g_arena, "((%s)vt_retain(%s))", c_type(ft), cv0);
    char *sig = fnptr_sig(ft->ret, "VtObj*", ft->params, ft->nparams, NULL);
    char *args = args_list(em, e->args, e->nargs, NULL, ft->params);
    /* Guard the temp: `((VtClosure*)f)->fn` on a null fn value is a segfault
       with nothing naming the call. Checked in release too — an uncallable
       closure is a program bug at any optimisation level. */
    char *g = arena_printf(&g_arena, "vt_ck_recv(%s, \"a function call\", \"%s\", %d)", tc,
                           c_escape(e->loc.file, strlen(e->loc.file)), e->loc.line);
    return arena_printf(&g_arena, "(%s = %s, ((%s)((VtClosure*)%s)->fn)(((VtClosure*)%s)->env%s%s))",
                        tc, cv, sig, g, tc, e->nargs ? ", " : "", args);
}

/* A binary operation whose left operand is already the C fragment `L`. */
static char *ex_bin(Em *em, Expr *e, char *L, bool *fresh) {
    Type *lt = e->lhs->type, *rt = e->rhs->type;
    if (e->op == T_PLUS && e->type->kind == TY_STRING) {
        *fresh = true;
        /* string + int: fuse the to-string and the concat into one alloc
           (vt_str_concat_int) instead of vt_str_concat(a, vt_str_from_int(v)). */
        if (lt->kind == TY_STRING && e->rhs->kind == EX_STRCONV &&
            type_is_int(e->rhs->lhs->type))
            return arena_printf(&g_arena, "vt_str_concat_int(%s, (int64_t)(%s))",
                                L, ex_v(em, e->rhs->lhs, NULL));
        return arena_printf(&g_arena, "vt_str_concat(%s, %s)", L,
                            ex_b(em, e->rhs));
    }
    if ((e->op == T_EQ || e->op == T_NEQ) &&
        (lt->kind == TY_STRING && rt->kind == TY_STRING))
        return arena_printf(&g_arena, "(%svt_str_eq(%s, %s))", e->op == T_NEQ ? "!" : "",
                            L, ex_b(em, e->rhs));
    if ((e->op == T_EQ || e->op == T_NEQ) && (type_is_ref(lt) || type_is_ref(rt)))
        return arena_printf(&g_arena, "((void*)(%s) %s (void*)(%s))", L,
                            e->op == T_EQ ? "==" : "!=", ex_b(em, e->rhs));
    const char *op = NULL;
    switch (e->op) {
    case T_PLUS: op = "+"; break; case T_MINUS: op = "-"; break;
    case T_STAR: op = "*"; break; case T_SLASH: op = "/"; break;
    case T_PERCENT: op = "%"; break;
    case T_LT: op = "<"; break; case T_LE: op = "<="; break;
    case T_GT: op = ">"; break; case T_GE: op = ">="; break;
    case T_EQ: op = "=="; break; case T_NEQ: op = "!="; break;
    case T_ANDAND: op = "&&"; break; case T_OROR: op = "||"; break;
    case T_AMP: op = "&"; break; case T_PIPE: op = "|"; break;
    case T_CARET: op = "^"; break;
    case T_SHL: op = "<<"; break; case T_SHR: op = ">>"; break;
    }
    const char *lo, *hi;
    if (g_checks && (e->op == T_PLUS || e->op == T_MINUS || e->op == T_STAR) &&
        int_bounds(e->type, &lo, &hi)) {
        const char *fn = e->op == T_PLUS ? "vt_ck_add"
                       : e->op == T_MINUS ? "vt_ck_sub" : "vt_ck_mul";
        return arena_printf(&g_arena, "%s(%s, %s, %s, %s, \"%s\", %d)", fn,
                            L, ex_b(em, e->rhs), lo, hi,
                            c_escape(e->loc.file, strlen(e->loc.file)), e->loc.line);
    }
    /* integer divide/modulo: guard zero divisor (SIGFPE) and INT_MIN/-1 (UB) */
    if (g_checks && (e->op == T_SLASH || e->op == T_PERCENT) && type_is_int(e->type)) {
        const char *esc = c_escape(e->loc.file, strlen(e->loc.file));
        if (type_unsigned_int(e->type)) {
            const char *fn = e->op == T_SLASH ? "vt_ck_udiv" : "vt_ck_umod";
            return arena_printf(&g_arena, "((%s)%s(%s, %s, \"%s\", %d))", c_type(e->type), fn,
                                L, ex_b(em, e->rhs), esc, e->loc.line);
        }
        if (e->op == T_PERCENT)
            return arena_printf(&g_arena, "((%s)vt_ck_mod(%s, %s, \"%s\", %d))", c_type(e->type),
                                L, ex_b(em, e->rhs), esc, e->loc.line);
        const char *dlo = "INT64_MIN", *dhi = "INT64_MAX";
        int_bounds(e->type, &dlo, &dhi);
        return arena_printf(&g_arena, "((%s)vt_ck_div(%s, %s, %s, %s, \"%s\", %d))",
                            c_type(e->type), L, ex_b(em, e->rhs), dlo, dhi, esc,
                            e->loc.line);
    }
    /* shifts: guard the amount (negative / >= width is C UB) */
    if (g_checks && (e->op == T_SHL || e->op == T_SHR) && type_is_int(e->type)) {
        const char *fn = e->op == T_SHL ? "vt_ck_shl"
                       : type_unsigned_int(e->type) ? "vt_ck_shru" : "vt_ck_shr";
        return arena_printf(&g_arena, "((%s)%s(%s, %s, %d, \"%s\", %d))", c_type(e->type), fn,
                            L, ex_b(em, e->rhs), type_bits(e->type),
                            c_escape(e->loc.file, strlen(e->loc.file)), e->loc.line);
    }
    return arena_printf(&g_arena, "(%s %s %s)", L, op, ex_b(em, e->rhs));
}

static char *ex(Em *em, Expr *e, bool *fresh) {
    *fresh = false;
    switch (e->kind) {
    case EX_INT:
        if (e->type && type_is_float(e->type))
            return arena_printf(&g_arena, "%lld.0", (long long)e->ival);
        return arena_printf(&g_arena, "%lldLL", (long long)e->ival);
    case EX_FLOAT: {
        char buf[64];
        snprintf(buf, sizeof buf, "%.17g", e->fval);
        if (!strchr(buf, '.') && !strchr(buf, 'e') && !strchr(buf, 'n'))
            strcat(buf, ".0");
        return arena_strdup(&g_arena, buf);
    }
    case EX_BOOL: return arena_strdup(&g_arena, e->ival ? "true" : "false");
    case EX_NULL: return arena_strdup(&g_arena, "0");
    case EX_STR: {
        /* A static immortal object, not a lazily built one: no branch, no
           allocation, no first-use race (VT_STR_LIT_DECL in vyto_rt.h). */
        const char *v = arena_printf(&g_arena, "_sl%d", em->tempc++);
        sb_printf(em->pre, "    VT_STR_LIT_DECL(%s, %d, \"%s\");\n", v, (int)e->slen,
                  c_escape(e->sval, e->slen));
        return arena_printf(&g_arena, "VT_STR_LIT(%s)", v);
    }
    case EX_THIS: return arena_strdup(&g_arena, "self");
    case EX_IDENT:
        switch (e->ref) {
        case REF_LOCAL: case REF_PARAM: return arena_strdup(&g_arena, e->local->cname);
        case REF_CAPTURE: return arena_printf(&g_arena, "_env->c_%s", e->name);
        case REF_CONST:
            /* string consts are lazy accessors: call them; all others are plain globals. */
            if (e->decl->const_init->kind == EX_STR)
                return arena_printf(&g_arena, "v_%s_%s()", e->decl->module->name, e->name);
            return arena_printf(&g_arena, "v_%s_%s", e->decl->module->name, e->name);
        case REF_GLOBAL_FN: {
            /* function used as a closure value: a lazily-built singleton, so
               `f == f` holds (stable identity) in every module. The thunk and
               the singleton live in the function's own module (fn_value_defs),
               declared in its header, which every user includes. */
            FnDecl *fd = e->decl->fn;
            *fresh = false; /* the cache owns its reference; consumers retain */
            const char *cv = arena_printf(&g_arena, "%s__c", fn_cname(fd));
            /* pinned: it lives as long as the program, by design, so it is
               never freed and does not count as alive (vyto_rt_objstats.c) */
            return arena_printf(&g_arena, "(%s ? %s : (%s = vt_pin(vt_closure_new((void*)%s__w, 0))))",
                                cv, cv, cv, fn_cname(fd));
        }
        default:
            fatal_at(e->loc, "internal: bad ident ref");
        }
        break;
    case EX_MEMBER: {
        if (e->ref == REF_METHOD_VAL) {
            /* Bound method: a closure carrying its receiver. Structurally this is
               an arrow with exactly one capture, so it emits the same three
               artifacts — env struct + deinit + VtType, thunk, maker — and shares
               the module's arrow counter for a unique id.

               Unlike a plain fn value there is no cached singleton: the closure
               is per-receiver, so each evaluation allocates. */
            FnDecl *m = e->method;
            SBuf *ax = em->aux;
            const char *mn = em->mod->name;
            int id = ++em->mod->arrow_counter;
            bool is_struct = m->sowner != NULL;
            const char *rct = is_struct ? arena_printf(&g_arena, "%s", struct_cname(m->sowner))
                                        : arena_printf(&g_arena, "%s*", class_cname(m->owner));

            sb_printf(ax, "typedef struct { VtObj hdr; %s self; } v_%s__bm%d_env;\n", rct, mn, id);
            sb_printf(ax, "static void v_%s__bm%d_deinit(void* p) {\n", mn, id);
            if (is_struct)
                sb_puts(ax, "    (void)p; /* struct receiver: copied by value */\n");
            else
                sb_printf(ax, "    vt_release(((v_%s__bm%d_env*)p)->self);\n", mn, id);
            sb_puts(ax, "}\n");
            const char *tn = arena_printf(&g_arena, "bound %s.%s",
                                          is_struct ? m->sowner->name : m->owner->name, m->name);
            sb_printf(ax, "static const VtType v_%s__bm%d_type = "
                          "{\"%s\", v_%s__bm%d_deinit, 0, 0};\n", mn, id,
                      c_escape(tn, strlen(tn)), mn, id);

            sb_printf(ax, "static %s v_%s__bm%d(VtObj* _e", c_type(m->ret), mn, id);
            for (int i = 0; i < m->nparams; i++)
                sb_printf(ax, ", %s a%d", c_type(m->params[i].type), i);
            sb_printf(ax, ") {\n    v_%s__bm%d_env* _b = (v_%s__bm%d_env*)_e;\n", mn, id, mn, id);
            sb_puts(ax, "    ");
            if (m->ret->kind != TY_VOID) sb_puts(ax, "return ");
            if (!is_struct && m->vslot >= 0) {
                /* Virtual: dispatch through the vtable. Calling fn_cname(m)
                   directly here would bind the base implementation and silently
                   skip every override. */
                char *sig = fnptr_sig(m->ret, rct, NULL, m->nparams, m->params);
                sb_printf(ax, "((%s)((VtObj*)_b->self)->type->vtbl[%d])(_b->self", sig, m->vslot);
            } else {
                sb_printf(ax, "%s(_b->self", fn_cname(m));
            }
            for (int i = 0; i < m->nparams; i++) sb_printf(ax, ", a%d", i);
            sb_puts(ax, ");\n}\n");

            sb_printf(ax, "static VtClosure* v_%s__mkbm%d(%s o) {\n", mn, id, rct);
            sb_printf(ax, "    v_%s__bm%d_env* e = vt_alloc(sizeof *e, &v_%s__bm%d_type);\n",
                      mn, id, mn, id);
            if (is_struct)
                sb_puts(ax, "    e->self = o;\n");
            else
                sb_printf(ax, "    e->self = (%s)vt_retain(o);\n", rct);
            sb_printf(ax, "    return vt_closure_new((void*)v_%s__bm%d, (VtObj*)e);\n}\n", mn, id);

            *fresh = true;
            /* A subclass receiver (sq.area where area is Shape's) is a pointer
               to the subclass: cast it up to the owner the maker takes. GCC 14
               made the implicit conversion an error (CI, ubuntu-26.04). */
            if (!is_struct)
                return arena_printf(&g_arena, "v_%s__mkbm%d((%s)%s)", mn, id, rct, ex_b(em, e->lhs));
            return arena_printf(&g_arena, "v_%s__mkbm%d(%s)", mn, id, ex_b(em, e->lhs));
        }
        if (e->ref == REF_BUILTIN && e->builtin == B_LEN)
            return arena_printf(&g_arena, "vt_len(%s, \"%s\", %d)", ex_b(em, e->lhs),
                                c_escape(e->loc.file, strlen(e->loc.file)), e->loc.line);
        if (e->sd) { /* struct field */
            const char *fname = e->sd->is_extern ? e->name
                                                 : arena_printf(&g_arena, "f_%s", e->name);
            return arena_printf(&g_arena, "(%s).%s", ex_b(em, e->lhs), fname);
        }
        /* class field */
        return arena_printf(&g_arena, "(((%s*)%s)->f_%s)", class_cname(e->cls),
                            guard_ptr(ex_b(em, e->lhs), e->lhs->type, "reading a member", e->loc),
                            e->name);
    }
    case EX_INDEX: {
        if (e->lhs->type->kind == TY_STRING)
            return arena_printf(&g_arena, "vt_str_index(%s, %s, \"%s\", %d)", ex_b(em, e->lhs),
                                ex_b(em, e->rhs), c_escape(e->loc.file, strlen(e->loc.file)),
                                e->loc.line);
        Type *et = e->lhs->type->elem;
        /* Index a typed pointer instead of offsetting a char* by
           i * elem_size: the element scale is a compile-time constant here, so
           this folds into an addressing mode and the loop vectorizes. Same
           bounds check either way — vt_arr_ati returns the index (vyto_rt.h).
           The array fragment is bound to a temp first because it may be an
           arbitrary expression (a call), and it is named twice below. */
        const char *ta = newtemp(em, e->lhs->type, false);
        char *af = ex_b(em, e->lhs);
        char *idx = ex_b(em, e->rhs);
        /* vt_arr_atp returns the checked ELEMENT POINTER. Writing
           `((T*)a->data)[vt_arr_ati(...)]` loads `->data` before the subscript
           is evaluated, so a null array segfaulted there before the check
           inside vt_arr_ati could panic — correct code, unreachable guard.
           Folding the load into the checked helper orders it properly; the
           element scale is still a compile-time constant, so this keeps the
           addressing mode and the loop still vectorizes. */
        return arena_printf(&g_arena, "(%s = %s, *(%s*)vt_arr_atp(%s, %s, sizeof(%s), \"%s\", %d))",
                            ta, af, c_type(et), ta, idx, c_type(et),
                            c_escape(e->loc.file, strlen(e->loc.file)), e->loc.line);
    }
    case EX_UN: {
        if (e->op == T_AMP)
            return arena_printf(&g_arena, "((void*)&%s)", e->lhs->local->cname);
        const char *lo, *hi;
        if (g_checks && e->op == T_MINUS && int_bounds(e->type, &lo, &hi))
            return arena_printf(&g_arena, "vt_ck_neg(%s, %s, %s, \"%s\", %d)",
                                ex_b(em, e->lhs), lo, hi,
                                c_escape(e->loc.file, strlen(e->loc.file)), e->loc.line);
        return arena_printf(&g_arena, "(%s%s)",
                            e->op == T_NOT ? "!" : e->op == T_TILDE ? "~" : "-",
                            ex_b(em, e->lhs));
    }
    case EX_BIN: {
        /* Operands evaluate left to right. C leaves the order of `a() + b()`
           unspecified, and gcc and clang really do differ (gcc runs b first),
           so when the order can show, the left operand is stored first and
           the comma operator, a sequence point, puts it before the right.
           `&&` and `||` are ordered by C already; arithmetic on locals and
           literals emits exactly as it always did. */
        if (e->op != T_ANDAND && e->op != T_OROR && bin_order_shows(e)) {
            const char *tl = newtemp(em, e->lhs->type, false);
            char *first = arena_printf(&g_arena, "%s = %s", tl, ex_b(em, e->lhs));
            char *rest = ex_bin(em, e, (char *)tl, fresh);
            return arena_printf(&g_arena, "(%s, %s)", first, rest);
        }
        return ex_bin(em, e, ex_b(em, e->lhs), fresh);
    }
    case EX_CALL: {
        char *saved = em->argseq;
        em->argseq = NULL;
        char *r = emit_call(em, e, fresh);
        if (em->argseq) r = arena_printf(&g_arena, "(%s, %s)", em->argseq, r);
        em->argseq = saved;
        return r;
    }
    case EX_NEW: {
        *fresh = true;
        if (e->cast_type) /* map */
            return arena_printf(&g_arena, "vt_map_new(%s)",
                                type_is_ref(e->type->elem) ? "true" : "false");
        ClassDecl *cd = e->cls;
        if (e->region_local) /* arena alloc: bump from the region, no ctor (arena
                                classes have none), rc sentinel makes RC a no-op */
            return arena_printf(&g_arena, "((%s*)vt_ralloc(&_rgn%d, sizeof(%s), &%s__type))",
                                class_cname(cd), e->region, class_cname(cd), class_cname(cd));
        FnDecl *ctor = NULL;
        for (ClassDecl *k = cd; k && !ctor; k = k->parent) ctor = k->ctor;
        char *saved = em->argseq;
        em->argseq = NULL;
        char *r = arena_printf(&g_arena, "%s__new(%s)", class_cname(cd),
                               ctor ? args_list(em, e->args, e->nargs, ctor->params, NULL) : "");
        if (em->argseq) r = arena_printf(&g_arena, "(%s, %s)", em->argseq, r);
        em->argseq = saved;
        return r;
    }
    case EX_ARRAYLIT: {
        *fresh = true;
        Type *et = e->type->elem;
        const char *ta = newtemp(em, e->type, false);
        SBuf sb;
        sb_init(&sb);
        sb_printf(&sb, "(%s = vt_arr_new(sizeof(%s), %s)", ta, c_type(et),
                  type_is_ref(et) ? "true" : "false");
        for (int i = 0; i < e->nargs; i++) {
            const char *tv = newtemp(em, et, false);
            sb_printf(&sb, ", (%s = %s, vt_arr_push(%s, &%s))", tv, ex_v(em, e->args[i], et), ta, tv);
        }
        sb_printf(&sb, ", %s)", ta);
        char *out = arena_strdup(&g_arena, sb.data);
        sb_free(&sb);
        return out;
    }
    case EX_TSTR: {
        *fresh = true;
        /* Fill a function-scoped array, then join it in one allocation. The
           parts are filled by a comma-expression rather than passed as call
           arguments on purpose: the comma operator is a sequence point, so the
           holes evaluate strictly left to right, while C leaves the order of
           function arguments unspecified. `+` and call arguments get the
           same order the same way (bin_order_shows, args_list).

           Every part goes through ex_b, which spills a freshly-built string
           into an owned temp released at the end of the statement and passes a
           borrowed one straight through; chunk literals are immortals, so they
           need neither. vt_str_join borrows, so there is no new ownership rule
           here at all. */
        const char *pa = arena_printf(&g_arena, "_p%d", em->tempc++);
        sb_printf(em->pre, "    VtString* %s[%d];\n", pa, e->nargs);
        SBuf sb;
        sb_init(&sb);
        sb_puts(&sb, "(");
        for (int i = 0; i < e->nargs; i++)
            sb_printf(&sb, "%s[%d] = %s, ", pa, i, ex_b(em, e->args[i]));
        sb_printf(&sb, "vt_str_join(%d, %s))", e->nargs, pa);
        char *out = arena_strdup(&g_arena, sb.data);
        sb_free(&sb);
        return out;
    }
    case EX_AS: {
        Type *src = e->lhs->type, *dst = e->type;
        if (src->kind == TY_CLASS && dst->kind == TY_CLASS) {
            if (class_derives(src->cdecl, dst->cdecl)) /* upcast */
                return arena_printf(&g_arena, "((%s)(%s))", c_type(dst), ex_b(em, e->lhs));
            return arena_printf(&g_arena, "((%s)vt_checked_cast(%s, &%s__type, \"%s\", %d))",
                                c_type(dst), ex_b(em, e->lhs), class_cname(dst->cdecl),
                                c_escape(e->loc.file, strlen(e->loc.file)), e->loc.line);
        }
        if (src->kind == TY_ARRAY) /* byte[] as cstring/rawptr: borrowed buffer view */
            return arena_printf(&g_arena, "((%s)vt_arr_data(%s))", c_type(dst), ex_b(em, e->lhs));
        /* value struct as rawptr: the address of the struct itself, so a shim
           can read or fill it in place. The checker restricted this to an
           addressable operand, so &-ing it is well-formed C. */
        if (src->kind == TY_STRUCT && dst->kind == TY_RAWPTR)
            return arena_printf(&g_arena, "((%s)&(%s))", c_type(dst), ex_b(em, e->lhs));
        /* int -> enum: the value may have come from C or a file, so a debug
           build checks it really names a variant. The comparison chain is
           emitted inline rather than calling a runtime helper, so a sparse or
           explicitly-valued enum needs no table. Compiles away in --release. */
        if (g_checks && dst->kind == TY_ENUM && type_is_int(src)) {
            EnumDecl *ed = dst->edecl;
            const char *tv = newtemp(em, dst, false);
            SBuf sb;
            sb_init(&sb);
            sb_printf(&sb, "(%s = %s, (", tv, ex_b(em, e->lhs));
            for (int i = 0; i < ed->nvariants; i++)
                sb_printf(&sb, "%s%s == %lldLL", i ? " || " : "", tv,
                          (long long)ed->variants[i].value);
            sb_printf(&sb, ") ? %s : vt_ck_enum(%s, \"%s\", \"%s\", %d))", tv, tv,
                      ed->name, c_escape(e->loc.file, strlen(e->loc.file)), e->loc.line);
            char *out = arena_strdup(&g_arena, sb.data);
            sb_free(&sb);
            return out;
        }
        return arena_printf(&g_arena, "((%s)(%s))", c_type(dst), ex_b(em, e->lhs));
    }
    case EX_STRCONV:
        if (e->lhs->type->kind == TY_STRING) {
            bool f;
            char *r = ex(em, e->lhs, &f);
            *fresh = f;
            return r;
        }
        *fresh = true;
        return strconv_frag(em, e->lhs);
    case EX_ARROW: {
        emit_arrow_defs(em, e);
        FnDecl *fd = e->fn_lit;
        *fresh = true;
        if (fd->ncaptures == 0)
            return arena_printf(&g_arena, "vt_closure_new((void*)v_%s__arrow%d, 0)",
                                em->mod->name, fd->arrow_id);
        SBuf sb;
        sb_init(&sb);
        sb_printf(&sb, "v_%s__mk%d(", em->mod->name, fd->arrow_id);
        for (int i = 0; i < fd->ncaptures; i++)
            sb_printf(&sb, "%s%s", i ? ", " : "", fd->captures[i].src->cname);
        sb_puts(&sb, ")");
        char *out = arena_strdup(&g_arena, sb.data);
        sb_free(&sb);
        return out;
    }
    case EX_ASSIGN:
        fatal_at(e->loc, "internal: assignment must be a statement");
    }
    fatal_at(e->loc, "internal: unhandled expr kind %d", e->kind);
    return NULL;
}

/* ---------------- arrows ---------------- */

static void emit_arrow_defs(Em *em, Expr *e) {
    FnDecl *fd = e->fn_lit;
    const char *mn = em->mod->name;
    int id = fd->arrow_id;
    SBuf *ax = em->aux;

    if (fd->ncaptures > 0) {
        sb_printf(ax, "typedef struct { VtObj hdr;");
        for (int i = 0; i < fd->ncaptures; i++)
            sb_printf(ax, " %s c_%s;", c_type(fd->captures[i].type), fd->captures[i].name);
        sb_printf(ax, " } v_%s__env%d;\n", mn, id);
        sb_printf(ax, "static void v_%s__env%d_deinit(void* p) {\n", mn, id);
        sb_printf(ax, "    v_%s__env%d* e = p; (void)e;\n", mn, id);
        for (int i = 0; i < fd->ncaptures; i++)
            if (type_is_ref(fd->captures[i].type))
                sb_printf(ax, "    vt_release(e->c_%s);\n", fd->captures[i].name);
        sb_puts(ax, "}\n");
        /* named after the arrow's source line, so an object count (and a
           leak report) says which closure's captures are still alive */
        const char *base = e->loc.file ? e->loc.file : "?";
        for (const char *q = base; *q; q++)
            if (*q == '/' || *q == '\\') base = q + 1;
        const char *tn = arena_printf(&g_arena, "env %s:%d", base, e->loc.line);
        sb_printf(ax, "static const VtType v_%s__env%d_type = {\"%s\", v_%s__env%d_deinit, 0, 0};\n",
                  mn, id, c_escape(tn, strlen(tn)), mn, id);
    }

    /* arrow function */
    SBuf proto;
    sb_init(&proto);
    sb_printf(&proto, "static %s v_%s__arrow%d(VtObj* _envv", c_type(fd->ret), mn, id);
    for (int i = 0; i < fd->nparams; i++)
        sb_printf(&proto, ", %s %s", c_type(fd->params[i].type), fd->params[i].local->cname);
    sb_puts(&proto, ")");

    SBuf body;
    sb_init(&body);
    Em aem = {0};
    aem.mod = em->mod;
    aem.aux = em->aux;
    aem.fn = fd;
    aem.cls = NULL;
    SBuf pre, out;
    sb_init(&pre);
    sb_init(&out);
    aem.pre = &pre;
    aem.out = &out;
    aem.indent = 1;
    epush(&aem, false);
    retain_assigned_params(&aem, fd);
    emit_stmts(&aem, fd->body, fd->nbody);
    escope_release(&aem, aem.scope);

    sb_printf(ax, "%s {\n", proto.data);
    if (fd->ncaptures > 0)
        sb_printf(ax, "    v_%s__env%d* _env = (v_%s__env%d*)_envv; (void)_env;\n", mn, id, mn, id);
    else
        sb_puts(ax, "    (void)_envv;\n");
    sb_puts(ax, pre.data);
    sb_puts(ax, out.data);
    if (fd->ret->kind != TY_VOID)
        sb_printf(ax, "    { %s _dead = {0}; return _dead; }\n", c_type(fd->ret));
    sb_puts(ax, "}\n");
    sb_free(&pre);
    sb_free(&out);
    sb_free(&proto);
    sb_free(&body);

    /* maker */
    if (fd->ncaptures > 0) {
        sb_printf(ax, "static VtClosure* v_%s__mk%d(", mn, id);
        for (int i = 0; i < fd->ncaptures; i++)
            sb_printf(ax, "%s%s a%d", i ? ", " : "", c_type(fd->captures[i].type), i);
        sb_puts(ax, ") {\n");
        sb_printf(ax, "    v_%s__env%d* e = vt_alloc(sizeof *e, &v_%s__env%d_type);\n", mn, id, mn, id);
        for (int i = 0; i < fd->ncaptures; i++) {
            if (type_is_ref(fd->captures[i].type))
                sb_printf(ax, "    e->c_%s = (%s)vt_retain(a%d);\n", fd->captures[i].name,
                          c_type(fd->captures[i].type), i);
            else
                sb_printf(ax, "    e->c_%s = a%d;\n", fd->captures[i].name, i);
        }
        sb_printf(ax, "    return vt_closure_new((void*)v_%s__arrow%d, (VtObj*)e);\n}\n", mn, id);
    }
}

/* ---------------- statements ---------------- */

static void emit_stmts(Em *em, Stmt **body, int n) {
    for (int i = 0; i < n; i++) emit_stmt(em, body[i]);
}

static void emit_assign(Em *em, Expr *e) {
    Expr *lhs = e->lhs;
    Type *lt = lhs->type;
    const char *cop = e->op == T_PLUSEQ ? "+=" : e->op == T_MINUSEQ ? "-="
                     : e->op == T_STAREQ ? "*=" : e->op == T_SLASHEQ ? "/="
                     : e->op == T_PERCENTEQ ? "%=" : e->op == T_AMPEQ ? "&="
                     : e->op == T_PIPEEQ ? "|=" : e->op == T_CARETEQ ? "^="
                     : e->op == T_SHLEQ ? "<<=" : e->op == T_SHREQ ? ">>=" : "=";

    /* string += x  →  s = concat(s, x) */
    bool str_append = e->op == T_PLUSEQ && lt->kind == TY_STRING;

    if (lhs->kind == EX_IDENT) {
        const char *n = lhs->local->cname;
        if (!type_is_ref(lt)) {
            const char *lo, *hi;
            if (g_checks && (e->op == T_PLUSEQ || e->op == T_MINUSEQ || e->op == T_STAREQ) &&
                int_bounds(lt, &lo, &hi)) {
                const char *fn = e->op == T_PLUSEQ ? "vt_ck_add"
                               : e->op == T_MINUSEQ ? "vt_ck_sub" : "vt_ck_mul";
                ind(em);
                sb_printf(em->out, "%s = %s(%s, %s, %s, %s, \"%s\", %d);\n", n, fn, n,
                          ex_v(em, e->rhs, lt), lo, hi,
                          c_escape(e->loc.file, strlen(e->loc.file)), e->loc.line);
                return;
            }
            ind(em);
            sb_printf(em->out, "%s %s %s;\n", n, cop, ex_v(em, e->rhs, lt));
            return;
        }
        const char *t = newtemp(em, lt, false);
        ind(em);
        if (str_append)
            sb_printf(em->out, "%s = vt_str_concat(%s, %s);\n", t, n, ex_b(em, e->rhs));
        else
            sb_printf(em->out, "%s = %s;\n", t, ex_o(em, e->rhs, lt));
        ind(em);
        sb_printf(em->out, "vt_release(%s);\n", n);
        ind(em);
        sb_printf(em->out, "%s = %s;\n", n, t);
        return;
    }

    bool ck_compound = g_checks &&
                       (e->op == T_PLUSEQ || e->op == T_MINUSEQ || e->op == T_STAREQ);
    const char *ck_fn = e->op == T_PLUSEQ ? "vt_ck_add"
                      : e->op == T_MINUSEQ ? "vt_ck_sub" : "vt_ck_mul";

    if (lhs->kind == EX_MEMBER) {
        if (lhs->sd) { /* struct field: plain C lvalue */
            const char *fname = lhs->sd->is_extern ? lhs->name
                                                   : arena_printf(&g_arena, "f_%s", lhs->name);
            const char *lo, *hi;
            if (ck_compound && int_bounds(lt, &lo, &hi)) {
                /* pointer temp: evaluate the receiver once */
                ind(em);
                sb_printf(em->out,
                          "{ %s *_pf = &(%s).%s; *_pf = %s(*_pf, %s, %s, %s, \"%s\", %d); }\n",
                          c_type(lt), ex_b(em, lhs->lhs), fname, ck_fn, ex_v(em, e->rhs, lt), lo,
                          hi, c_escape(e->loc.file, strlen(e->loc.file)), e->loc.line);
                return;
            }
            ind(em);
            sb_printf(em->out, "(%s).%s %s %s;\n", ex_b(em, lhs->lhs), fname, cop,
                      ex_v(em, e->rhs, lt));
            return;
        }
        /* class field */
        Field *f = NULL;
        class_find_field(lhs->cls, lhs->name, &f);
        bool weak = f && f->type->weak;
        const char *tr = newtemp(em, lhs->lhs->type, false);
        ind(em);
        sb_printf(em->out, "%s = %s;\n", tr, ex_b(em, lhs->lhs));
        const char *slot = arena_printf(&g_arena, "((%s*)%s)->f_%s", class_cname(lhs->cls),
                                        guard_ptr((char *)tr, lhs->lhs->type, "writing a member",
                                                  e->loc),
                                        lhs->name);
        if (!type_is_ref(lt)) {
            const char *lo, *hi;
            if (ck_compound && int_bounds(lt, &lo, &hi)) {
                ind(em);
                sb_printf(em->out, "%s = %s(%s, %s, %s, %s, \"%s\", %d);\n", slot, ck_fn, slot,
                          ex_v(em, e->rhs, lt), lo, hi,
                          c_escape(e->loc.file, strlen(e->loc.file)), e->loc.line);
                return;
            }
            ind(em);
            sb_printf(em->out, "%s %s %s;\n", slot, cop, ex_v(em, e->rhs, lt));
            return;
        }
        if (weak) {
            ind(em);
            sb_printf(em->out, "vt_weak_set((void**)&%s, %s);\n", slot, ex_v(em, e->rhs, f->type));
            return;
        }
        const char *tv = newtemp(em, lt, false);
        ind(em);
        if (str_append)
            sb_printf(em->out, "%s = vt_str_concat(%s, %s);\n", tv, slot, ex_b(em, e->rhs));
        else
            sb_printf(em->out, "%s = %s;\n", tv, ex_o(em, e->rhs, f ? f->type : lt));
        ind(em);
        sb_printf(em->out, "vt_release(%s);\n", slot);
        ind(em);
        sb_printf(em->out, "%s = %s;\n", slot, tv);
        return;
    }

    /* index assignment: vt_arr_set handles retain/release */
    Expr *arr = lhs->lhs, *idx = lhs->rhs;
    Type *et = lt;
    const char *ta = newtemp(em, arr->type, false);
    const char *ti = newtemp(em, idx->type, false);
    const char *tv = newtemp(em, et, false);
    ind(em);
    sb_printf(em->out, "%s = %s;\n", ta, ex_b(em, arr));
    ind(em);
    sb_printf(em->out, "%s = %s;\n", ti, ex_b(em, idx));
    const char *fl = arena_printf(&g_arena, "\"%s\", %d",
                                  c_escape(lhs->loc.file, strlen(lhs->loc.file)), lhs->loc.line);
    if (e->op == T_ASSIGN) {
        ind(em);
        sb_printf(em->out, "%s = %s;\n", tv, ex_v(em, e->rhs, et));
    } else if (str_append) {
        ind(em);
        sb_printf(em->out, "%s = vt_str_concat(*(VtString**)vt_arr_at(%s, %s, %s), %s);\n", tv, ta,
                  ti, fl, ex_b(em, e->rhs));
    } else {
        const char *lo, *hi;
        if (ck_compound && int_bounds(et, &lo, &hi)) {
            ind(em);
            sb_printf(em->out,
                      "%s = %s(*(%s*)vt_arr_atp(%s, %s, sizeof(%s), %s), %s, %s, %s, %s);\n",
                      tv, ck_fn, c_type(et), ta, ti, c_type(et), fl, ex_v(em, e->rhs, et), lo, hi,
                      fl);
        } else {
            /* the compound operator minus its trailing '=' is the plain binary op */
            char *bop = arena_strndup(&g_arena, cop, strlen(cop) - 1);
            ind(em);
            sb_printf(em->out, "%s = *(%s*)vt_arr_atp(%s, %s, sizeof(%s), %s) %s %s;\n", tv,
                      c_type(et), ta, ti, c_type(et), fl, bop, ex_v(em, e->rhs, et));
        }
    }
    ind(em);
    if (!type_is_ref(et))
        /* non-ref element: no retain/release, so store inline through the
           inlined bounds-checked slot — lets the C compiler hoist/vectorize
           instead of emitting an out-of-line vt_arr_set call per element.
           vt_arr_wri, not vt_arr_ati: same compare plus one predicted-away
           branch that turns a store into a read-only view into a panic.
           Indexing a typed pointer rather than offsetting a char* folds the
           element scale at compile time — see vt_arr_wrp in vyto_rt.h. `ta`
           and `ti` are already spilled to temps above, so naming them twice
           here evaluates nothing twice. The load goes THROUGH vt_arr_wrp
           rather than `ta->data` so a null array panics instead of faulting on
           `->data` before the check runs. */
        sb_printf(em->out, "*(%s*)vt_arr_wrp(%s, %s, sizeof(%s), %s) = %s;\n", c_type(et), ta, ti,
                  c_type(et), fl, tv);
    else
        sb_printf(em->out, "vt_arr_set(%s, %s, &%s, %s);\n", ta, ti, tv, fl);
    if (str_append) {
        ind(em);
        sb_printf(em->out, "VT_RELEASE(%s);\n", tv); /* concat result was +1; set retained it */
    }
}

/* A return may fire while enclosing statements (e.g. a for-each holding its
   iterated array in an owned spill temp) still have live stmt temps below the
   return's watermark. Emit releases for them on this path only — without
   unregistering, since the enclosing statement's own end-of-stmt flush must
   still cover the fall-through path. VT_RELEASE nulls the temp, and every ref
   temp starts at 0, so the two paths each release exactly once. */
static void release_outer_stmt_temps(Em *em, int wm) {
    for (int i = wm - 1; i >= 0; i--) {
        ind(em);
        sb_printf(em->out, "VT_RELEASE(%s);\n", em->stmt_temps[i]);
    }
}

static void release_for_jump(Em *em, bool through_loop) {
    for (EScope *s = em->scope; s; s = s->parent) {
        escope_release(em, s);
        if (through_loop && s->is_loop) break;
        if (!s->parent) break;
    }
}

static void emit_stmt(Em *em, Stmt *s) {
    int wm = em->nstmt;
    switch (s->kind) {
    case ST_LET: {
        Type *t = s->local->type;
        if (type_is_ref(t)) {
            ind(em);
            sb_printf(em->out, "%s %s = %s;\n", c_type(t), s->local->cname, ex_o(em, s->init, t));
            ereg(em, s->local->cname, t);
        } else {
            ind(em);
            sb_printf(em->out, "%s %s = %s;\n", c_type(t), s->local->cname, ex_v(em, s->init, t));
        }
        break;
    }
    case ST_EXPR:
        if (s->expr->kind == EX_ASSIGN) {
            emit_assign(em, s->expr);
        } else {
            char *f = ex_b(em, s->expr);
            ind(em);
            if (s->expr->type->kind == TY_VOID) sb_printf(em->out, "%s;\n", f);
            else sb_printf(em->out, "(void)(%s);\n", f);
        }
        break;
    case ST_IF: {
        const char *tc = newtemp(em, s->expr->type, false);
        ind(em);
        sb_printf(em->out, "%s = %s;\n", tc, ex_b(em, s->expr));
        flush_temps(em, wm, true);
        ind(em);
        sb_printf(em->out, "if (%s) {\n", tc);
        em->indent++;
        epush(em, false);
        emit_stmts(em, s->body, s->nbody);
        epop(em);
        em->indent--;
        if (s->els) {
            ind(em);
            sb_puts(em->out, "} else {\n");
            em->indent++;
            epush(em, false);
            emit_stmts(em, s->els, s->nels);
            epop(em);
            em->indent--;
        }
        ind(em);
        sb_puts(em->out, "}\n");
        break;
    }
    case ST_WHILE: {
        ind(em);
        sb_puts(em->out, "for (;;) {\n");
        em->indent++;
        EScope *ls = loop_begin(em);
        int cwm = em->nstmt;
        const char *tc = newtemp(em, s->expr->type, false);
        ind(em);
        sb_printf(em->out, "%s = %s;\n", tc, ex_b(em, s->expr));
        flush_temps(em, cwm, true);
        ind(em);
        sb_printf(em->out, "if (!%s) break;\n", tc);
        epush(em, false);
        emit_stmts(em, s->body, s->nbody);
        epop(em);
        epop(em);
        em->indent--;
        ind(em);
        sb_puts(em->out, "}\n");
        loop_end(em, ls);
        break;
    }
    case ST_FOR_RANGE: {
        const char *lo = newtemp(em, s->range_lo->type, false);
        const char *hi = newtemp(em, s->range_hi->type, false);
        ind(em);
        sb_printf(em->out, "%s = %s;\n", lo, ex_b(em, s->range_lo));
        ind(em);
        sb_printf(em->out, "%s = %s;\n", hi, ex_b(em, s->range_hi));
        flush_temps(em, wm, true);
        ind(em);
        sb_printf(em->out, "for (int64_t %s = %s; %s < %s; %s++) {\n", s->local->cname, lo,
                  s->local->cname, hi, s->local->cname);
        em->indent++;
        EScope *ls = loop_begin(em);
        emit_stmts(em, s->body, s->nbody);
        epop(em);
        em->indent--;
        ind(em);
        sb_puts(em->out, "}\n");
        loop_end(em, ls);
        break;
    }
    case ST_FOR_EACH: {
        Type *et = s->local->type;
        /* The array is held at +1 for the whole loop, like ST_FOR_ITER's
           container. It used to be borrowed, and `for (let b in xs) { xs = []; }`
           freed the array under the loop: the next condition read ->len from
           freed memory (heap-use-after-free under ASan). One retain/release per
           loop, not per element. Registered in the ENCLOSING scope, so `return`
           releases it and `break` -- which stays in that scope -- does not. */
        const char *ta = newtemp(em, s->iter->type, false);
        ind(em);
        sb_printf(em->out, "%s = %s;\n", ta, ex_o(em, s->iter, s->iter->type));
        ereg(em, ta, s->iter->type);
        ind(em);
        const char *iv = arena_printf(&g_arena, "_i%d", em->tempc++);
        sb_printf(em->out, "for (int64_t %s = 0; %s < vt_len(%s, \"%s\", %d); %s++) {\n", iv, iv,
                  ta, c_escape(s->loc.file, strlen(s->loc.file)), s->loc.line, iv);
        em->indent++;
        EScope *ls = loop_begin(em);
        ind(em);
        /* iv runs [0, len) and the load sits right after the loop condition, so
           the index is in bounds by construction — skip the per-element bounds
           check (raw slot read) and let the C compiler vectorize the loop.
           ta->data/->len are reloaded each iteration, so a body that grows the
           array (aliased push) stays correct, matching vt_arr_at semantics. */
        sb_printf(em->out, "%s %s = ((%s*)%s->data)[%s];\n", c_type(et),
                  s->local->cname, c_type(et), ta, iv);
        if (type_is_ref(et)) {
            ind(em);
            sb_printf(em->out, "vt_retain(%s);\n", s->local->cname);
            ereg(em, s->local->cname, et);
        }
        emit_stmts(em, s->body, s->nbody);
        epop(em);
        em->indent--;
        ind(em);
        sb_puts(em->out, "}\n");
        loop_end(em, ls);
        /* Drop the loop's hold as soon as the loop is done (normal exit and
           `break` both land here), not at the end of the enclosing scope --
           otherwise `for (o in xs) {...} xs = [];` would keep every element
           alive until the function returned. VT_RELEASE nulls the slot, so
           the scope-exit release registered above becomes a no-op; it is
           still what covers a `return` out of the body. */
        ind(em);
        sb_printf(em->out, "VT_RELEASE(%s);\n", ta);
        break;
    }
    case ST_FOR_ENUM: {
        /* for (let v in Color). The variant values are compile-time constants,
           so this is a static table in rodata plus a plain indexed loop — no
           allocation, no refcount, and nothing to release. The table is written
           once per enum on first use, like the name and find tables, so an enum
           nobody iterates costs nothing.

           A table rather than a 0..count range because an enum may be sparse or
           explicitly valued (PgMsg { Auth = 82, ... }); iterating the ordinals
           would be wrong for exactly the enums whose values were pinned on
           purpose. */
        EnumDecl *ed = s->iter_enum;
        if (!ed->vals_tbl_emitted) {
            ed->vals_tbl_emitted = true;
            SBuf *ax = em->aux;
            sb_printf(ax, "static const int64_t v_enm_%s_%s_vals[%d] = {",
                      ed->module->name, ed->name, ed->nvariants);
            for (int i = 0; i < ed->nvariants; i++)
                sb_printf(ax, "%s%lldLL", i ? ", " : "",
                          (long long)ed->variants[i].value);
            sb_puts(ax, "};\n");
        }
        const char *iv = arena_printf(&g_arena, "_i%d", em->tempc++);
        ind(em);
        sb_printf(em->out, "for (int64_t %s = 0; %s < %d; %s++) {\n",
                  iv, iv, ed->nvariants, iv);
        em->indent++;
        EScope *ls = loop_begin(em);
        ind(em);
        sb_printf(em->out, "int64_t %s = v_enm_%s_%s_vals[%s];\n",
                  s->local->cname, ed->module->name, ed->name, iv);
        emit_stmts(em, s->body, s->nbody);
        epop(em);
        em->indent--;
        ind(em);
        sb_puts(em->out, "}\n");
        loop_end(em, ls);
        break;
    }
    case ST_FOR_ITER: {
        /* for (let x in c) over a class with len()/at(i). The checker built the
           two calls as ordinary AST, so this is a plain index loop.

           The container is held at +1 for the whole loop, which is stricter
           than the array path (which borrows): unlike an array read, every
           iteration re-enters user code, and at() can drop the caller's last
           reference. ereg puts the release in the *enclosing* scope, so a
           `return` releases it and a `break` correctly does not. */
        Type *ct = s->iter_local->type, *et = s->local->type;
        ind(em);
        sb_printf(em->out, "%s %s = %s;\n", c_type(ct), s->iter_local->cname,
                  ex_o(em, s->iter, ct));
        ereg(em, s->iter_local->cname, ct);
        flush_temps(em, wm, true);
        int cwm = em->nstmt;
        ind(em);
        /* len() is re-evaluated each iteration, matching the array path above:
           a body that grows the container stays correct, and hoisting would
           run at(i) past the end for a body that shrinks it. */
        sb_printf(em->out, "for (int64_t %s = 0; %s < %s; %s++) {\n", s->index_local->cname,
                  s->index_local->cname, ex_b(em, s->len_call), s->index_local->cname);
        em->indent++;
        EScope *ls = loop_begin(em);
        ind(em);
        /* at() returns +1 for a ref (emit_call marks it fresh), so ex_o adds
           nothing and epop's release below is the matching -1. */
        sb_printf(em->out, "%s %s = %s;\n", c_type(et), s->local->cname,
                  ex_o(em, s->at_call, et));
        if (type_is_ref(et)) ereg(em, s->local->cname, et);
        flush_temps(em, cwm, true);
        emit_stmts(em, s->body, s->nbody);
        epop(em);
        em->indent--;
        ind(em);
        sb_puts(em->out, "}\n");
        loop_end(em, ls);
        /* Same early drop as ST_FOR_EACH: release the container when the loop
           ends rather than when the enclosing scope does. */
        ind(em);
        sb_printf(em->out, "VT_RELEASE(%s);\n", s->iter_local->cname);
        break;
    }
    case ST_SWITCH: {
        /* Ints get a real C switch, i.e. a jump table. Strings get an
           if/else-if chain over vt_str_eq, because C cannot switch on one.
           Either way there is no fallthrough: each arm ends with its own
           break, and a Vyto `break` inside an arm was already rewritten to a
           goto by ST_BREAK above. */
        Type *st = s->expr->type;
        bool is_str = st->kind == TY_STRING;
        ind(em);
        sb_puts(em->out, "{\n");
        em->indent++;
        epush(em, false);
        em->scope->is_switch = true;
        /* The subject goes in a scope-registered slot rather than a statement
           temp: a `break` or `return` out of an arm jumps past the trailing
           flush, and release_for_jump walks scopes. */
        const char *sv = newtemp(em, st, false);
        ind(em);
        sb_printf(em->out, "%s = %s;\n", sv, ex_o(em, s->expr, st));
        ereg(em, sv, st);
        flush_temps(em, wm, true);

        if (is_str) {
            bool first = true;
            SwitchArm *dflt = NULL;
            for (int a = 0; a < s->narms; a++) {
                SwitchArm *arm = &s->arms[a];
                if (arm->is_default) { dflt = arm; continue; }
                ind(em);
                sb_printf(em->out, "%sif (", first ? "" : "else ");
                for (int j = 0; j < arm->nvalues; j++)
                    sb_printf(em->out, "%svt_str_eq(%s, %s)", j ? " || " : "", sv,
                              ex_b(em, arm->values[j]));
                sb_puts(em->out, ") {\n");
                first = false;
                em->indent++;
                epush(em, false);
                int awm = em->nstmt;
                emit_stmts(em, arm->body, arm->nbody);
                flush_temps(em, awm, true);
                epop(em);
                em->indent--;
                ind(em);
                sb_puts(em->out, "}\n");
            }
            /* The default arm becomes the trailing else, wherever it was
               written. With no other arm it is an unconditional block. */
            if (dflt) {
                ind(em);
                sb_printf(em->out, "%s{\n", first ? "" : "else ");
                em->indent++;
                epush(em, false);
                int awm = em->nstmt;
                emit_stmts(em, dflt->body, dflt->nbody);
                flush_temps(em, awm, true);
                epop(em);
                em->indent--;
                ind(em);
                sb_puts(em->out, "}\n");
            }
        } else {
            /* An unsigned subject needs an unsigned label, or the conversion
               is implementation-defined for values above the signed max. */
            const char *sfx = (st->kind == TY_U64 || st->kind == TY_CULONG) ? "ULL" : "LL";
            ind(em);
            sb_printf(em->out, "switch (%s) {\n", sv);
            for (int a = 0; a < s->narms; a++) {
                SwitchArm *arm = &s->arms[a];
                if (arm->is_default) {
                    ind(em);
                    sb_puts(em->out, "default: {\n");
                } else {
                    for (int j = 0; j < arm->nvalues; j++) {
                        ind(em);
                        sb_printf(em->out, "case %lld%s:%s\n",
                                  (long long)arm->values[j]->ival, sfx,
                                  j == arm->nvalues - 1 ? " {" : "");
                    }
                }
                em->indent++;
                epush(em, false);
                int awm = em->nstmt;
                emit_stmts(em, arm->body, arm->nbody);
                flush_temps(em, awm, true);
                epop(em);
                ind(em);
                sb_puts(em->out, "break;\n");
                em->indent--;
                ind(em);
                sb_puts(em->out, "}\n");
            }
            ind(em);
            sb_puts(em->out, "}\n");
        }
        epop(em);
        em->indent--;
        ind(em);
        sb_puts(em->out, "}\n");
        break;
    }
    case ST_RETURN: {
        if (s->expr && s->expr->type->kind != TY_VOID) {
            Type *rt = em->fn->ret;
            if (type_is_ref(rt)) {
                const char *tr = newtemp(em, rt, false);
                ind(em);
                sb_printf(em->out, "%s = %s;\n", tr, ex_o(em, s->expr, rt));
                flush_temps(em, wm, true);
                release_outer_stmt_temps(em, wm);
                release_for_jump(em, false);
                ind(em);
                sb_printf(em->out, "return %s;\n", tr);
            } else {
                const char *tr = newtemp(em, rt, false);
                ind(em);
                sb_printf(em->out, "%s = %s;\n", tr, ex_v(em, s->expr, rt));
                flush_temps(em, wm, true);
                release_outer_stmt_temps(em, wm);
                release_for_jump(em, false);
                ind(em);
                sb_printf(em->out, "return %s;\n", tr);
            }
        } else {
            flush_temps(em, wm, true);
            release_outer_stmt_temps(em, wm);
            release_for_jump(em, false);
            ind(em);
            sb_puts(em->out, "return;\n");
        }
        em->nstmt = wm;
        return;
    }
    case ST_BREAK: {
        release_for_jump(em, true);
        ind(em);
        /* If a switch scope sits between here and the target loop, a plain C
           `break` would leave the switch instead. Jump past the loop instead,
           and mark it so the label gets emitted. `continue` needs none of this:
           C's continue already binds to the loop. */
        EScope *target = NULL;
        for (EScope *sc = em->scope; sc; sc = sc->parent) {
            if (sc->is_switch) target = target ? target : sc;   /* crossed one */
            if (sc->is_loop) {
                if (target) { target = sc; sc->needs_label = true; }
                else target = NULL;
                break;
            }
        }
        if (target && target->is_loop) sb_printf(em->out, "goto _lb%d;\n", target->loop_id);
        else sb_puts(em->out, "break;\n");
        return;
    }
    case ST_CONTINUE:
        release_for_jump(em, true);
        ind(em);
        sb_puts(em->out, "continue;\n");
        return;
    case ST_BLOCK:
        ind(em);
        sb_puts(em->out, "{\n");
        em->indent++;
        epush(em, false);
        emit_stmts(em, s->body, s->nbody);
        epop(em);
        em->indent--;
        ind(em);
        sb_puts(em->out, "}\n");
        break;
    case ST_ARENA:
        /* open a region at block entry, bulk-free it at the single fall-through
           exit (return/break/continue out of an arena are rejected by the
           checker, so there is no other exit path to clean up). */
        ind(em);
        sb_puts(em->out, "{\n");
        em->indent++;
        ind(em);
        sb_printf(em->out, "VtRegion _rgn%d; vt_region_open(&_rgn%d);\n", s->region, s->region);
        epush(em, false);
        emit_stmts(em, s->body, s->nbody);
        epop(em);
        ind(em);
        sb_printf(em->out, "vt_region_close(&_rgn%d);\n", s->region);
        em->indent--;
        ind(em);
        sb_puts(em->out, "}\n");
        break;
    }
    flush_temps(em, wm, true);
}

/* ---------------- functions ---------------- */

/* Cross-module inlining of small value-struct methods.
 *
 * One .c/.o per module means a call to Vec3.cross() from another module is a
 * real call across a translation unit, and no C compiler can see through it.
 * For a value type that costs more than the arithmetic it performs: the
 * rasterizer spike measured ~2x against hand C, all of it per-triangle geom
 * calls (see local/docs/RASTER3D-SPIKE.md), while its per-pixel loop was at
 * parity.
 *
 * So: emit qualifying struct methods as `static inline` in the module HEADER
 * instead of the .c, letting every consumer inline them. The bar is
 * deliberately strict — this is a body duplicated into every TU that includes
 * the header, so it must be small, pure arithmetic with no runtime calls, no
 * refcounting and no control flow beyond a straight-line `return`.
 *
 * Conditions, all required:
 *   - a STRUCT method (value receiver; classes are refcounted)
 *   - non-generic, non-virtual, not extern, no captures
 *   - returns a non-ref value; every param and the receiver non-ref
 *   - body is only ST_LET / ST_RETURN, at most INLINE_MAX_STMTS of them
 *   - no allocation, no closures, no calls other than to other inline-able
 *     value-struct methods and math builtins
 */
#define INLINE_MAX_STMTS 6

static bool inline_expr_ok(Expr *e);

static bool inline_exprs_ok(Expr **xs, int n) {
    for (int i = 0; i < n; i++)
        if (!inline_expr_ok(xs[i])) return false;
    return true;
}

/* Whether a callee may appear inside an inline-able body. Only another
   inline-able value-struct method: anything else may pull in the runtime, and
   a call we cannot see through defeats the point anyway. */
static bool fn_is_inlinable(FnDecl *fd);

static bool inline_expr_ok(Expr *e) {
    if (!e) return true;
    /* A ref-typed subexpression means refcounting, which the header form must
       never carry. */
    if (e->type && type_is_ref(e->type)) return false;
    switch (e->kind) {
    case EX_INT: case EX_FLOAT: case EX_BOOL: case EX_NULL:
    case EX_THIS:
        return true;
    case EX_IDENT:
        /* locals, params and consts only — a global could be anything. */
        return e->ref == REF_LOCAL || e->ref == REF_PARAM || e->ref == REF_CONST;
    case EX_UN:
        return inline_expr_ok(e->lhs);
    case EX_BIN:
        return inline_expr_ok(e->lhs) && inline_expr_ok(e->rhs);
    case EX_AS:
        return inline_expr_ok(e->lhs);
    case EX_MEMBER:
        /* field read off a value struct (this.x, v.y) */
        return e->ref == REF_FIELD && inline_expr_ok(e->lhs);
    case EX_CALL:
        /* struct construction — Vec3(x, y, z) — is an EX_CALL with sd set and
           ref left REF_NONE by the checker (src/check.c:1654-1668). */
        if (e->sd && e->ref == REF_NONE) return inline_exprs_ok(e->args, e->nargs);
        if (e->is_super_call) return false;
        if (e->ref == REF_METHOD) {
            FnDecl *m = e->method;
            if (!m || !m->sowner || m->vslot >= 0) return false;
            if (!fn_is_inlinable(m)) return false;
            return inline_expr_ok(e->lhs->lhs) && inline_exprs_ok(e->args, e->nargs);
        }
        if (e->ref == REF_GLOBAL_FN) {
            FnDecl *fd = e->decl ? e->decl->fn : NULL;
            if (!fn_is_inlinable(fd)) return false;
            return inline_exprs_ok(e->args, e->nargs);
        }
        return false;   /* builtins, extern, closures, vtable dispatch */
    default:
        return false;   /* strings, arrays, maps, index, new, arrow, strconv */
    }
}

static bool inline_body_ok(Stmt **body, int nbody) {
    if (nbody == 0 || nbody > INLINE_MAX_STMTS) return false;
    bool saw_return = false;
    for (int i = 0; i < nbody; i++) {
        Stmt *s = body[i];
        switch (s->kind) {
        case ST_LET:
            if (s->decl_type && type_is_ref(s->decl_type)) return false;
            if (s->local && s->local->type && type_is_ref(s->local->type)) return false;
            if (!inline_expr_ok(s->init)) return false;
            break;
        case ST_RETURN:
            if (!inline_expr_ok(s->expr)) return false;
            saw_return = true;
            break;
        default:
            return false;   /* if/while/for/switch/arena/break/... */
        }
    }
    return saw_return;
}

/* The shared gate. Memoized: the predicate recurses through calls, and both
   the header pass and the body pass ask the same question. */
static bool fn_is_inlinable(FnDecl *fd) {
    if (!fd) return false;
    if (fd->inline_state != 0) return fd->inline_state > 0;
    /* Mark in-progress as "no" so a recursive method terminates conservatively
       (and stays out of the header, which is what we want for one anyway). */
    fd->inline_state = -1;

    if (!fd->sowner) return false;              /* value structs only */
    if (fd->owner) return false;                /* class method: refcounted */
    if (fd->is_virtual || fd->is_override) return false;
    if (fd->is_extern || fd->is_builder) return false;
    if (fd->ntyparams > 0) return false;        /* uninstantiated template */
    if (fd->ncaptures > 0) return false;
    if (fd->has_region) return false;
    if (!fd->ret || fd->ret->kind == TY_VOID) return false;
    if (type_is_ref(fd->ret)) return false;
    for (int i = 0; i < fd->nparams; i++)
        if (type_is_ref(fd->params[i].type)) return false;
    if (!inline_body_ok(fd->body, fd->nbody)) return false;

    fd->inline_state = 1;
    return true;
}

/* A function some module uses as a closure value (Decl.as_value): the thunk
   that adapts it to the closure calling convention, and the singleton closure
   every use hands out. Declared in the header and defined in the .c of the
   function's own module, so two modules that both pass `f` share one closure
   instead of each needing its own static copy (which only the first module to
   use `f` used to get: the second failed to link).

   The singleton has no environment, so it holds no reference and cannot be
   part of a cycle. Its cache keeps it for the life of the program, as
   before. Keyed on the mangled cname, not fd->name: every instantiation of
   a generic fn shares the source name. */
static void fn_value_sig(SBuf *b, FnDecl *fd) {
    sb_printf(b, "%s %s__w(VtObj* _e", c_type(fd->ret), fn_cname(fd));
    for (int i = 0; i < fd->nparams; i++)
        sb_printf(b, ", %s a%d", c_type(fd->params[i].type), i);
    sb_puts(b, ")");
}
static void fn_value_hdr(SBuf *h, Decl *d, FnDecl *fd) {
    if (!d || !d->as_value) return;
    fn_value_sig(h, fd);
    sb_printf(h, ";\nextern VtClosure* %s__c;\n", fn_cname(fd));
}
static void fn_value_defs(SBuf *c, Decl *d, FnDecl *fd) {
    if (!d || !d->as_value) return;
    fn_value_sig(c, fd);
    sb_puts(c, " { (void)_e; ");
    if (fd->ret->kind != TY_VOID) sb_puts(c, "return ");
    sb_printf(c, "%s(", fn_cname(fd));
    for (int i = 0; i < fd->nparams; i++) sb_printf(c, "%sa%d", i ? ", " : "", i);
    sb_puts(c, "); }\n");
    sb_printf(c, "VtClosure* %s__c;\n", fn_cname(fd));
}
static char *fn_proto(FnDecl *fd, bool with_names) {
    SBuf sb;
    sb_init(&sb);
    sb_printf(&sb, "%s %s(", c_type(fd->ret), fn_cname(fd));
    bool first = true;
    /* A static belongs to a class for naming only: no receiver, so no self. */
    if (fd->owner && !fd->is_static) {
        sb_printf(&sb, "%s* self", class_cname(fd->owner));
        first = false;
    } else if (fd->sowner) {
        sb_printf(&sb, "%s self", struct_cname(fd->sowner));
        first = false;
    }
    for (int i = 0; i < fd->nparams; i++) {
        if (!first) sb_puts(&sb, ", ");
        first = false;
        sb_printf(&sb, "%s", c_type(fd->params[i].type));
        if (with_names)
            sb_printf(&sb, " %s",
                      fd->params[i].local ? fd->params[i].local->cname
                                          : arena_printf(&g_arena, "p_%s", fd->params[i].name));
    }
    if (first) sb_puts(&sb, "void");
    sb_puts(&sb, ")");
    char *out = arena_strdup(&g_arena, sb.data);
    sb_free(&sb);
    return out;
}

static void emit_fn(Em *base, FnDecl *fd, ClassDecl *cls, SBuf *dst) {
    Em em = {0};
    em.mod = base->mod;
    em.aux = base->aux;
    em.fn = fd;
    em.cls = cls;
    SBuf pre, out;
    sb_init(&pre);
    sb_init(&out);
    em.pre = &pre;
    em.out = &out;
    em.indent = 1;
    epush(&em, false);
    retain_assigned_params(&em, fd);
    emit_stmts(&em, fd->body, fd->nbody);
    escope_release(&em, em.scope);

    /* An inline-able value method's body lives in the module header instead,
       so other modules can see through the call (see fn_is_inlinable). */
    if (fn_is_inlinable(fd)) sb_puts(dst, "static inline ");
    sb_printf(dst, "%s {\n", fn_proto(fd, true));
    sb_puts(dst, pre.data);
    sb_puts(dst, out.data);
    if (fd->ret->kind != TY_VOID)
        sb_printf(dst, "    { %s _dead = {0}; return _dead; }\n", c_type(fd->ret));
    sb_puts(dst, "}\n\n");
    sb_free(&pre);
    sb_free(&out);
}

/* ---------------- classes ---------------- */

static FnDecl *vslot_impl(ClassDecl *cd, int slot) {
    for (ClassDecl *k = cd; k; k = k->parent)
        for (int i = 0; i < k->nmethods; i++)
            if (k->methods[i]->vslot == slot) return k->methods[i];
    return NULL;
}

static void emit_class_infra(Em *base, ClassDecl *cd, SBuf *dst) {
    const char *cn = class_cname(cd);

    /* deinit */
    sb_printf(dst, "void %s__deinit(void* vself) {\n", cn);
    sb_printf(dst, "    %s* self = vself; (void)self;\n", cn);
    if (cd->deinit_body) {
        Em em = {0};
        em.mod = base->mod;
        em.aux = base->aux;
        FnDecl dd = {0};
        dd.name = "deinit";
        dd.module = base->mod;
        dd.owner = cd;
        dd.ret = NEW(Type); /* TY_VOID zero value */
        dd.body = cd->deinit_body;
        dd.nbody = cd->ndeinit;
        em.fn = &dd;
        em.cls = cd;
        SBuf pre, out;
        sb_init(&pre);
        sb_init(&out);
        em.pre = &pre;
        em.out = &out;
        em.indent = 1;
        epush(&em, false);
        emit_stmts(&em, cd->deinit_body, cd->ndeinit);
        escope_release(&em, em.scope);
        sb_puts(dst, pre.data);
        sb_puts(dst, out.data);
        sb_free(&pre);
        sb_free(&out);
    }
    for (int i = 0; i < cd->nfields; i++) {
        Field *f = &cd->fields[i];
        if (type_is_ref(f->type)) {
            if (f->type->weak)
                sb_printf(dst, "    vt_weak_drop((void**)&self->f_%s);\n", f->name);
            else
                sb_printf(dst, "    vt_release(self->f_%s);\n", f->name);
        }
    }
    if (cd->parent)
        sb_printf(dst, "    %s__deinit(vself);\n", class_cname(cd->parent));
    sb_puts(dst, "}\n");

    /* vtable + type */
    if (cd->nvslots > 0) {
        sb_printf(dst, "static void* %s__vtbl[] = {", cn);
        for (int s = 0; s < cd->nvslots; s++) {
            FnDecl *impl = vslot_impl(cd, s);
            sb_printf(dst, "%s(void*)%s", s ? ", " : "", fn_cname(impl));
        }
        sb_puts(dst, "};\n");
    }
    sb_printf(dst, "const VtType %s__type = {\"%s\", %s__deinit, %s, %s};\n\n", cn, cd->name, cn,
              cd->parent ? arena_printf(&g_arena, "&%s__type", class_cname(cd->parent)) : "0",
              cd->nvslots > 0 ? arena_printf(&g_arena, "%s__vtbl", cn) : "0");
}

static void emit_class_new(Em *base, ClassDecl *cd, SBuf *dst) {
    (void)base;
    const char *cn = class_cname(cd);
    FnDecl *ctor = NULL;
    for (ClassDecl *k = cd; k && !ctor; k = k->parent) ctor = k->ctor;
    SBuf sb;
    sb_init(&sb);
    sb_printf(&sb, "%s* %s__new(", cn, cn);
    if (!ctor || ctor->nparams == 0) sb_puts(&sb, "void");
    else
        for (int i = 0; i < ctor->nparams; i++)
            sb_printf(&sb, "%s%s a%d", i ? ", " : "", c_type(ctor->params[i].type), i);
    sb_puts(&sb, ")");
    sb_printf(dst, "%s {\n", sb.data);
    sb_free(&sb);
    sb_printf(dst, "    %s* self = vt_alloc(sizeof(%s), &%s__type);\n", cn, cn, cn);
    if (ctor) {
        sb_printf(dst, "    %s((%s*)self", fn_cname(ctor), class_cname(ctor->owner));
        for (int i = 0; i < ctor->nparams; i++) sb_printf(dst, ", a%d", i);
        sb_puts(dst, ");\n");
    }
    sb_puts(dst, "    return self;\n}\n\n");
}

/* ---------------- module ---------------- */

static void emit_class_struct(ClassDecl *cd, SBuf *h, bool *emitted, ClassDecl **order, int n) {
    /* emit parent (same module) first */
    for (int i = 0; i < n; i++) {
        if (order[i] == cd) {
            if (emitted[i]) return;
            emitted[i] = true;
        }
    }
    if (cd->parent && cd->parent->module == cd->module)
        emit_class_struct(cd->parent, h, emitted, order, n);
    const char *cn = class_cname(cd);
    sb_printf(h, "struct %s {\n", cn);
    if (cd->parent)
        sb_printf(h, "    %s base;\n", class_cname(cd->parent));
    else
        sb_puts(h, "    VtObj hdr;\n");
    for (int i = 0; i < cd->nfields; i++)
        sb_printf(h, "    %s f_%s;\n", c_type(cd->fields[i].type), cd->fields[i].name);
    sb_puts(h, "};\n");
}

/* Guarded so a class named in two headers typedefs once per TU. A repeated
   typedef is a C11 relaxation, not C99, and tcc is a supported backend. */
static void emit_fwd_class(SBuf *h, ClassDecl *cd) {
    const char *cn = class_cname(cd);
    sb_printf(h, "#ifndef VT_FWD_%s\n#define VT_FWD_%s\ntypedef struct %s %s;\n#endif\n",
              cn, cn, cn, cn);
}

static bool sd_seen(StructDecl **arr, int n, StructDecl *sd) {
    for (int i = 0; i < n; i++) if (arr[i] == sd) return true;
    return false;
}

/* Emit a struct's typedef+body, emitting any same-module/instance struct-typed
   field dependencies first (by-value members need a complete type). */
static void emit_one_struct(StructDecl *sd, Module *m, SBuf *h, StructDecl **done, int *ndone) {
    if (sd_seen(done, *ndone, sd)) return;
    for (int f = 0; f < sd->nfields; f++) {
        Type *ft = sd->fields[f].type;
        /* A generic instance is emitted by its *origin's* module, so only
           recurse into one when that module is us -- otherwise the instance's
           own header already defined it and we would redefine the struct. */
        if (ft->kind == TY_STRUCT && !ft->sdecl->is_extern &&
            (ft->sdecl->module == m ||
             (ft->sdecl->generic_origin && ft->sdecl->generic_origin->module == m)))
            emit_one_struct(ft->sdecl, m, h, done, ndone);
    }
    if (sd_seen(done, *ndone, sd)) return;
    done[(*ndone)++] = sd;
    const char *sn = struct_cname(sd);
    sb_printf(h, "typedef struct %s %s;\n", sn, sn);
    sb_printf(h, "struct %s {\n", sn);
    for (int f = 0; f < sd->nfields; f++)
        sb_printf(h, "    %s %s%s;\n", c_type(sd->fields[f].type), sd->is_extern ? "" : "f_",
                  sd->fields[f].name);
    sb_puts(h, "};\n");
}

/* ---- cross-module generic instantiation ---------------------------------
 *
 * A generic instance is emitted into the module that *declared* the generic
 * (check.c, instantiate_*), so `Deque<Node>` used from an app lands in
 * mod_vyto_coll_deque even though Node lives in mod_app. Two properties make
 * that legal without a header cycle:
 *
 *   - A class is always a pointer in C (c_type, TY_CLASS -> "%s*"), so the
 *     defining module's *header* needs only a forward typedef of a foreign
 *     class, never its definition. Foreign structs are by value and do need
 *     the definition -- check.c rejects those up front.
 *   - The defining module's *.c* may include the foreign header outright. A
 *     .c including a header is not a cycle, and the include guards make the
 *     back-edge (mod_app.h -> mod_coll.h) a no-op.
 *
 * Both typedefs and includes are idempotent, so a type reachable from two
 * directions costs nothing. */

typedef struct PtrVec {
    void **v;
    int n, cap;
} PtrVec;

static bool pv_has(PtrVec *pv, void *p) {
    for (int i = 0; i < pv->n; i++) if (pv->v[i] == p) return true;
    return false;
}

static void pv_add(PtrVec *pv, void *p) {
    if (!p || pv_has(pv, p)) return;
    if (pv->n == pv->cap) {
        pv->cap = pv->cap ? pv->cap * 2 : 8;
        pv->v = realloc(pv->v, sizeof(void *) * (size_t)pv->cap);
        if (!pv->v) fatal("out of memory");
    }
    pv->v[pv->n++] = p;
}

/* A foreign class spelled in m's header: forward typedef only (see above).
   Deliberately NOT recursive -- an array/map/fn type spells as VtArray* /
   VtMap* / VtClosure*, so its element type never reaches the header. */
static void note_hdr_type(PtrVec *out, Module *m, Type *t) {
    if (t && t->kind == TY_CLASS && t->cdecl && t->cdecl->module != m)
        pv_add(out, t->cdecl);
}

static void note_hdr_fn(PtrVec *out, Module *m, FnDecl *fd) {
    if (!fd) return;
    for (int i = 0; i < fd->nparams; i++) note_hdr_type(out, m, fd->params[i].type);
    note_hdr_type(out, m, fd->ret);
}

/* Every module a generic instance's *body* may name. Recursive, unlike the
   header walk: a body can spell sizeof(v_app_Point) for a `T = Point[]`
   argument, and `x as T` emits &v_app_Point__type. */
static void note_src_type(PtrVec *out, Module *m, Type *t, int depth) {
    if (!t || depth > 16) return;
    switch (t->kind) {
    case TY_CLASS:
        if (t->cdecl && t->cdecl->module != m) pv_add(out, t->cdecl->module);
        break;
    case TY_STRUCT:
        if (t->sdecl && !t->sdecl->is_extern && t->sdecl->module != m)
            pv_add(out, t->sdecl->module);
        break;
    case TY_ARRAY:
    case TY_MAP:
        note_src_type(out, m, t->elem, depth + 1);
        break;
    case TY_FN:
        for (int i = 0; i < t->nparams; i++) note_src_type(out, m, t->params[i], depth + 1);
        note_src_type(out, m, t->ret, depth + 1);
        break;
    default: break;
    }
}

static void note_src_args(PtrVec *out, Module *m, Type **args, int n) {
    for (int i = 0; i < n; i++) note_src_type(out, m, args[i], 0);
}

void emit_module(Module *m, bool is_entry, bool checks, EntryMode mode, SBuf *h, SBuf *c) {
    g_checks = checks;

    /* Foreign types reached only through a generic instantiation: classes that
       need a forward typedef in the header, modules that need an include in
       the .c. Both are empty for a module that declares no generics. */
    PtrVec fwd = {0}, inc = {0};
    for (int i = 0; i < m->ndecls; i++) {
        Decl *d = m->decls[i];
        if (d->kind == D_FN && d->fn->ntyparams > 0) {
            for (FnDecl *it = d->fn->next_inst; it; it = it->next_inst) {
                note_hdr_fn(&fwd, m, it);
                note_src_args(&inc, m, it->type_args, d->fn->ntyparams);
            }
        } else if (d->kind == D_STRUCT && d->sd->ntyparams > 0) {
            for (StructDecl *it = d->sd->next_inst; it; it = it->next_inst) {
                for (int f = 0; f < it->nfields; f++) note_hdr_type(&fwd, m, it->fields[f].type);
                for (int mi = 0; mi < it->nmethods; mi++) note_hdr_fn(&fwd, m, it->methods[mi]);
                note_src_args(&inc, m, it->type_args, d->sd->ntyparams);
            }
        } else if (d->kind == D_CLASS && d->cd->ntyparams > 0) {
            for (ClassDecl *it = d->cd->next_inst; it; it = it->next_inst) {
                for (int f = 0; f < it->nfields; f++) note_hdr_type(&fwd, m, it->fields[f].type);
                note_hdr_fn(&fwd, m, it->ctor);
                for (int mi = 0; mi < it->nmethods; mi++) note_hdr_fn(&fwd, m, it->methods[mi]);
                note_src_args(&inc, m, it->type_args, d->cd->ntyparams);
            }
        }
    }
    /* A forward-declared class is still an incomplete type in the .c, where
       method bodies dereference it -- so its module is needed there too. */
    for (int i = 0; i < fwd.n; i++) pv_add(&inc, ((ClassDecl *)fwd.v[i])->module);
    for (int i = 0; i < m->ndecls; i++)
        if (m->decls[i]->kind == D_IMPORT) {
            Module *im = m->decls[i]->import_module;
            for (int k = 0; k < inc.n; k++)
                if (inc.v[k] == im) { inc.v[k] = inc.v[--inc.n]; break; }
        }

    /* ---------- header ---------- */
    sb_printf(h, "#ifndef VYTO_MOD_%s_H\n#define VYTO_MOD_%s_H\n", m->name, m->name);
    sb_puts(h, "#include \"vyto_rt.h\"\n");
    for (int i = 0; i < m->ndecls; i++)
        if (m->decls[i]->kind == D_IMPORT)
            sb_printf(h, "#include \"mod_%s.h\"\n", m->decls[i]->import_module->name);
    sb_puts(h, "\n");
    for (int i = 0; i < fwd.n; i++) emit_fwd_class(h, (ClassDecl *)fwd.v[i]);

    /* struct typedefs + bodies (deps-first; generic templates -> instances) */
    int nsd = 0;
    for (int i = 0; i < m->ndecls; i++)
        if (m->decls[i]->kind == D_STRUCT) {
            if (m->decls[i]->sd->ntyparams > 0)
                for (StructDecl *it = m->decls[i]->sd->next_inst; it; it = it->next_inst) nsd++;
            else nsd++;
        }
    StructDecl **sdone = arena_alloc(&g_arena, sizeof(StructDecl *) * (size_t)(nsd ? nsd : 1));
    int nsdone = 0;
    for (int i = 0; i < m->ndecls; i++) {
        if (m->decls[i]->kind != D_STRUCT) continue;
        StructDecl *sd = m->decls[i]->sd;
        if (sd->ntyparams > 0) {
            for (StructDecl *it = sd->next_inst; it; it = it->next_inst)
                emit_one_struct(it, m, h, sdone, &nsdone);
        } else {
            emit_one_struct(sd, m, h, sdone, &nsdone);
        }
    }

    /* class forward typedefs (generic templates -> their instances) */
    int nclasses = 0;
    for (int i = 0; i < m->ndecls; i++)
        if (m->decls[i]->kind == D_CLASS) {
            if (m->decls[i]->cd->ntyparams > 0)
                for (ClassDecl *it = m->decls[i]->cd->next_inst; it; it = it->next_inst) nclasses++;
            else nclasses++;
        }
    ClassDecl **classes = arena_alloc(&g_arena, sizeof(ClassDecl *) * (size_t)(nclasses ? nclasses : 1));
    bool *emitted = arena_alloc(&g_arena, sizeof(bool) * (size_t)(nclasses ? nclasses : 1));
    int ci = 0;
    for (int i = 0; i < m->ndecls; i++)
        if (m->decls[i]->kind == D_CLASS) {
            if (m->decls[i]->cd->ntyparams > 0) {
                for (ClassDecl *it = m->decls[i]->cd->next_inst; it; it = it->next_inst) classes[ci++] = it;
            } else classes[ci++] = m->decls[i]->cd;
        }
    for (int i = 0; i < nclasses; i++) emit_fwd_class(h, classes[i]);
    for (int i = 0; i < nclasses; i++)
        emit_class_struct(classes[i], h, emitted, classes, nclasses);
    for (int i = 0; i < nclasses; i++) {
        const char *cn = class_cname(classes[i]);
        sb_printf(h, "extern const VtType %s__type;\n", cn);
        sb_printf(h, "void %s__deinit(void* vself);\n", cn);
        FnDecl *ctor = NULL;
        for (ClassDecl *k = classes[i]; k && !ctor; k = k->parent) ctor = k->ctor;
        sb_printf(h, "%s* %s__new(", cn, cn);
        if (!ctor || ctor->nparams == 0) sb_puts(h, "void");
        else
            for (int p = 0; p < ctor->nparams; p++)
                sb_printf(h, "%s%s", p ? ", " : "", c_type(ctor->params[p].type));
        sb_puts(h, ");\n");
    }
    sb_puts(h, "\n");

    /* extern fns, function prototypes, consts */
    for (int i = 0; i < m->ndecls; i++) {
        Decl *d = m->decls[i];
        switch (d->kind) {
        case D_EXTERN_FN:
            sb_printf(h, "extern %s __asm__(VT_SYM(\"%s\"));\n", fn_proto(d->fn, false),
                      d->fn->name);
            break;
        case D_FN:
            if (d->fn->ntyparams > 0) {
                for (FnDecl *it = d->fn->next_inst; it; it = it->next_inst) {
                    sb_printf(h, "%s;\n", fn_proto(it, false));
                    fn_value_hdr(h, it->inst_decl, it);
                }
            } else {
                sb_printf(h, "%s;\n", fn_proto(d->fn, false));
                fn_value_hdr(h, d, d->fn);
            }
            break;
        case D_CLASS:
            if (d->cd->ntyparams > 0) {
                for (ClassDecl *cd = d->cd->next_inst; cd; cd = cd->next_inst) {
                    if (cd->ctor) sb_printf(h, "%s;\n", fn_proto(cd->ctor, false));
                    for (int mi = 0; mi < cd->nmethods; mi++)
                        sb_printf(h, "%s;\n", fn_proto(cd->methods[mi], false));
                }
            } else {
                ClassDecl *cd = d->cd;
                if (cd->ctor) sb_printf(h, "%s;\n", fn_proto(cd->ctor, false));
                for (int mi = 0; mi < cd->nmethods; mi++)
                    sb_printf(h, "%s;\n", fn_proto(cd->methods[mi], false));
            }
            break;
        case D_STRUCT:
            /* An inline-able method gets its whole BODY appended to this header
               by the source pass below. Its declaration here must therefore
               also say `static inline`: C requires every declaration of a
               static function to agree, and one inline method may call another
               that is declared later in the file (Rect.center_x from
               Rect.center — see lib/vyto/surface). Emitting all the prototypes
               up front is what makes that legal regardless of order. */
            if (d->sd->ntyparams > 0) {
                for (StructDecl *it = d->sd->next_inst; it; it = it->next_inst)
                    for (int mi = 0; mi < it->nmethods; mi++)
                        sb_printf(h, "%s%s;\n", fn_is_inlinable(it->methods[mi]) ? "static inline " : "",
                                  fn_proto(it->methods[mi], false));
            } else {
                for (int mi = 0; mi < d->sd->nmethods; mi++)
                    sb_printf(h, "%s%s;\n", fn_is_inlinable(d->sd->methods[mi]) ? "static inline " : "",
                              fn_proto(d->sd->methods[mi], false));
            }
            break;
        case D_CONST: {
            Expr *e = d->const_init;
            if (e->kind == EX_STR) {
                /* string consts are static immortal objects (VT_STR_LIT_DECL); a
                   static inline accessor avoids unused-variable warnings across TUs. */
                sb_printf(h, "static inline VtString* v_%s_%s(void) {\n"
                             "    VT_STR_LIT_DECL(_s, %d, \"%s\");\n"
                             "    return VT_STR_LIT(_s);\n"
                             "}\n",
                          m->name, d->name, (int)e->slen, c_escape(e->sval, e->slen));
                break;
            }
            const char *v;
            if (e->kind == EX_INT) v = arena_printf(&g_arena, "%lldLL", (long long)e->ival);
            else if (e->kind == EX_FLOAT) v = arena_printf(&g_arena, "%.17g", e->fval);
            else if (e->kind == EX_BOOL) v = e->ival ? "true" : "false";
            else if (e->kind == EX_NULL) v = "0";
            else if (e->kind == EX_UN && e->lhs->kind == EX_INT)
                v = arena_printf(&g_arena, "-%lldLL", (long long)e->lhs->ival);
            else v = arena_printf(&g_arena, "-%.17g", e->lhs->fval);
            sb_printf(h, "static const %s v_%s_%s = %s;\n", c_type(d->const_type), m->name, d->name,
                      v);
            break;
        }
        default: break;
        }
    }
    /* NB: the include guard is closed at the END of this function, not here —
       the source pass below still appends `static inline` method bodies to the
       header, and they must land inside the guard. */

    /* ---------- source ---------- */
    SBuf aux, code;
    sb_init(&aux);
    sb_init(&code);
    Em base = {0};
    base.mod = m;
    base.aux = &aux;

    for (int i = 0; i < m->ndecls; i++) {
        Decl *d = m->decls[i];
        if (d->kind == D_FN) {
            if (d->fn->ntyparams > 0) {
                for (FnDecl *it = d->fn->next_inst; it; it = it->next_inst) {
                    emit_fn(&base, it, NULL, &code);
                    fn_value_defs(&code, it->inst_decl, it);
                }
            } else {
                emit_fn(&base, d->fn, NULL, &code);
                fn_value_defs(&code, d, d->fn);
            }
        }
        else if (d->kind == D_STRUCT) {
            /* An inline-able method's body goes to the HEADER so every module
               that includes it can inline the call; the rest stay in the .c.
               The header pass above skipped the prototype for exactly these. */
            if (d->sd->ntyparams > 0) {
                for (StructDecl *it = d->sd->next_inst; it; it = it->next_inst)
                    for (int mi = 0; mi < it->nmethods; mi++)
                        emit_fn(&base, it->methods[mi], NULL,
                                fn_is_inlinable(it->methods[mi]) ? h : &code);
            } else {
                for (int mi = 0; mi < d->sd->nmethods; mi++)
                    emit_fn(&base, d->sd->methods[mi], NULL,
                            fn_is_inlinable(d->sd->methods[mi]) ? h : &code);
            }
        }
        else if (d->kind == D_CLASS) {
            if (d->cd->ntyparams > 0) {
                for (ClassDecl *cd = d->cd->next_inst; cd; cd = cd->next_inst) {
                    if (cd->ctor) emit_fn(&base, cd->ctor, cd, &code);
                    for (int mi = 0; mi < cd->nmethods; mi++) emit_fn(&base, cd->methods[mi], cd, &code);
                    emit_class_infra(&base, cd, &code);
                    emit_class_new(&base, cd, &code);
                }
            } else {
                ClassDecl *cd = d->cd;
                if (cd->ctor) emit_fn(&base, cd->ctor, cd, &code);
                for (int mi = 0; mi < cd->nmethods; mi++) emit_fn(&base, cd->methods[mi], cd, &code);
                emit_class_infra(&base, cd, &code);
                emit_class_new(&base, cd, &code);
            }
        }
    }

    /* Close the include guard now that the inline method bodies are in. */
    sb_puts(h, "#endif\n");

    sb_printf(c, "#include \"mod_%s.h\"\n", m->name);
    for (int i = 0; i < inc.n; i++)
        sb_printf(c, "#include \"mod_%s.h\"\n", ((Module *)inc.v[i])->name);
    sb_puts(c, "\n");
    sb_puts(c, aux.data);
    sb_puts(c, "\n");
    sb_puts(c, code.data);
    if (is_entry) {
        switch (mode) {
        case ENTRY_FREESTANDING:
            /* Bare-metal has no argc/argv and owns its own startup: export an
               entry the reset handler / RTOS task calls. Args stay empty. */
            sb_printf(c, "void vt_main(void) {\n    v_%s_main();\n}\n", m->name);
            break;
        case ENTRY_SHARED:
            /* A shared library is entered by its loader, not by a crt0, and has
               no argc/argv either -- the Android JNI boot thread calls this and
               expects it to return when the app's Window.run() exits. Default
               visibility so the dynamic symbol table carries it (and so
               --gc-sections treats it as a root). A PE DLL has no visibility:
               dllexport is what puts it in the export table, and once one
               symbol is exported explicitly ld stops auto-exporting all of
               them, so the DLL exports exactly this entry. */
            sb_printf(c, "#ifdef _WIN32\n__declspec(dllexport)\n#else\n"
                         "__attribute__((visibility(\"default\")))\n#endif\n"
                         "void vyto_app_main(void) {\n    v_%s_main();\n}\n", m->name);
            break;
        case ENTRY_EXE:
            sb_printf(c, "int main(int argc, char **argv) {\n    vt_set_args(argc, argv);\n"
                         "    v_%s_main();\n    vt_objstats_exit();\n    return 0;\n}\n", m->name);
            break;
        }
    }
    sb_free(&aux);
    sb_free(&code);
    free(fwd.v);
    free(inc.v);
}
