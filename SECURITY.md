# Security Policy

## Supported versions

Security fixes go into the latest release. Please update to it before reporting.

## Reporting a vulnerability

Please **don't open a public issue** for security problems. Report them
privately through GitHub instead: on the repository's **Security** tab, choose
**Report a vulnerability**. If that isn't possible, email
[contact@shanukj.me](mailto:contact@shanukj.me).

Include what you found, how to reproduce it and the versions involved. We aim
to reply within a week and will agree on a disclosure date with you once a fix
is ready.

## Known limitations

These are by design in the current version and don't need a report:

- **The video stream is not encrypted or authenticated.** While the phone app
  is running, any device on the same network can connect to it on TCP port 8765
  and receive the camera video. Use it on networks you trust, or connect over
  USB, which is only reachable from the computer it's plugged into. Stop the app
  (in the app or from its notification) when you're done.
- The phone announces itself on the local network with a UDP broadcast on port
  8766, including its device model.
- The desktop setup makes `/sys/class/video4linux/<device>/uevent` of the
  WebCamDroid virtual camera writable for all users, so the client can tell
  running apps the camera is available. This only lets local users re-announce
  that one device.
- On Windows, the app passes video to the virtual camera through shared memory
  that any logged-on user of the computer can write to, so another local user
  could replace the WebCamDroid picture while it is in use. If you allow it
  while installing, the installer also lets the phone's discovery broadcast
  (UDP 8766) through the firewall, for the WebCamDroid app only.
