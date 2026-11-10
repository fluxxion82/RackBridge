#pragma once
// M7 (design §5.4, §6.3): a port's persisted name ("es8.in1", "es3-2.out4") in a fixed, trivially copyable field, for
// the records that ride in a RouteBank (Route, EnvSettings): the instance state keeps the name a route reads or an
// envelope listens to, resolved or not; main resolves it per studio epoch. Generated names are at most 15 characters
// ("esx8gt-99.gate8"). from() of anything longer (or empty) gives the empty name.
#include <array>
#include <cstddef>
#include <string>
#include <string_view>
#include <type_traits>

namespace rackbridge {

struct PortName {
  static constexpr size_t kCapacity = 16;   // 15 characters and the terminating zero
  std::array<char, kCapacity> c{};
  bool empty() const noexcept { return c[0] == '\0'; }
  std::string_view view() const noexcept {
    size_t n = 0;
    while (n < kCapacity && c[n] != '\0') ++n;
    return std::string_view(c.data(), n);
  }
  std::string str() const { return std::string(view()); }
  static PortName from(std::string_view s) noexcept {
    PortName p;
    if (s.size() >= kCapacity) return p;
    for (size_t i = 0; i < s.size(); ++i) p.c[i] = s[i];
    return p;
  }
  bool operator==(const PortName& o) const noexcept { return c == o.c; }
  bool operator!=(const PortName& o) const noexcept { return c != o.c; }
};

static_assert(std::is_trivially_copyable_v<PortName>);

}  // namespace rackbridge
