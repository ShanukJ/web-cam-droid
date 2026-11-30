# WebCamDroid protocol (version 1)

The Android app is the server; every desktop client (Linux today, Windows and
macOS later) speaks this same protocol, so the phone app never changes per OS.

## Transport

| Link | How the desktop reaches the phone |
|------|-----------------------------------|
| USB  | `adb forward tcp:8765 tcp:8765`, then connect to `127.0.0.1:8765` |
| WiFi | connect to `<phone-ip>:8765`; the IP comes from the discovery beacon or the user |

TCP port **8765**. One client at a time: a new connection replaces the old one.

## Discovery (WiFi)

While the app is open, the phone sends a UDP broadcast to port **8766** every second:

```
WEBCAMDROID <protocol-version> <tcp-port> <device-name>
```

Example: `WEBCAMDROID 1 8765 HUAWEI_YAL-L21`. The packet's source address is the phone's IP.

## Session

1. Client → phone, one ASCII line (optional; defaults are 1280 720 30):
   ```
   WCD 1 <width> <height> <fps>\n
   ```
2. Phone → client, one ASCII line with the size it will actually send
   (the closest size the camera supports):
   ```
   OK 1 <width> <height>\n
   ```
3. Phone → client, frames until the connection closes:

   | Bytes | Field |
   |-------|-------|
   | 4     | JPEG length N, unsigned big-endian |
   | 8     | capture timestamp in microseconds, big-endian (monotonic, phone clock) |
   | N     | baseline JPEG, YCbCr 4:2:0, full range (JFIF) |

4. Client → phone, optional commands at any time, one ASCII line each
   (unknown commands are ignored):

   | Command  | Effect |
   |----------|--------|
   | `SWITCH` | toggle between the front and back camera |

A zero-length frame (N = 0) means the user stopped WebCamDroid on the phone.
The connection closes after it. Clients should not relaunch the app until the
user opens it again.

The phone sends only the newest frame. If the link is slower than the camera,
frames are dropped, never queued, so latency stays low. Frames can change size
mid-stream (for example after the user switches cameras), so clients should
read the size from each JPEG.
