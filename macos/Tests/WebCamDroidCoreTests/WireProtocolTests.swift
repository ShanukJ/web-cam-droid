import Testing
@testable import WebCamDroidCore

@Suite struct WireProtocolTests {
    @Test func helloLine() {
        #expect(WireProtocol.hello(width: 1920, height: 1080, fps: 30) == "WCD 1 1920 1080 30\n")
    }

    @Test func okLine() {
        let size = WireProtocol.parseOK("OK 1 1280 720")
        #expect(size?.width == 1280)
        #expect(size?.height == 720)
        #expect(WireProtocol.parseOK("NO 1 1280 720") == nil)
        #expect(WireProtocol.parseOK("OK 1 1280") == nil)
        #expect(WireProtocol.parseOK("OK 1 x 720") == nil)
    }

    @Test func beacon() {
        #expect(WireProtocol.parseBeacon("WEBCAMDROID 1 8765 HUAWEI_YAL-L21")
                == .init(port: 8765, deviceName: "HUAWEI_YAL-L21"))
        #expect(WireProtocol.parseBeacon("WEBCAMDROID 1 9000\n") == .init(port: 9000, deviceName: ""))
        #expect(WireProtocol.parseBeacon("WEBCAMDROID 2 8765 Future") == nil, "other protocol versions are ignored")
        #expect(WireProtocol.parseBeacon("WEBCAMDROID 1 70000 X") == nil)
        #expect(WireProtocol.parseBeacon("HELLO 1 8765 X") == nil)
    }

    @Test func frameHeader() {
        let bytes: [UInt8] = [0x00, 0x01, 0x02, 0x03, 0, 0, 0, 0, 0x3B, 0x9A, 0xCA, 0x00]
        let h = WireProtocol.parseFrameHeader(bytes)
        #expect(h?.length == 0x010203)
        #expect(h?.timestampUs == 1_000_000_000)
        #expect(h?.isStopMarker == false)
        #expect(WireProtocol.parseFrameHeader([UInt8](repeating: 0, count: 12))?.isStopMarker == true)
        #expect(WireProtocol.parseFrameHeader([UInt8](repeating: 0, count: 11)) == nil)
    }
}
