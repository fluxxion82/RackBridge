import Foundation

/// A signal id as the plug-in names it in `setPort`, `portErrors` and the port table's owners (`RackBridge.mm`,
/// `WantedPorts`): `clock`, `run`, `reset`; `pitch1`–`pitch4`, `gate1`–`gate4`, `aux1`–`aux4` (M5), `velocity`, `mod`; `cv1`–`cv8`;
/// `test` (the Calibrate page's level). `table1`–`table4` are not ports: they key a voice's calibration-table
/// error in `portErrors`.
enum Signal {
  static let clock = "clock"
  static let run = "run"
  static let reset = "reset"
  static let velocity = "velocity"
  static let mod = "mod"
  static let test = "test"
  static func pitch(_ voice: Int) -> String { "pitch\(voice)" }
  static func gate(_ voice: Int) -> String { "gate\(voice)" }
  /// M5: a voice's Aux output (the `Voice aux` destination).
  static func aux(_ voice: Int) -> String { "aux\(voice)" }
  static func cv(_ slot: Int) -> String { "cv\(slot)" }
  static func table(_ voice: Int) -> String { "table\(voice)" }

  /// A signal that carries a level (pitch, velocity, mod, cv, aux): a level output only. A gate signal may use either.
  static func continuous(_ id: String) -> Bool {
    id.hasPrefix("pitch") || id == velocity || id == mod || id.hasPrefix("cv") || id.hasPrefix("aux")
  }

  /// Task 17b (design §7.3): a gate signal: a voice's gate, the Clock role's clock, run and reset. Its picker marks an
  /// ESX-8CV output "slow" (a multiplexed DAC updates every 24 samples).
  static func gateLike(_ id: String) -> Bool {
    id == clock || id == run || id == reset || numbered(id, prefix: "gate", max: 4) != nil
  }

  /// "Pitch 1", "Gate 3", "Aux 2", "CV 5", "Table 2", "Clock"; an id the editor does not know is returned as is.
  static func title(_ id: String) -> String {
    switch id {
    case clock: return "Clock"
    case run: return "Run"
    case reset: return "Reset"
    case velocity: return "Velocity"
    case mod: return "Mod"
    case test: return "Test"
    default: break
    }
    for (prefix, word, max) in [("pitch", "Pitch", 4), ("gate", "Gate", 4), ("aux", "Aux", 4), ("table", "Table", 4), ("cv", "CV", 8)] {
      if let n = numbered(id, prefix: prefix, max: max) { return "\(word) \(n)" }
    }
    return id
  }

  /// `prefix<n>` with n in 1...max and no leading zero; nil otherwise.
  private static func numbered(_ id: String, prefix: String, max: Int) -> Int? {
    guard id.hasPrefix(prefix) else { return nil }
    let digits = id.dropFirst(prefix.count)
    guard digits.count == 1, let n = Int(digits), (1...max).contains(n) else { return nil }
    return n
  }
}
