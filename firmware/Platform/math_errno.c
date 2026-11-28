/* The nominal application uses no stdio streams or allocator. The non-reentrant
 * newlib configuration otherwise retains stream bookkeeping only via libm's
 * errno accessor. Keep the same single errno cell, without a FILE subsystem.
 * Product callers validate math domains and consume explicit return statuses. */
int *__errno(void)
{
    static int value;
    return &value;
}
