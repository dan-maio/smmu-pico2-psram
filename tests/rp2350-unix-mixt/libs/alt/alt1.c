/* alt1.c - alt1-{arm,riscv}.lib: one of two libraries that define the
 * same function; exec -l chooses which one an app is linked with. */
int alt_id (void) { return 1; }
