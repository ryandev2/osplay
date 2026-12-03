import Testing

@testable import Osplay

@Suite("Congestion frame cadence")
struct CongestionFrameCadenceTests {
    @Test("Halving the bitrate preserves about half the changed frames")
    func reducedBitrate() {
        var cadence = CongestionFrameCadence(frameRate: 144, bitrateKbps: 30_000)
        let cappedRate = cadence.update(bitrateKbps: 15_000)
        #expect(cappedRate == 72)
        var count = 0
        for index in 0..<144 {
            if cadence.shouldEncode(at: Double(index) / 144, forceKeyframe: false) { count += 1 }
        }
        #expect(count == 72)
    }

    @Test("A keyframe request bypasses throttling, and recovered bandwidth restores full rate")
    func bypassAndRecovery() {
        var cadence = CongestionFrameCadence(frameRate: 165, bitrateKbps: 32_000)
        let minimumRate = cadence.update(bitrateKbps: 3_000)
        let first = cadence.shouldEncode(at: 0, forceKeyframe: false)
        let skipped = cadence.shouldEncode(at: 0.005, forceKeyframe: false)
        let keyframe = cadence.shouldEncode(at: 0.006, forceKeyframe: true)
        let restoredRate = cadence.update(bitrateKbps: 30_000)
        let afterRecovery = cadence.shouldEncode(at: 0.009, forceKeyframe: false)
        #expect(minimumRate == 30)
        #expect(first)
        #expect(!skipped)
        #expect(keyframe)
        #expect(restoredRate == 165)
        #expect(afterRecovery)
    }
}
