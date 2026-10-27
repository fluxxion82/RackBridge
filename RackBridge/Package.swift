// swift-tools-version: 5.9
// Unit tests for the SwiftUI editor's pure logic (`swift test` from this directory). The library is everything
// in UI/Core: files that depend on nothing but Foundation (and, if ever needed, SwiftUI value types). The views,
// the state object and the iPlug2 bridge stay in UI/ outside Core and are built only by the Xcode project, whose
// synchronized UI group compiles UI/ and its subfolders (Core included). A new pure file that wants tests goes
// into UI/Core.
import PackageDescription

let package = Package(
  name: "RackBridgeUI",
  platforms: [.macOS("15.0")],   // `.v15` needs tools 6.0; the string form is the same deployment target
  products: [
    .library(name: "RackBridgeUICore", targets: ["RackBridgeUICore"]),
  ],
  targets: [
    .target(
      name: "RackBridgeUICore",
      path: "UI/Core"
    ),
    .testTarget(
      name: "RackBridgeUICoreTests",
      dependencies: ["RackBridgeUICore"],
      path: "tests/RackBridgeUICoreTests",   // lower case: RackBridge/tests/ also holds the VST3 smoke test
      // The plug-in's snapshotJson() output, byte for byte (tests/snapshot_golden.cpp pins it).
      resources: [.copy("Fixtures")]
    ),
  ]
)
