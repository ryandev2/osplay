import Testing

@testable import Osplay

@Suite("Network data-use approval")
struct NetworkUseGateTests {
    @Test("The app waits for the first path, and normal Wi-Fi can start without consent")
    func waitsForInitialPath() {
        var gate = NetworkUseGate()
        #expect(!gate.canStart)
        gate.update(.regular)
        #expect(gate.canStart)
        #expect(!gate.needsConfirmation)
    }

    @Test(
        "Hotspots and Low Data Mode require approval again after stopping",
        arguments: [
            NetworkUseGate.Cost.hotspot, NetworkUseGate.Cost.lowDataMode,
        ])
    func requiresApproval(_ cost: NetworkUseGate.Cost) {
        var gate = NetworkUseGate()
        gate.update(cost)
        #expect(gate.needsConfirmation)
        #expect(!gate.canStart)
        gate.confirm()
        #expect(gate.canStart)
        let changed = gate.update(cost)
        #expect(!changed)
        #expect(gate.canStart)
        gate.resetConsent()
        #expect(!gate.canStart)
    }

    @Test("Reconnecting to a hotspot does not reuse approval from the previous network session")
    func revokesPreviousApproval() {
        var gate = NetworkUseGate()
        gate.update(.hotspot)
        gate.confirm()
        gate.update(.offline)
        #expect(gate.canStart)
        gate.update(.hotspot)
        #expect(gate.needsConfirmation)
        #expect(!gate.canStart)
    }
}
