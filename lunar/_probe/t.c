typedef unsigned char uint8_t;
typedef unsigned int uint32_t;

static uint32_t counter;

uint32_t add_it(uint32_t a, uint32_t b)
{
    counter += a;
    return a + b + counter;
}