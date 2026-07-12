// doctest_main.cpp - single translation unit that provides doctest's runner
// and main(). Every other test .cpp only #includes "doctest.h" (interface
// only) and registers TEST_CASEs; this file compiles the implementation once.
//
// The executable returns doctest's exit code: 0 iff all assertions passed, so
// Voxtrot-Tests.exe can gate a build / CI step.

#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"
