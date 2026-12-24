/* link.c: objects, the layout, and the ELF file.
 *
 * What a compile makes is an object: code, read-only data (strings),
 * data with its bytes, and the size of the zeroes (bss), with symbols
 * naming places in them and relocations saying where an address goes - a
 * call's 32-bit distance in the code, a pointer's 64 bits in the data.
 * cc -c writes one to a file, in a format of cc's own (below); linking
 * reads them back, puts every object's sections one after another, finds
 * each symbol its address, and writes the addresses in.
 *
 * A program then is a static ELF executable as nyrf loads it: code,
 * constants and data each in a segment of its own (execute, read, write)
 * at 4 MiB, the entry the _start that gen.c makes.
 *
 * Only what main can reach is kept: a function, or a global, that
 * nothing reachable names is left out, so a program carries the part of
 * the C library it uses and not the rest.
 *
 * The REPL links with a layout that does not move (persist): every
 * global, string and the heap at an address that stays the same from one
 * entry to the next, so the memory one entry left can be given to the
 * next as it was. */

#define BASE     0x400000L
#define TEXT_AT  0x1000L
#define OBJ_MAGIC "NYRFOBJ1"

static Object *new_object(const char *name)
{
    Object *o = calloc(1, sizeof(Object));
    o->name   = hstrdup(name);
    return o;
}

static int add_sym(Object *o, const char *name, int section, long offset, long size, int local, int align)
{
    if (o->nsyms == o->cap_syms) {
        o->cap_syms = o->cap_syms ? o->cap_syms * 2 : 256;
        Sym *g      = malloc(sizeof(Sym) * (size_t)o->cap_syms);
        if (o->nsyms > 0) {
            memcpy(g, o->syms, sizeof(Sym) * (size_t)o->nsyms);
        }
        free(o->syms);
        o->syms = g;
    }
    Sym *s     = &o->syms[o->nsyms];
    s->name    = hstrdup(name);
    s->section = section;
    s->offset  = offset;
    s->size    = size;
    s->local   = local;
    s->common  = 0;
    s->align   = align;
    return o->nsyms++;
}

static void add_rel(Object *o, int section, long offset, const char *label, long addend, int kind)
{
    if (o->nrels == o->cap_rels) {
        o->cap_rels = o->cap_rels ? o->cap_rels * 2 : 1024;
        ObjReloc *g = malloc(sizeof(ObjReloc) * (size_t)o->cap_rels);
        if (o->nrels > 0) {
            memcpy(g, o->rels, sizeof(ObjReloc) * (size_t)o->nrels);
        }
        free(o->rels);
        o->rels = g;
    }
    ObjReloc *r = &o->rels[o->nrels++];
    r->section  = section;
    r->offset   = offset;
    r->label    = hstrdup(label);
    r->addend   = addend;
    r->kind     = kind;
}

static void free_object(Object *o)
{
    buf_free(&o->text);
    buf_free(&o->rodata);
    buf_free(&o->data);
    for (int i = 0; i < o->nsyms; i++) {
        free(o->syms[i].name);
    }
    for (int i = 0; i < o->nrels; i++) {
        free(o->rels[i].label);
    }
    free(o->syms);
    free(o->rels);
    free(o->name);
    free(o);
}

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

/* -- object files -- */

static void put32(Buf *b, uint32_t v)
{
    buf_add(b, &v, 4);
}

static void put64(Buf *b, uint64_t v)
{
    buf_add(b, &v, 8);
}

static void put_str(Buf *b, const char *s)
{
    const uint16_t n = (uint16_t)strlen(s);
    buf_add(b, &n, 2);
    buf_add(b, s, n);
}

