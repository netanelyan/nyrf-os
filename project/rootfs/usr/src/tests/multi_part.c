/* The other half of multi.c. */
int        shared  = 42;
int        table[] = { 10, 20, 30 };
static int hidden  = 2;
extern int defined_here;

static int helper(void) { return 200; }

const char *part_name(void) { return "part"; }
int         part_add(int a, int b) { return a + b + helper() - 200; }
int         bump(void) { return ++hidden; }
int         part_reads_defined_here(void) { return defined_here; }
