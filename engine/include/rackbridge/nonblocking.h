#pragma once
// Clang's function-effect analysis for the io-thread path. RB_NONBLOCKING marks a function that must not
// allocate, lock, block or throw; with -Wfunction-effects (Apple clang 17+) the compiler verifies its body and
// every callee whose definition it can see. A callee defined in another translation unit must carry the
// attribute on its declaration (and, with -Wextra, be noexcept), so the engine's io-thread entry points
// (Renderer, ClockGenerator, CycleAnchor, portOrdinal) are annotated here and verified where they are defined.
// RB_NONBLOCKING_UNSAFE(expr) is the documented escape hatch for a call the analysis cannot verify but we know
// to be real-time safe (a CoreAudio host-time conversion, the render callback whose contract forbids blocking).
// Other compilers see neither. The bridge's rackbridge/bridge/nonblocking.h includes this header.
#if defined(__clang__) && defined(__has_cpp_attribute)
#if __has_cpp_attribute(clang::nonblocking)
#define RB_NONBLOCKING [[clang::nonblocking]]
#define RB_NONBLOCKING_UNSAFE(...)                                                              \
  _Pragma("clang diagnostic push") _Pragma("clang diagnostic ignored \"-Wunknown-warning-option\"") \
      _Pragma("clang diagnostic ignored \"-Wfunction-effects\"") __VA_ARGS__ _Pragma("clang diagnostic pop")
#endif
#endif
#ifndef RB_NONBLOCKING
#define RB_NONBLOCKING
#define RB_NONBLOCKING_UNSAFE(...) __VA_ARGS__
#endif
