# Changelog

*[Deutsche Version](CHANGELOG.md)*

## v1.0.3 (2026-12-12)

### New (S3 and P4)
- **Signed updates:** every firmware now carries a digital WetterCube signature. The Fusion checks it on every update, over the network and when a file is uploaded in the web interface, before it switches to the new firmware. Unsigned, modified or foreign-signed firmware is rejected (“Die Firmware ist nicht signiert …”). This way nobody can slip in foreign software through the update path.

### Note
- From this version on, older unsigned versions can no longer be installed over the network, only via USB or the web installer, or with the recovery app from the SD card.
