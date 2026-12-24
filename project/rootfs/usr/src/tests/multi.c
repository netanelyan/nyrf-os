/* with: multi_part.c */
/* Two files: globals shared by name, statics kept to their file, an
 * extern declared here and defined there, functions both ways. */
#include "check.h"

extern int  shared;           /* defined in multi_part.c */
extern int  table[];
extern const char *part_name(void);
int         part_add(int a, int b);
int         bump(void);
static int  hidden = 1;       /* multi_part.c has a hidden of its own */
int         defined_here = 7; /* multi_part.c reads it */
int         part_reads_defined_here(void);

static int helper(void) { return 100; } /* so does multi_part.c */

int main(void)
{
    CHECK_INT(shared, 42);
    CHECK_INT(table[2], 30);
    CHECK_STR(part_name(), "part");
    CHECK_INT(part_add(2, 3), 5);
    CHECK_INT(hidden, 1);
    CHECK_INT(helper(), 100);
    CHECK_INT(bump(), 3); /* its hidden starts at 2 */
    CHECK_INT(bump(), 4);
    CHECK_INT(hidden, 1);
    shared = 50;
    CHECK_INT(part_add(shared, 0), 50);
    CHECK_INT(part_reads_defined_here(), 7);
    return done("multi");
}
