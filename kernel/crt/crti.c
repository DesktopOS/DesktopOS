void frame_dummy();

typedef void (*func_ptr)();
extern func_ptr __init_array_start;
extern func_ptr __init_array_end;

static void __do_global_ctors_aux()
{
    func_ptr* p;
    for (p = &__init_array_start; p != &__init_array_end; p++)
    {
        (*p)();
    }
}

void __attribute__((used)) __attribute__((section(".init"))) _init()
{
    frame_dummy();
    __do_global_ctors_aux();
}