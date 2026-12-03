import Testing

@testable import Osplay

@Suite("Congestion frame cadence")
struct CongestionFrameCadenceTests {
    @Test("The measured 1080p link budget carries 60 fps without discarding changing video frames")
    func preserves60FpsVideo() {
        var cadence = CongestionFrameCadence(configuration: configuration(refresh: 165))
        let cappedRate = cadence.update(bitrateKbps: 8_554)
        #expect(cappedRate > 60 && cappedRate < 70)
        for index in 0..<120 {
            let accepted = cadence.shouldEncode(at: Double(index) / 59.94, forceKeyframe: false)
            #expect(accepted)
        }
    }

    @Test("High refresh changes are paced at the Balanced bits-per-frame budget")
    func reducedBitrate() {
        var cadence = CongestionFrameCadence(configuration: configuration(refresh: 144))
        let cappedRate = cadence.update(bitrateKbps: 14_930)
        #expect(abs(cappedRate - 120) < 0.1)
        var count = 0
        for index in 0..<144 {
            if cadence.shouldEncode(at: Double(index) / 144, forceKeyframe: false) { count += 1 }
        }
        #expect(count == 120)
    }

    @Test("A keyframe request bypasses throttling, and recovered bandwidth restores full rate")
    func bypassAndRecovery() {
        var cadence = CongestionFrameCadence(configuration: configuration(refresh: 165))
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

    private func configuration(refresh: Double) -> EncoderConfiguration {
        EncoderConfiguration(
            width: 1920, height: 1080, frameRate: refresh,
            bitrateKbps: Int(1920 * 1080 * refresh * 0.1 / 1000), profile: .high)
    }
}
