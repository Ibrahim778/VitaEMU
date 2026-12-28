// A function whose work has to be done where it is called: a loop that runs millions of times
// a second is only fast while the compiler sees all of it.
#pragma once

#ifdef _MSC_VER
#define VITAEMU_ALWAYS __forceinline
#else
#define VITAEMU_ALWAYS inline __attribute__((always_inline))
#endif
