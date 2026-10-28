#!/bin/bash
# The lease book's tests (tests/lease_book_test.cpp): the plug-in's lease bookkeeping (RackBridge/lease_book.h) is
# pure, so it compiles with plain clang++ like the snapshot golden test. No plug-in build, bridge or device.
set -euo pipefail
cd "$(dirname "$0")/.."
mkdir -p tests/build
clang++ -std=c++17 -O1 -Wall -Wextra -Wpedantic -Wshadow -Werror -I . -I ../engine/include -I ../engine/third_party \
  tests/lease_book_test.cpp -o tests/build/lease_book_test
tests/build/lease_book_test
