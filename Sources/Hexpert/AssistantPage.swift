import HexpertCore
import SwiftUI

struct AssistantPage: View {
    let coordinator: Coordinator

    var body: some View {
        Form {
            SetupSection(page: .assistant, coordinator: coordinator)
            Section {
                Toggle(isOn: coordinator.binding(\.localRouting)) {
                    RowLabel("Handle Simple Commands on This Mac", symbol: "bolt", detail: "Opens and switches apps instantly, without a provider.")
                }
                if coordinator.config.localRouting {
                    LabeledContent {
                        switch coordinator.decisionModelState {
                        case .notInstalled:
                            Button("Download \(DecisionModelSpec.d1_2B.name) (1.1 GB)") {
                                coordinator.installDecisionModel()
                            }
                        case .downloading(_, let fraction):
                            HStack(spacing: 8) {
                                ProgressView(value: fraction).frame(width: 110)
                                Button("Cancel", action: coordinator.cancelDecisionModelInstall)
                            }
                        case .verifying:
                            HStack(spacing: 8) {
                                ProgressView().controlSize(.small)
                                Button("Cancel", action: coordinator.cancelDecisionModelInstall)
                            }
                        case .loading:
                            ProgressView().controlSize(.small)
                        case .ready:
                            HStack(spacing: 10) {
                                Label("Ready", systemImage: "checkmark.circle.fill").foregroundStyle(.green)
                                Button("Remove", role: .destructive, action: coordinator.removeDecisionModel)
                            }
                        case .failed:
                            HStack(spacing: 8) {
                                Button("Try Again") { coordinator.installDecisionModel() }
                                if coordinator.hasLocalDecisionModelFiles {
                                    Button("Remove", role: .destructive, action: coordinator.removeDecisionModel)
                                }
                            }
                        }
                    } label: {
                        RowLabel("Local Model", symbol: "cpu", detail: coordinator.decisionModelDetail)
                    }
                }
            }
        }
    }
}
