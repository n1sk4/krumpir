#pragma once

#include <chrono>
#include <thread>

// Asks f every 10 ms until it holds, for up to 3 s. Returns whether it did.
template <class F> bool eventually(F &&f)
{
  for (int i = 0; i < 300; i++) {
    if (f()) {
      return true;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  return false;
}
