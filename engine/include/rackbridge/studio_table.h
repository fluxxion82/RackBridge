#pragma once
// M7 (design §4.4, §6): every port of a studio, rebuilt with the config. Output ports have dense ordinals (module order,
// then jack order): the identity the engine uses for one studio epoch (PortId); input ports have their own ordinals and,
// per device, a device-local index (the engine's input block). Names are the persisted identity ("es8.out3",
// "es5.gate2", "es8.in1"); labels are what the editor shows ("ES-8 out 3", "ES-5 gate 2", with the migrated labels
// exactly v0.1's texts). Main thread (allocates); immutable once built, so a shared copy may be read from any thread.
#include <string>
#include <string_view>
#include <vector>
#include "rackbridge/device_output_table.h"
#include "rackbridge/port_resolver.h"
#include "rackbridge/studio.h"

namespace rackbridge {

inline constexpr const char* kEs5DataReason = "ES-5 data";      // the alias reservation (design §4.2), v0.1's text
inline constexpr const char* kNotMappedReason = "not mapped";   // an unavailable port (channel 0)
inline constexpr const char* kAcCoupledReason = "AC-coupled: cannot carry CV";   // a generic interface's input (§4.5)

struct TableOutput {
  std::string name;        // "<moduleId>.<word><n>"
  std::string label;       // "<module label> <word> <n>"
  JackKind kind{JackKind::Level};
  int module{-1};          // index into Studio::modules
  std::string device;      // the studio device id ("" when the module's chain is broken)
  int channel{0};          // Level: the 1-based device channel, 0 not mapped; Gate, Cv12: 0
  int es5{-1};             // Gate, Cv12: the ES-5's module index
  int header{0};           // Gate, Cv12: 1..6
  int bit{0};              // Gate: 0..7; Cv12: the DAC 0..7
  double voltsFs{0.0};     // Level: its module's volts at full scale +1.0 (design §4.4, Decision 56); Gate, Cv12: 0
  std::string reserved;    // kEs5DataReason for a host output carrying an ES-5's data, else ""
  bool available{false};   // false: never claimable (kNotMappedReason): a level on channel 0, or behind an unmapped ES-5
};

struct TableInput {
  std::string name;        // "<moduleId>.in<n>"
  std::string label;       // "<module label> in <n>"
  int module{-1};
  std::string device;
  int channel{0};          // 1-based device input channel, 0 not mapped
  int index{-1};           // the device-local index (0-based): the position among the device's input ports
  double voltsFs{10.0};    // its module's volts at full scale +1.0 (Decision 56)
  bool dc{true};           // false: a generic interface's AC-coupled input (kAcCoupledReason), never available
  bool available{false};
};

class StudioTable {
public:
  StudioTable() = default;                 // no ports
  explicit StudioTable(const Studio& s);   // any studio; one studioError() refuses still builds (what can be named)
  const std::vector<TableOutput>& outputs() const { return outputs_; }
  const std::vector<TableInput>& inputs() const { return inputs_; }
  int outputOrdinal(std::string_view name) const;   // -1 when no such port
  int inputOrdinal(std::string_view name) const;
  const TableOutput* output(int ordinal) const;     // nullptr out of range
  const TableInput* input(int ordinal) const;
  // A device's input ports in device-local order (input ordinals), and one input's device-local index on `device`
  // (-1 when the name is not an input, its module is on another device or it is not mapped).
  std::vector<int> deviceInputs(std::string_view device) const;
  int deviceInputIndex(std::string_view name, std::string_view device) const;
private:
  std::vector<TableOutput> outputs_;
  std::vector<TableInput> inputs_;
};

// M7 (design §6.3): the table's resolver for one instance, on `device` (a studio device id). An output resolves when the
// table has it, it is available and on that device; an input when it is on that device (its device-local index).
// Keeps a copy of the table and the device ids' labels for the texts.
class StudioPortResolver final : public PortResolver {
public:
  StudioPortResolver() = default;
  StudioPortResolver(const Studio& studio, std::string device);
  std::optional<PortId> output(const std::string& name, std::string* why = nullptr) const override;
  int input(const std::string& name) const override;   // -1 also for an input that is not mapped (review round 1)
  // Why input(name) fails ("not in this studio", "on ES-9; this instance plays on ES-8", "not mapped", kAcCoupledReason);
  // "" when it resolves.
  std::string inputReason(const std::string& name) const;
  bool carriesLevels(PortId p) const override;
  const StudioTable& table() const { return table_; }
  const std::string& device() const { return device_; }
private:
  StudioTable table_;
  std::string device_;
  std::vector<std::pair<std::string, std::string>> deviceNames_;   // studio device id -> its name
};

// What the renderer of `device` writes (design §7.1): every output ordinal (ports of other devices written nowhere),
// each level's trim from `trims` (bounded; absent = identity), the ES-5 encoders whose data is on this device and the
// device's input channels. "" on success; else why the device cannot be rendered (`out` then holds no port). Phase C
// adds the expanders: an ESX-8GT's header carries its gates, an ESX-8CV's its multiplexer byte.
std::string deviceOutputTable(const Studio& s, const StudioTable& table, std::string_view device, const OutputTrims& trims,
                              DeviceOutputTable& out);

}  // namespace rackbridge
