#include <ulib.h>
#include <stdio.h>

int main(void)
{
    int ret = lab6_set_expt(100);

    assert(ret == 0);

    cprintf("set expected runtime success!\n");

    return 0;
}