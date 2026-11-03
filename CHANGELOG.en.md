# Changelog

*[Deutsche Version](CHANGELOG.md)*

## v1.0.6 (2026-12-25)

### Fixed (S3 and P4)
- **Setup mode froze (P4):** if a Wi-Fi was already saved, the setup Wi-Fi stopped responding about 15 seconds after a phone had joined. The page could no longer be opened or saved, or the phone reported a wrong password. A new Wi-Fi could then only be entered after erasing the device completely.
- **Wi-Fi data from the phone did not arrive:** phones open several connections at once, the Fusion ran out of them, and saving ended with "page not available". There is now enough room, and the page with the network list opens faster.
- **Changing the Wi-Fi over the USB cable:** a Fusion that was already set up did not accept new Wi-Fi data from WetterCube Control, because it was still connected to the old Wi-Fi or searching for it at startup. It now accepts them at any time, tries the new Wi-Fi and only saves it if the connection works. Otherwise the previous one stays. All other settings are kept.
- **Wi-Fi data are really saved:** after saving, the Fusion reads the Wi-Fi data back and only then reports success. If the settings memory is full, it rewrites the settings, Wi-Fi first. Previously the old Wi-Fi silently stayed in that case.
- **Setup mode and "WLAN ändern":** the network name can now also be typed in, for example for a Wi-Fi that is not in range yet. If the network list was empty, the Fusion used to save the old name with the new password; it now says so and changes nothing. When a phone joins the setup Wi-Fi, it stops searching for the old Wi-Fi.
- **Clearer display when the connection fails:** the screen now names the Wi-Fi that was tried and the reason (for example "network not found" or "password?"). The Wi-Fi pages can show the password, and the log is written to the memory card in setup mode as well.
