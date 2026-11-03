# Changelog

*[English version](CHANGELOG.en.md)*

## v1.0.4 (2026-12-12)

### Neu (S3 und P4)
- **Was ist neu?** Findet der Fusion ein Update, zeigt er die Änderungsliste der neuen Version: im Update-Fenster am Display (zum Blättern), im Update-Bildschirm während der Installation (auch wenn das Update aus der Web-Oberfläche oder aus WetterCube Control kommt) und in der Web-Oberfläche unter „Firmware-Update“. WetterCube Control holt die Liste über `/aenderungen`.

### Behoben (P4)
- Die Notfall-App startete auf dem P4 nicht („Illegal instruction“, das Gerät hing in einer Startschleife): Sie nutzte einen kleineren L2-Cache als Firmware und Bootloader. Die Notfall-App kommt nur per USB bzw. Web-Installer aufs Gerät.
