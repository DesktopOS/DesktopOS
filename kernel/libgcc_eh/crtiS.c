void frame_dummy();

void __attribute__((used)) __attribute__((section(".init"))) __attribute__((visibility("default"))) _init()
{
    frame_dummy();
}