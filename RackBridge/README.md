# RackBridge (plug-in shell)

The iPlug2 plug-in shell and the SwiftUI editor for RackBridge; it builds the VST3, the AU and the standalone macOS app.
The design and the plans live in `docs/plans/` at the repo root.
Build it with `scripts/check.sh --plugin` from the repo root, or with the macOS Xcode project `projects/RackBridge-macOS.xcodeproj` (schemes `macOS-VST3`, `macOS-AUv2`, `macOS-APP`).
`Package.swift` holds the editor's host-independent core (`UI/Core`) and its tests (`swift test` in this directory).
