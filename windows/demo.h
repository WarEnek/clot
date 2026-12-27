#pragma once
#include <windows.h>
#include <memory>

// A real, non-activating window. The scripted pointer stays inside the movie.
class Demo {
  public:
    Demo();
    ~Demo();
    HWND window() const;
    void tick(double seconds, float &x, float &y, bool &click);

  private:
    struct State;
    std::unique_ptr<State> state;
    int nextClick = 0;
};
