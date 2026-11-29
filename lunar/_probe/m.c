typedef unsigned char uint8_t;

static volatile uint8_t *const com1 = (volatile uint8_t *)0x3F8;

void kmain(void)
{
    *com1 = 'K';
    *com1 = 'M';
    *com1 = 'A';
    *com1 = 'I';
    *com1 = 'N';
    for (;;) {
    }
}