__attribute__((unused)) static int write_object(Object *o, const char *path)
{
    Buf b = { 0 };
    buf_add(&b, OBJ_MAGIC, 8);
    put32(&b, (uint32_t)o->text.n);
    put32(&b, (uint32_t)o->rodata.n);
    put32(&b, (uint32_t)o->data.n);
    put64(&b, (uint64_t)o->bss_size);
    put32(&b, (uint32_t)o->nsyms);
    put32(&b, (uint32_t)o->nrels);
    buf_add(&b, o->text.p, o->text.n);
    buf_add(&b, o->rodata.p, o->rodata.n);
    buf_add(&b, o->data.p, o->data.n);
    for (int i = 0; i < o->nsyms; i++) {
        Sym *s = &o->syms[i];
        put_str(&b, s->name);
        const uint8_t sec = (uint8_t)s->section, fl = (uint8_t)(s->local | s->common << 1);
        buf_add(&b, &sec, 1);
        buf_add(&b, &fl, 1);
        const uint16_t al = (uint16_t)s->align;
        buf_add(&b, &al, 2);
        put64(&b, (uint64_t)s->offset);
        put64(&b, (uint64_t)s->size);
    }
    for (int i = 0; i < o->nrels; i++) {
        ObjReloc     *r  = &o->rels[i];
        const uint8_t sec = (uint8_t)r->section, kind = (uint8_t)r->kind;
        buf_add(&b, &sec, 1);
        buf_add(&b, &kind, 1);
        put_str(&b, r->label);
        put64(&b, (uint64_t)r->offset);
        put64(&b, (uint64_t)r->addend);
    }
    const int fd = open(path, O_WRITE);
    if (fd < 0) {
        buf_free(&b);
        return 0;
    }
    const long w = write(fd, b.p, (size_t)b.n);
    close(fd);
    const int ok = w == b.n;
    buf_free(&b);
    return ok;
}

typedef struct {
    const char *p, *end;
    int         bad;
} Reader;

static uint32_t get32(Reader *r)
{
    uint32_t v = 0;
    if (r->end - r->p < 4) {
        r->bad = 1;
        return 0;
    }
    memcpy(&v, r->p, 4);
    r->p += 4;
    return v;
}

static uint64_t get64(Reader *r)
{
    uint64_t v = 0;
    if (r->end - r->p < 8) {
        r->bad = 1;
        return 0;
    }
    memcpy(&v, r->p, 8);
    r->p += 8;
    return v;
}

static int get8(Reader *r)
{
    if (r->p >= r->end) {
        r->bad = 1;
        return 0;
    }
    return (unsigned char)*r->p++;
}

static char *get_str(Reader *r)
{
    uint16_t n = 0;
    if (r->end - r->p < 2) {
        r->bad = 1;
        return hstrdup("");
    }
    memcpy(&n, r->p, 2);
    r->p += 2;
    if (r->end - r->p < n) {
        r->bad = 1;
        return hstrdup("");
    }
    char *s = malloc((size_t)n + 1);
    memcpy(s, r->p, n);
    s[n] = '\0';
    r->p += n;
    return s;
}

__attribute__((unused)) static int is_object_file(const char *path)
{
    const int fd = open(path, O_READ);
    if (fd < 0) {
        return 0;
    }
    char m[8];
    const long n = read(fd, m, 8);
    close(fd);
    return n == 8 && memcmp(m, OBJ_MAGIC, 8) == 0;
}

__attribute__((unused)) static Object *read_object(const char *path)
{
    long  len;
    char *d = read_file(path, &len);
    if (d == NULL) {
        return NULL;
    }
    Reader r = { d, d + len, 0 };
    if (len < 8 || memcmp(d, OBJ_MAGIC, 8) != 0) {
        free(d);
        return NULL;
    }
    r.p += 8;
    Object        *o  = new_object(path);
    const uint32_t tn = get32(&r), rn = get32(&r), dn = get32(&r);
    o->bss_size       = (long)get64(&r);
    const uint32_t ns = get32(&r), nr = get32(&r);
    if (r.bad || (uint64_t)(r.end - r.p) < (uint64_t)tn + rn + dn) {
        free(d);
        free_object(o);
        return NULL;
    }
    buf_add(&o->text, r.p, (int)tn);
    r.p += tn;
    buf_add(&o->rodata, r.p, (int)rn);
    r.p += rn;
    buf_add(&o->data, r.p, (int)dn);
    r.p += dn;
    for (uint32_t i = 0; i < ns && !r.bad; i++) {
        char     *name = get_str(&r);
        const int sec  = get8(&r), fl = get8(&r);
        uint16_t  al   = (uint16_t)get8(&r);
        al |= (uint16_t)(get8(&r) << 8);
        const long off  = (long)get64(&r);
        const long size = (long)get64(&r);
        const int  s    = add_sym(o, name, sec, off, size, fl & 1, al);
        o->syms[s].common = (fl >> 1) & 1;
        free(name);
    }
    for (uint32_t i = 0; i < nr && !r.bad; i++) {
        const int sec  = get8(&r), kind = get8(&r);
        char     *lbl  = get_str(&r);
        const long off = (long)get64(&r);
        const long add = (long)get64(&r);
        add_rel(o, sec, off, lbl, add, kind);
        free(lbl);
    }
    free(d);
    if (r.bad) {
        free_object(o);
        return NULL;
    }
    return o;
}

