# Changelog

*[Deutsche Version](CHANGELOG.md)*

## v1.0.4 (2026-12-12)

### New (S3 and P4)
- **What's new?** When the Fusion finds an update, it shows the change list of the new version: in the update window on the display (scrollable), on the update screen during installation (also when the update is started from the web interface or from WetterCube Control) and in the web interface under “Firmware update”. WetterCube Control reads the list via `/aenderungen`.

### Fixed (P4)
- The recovery app did not start on the P4 (“Illegal instruction”, the device was stuck in a boot loop): it used a smaller L2 cache than the firmware and bootloader. The recovery app only gets onto the device via USB or the web installer.
