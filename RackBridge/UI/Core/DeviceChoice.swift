import Foundation

/// The device picker: the bridge selects the output device whose whole name equals `config.deviceName`, else the
/// first whose name contains it, ignoring case (`findDevice` in bridge/src/coreaudio_client.mm), so picking "X"
/// selects "X" even when "X USB" is listed first. The picker lists the enumerated devices; when none matches, the configured name
/// gets an entry of its own so the picker can show it.
enum DeviceChoice {
  struct Option: Equatable, Identifiable {
    /// What `setDevice` sends.
    let name: String
    let title: String
    let found: Bool
    var id: String { name }
  }

  /// The option the bridge would pick for `configured`, or nil when no device matches.
  static func match(_ configured: String, in devices: [String]) -> String? {
    let want = configured.lowercased()
    if let exact = devices.first(where: { $0.lowercased() == want }) { return exact }
    return devices.first { want.isEmpty || $0.lowercased().contains(want) }
  }

  static func options(devices: [String], configured: String) -> (options: [Option], selected: String) {
    var opts = devices.map { Option(name: $0, title: $0, found: true) }
    if let m = match(configured, in: devices) { return (opts, m) }
    let title = configured.isEmpty ? "(none)" : "\(configured) (not found)"
    opts.insert(Option(name: configured, title: title, found: false), at: 0)
    return (opts, configured)
  }
}
