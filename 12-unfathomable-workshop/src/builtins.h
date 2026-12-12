/* The functions of the runtime module (src/luaj.erl) that programs can call.
 * arity -n means n-1 fixed arguments and then any number more, which arrive
 * as one table. An updater called as a statement on a local, as in
 * `t:insert(x)`, stores its result back into the local. */
typedef struct { const char *name; int arity, updater; } Builtin;
static const Builtin builtins[] = {
    { "print", -1, 0 }, { "write", -1, 0 }, { "tostring", 1, 0 }, { "tonumber", 1, 0 }, { "type", 1, 0 },
    { "error", 1, 0 }, { "assert", 1, 0 }, { "assert", 2, 0 }, { "format", -2, 0 },
    { "input", 0, 0 }, { "lines", 1, 0 }, { "split", 2, 0 }, { "sub", 2, 0 }, { "sub", 3, 0 }, { "chars", 1, 0 },
    { "trim", 1, 0 }, { "find", 2, 0 }, { "upper", 1, 0 }, { "lower", 1, 0 }, { "byte", 2, 0 }, { "char", 1, 0 },
    { "rep", 2, 0 }, { "startswith", 2, 0 }, { "len", 1, 0 },
    { "insert", 2, 1 }, { "sort", 1, 1 }, { "sort", 2, 1 }, { "reverse", 1, 0 }, { "keys", 1, 0 }, { "values", 1, 0 },
    { "concat", 1, 0 }, { "concat", 2, 0 }, { "contains", 2, 0 }, { "sum", 1, 0 }, { "map", 2, 0 }, { "filter", 2, 0 },
    { "range", 1, 0 }, { "range", 2, 0 }, { "pairs", 1, 0 }, { "ipairs", 1, 0 }, { "tolist", 1, 0 }, { "fromlist", 1, 0 },
    { "max", 2, 0 }, { "min", 2, 0 }, { "abs", 1, 0 }, { "floor", 1, 0 }, { "ceil", 1, 0 }, { "sqrt", 1, 0 },
    { "spawn", 1, 0 }, { "send", 2, 0 }, { "self", 0, 0 }, { "sleep", 1, 0 }, { "cores", 0, 0 }, { "now", 0, 0 },
    { "cache", 0, 0 }, { "cached", 2, 0 }, { "remember", 3, 0 },
    { "heap", 0, 0 }, { "push", 3, 0 }, { "pop", 1, 0 }, { "size", 1, 0 },
    { 0, 0, 0 }
};
