void frame_dummy();

void __attribute__((used)) __attribute__((section(".init"))) _init()
{
    frame_dummy();
}