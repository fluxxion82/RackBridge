#include "doctest/doctest.h"
#include "rackbridge/spsc_ring.h"
#include "rackbridge/command.h"
#include <thread>
#include <type_traits>
using namespace rackbridge;

TEST_CASE("ring is FIFO and reports full/empty") {
  SpscRing<int, 4> r;   // capacity 4 means 3 usable slots
  CHECK(r.empty());
  CHECK(r.push(1)); CHECK(r.push(2)); CHECK(r.push(3));
  CHECK_FALSE(r.push(4));
  int v = 0;
  CHECK(r.pop(v)); CHECK(v == 1);
  CHECK(r.peek(v)); CHECK(v == 2);
  CHECK(r.pop(v)); CHECK(r.pop(v)); CHECK(v == 3);
  CHECK_FALSE(r.pop(v));
}

TEST_CASE("ring survives a producer and a consumer on two threads") {
  SpscRing<uint32_t, 1024> r;
  constexpr uint32_t N = 200000;
  std::thread producer([&] { for (uint32_t i = 0; i < N;) if (r.push(i)) ++i; });
  uint32_t expect = 0, v;
  while (expect < N) if (r.pop(v)) { REQUIRE(v == expect); ++expect; }
  producer.join();
}

TEST_CASE("clear from the consumer side empties the ring") {
  SpscRing<int, 8> r;
  r.push(1); r.push(2);
  r.clear();
  CHECK(r.empty());
}

TEST_CASE("Command is a trivially copyable POD small enough for the ring") {
  static_assert(std::is_trivially_copyable_v<Command>);
  CHECK(sizeof(Command) <= 80);
  Command c{};
  CHECK(c.type == CommandType::None);
  CHECK(c.instanceId == 0);
}
