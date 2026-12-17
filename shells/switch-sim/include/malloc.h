// mallinfo() for the simulator: bytes currently allocated through operator new (see vs_world.cpp).
#pragma once
#include <cstddef>
struct mallinfo { int uordblks; };
struct mallinfo mallinfo(void);
