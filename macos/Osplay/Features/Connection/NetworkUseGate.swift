import Network

/// Treats Apple's reported hotspot/cellular and Low Data Mode paths as opt-in.
struct NetworkUseGate {
    enum Cost: Equatable, Sendable {
        case unknown
        case offline
        case regular
        case hotspot
        case lowDataMode

        init(path: NWPath) {
            if path.status != .satisfied {
                self = .offline
            } else if path.isExpensive {
                self = .hotspot
            } else if path.isConstrained {
                self = .lowDataMode
            } else {
                self = .regular
            }
        }

        var requiresConfirmation: Bool { self == .hotspot || self == .lowDataMode }
    }

    private(set) var cost: Cost = .unknown
    private var accepted = false

    var needsConfirmation: Bool { cost.requiresConfirmation && !accepted }
    var canStart: Bool { cost != .unknown && !needsConfirmation }

    @discardableResult
    mutating func update(_ cost: Cost) -> Bool {
        guard cost != self.cost else { return false }
        self.cost = cost
        accepted = false
        return true
    }

    mutating func confirm() { accepted = cost.requiresConfirmation }
    mutating func resetConsent() { accepted = false }
}
