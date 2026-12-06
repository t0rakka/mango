#include <cstdio>
#include <mango/core/timer.hpp>

int main()
{
    const mango::u64 t0 = mango::Time::us();
    const mango::u64 t1 = mango::Time::us();
    std::printf("mango_consumer: %llu us\n", static_cast<unsigned long long>(t1 - t0));
    return 0;
}
