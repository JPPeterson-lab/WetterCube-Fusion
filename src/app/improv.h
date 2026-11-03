// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Jan Althaus (JPPeterson-lab)
#pragma once
// WLAN per USB-Kabel einrichten oder wechseln (Improv Serial, https://www.improv-wifi.com/serial/): WetterCube Control oder ein Web-Installer schickt
// WLAN-Name und Passwort ueber die serielle Schnittstelle (UART0, dieselbe wie das Log; beim Fusion zusaetzlich USB-Serial/JTAG). Das Geraet nimmt sie
// jederzeit an (Einrichtungsmodus, Verbindungsaufbau beim Start, Normalbetrieb), probiert die Verbindung aus und speichert sie erst bei Erfolg.
// Klappt es nicht, bleibt das bisherige WLAN. Bis 1.0.5 ging das nur im Einrichtungsmodus: Ein fertig eingerichtetes Geraet liess sich nicht umziehen.
void improvStart();   // Task, der die Pakete liest (vor dem WLAN-Start aufrufen)
bool improvTick();    // im Netzwerk-Task aufrufen, auch in Warteschleifen: fuehrt Verbindungsversuch oder Netzsuche aus. true = hat am WLAN gearbeitet
