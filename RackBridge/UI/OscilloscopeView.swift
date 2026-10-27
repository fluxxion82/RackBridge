import SwiftUI

struct OscilloscopeView: View {
    @EnvironmentObject var state: RackBridgeState
    @State private var startDate = Date()
    
    var labels: [GridLabel] = [
        GridLabel(text: "Amplitude", position: .left),
        GridLabel(text: "Time", position: .bottom)
    ]
  
    var body: some View {
        VStack {
            GeometryReader { _ in
                ZStack {
                    // The template's Metal shaders (oscilloscope trace, CRT effect) are removed: building them needs
                    // Xcode's separately downloaded Metal Toolchain. Task 14 replaces this view.
                    scopeGrid
                  
                  GridLabelsView(labels: labels)
                    .padding(40)
                }
            }

            Spacer()
        }
        .background(
            RadialGradient(stops: [
                .init(color: .white.opacity(0.2), location: 0),
                .init(color: .black, location: 1)
            ], center: .center, startRadius: 10, endRadius: 1000)
        )
    }
      
    var scopeGrid: some View {
        GridLinesView(rows: 8, columns: 4, showOuterLines: false, opacity: 0.5)
            .padding(40)
            .background(Color.black)
    }
}

#Preview {
  OscilloscopeView().environmentObject(RackBridgeState())
}
