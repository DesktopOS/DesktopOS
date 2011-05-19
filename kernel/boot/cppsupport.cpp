extern "C" void _main()
{
	/*//Walk and call the constructors in the ctor_list

    //the ctor list is defined in the linker script
    extern void (*__CTOR_LIST__)() ;

    //hold current constructor in list
    void (**constructor)() = &__CTOR_LIST__ ;

    //the first int is the number of constructors
    int total = *(int *)constructor ;

    //increment to first constructor
    constructor++ ;

    while(total)
    {
        (*constructor)() ;
        total-- ;
        constructor++ ;
    }*/

	/*extern void (*__CTOR_LIST__)() ;
	void (*constructor)() = __CTOR_LIST__ ;
    constructor() ;*/
	//frame_dummy();
}