/* -- the layout and the ELF -- */

/* The REPL's: addresses that do not move between links. */
typedef struct {
    long offset, size;
} PSlot;

typedef struct {
    Map  slots;
    long base;     /* where the region is */
    long size;     /* what it reserves: the heap starts after it */
    long used;     /* how much of it is given out */
    long prev_used;
} Persist;

static Persist *persist;

typedef struct {
    Object *o;
    long    text, rodata, data, bss; /* each section's address */
    long   *addr;                    /* each symbol's */
} Placed;

static long page_up(long v)
{
    return (v + 4095) & ~4095L;
}

static void phdr(Buf *b, uint32_t flags, long off, long vaddr, long filesz, long memsz)
{
    put32(b, 1); /* PT_LOAD */
    put32(b, flags);
    put64(b, (uint64_t)off);
    put64(b, (uint64_t)vaddr);
    put64(b, (uint64_t)vaddr);
    put64(b, (uint64_t)filesz);
    put64(b, (uint64_t)memsz);
    put64(b, 4096);
}

static void pad_to(Buf *b, long to)
{
    static const char zero[256] = { 0 };
    while (b->n < to) {
        buf_add(b, zero, (int)(to - b->n < 256 ? to - b->n : 256));
    }
}

static char *hex_key(const char *prefix, const char *p, long n)
{
    static const char digits[] = "0123456789abcdef";
    const int plen = (int)strlen(prefix);
    char     *k    = xalloc((size_t)(plen + n * 2 + 1));
    memcpy(k, prefix, (size_t)plen);
    for (long i = 0; i < n; i++) {
        k[plen + 2 * i]     = digits[(unsigned char)p[i] >> 4];
        k[plen + 2 * i + 1] = digits[(unsigned char)p[i] & 15];
    }
    k[plen + n * 2] = '\0';
    return k;
}

/* A persistent slot for a symbol: the one it had, or new at the end. */
static long persist_slot(const char *key, long size, int align)
{
    PSlot *s = map_get(&persist->slots, key);
    if (s != NULL && s->size == size) {
        return persist->base + s->offset;
    }
    if (align < 1) {
        align = 1;
    }
    persist->used = align_to((int)persist->used, align > 16 ? 16 : align);
    s             = malloc(sizeof(PSlot));
    s->offset     = persist->used;
    s->size       = size;
    persist->used += size > 0 ? size : 1;
    char *k = hstrdup(key);
    map_put(&persist->slots, k, s);
    return persist->base + s->offset;
}

static long find_in_section(Placed *p, int sec, long off)
{
    for (int i = 0; i < p->o->nsyms; i++) {
        Sym *s = &p->o->syms[i];
        if (s->section == sec && off >= s->offset && off < s->offset + (s->size > 0 ? s->size : 1)) {
            return p->addr[i] + (off - s->offset);
        }
    }
    return 0;
}

