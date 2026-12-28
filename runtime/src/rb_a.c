/* First of the variables that rollback copies (rb.c, tools/build.py). */
char rb_mark_da[16] __attribute__((aligned(16))) = {1};
char rb_mark_ba[16] __attribute__((aligned(16)));
