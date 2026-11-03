# Changelog

*[English version](CHANGELOG.en.md)*

## v1.0.6 (2026-12-25)

### Behoben (S3 und P4)
- **Einrichtungsmodus blieb hängen (P4):** War schon ein WLAN gespeichert, reagierte das Einrichtungs-WLAN rund 15 Sekunden nach dem Verbinden eines Handys nicht mehr. Die Seite ließ sich nicht mehr öffnen oder speichern, oder das Handy meldete ein falsches Passwort. Ein neues WLAN ließ sich dann nur nach komplettem Löschen eintragen.
- **WLAN-Daten vom Handy kamen nicht an:** Handys öffnen mehrere Verbindungen gleichzeitig, dem Fusion gingen sie aus, und das Speichern endete mit „Seite nicht erreichbar“. Jetzt ist genug Platz, und die Seite mit der Netzliste öffnet sich schneller.
- **WLAN wechseln per USB-Kabel:** Ein fertig eingerichteter Fusion nahm von WetterCube Control keine neuen WLAN-Daten an, weil er noch mit dem alten WLAN verbunden war oder es beim Start suchte. Jetzt nimmt er sie jederzeit an, probiert das neue WLAN aus und speichert es nur, wenn die Verbindung klappt. Sonst bleibt das bisherige. Alle anderen Einstellungen bleiben erhalten.
- **WLAN-Daten werden wirklich gespeichert:** Nach dem Speichern liest der Fusion die WLAN-Daten zurück und meldet erst dann Erfolg. Ist der Einstellungsspeicher voll, schreibt er die Einstellungen neu, das WLAN zuerst. Vorher blieb in diesem Fall unbemerkt das alte WLAN stehen.
- **Einrichtungsmodus und „WLAN ändern“:** Der Netzname lässt sich jetzt auch eintragen, zum Beispiel für ein WLAN, das noch nicht in Reichweite ist. Blieb die Netzliste leer, speicherte der Fusion bisher den alten Namen mit dem neuen Passwort; jetzt weist er darauf hin und ändert nichts. Verbindet sich ein Handy mit dem Einrichtungs-WLAN, sucht er nicht weiter nach dem alten WLAN.
- **Klarere Anzeige, wenn die Verbindung nicht klappt:** Der Bildschirm nennt jetzt das WLAN, das versucht wurde, und den Grund (zum Beispiel „Netzwerk nicht gefunden“ oder „Passwort?“). Auf den WLAN-Seiten lässt sich das Passwort anzeigen, und das Log landet auch im Einrichtungsmodus auf der Speicherkarte.