/* The objects into a program at out: its size, or 0 after a message. */
static long link_program(Object **objs, int nobj, const char *out, long *code_bytes, long *data_bytes)
{
    Placed *pl = calloc((size_t)nobj, sizeof(Placed));
    long    tn = 0, rn = 0, dn = 0, bn = 0;
    for (int i = 0; i < nobj; i++) {
        pl[i].o = objs[i];
        tn      = align_to((int)tn, 16);
        pl[i].text = tn;
        tn += objs[i]->text.n;
        rn = align_to((int)rn, 16);
        pl[i].rodata = rn;
        rn += objs[i]->rodata.n;
        dn = align_to((int)dn, 16);
        pl[i].data = dn;
        dn += objs[i]->data.n;
        bn = align_to((int)bn, 16);
        pl[i].bss = bn;
        bn += objs[i]->bss_size;
    }
    const long text_base = BASE + TEXT_AT;
    const long ro_base   = page_up(text_base + tn);
    long       data_base = page_up(ro_base + (rn > 0 ? rn : 1));
    long       bss_base  = data_base + align_to((int)dn, 16);
    if (persist != NULL) {
        data_base = bss_base = persist->base;
    }
    /* Each symbol's address; the globals by name. */
    Map globals_map = { 0 };
    int errors      = 0;
    for (int i = 0; i < nobj; i++) {
        Object *o = objs[i];
        pl[i].addr = calloc((size_t)(o->nsyms + 1), sizeof(long));
        for (int k = 0; k < o->nsyms; k++) {
            Sym *s = &o->syms[k];
            long a = 0;
            if (persist != NULL && s->section != SEC_TEXT) {
                const char *key = s->section == SEC_RODATA ? hex_key("s:", o->rodata.p + s->offset, s->size) : s->name;
                a               = persist_slot(key, s->size, s->align);
            } else {
                switch (s->section) {
                case SEC_TEXT: a = text_base + pl[i].text + s->offset; break;
                case SEC_RODATA: a = ro_base + pl[i].rodata + s->offset; break;
                case SEC_DATA: a = data_base + pl[i].data + s->offset; break;
                case SEC_BSS: a = bss_base + align_to((int)dn, 16) * 0 + pl[i].bss + s->offset; break;
                default: break;
                }
            }
            pl[i].addr[k] = a;
            if (s->local || s->section == SEC_UNDEF) {
                continue;
            }
            Sym *prev = map_get(&globals_map, s->name);
            if (prev != NULL) {
                if (prev->common && s->common) {
                    continue; /* int x; in two files: one x */
                }
                if (prev->common && !s->common) {
                    /* the defined one wins over the tentative */
                } else if (!s->common) {
                    Buf msg = { 0 };
                    buf_printf(&msg, "cc: %s is defined twice (in %s, and before)\n", s->name, o->name);
                    diag_write(msg.p, msg.n);
                    buf_free(&msg);
                    errors++;
                    continue;
                } else {
                    continue;
                }
            }
            /* the address goes with it: the Sym's size field is borrowed for it */
            Sym *g    = xalloc(sizeof(Sym));
            *g        = *s;
            g->offset = a;
            map_put(&globals_map, s->name, g);
        }
    }
    if (bss_base == data_base && persist == NULL) {
        bss_base = data_base + align_to((int)dn, 16);
        for (int i = 0; i < nobj; i++) {
            Object *o = objs[i];
            for (int k = 0; k < o->nsyms; k++) {
                if (o->syms[k].section == SEC_BSS) {
                    pl[i].addr[k] = bss_base + pl[i].bss + o->syms[k].offset;
                    Sym *g        = map_get(&globals_map, o->syms[k].name);
                    if (g != NULL && g->section == SEC_BSS && !o->syms[k].local) {
                        g->offset = pl[i].addr[k];
                    }
                }
            }
        }
    }
    /* The sections' bytes, and the addresses written in. */
    Buf text = { 0 }, ro = { 0 }, data = { 0 };
    for (int i = 0; i < nobj; i++) {
        pad_to(&text, pl[i].text);
        buf_add(&text, objs[i]->text.p, objs[i]->text.n);
        if (persist == NULL) {
            pad_to(&ro, pl[i].rodata);
            buf_add(&ro, objs[i]->rodata.p, objs[i]->rodata.n);
            pad_to(&data, pl[i].data);
            buf_add(&data, objs[i]->data.p, objs[i]->data.n);
        }
    }
    if (persist != NULL) {
        /* the region: each symbol's first bytes at its slot */
        pad_to(&data, persist->used);
        for (int i = 0; i < nobj; i++) {
            Object *o = objs[i];
            for (int k = 0; k < o->nsyms; k++) {
                Sym *s = &o->syms[k];
                if (s->section == SEC_DATA || s->section == SEC_RODATA) {
                    const char *src = s->section == SEC_DATA ? o->data.p : o->rodata.p;
                    memcpy(data.p + (pl[i].addr[k] - persist->base), src + s->offset, (size_t)s->size);
                }
            }
        }
    }
    for (int i = 0; i < nobj && errors < 20; i++) {
        Object *o = objs[i];
        for (int k = 0; k < o->nrels; k++) {
            ObjReloc *r = &o->rels[k];
            long      S = 0;
            int       found = 0;
            for (int j = 0; j < o->nsyms; j++) {
                if (o->syms[j].local && o->syms[j].section != SEC_UNDEF && strcmp(o->syms[j].name, r->label) == 0) {
                    S = pl[i].addr[j], found = 1;
                    break;
                }
            }
            if (!found) {
                Sym *g = map_get(&globals_map, r->label);
                if (g != NULL) {
                    S = g->offset, found = 1;
                }
            }
            if (!found) {
                const char *shown = r->label;
                if (strncmp(shown, ".F", 2) == 0 && strchr(shown + 2, '.') != NULL) {
                    shown = strchr(shown + 2, '.') + 1; /* a static's own name */
                }
                Buf msg = { 0 };
                buf_printf(&msg, "%scc:%s %serror:%s undefined reference to '%s'%s\n", colour ? "\x1b[1m" : "",
                           colour ? "\x1b[0m" : "", colour ? "\x1b[1;31m" : "", colour ? "\x1b[0m" : "", shown,
                           strcmp(shown, "main") == 0 ? " (a program needs a main)"
                                                      : " (declared but never defined: a library function this libc does not have?)");
                diag_write(msg.p, msg.n);
                buf_free(&msg);
                errors++;
                break;
            }
            if (r->section == SEC_TEXT) {
                const long P = text_base + pl[i].text + r->offset;
                const long v = S + r->addend - P;
                if (v != (int)v) {
                    diag_write("cc: a jump too far for 32 bits\n", 31);
                    errors++;
                    continue;
                }
                uint32_t v32 = (uint32_t)v;
                memcpy(text.p + pl[i].text + r->offset, &v32, 4);
            } else {
                const uint64_t v = (uint64_t)(S + r->addend);
                if (persist != NULL) {
                    const long at = find_in_section(&pl[i], SEC_DATA, r->offset);
                    memcpy(data.p + (at - persist->base), &v, 8);
                } else {
                    memcpy(data.p + pl[i].data + r->offset, &v, 8);
                }
            }
        }
    }
    long entry = 0;
    Sym *start = map_get(&globals_map, "_start");
    if (start != NULL) {
        entry = start->offset;
    } else {
        diag_write("cc: no _start: nothing to begin the program with\n", 50);
        errors++;
    }
    long result = 0;
    if (errors == 0) {
        /* The file: the header, three program headers, then each segment at its page. */
        Buf f = { 0 };
        const uint8_t ident[16] = { 0x7F, 'E', 'L', 'F', 2, 1, 1, 0 };
        buf_add(&f, ident, 16);
        const uint16_t h16[] = { 2, 0x3E }; /* ET_EXEC, x86-64 */
        buf_add(&f, h16, 4);
        put32(&f, 1);
        put64(&f, (uint64_t)entry);
        put64(&f, 64); /* program headers */
        put64(&f, 0);  /* no section headers */
        put32(&f, 0);
        const uint16_t t16[] = { 64, 56, 3, 64, 0, 0 };
        buf_add(&f, t16, 12);
        const long ro_off   = page_up(TEXT_AT + text.n);
        const long ro_len   = persist != NULL ? 0 : ro.n;
        const long data_off = page_up(ro_off + (ro_len > 0 ? ro_len : 1));
        long       memsz    = (bss_base - data_base) + bn;
        if (persist != NULL) {
            memsz = persist->size;
        }
        phdr(&f, 5, TEXT_AT, text_base, text.n, text.n);                       /* R X */
        phdr(&f, 4, ro_off, ro_base, ro_len, ro_len > 0 ? ro_len : 1);         /* R */
        phdr(&f, 6, data_off, data_base, data.n, memsz > data.n ? memsz : (data.n > 0 ? data.n : 8)); /* R W */
        pad_to(&f, TEXT_AT);
        buf_add(&f, text.p, text.n);
        pad_to(&f, ro_off);
        if (ro_len > 0) {
            buf_add(&f, ro.p, (int)ro_len);
        }
        pad_to(&f, data_off);
        buf_add(&f, data.p, data.n);
        const int fd = open(out, O_WRITE);
        if (fd < 0 || write(fd, f.p, (size_t)f.n) != f.n) {
            Buf msg = { 0 };
            buf_printf(&msg, "cc: %s cannot be written\n", out);
            diag_write(msg.p, msg.n);
            buf_free(&msg);
        } else {
            result = f.n;
        }
        if (fd >= 0) {
            close(fd);
        }
        buf_free(&f);
        *code_bytes = text.n;
        *data_bytes = ro.n + data.n + bn;
    }
    buf_free(&text);
    buf_free(&ro);
    buf_free(&data);
    for (int i = 0; i < nobj; i++) {
        free(pl[i].addr);
    }
    free(pl);
    return result;
}
