/* link.c: what of a compile is kept, into its object.
 *
 * Only what main can reach is kept: a function, or a global, that
 * nothing reachable names is left out, so a program carries the part of
 * the C library it uses and not the rest. The live globals' bytes then
 * go into the object beside the code gen.c made (object.c). */


/* -- what is kept -- */

static void mark_live(Obj *g)
{
    if (g == NULL || g->live) {
        return;
    }
    g->live = 1;
    for (int i = 0; i < g->nrefs; i++) {
        mark_live(g->refs[i]);
    }
    for (Reloc *r = g->rel; r != NULL; r = r->next) {
        mark_live(find_global(r->label));
    }
}

__attribute__((unused)) static void mark_live_name(const char *name)
{
    mark_live(find_global(name));
}

static void mark_all_live(int statics_too)
{
    for (Obj *g = globals; g != NULL; g = g->next) {
        if (g->is_definition && (statics_too || !g->is_static)) {
            mark_live(g);
        }
    }
}

/* The live globals' data into the object, after codegen put the functions in. */
static void emit_data(Object *o)
{
    /* in the order they were made, oldest first, so a layout is the same each time */
    int n = 0;
    for (Obj *g = globals; g != NULL; g = g->next) {
        n++;
    }
    Obj **all = malloc(sizeof(Obj *) * (size_t)(n + 1));
    int   k   = n;
    for (Obj *g = globals; g != NULL; g = g->next) {
        all[--k] = g;
    }
    for (int i = 0; i < n; i++) {
        Obj *g = all[i];
        if (g->is_func || !g->is_definition || !g->live) {
            continue;
        }
        int al = g->align > 0 ? g->align : 1;
        if (al > 4096) {
            al = 4096;
        }
        const long size = g->ty->size;
        if (g->is_string) {
            while (o->rodata.n % al) {
                buf_add(&o->rodata, "", 1);
            }
            add_sym(o, g->name, SEC_RODATA, o->rodata.n, size, 1, al);
            buf_add(&o->rodata, g->init_data, (int)size);
            continue;
        }
        if (g->has_init) {
            while (o->data.n % al) {
                buf_add(&o->data, "", 1);
            }
            const long at = o->data.n;
            add_sym(o, g->name, SEC_DATA, at, size, g->is_static, al);
            buf_add(&o->data, g->init_data, (int)size);
            for (Reloc *r = g->rel; r != NULL; r = r->next) {
                add_rel(o, SEC_DATA, at + r->offset, r->label, r->addend, R_ABS64);
            }
            continue;
        }
        o->bss_size = align_to((int)o->bss_size, al);
        const int s = add_sym(o, g->name, SEC_BSS, o->bss_size, size, g->is_static, al);
        o->syms[s].common = g->is_tentative;
        o->bss_size += size > 0 ? size : 1;
    }
    free(all);
}
