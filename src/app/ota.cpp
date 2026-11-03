// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Jan Althaus (JPPeterson-lab)
// Firmware-Update: automatische Prüfung, Update-Symbol auf dem Hauptscreen, Popup "Jetzt installieren / Später",
// Update-Fenster mit Fortschrittsbalken. Die Installation läuft im Netzwerk-Task (nie im LVGL-Callback).
#include "app_state.h"
#include "esp_ota_ops.h"
#include "esp_app_format.h"
#include "fw_signatur.h"
#include <ArduinoJson.h>
#include "navigation.h"
#include "../sensors/sensors.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_crc.h"
#include "../ui/screens.h"
#include "../ui/fonts/fonts.h"

// Fehlersuche bei "Firmware-Datei ist beschaedigt": die IDF-Meldungen von esp_image/esp_ota ins Diagnose-Log (/log) holen und den Flash
// nach dem Schreiben mit den empfangenen Daten vergleichen (je Schreibblock eine CRC), damit klar wird, ob Empfang, Schreiben oder Pruefung fehlschlaegt.
namespace {
struct Block { uint32_t off; uint16_t len; uint32_t crc; };
constexpr int BLOCK_MAX = 6000;
vprintf_like_t s_altesVprintf = nullptr;
int idfLogWeiter(const char* fmt, va_list ap) {
  va_list kopie; va_copy(kopie, ap);
  char z[160]; vsnprintf(z, sizeof(z), fmt, kopie); va_end(kopie);
  if (strstr(z, "esp_image") || strstr(z, "esp_ota") || strstr(z, "ota_ops") || strstr(z, "boot_comm") || strstr(z, "flash")) {
    for (char* p = z; *p; p++) if (*p == '\n' || *p == '\r') *p = ' ';
    // ANSI-Farbcodes am Anfang entfernen
    const char* s = z; if ((unsigned char)s[0] == 27) { const char* m = strchr(s, 'm'); if (m) s = m + 1; }
    logDiag("[OTA-IDF] %.120s", s);
  }
  return s_altesVprintf ? s_altesVprintf(fmt, ap) : vprintf(fmt, ap);
}
void flashMitEmpfangVergleichen(const esp_partition_t* ziel, const Block* b, int n, bool alleErfasst) {
  uint8_t* r = (uint8_t*)heap_caps_malloc(4096, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
  if (!r || !ziel || !b) { if (r) heap_caps_free(r); logDiag("[OTA] Vergleich mit dem Flash nicht moeglich (kein Speicher)"); return; }
  int falsch = 0, erster = -1;
  for (int i = 0; i < n; i++) {
    if (esp_partition_read(ziel, b[i].off, r, b[i].len) != ESP_OK) { falsch++; if (erster < 0) erster = i; continue; }
    if (esp_crc32_le(0, r, b[i].len) != b[i].crc) { falsch++; if (erster < 0) erster = i; }
  }
  heap_caps_free(r);
  if (falsch == 0) logDiag("[OTA] Vergleich: Flash stimmt mit den empfangenen Daten ueberein (%d Bloecke%s)", n, alleErfasst ? "" : ", nicht alle erfasst");
  else logDiag("[OTA] Vergleich: %d von %d Bloecken im Flash weichen ab, erster bei Byte %u", falsch, n, (unsigned)b[erster].off);
}
}

// Schreibt eine Firmware in den freien Update-Slot (esp_ota_*): begin, write (nacheinander), end prüft Signatur und Abbild und setzt den Startslot.
// Jeder Weg (Netz, Datei-Upload) läuft hier durch: ohne gültige WetterCube-Signatur (fw_signatur.h) wird nie umgeschaltet.
namespace {
struct OtaSchreiber {
  const esp_partition_t* ziel = nullptr;
  esp_ota_handle_t h = 0;
  bool offen = false;
  size_t geschrieben = 0;
  String fehler;
  Block* bl = nullptr; int nbl = 0; bool alleErfasst = true;   // je Schreibblock eine CRC, fuer den Vergleich mit dem Flash bei Fehlern
  void blFrei() { if (bl) { heap_caps_free(bl); bl = nullptr; } nbl = 0; }
  bool begin() {
    ziel = esp_ota_get_next_update_partition(nullptr);
    if (!ziel) { fehler = "Kein Platz für das Update vorhanden"; return false; }
    esp_err_t e = esp_ota_begin(ziel, OTA_WITH_SEQUENTIAL_WRITES, &h);
    if (e != ESP_OK) { fehler = String("Der Update-Platz lässt sich nicht beschreiben (") + esp_err_to_name(e) + ")"; return false; }
    offen = true; geschrieben = 0; fehler = "";
    fw_sig_ende(&sig); fw_sig_start(&sig);   // Rest eines nicht abgeschlossenen Laufs freigeben, dann neu rechnen
    blFrei(); alleErfasst = true; bl = (Block*)heap_caps_malloc(sizeof(Block) * BLOCK_MAX, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    return true;
  }
  bool write(const uint8_t* d, size_t n) {
    if (bl && n <= 0xFFFF) { if (nbl < BLOCK_MAX) bl[nbl++] = { (uint32_t)geschrieben, (uint16_t)n, esp_crc32_le(0, d, (uint32_t)n) }; else alleErfasst = false; }
    esp_err_t e = esp_ota_write(h, d, n);
    if (e != ESP_OK) { fehler = String("Schreibfehler im Flash (") + esp_err_to_name(e) + ")"; return false; }
    fw_sig_daten(&sig, d, n);
    geschrieben += n;
    return true;
  }
  bool end() {
    int s = fw_sig_pruefen(&sig);
    if (s != FW_SIG_OK) {
      fehler = fw_sig_text(s);
      logDiag("[OTA] Signatur abgelehnt (%d) nach %u Bytes", s, (unsigned)geschrieben);
      abbrechen();
      return false;
    }
    logDiag("[OTA] Signatur in Ordnung");
    offen = false;
    s_altesVprintf = esp_log_set_vprintf(idfLogWeiter);
    esp_err_t e = esp_ota_end(h);
    esp_log_set_vprintf(s_altesVprintf);
    if (e != ESP_OK) {
      logDiag("[OTA] esp_ota_end: %s, geschrieben %u Bytes", esp_err_to_name(e), (unsigned)geschrieben);
      flashMitEmpfangVergleichen(ziel, bl, nbl, alleErfasst); blFrei();
      fehler = e == ESP_ERR_OTA_VALIDATE_FAILED ? String("Die Firmware-Datei ist beschädigt") : String("Abschluss fehlgeschlagen (") + esp_err_to_name(e) + ")"; return false; }
    blFrei();
    e = esp_ota_set_boot_partition(ziel);
    if (e != ESP_OK) { fehler = String("Startpartition lässt sich nicht setzen (") + esp_err_to_name(e) + ")"; return false; }
    return true;
  }
  void abbrechen() { fw_sig_ende(&sig); if (offen) { esp_ota_abort(h); offen = false; } blFrei(); }
  fw_sig_t sig = {};
} g_ota;
}

bool          updateVerfuegbar     = false;
String        updateNeueVersion;
volatile bool otaStartAngefordert  = false;
unsigned long letzterUpdateCheck   = 0;
unsigned long updateCheckIntervall = UPDATE_CHECK_ERST;
int           updateLetztesErgebnis = 0;

// Pruefabstand aus der Einstellung (1, 6 oder 24 Stunden)
unsigned long updateIntervallMs() { return (unsigned long)cfg.update_intervall_h * 3600000UL; }

// true, wenn Version a neuer ist als b. Vorabversionen ("0.9.9-alpha2", "1.0.0-beta1", "1.0.0-rc1") sind alter als das Release
// ohne Zusatz und werden untereinander nach Name (alpha < beta < rc) und dann nach Nummer verglichen
bool versionNeuer(const String& a, const String& b) {
  int pa[3] = {0, 0, 0}, pb[3] = {0, 0, 0};
  sscanf(a.c_str(), "%d.%d.%d", &pa[0], &pa[1], &pa[2]);
  sscanf(b.c_str(), "%d.%d.%d", &pb[0], &pb[1], &pb[2]);
  for (int i = 0; i < 3; i++) if (pa[i] != pb[i]) return pa[i] > pb[i];
  const char* sa = strchr(a.c_str(), '-');
  const char* sb = strchr(b.c_str(), '-');
  if (!sa || !sb) return sb && !sa;                   // Release ist neuer als jede Vorabversion
  sa++; sb++;
  size_t za = 0, zb = 0;                              // Name (Buchstaben) und Nummer trennen
  while (sa[za] && !isdigit((unsigned char)sa[za])) za++;
  while (sb[zb] && !isdigit((unsigned char)sb[zb])) zb++;
  int c = strncmp(sa, sb, za < zb ? za : zb);
  if (c == 0 && za != zb) c = za > zb ? 1 : -1;
  if (c != 0) return c > 0;
  return atoi(sa + za) > atoi(sb + zb);
}

// ── Aenderungsliste ("Was ist neu?") ─────────────────────────────────────────
// Liegt neben version.json unter <version>/aenderungen.md (das Hochlade-Skript erzeugt sie aus der CHANGELOG.md). Das Geraet holt sie,
// sobald es eine neue Version findet, und zeigt sie im Update-Fenster, im Update-Bildschirm waehrend der Installation (auch wenn das
// Update aus der Web-Oberflaeche oder aus WetterCube Control kommt) und in der Web-Oberflaeche. WetterCube Control fragt /aenderungen.
String updateAenderungen;           // aufbereiteter Text fuers Display (leer = keine Liste)
String updateAenderungenMd;         // Markdown wie geladen (Web-Oberflaeche, Control)
String updateAenderungenVersion;    // zu welcher Version die Liste gehoert

static bool versionZeichenOk(const String& v) {
  if (v.isEmpty() || v.length() > 30) return false;
  for (size_t i = 0; i < v.length(); i++) { char c = v[i]; if (!isalnum((unsigned char)c) && c != '.' && c != '-') return false; }
  return true;
}

// Markdown des Changelogs als einfacher Text: Ueberschriften als eigene Zeile, Punkte mit "- ", ohne ** und `. Typografische Zeichen
// (Gedankenstrich, deutsche Anfuehrungszeichen, Auslassungspunkte, Pfeil) werden ASCII, weil nicht jede Schrift sie hat.
// Hoechstens max Bytes (an einer Zeilengrenze gekuerzt, dann "...").
String aenderungenAlsText(const String& md, size_t max) {
  String aus;
  int von = 0;
  while (von < (int)md.length()) {
    int bis = md.indexOf('\n', von);
    if (bis < 0) bis = md.length();
    String z = md.substring(von, bis);
    von = bis + 1;
    z.trim();
    if (z.isEmpty() || z.startsWith("## ") || z.startsWith("# ")) continue;
    String zeile;
    if (z.startsWith("### ")) zeile = String(aus.length() ? "\n" : "") + z.substring(4) + ":";
    else if (z.startsWith("- ") || z.startsWith("* ")) zeile = String("- ") + z.substring(2);
    else zeile = z;
    zeile.replace("**", ""); zeile.replace("`", "");
    zeile.replace("\xE2\x80\x93", "-"); zeile.replace("\xE2\x80\x94", "-"); zeile.replace("\xE2\x80\xA2", "-");      // – — •
    zeile.replace("\xE2\x80\x9E", "\""); zeile.replace("\xE2\x80\x9C", "\""); zeile.replace("\xE2\x80\x9D", "\"");  // „ “ ”
    zeile.replace("\xE2\x80\x9A", "'"); zeile.replace("\xE2\x80\x98", "'"); zeile.replace("\xE2\x80\x99", "'");       // ‚ ‘ ’
    zeile.replace("\xE2\x80\xA6", "..."); zeile.replace("\xE2\x86\x92", "->"); zeile.replace("\xC2\xA0", " ");          // … → geschuetztes Leerzeichen
    if (aus.length() + zeile.length() + 1 > max) { aus += "\n..."; break; }
    if (aus.length()) aus += "\n";
    aus += zeile;
  }
  return aus;
}

// Liste fuer eine Version vom Webspace holen (nur von dort, GitHub hat keine). Leer bei Fehler.
String holeAenderungen(const String& ver) {
  if (WiFi.status() != WL_CONNECTED || !versionZeichenOk(ver)) return "";
  String url = OTA_VERSION_URL; url = url.substring(0, url.lastIndexOf('/') + 1) + ver + "/aenderungen.md";
  WiFiClientSecure sc;
  HTTPClient http;
  http.begin(sc, url);
  http.setTimeout(8000);
  String text;
  if (http.GET() == 200 && http.getSize() < 16384) text = http.getString();
  http.end();
  return text.length() < 16384 ? text : String("");
}

// Liste der neuen Version laden, wenn sie noch fehlt (Netzwerk-Task oder Web-Server, nie im LVGL-Callback)
void aenderungenLaden(const String& ver) {
  if (ver.isEmpty() || ver == updateAenderungenVersion) return;
  String md = holeAenderungen(ver);
  String txt = aenderungenAlsText(md, 2400);
  { LvLock lock; updateAenderungenMd = md; updateAenderungen = txt; updateAenderungenVersion = ver; }
  logDiag("[Update] Aenderungsliste %s: %s", ver.c_str(), md.length() ? "geladen" : "keine");
}

// Welche Quelle zuletzt geantwortet hat: 0 = Webspace (wettercube.de), 1 = GitHub (Rueckfall). Die Firmware kommt von derselben Quelle wie die Versionsangabe.
static int s_otaQuelle = 0;

// Fragt die neueste veröffentlichte Version ab (erst unser Webspace, bei Misserfolg GitHub)
bool holeNeuesteVersion(String& latest) {
  if (WiFi.status() != WL_CONNECTED) return false;
  static const char* const URLS[2] = { OTA_VERSION_URL, OTA_VERSION_URL2 };
  for (int q = 0; q < 2; q++) {
    WiFiClientSecure sc;
    HTTPClient http;
    http.begin(sc, URLS[q]);
    http.setTimeout(10000);
    bool ok = false;
    if (http.GET() == 200) {
      JsonDocument doc;
      if (deserializeJson(doc, http.getString()) == DeserializationError::Ok) {
        const char* v = doc["version"] | "";
        if (v[0]) { latest = String(v); ok = true; }
      }
    }
    http.end();
    if (ok) { s_otaQuelle = q; if (q) logDiag("[Update] Webspace nicht erreichbar, Version von GitHub"); return true; }
  }
  return false;
}

void pruefeUpdate() {
  letzterUpdateCheck = millis();
  if (cfg.update_modus == 0) {                    // Updates ganz aus: keine Anfrage, kein Hinweis
    updateCheckIntervall = updateIntervallMs();
    updateVerfuegbar = false;
    aktualisiereUpdateBadge();
    return;
  }
  String latest;
  if (!holeNeuesteVersion(latest)) {
    updateLetztesErgebnis = 2;
    updateCheckIntervall = UPDATE_CHECK_RETRY;
    logDiag("[Update] Pruefung fehlgeschlagen, neuer Versuch in 1 Std.");
    return;
  }
  updateLetztesErgebnis = 1;
  updateCheckIntervall = updateIntervallMs();
  bool neu = versionNeuer(latest, FIRMWARE_VERSION);
  logDiag("[Update] Pruefung: installiert %s, verfuegbar %s", FIRMWARE_VERSION, latest.c_str());
  if (neu && (!updateVerfuegbar || updateNeueVersion != latest))
    logDiag("[Update] Neue Version verfuegbar: %s (installiert: %s)", latest.c_str(), FIRMWARE_VERSION);
  updateVerfuegbar  = neu;
  updateNeueVersion = latest;
  if (neu) aenderungenLaden(latest);
  aktualisiereUpdateBadge();
}

// ── Symbol und Popup auf dem Hauptscreen ─────────────────────────────────────
static lv_obj_t* updateBadge = nullptr;
static lv_obj_t* updatePopup = nullptr;

static void cbPopupSchliessen(lv_event_t*) {
  if (updatePopup) { lv_obj_del(updatePopup); updatePopup = nullptr; }
}
static void cbPopupInstallieren(lv_event_t*) {
  if (updatePopup) { lv_obj_del(updatePopup); updatePopup = nullptr; }
  otaStartAngefordert = true;     // der Netzwerk-Task startet die Installation
}

// Kasten mit der Aenderungsliste (rollbar), fuer Update-Fenster und Update-Bildschirm. Leer = kein Kasten.
static lv_obj_t* aenderungenKasten(lv_obj_t* eltern, int b, int h, uint32_t hintergrund) {
  if (updateAenderungen.isEmpty() || updateAenderungenVersion != updateNeueVersion) return nullptr;
  lv_obj_t* k = lv_obj_create(eltern);
  lv_obj_set_size(k, b, h);
  lv_obj_set_style_bg_color(k, lv_color_hex(hintergrund), 0);
  lv_obj_set_style_bg_opa(k, LV_OPA_COVER, 0);
  lv_obj_set_style_border_color(k, lv_color_hex(0x4cd964), 0);
  lv_obj_set_style_border_width(k, 1, 0);
  lv_obj_set_style_radius(k, 8, 0);
  lv_obj_set_style_pad_all(k, 12, 0);
  lv_obj_set_scroll_dir(k, LV_DIR_VER);
  lv_obj_t* t = lv_label_create(k);
  lv_label_set_long_mode(t, LV_LABEL_LONG_WRAP);
  lv_obj_set_width(t, b - 34);
  String s = "Was ist neu in " + updateNeueVersion + ":\n" + updateAenderungen;
  lv_label_set_text(t, s.c_str());
  lv_obj_set_style_text_font(t, &font_montserrat_20, 0);
  lv_obj_set_style_text_color(t, lv_color_hex(0xeeeeee), 0);
  return k;
}

static void zeigeUpdatePopup() {
  if (updatePopup || !objects.screen_1) return;

  // Abgedunkeltes Overlay über den ganzen Screen: fängt Berührungen ab, damit darunter nichts ausgelöst wird
  updatePopup = lv_obj_create(objects.screen_1);
  lv_obj_set_size(updatePopup, 1024, 600);
  lv_obj_set_pos(updatePopup, 0, 0);
  lv_obj_set_style_bg_color(updatePopup, lv_color_hex(0x000000), 0);
  lv_obj_set_style_bg_opa(updatePopup, LV_OPA_60, 0);
  lv_obj_set_style_border_width(updatePopup, 0, 0);
  lv_obj_set_style_radius(updatePopup, 0, 0);
  lv_obj_clear_flag(updatePopup, LV_OBJ_FLAG_SCROLLABLE);

  const bool mitListe = updateAenderungen.length() && updateAenderungenVersion == updateNeueVersion;
  lv_obj_t* karte = lv_obj_create(updatePopup);
  lv_obj_set_size(karte, mitListe ? 900 : 700, mitListe ? 560 : 380);
  lv_obj_align(karte, LV_ALIGN_CENTER, 0, 0);
  lv_obj_set_style_bg_color(karte, lv_color_hex(0x111111), 0);
  lv_obj_set_style_bg_opa(karte, LV_OPA_COVER, 0);
  lv_obj_set_style_border_color(karte, lv_color_hex(0xffffff), 0);
  lv_obj_set_style_border_width(karte, 2, 0);
  lv_obj_set_style_radius(karte, 12, 0);
  lv_obj_clear_flag(karte, LV_OBJ_FLAG_SCROLLABLE);

  lv_obj_t* titel = lv_label_create(karte);
  lv_label_set_text(titel, "Update verfügbar");
  lv_obj_set_style_text_font(titel, &font_montserrat_32, 0);
  lv_obj_set_style_text_color(titel, lv_color_hex(0xf5a623), 0);
  lv_obj_align(titel, LV_ALIGN_TOP_MID, 0, mitListe ? 0 : 10);

  const int innen = mitListe ? 840 : 640;
  String text = mitListe ? "Neue Version " + updateNeueVersion + " (installiert: " + String(FIRMWARE_VERSION) + ")"
                         : "Neue Version: " + updateNeueVersion + "\nInstalliert: " + String(FIRMWARE_VERSION) +
                           "\n\nDas Update dauert ca. 1 Minute, danach startet das Gerät selbst neu.";
  lv_obj_t* lbl = lv_label_create(karte);
  lv_label_set_long_mode(lbl, LV_LABEL_LONG_WRAP);
  lv_obj_set_width(lbl, innen);
  lv_label_set_text(lbl, text.c_str());
  lv_obj_set_style_text_font(lbl, &font_montserrat_22, 0);
  lv_obj_set_style_text_color(lbl, lv_color_hex(0xeeeeee), 0);
  lv_obj_set_style_text_align(lbl, mitListe ? LV_TEXT_ALIGN_CENTER : LV_TEXT_ALIGN_LEFT, 0);
  lv_obj_align(lbl, LV_ALIGN_TOP_MID, 0, mitListe ? 46 : 62);

  if (mitListe) {
    lv_obj_t* k = aenderungenKasten(karte, innen, 300, 0x1c1c1c);
    if (k) lv_obj_align(k, LV_ALIGN_TOP_MID, 0, 82);
  }

  // Warnhinweis: kein Strom trennen (beim Arduino-Build zusätzlich: damit niemand das Flackern für einen Defekt hält)
  lv_obj_t* warn = lv_label_create(karte);
  lv_label_set_long_mode(warn, LV_LABEL_LONG_WRAP);
  lv_obj_set_width(warn, innen);
#if UPDATE_DISPLAY_FLACKERT
  lv_label_set_text(warn, mitListe ? "Das Display flackert dabei, das ist normal. NICHT vom Strom trennen!" : "Achtung: Das Display flackert dabei wild!\nDas ist normal. Gerät NICHT vom Strom trennen!");
#else
  lv_label_set_text(warn, mitListe ? "Dauert ca. 1 Minute, danach Neustart. Gerät NICHT vom Strom trennen!" : "Das Update dauert ca. 1 Minute.\nGerät dabei NICHT vom Strom trennen!");
#endif
  lv_obj_set_style_text_font(warn, mitListe ? &font_montserrat_20 : &font_montserrat_22, 0);
  lv_obj_set_style_text_color(warn, lv_color_hex(0xffa500), 0);
  lv_obj_set_style_text_align(warn, LV_TEXT_ALIGN_CENTER, 0);
  lv_obj_align(warn, LV_ALIGN_TOP_MID, 0, mitListe ? 392 : 196);

  lv_obj_t* btnJa = lv_btn_create(karte);
  lv_obj_set_size(btnJa, 300, 62);
  lv_obj_align(btnJa, LV_ALIGN_BOTTOM_LEFT, 14, -12);
  lv_obj_set_style_bg_color(btnJa, lv_color_hex(0x2e8b57), 0);
  lv_obj_t* lblJa = lv_label_create(btnJa);
  lv_label_set_text(lblJa, "Jetzt installieren");
  lv_obj_set_style_text_font(lblJa, &font_montserrat_22, 0);
  lv_obj_set_style_text_color(lblJa, lv_color_hex(0xffffff), 0);
  lv_obj_center(lblJa);
  lv_obj_add_event_cb(btnJa, cbPopupInstallieren, LV_EVENT_CLICKED, nullptr);

  lv_obj_t* btnNein = lv_btn_create(karte);
  lv_obj_set_size(btnNein, 240, 62);
  lv_obj_align(btnNein, LV_ALIGN_BOTTOM_RIGHT, -14, -12);
  lv_obj_set_style_bg_color(btnNein, lv_color_hex(0x333333), 0);
  lv_obj_set_style_border_color(btnNein, lv_color_hex(0xffffff), 0);
  lv_obj_set_style_border_width(btnNein, 1, 0);
  lv_obj_t* lblNein = lv_label_create(btnNein);
  lv_label_set_text(lblNein, "Später");
  lv_obj_set_style_text_font(lblNein, &font_montserrat_22, 0);
  lv_obj_set_style_text_color(lblNein, lv_color_hex(0xffffff), 0);
  lv_obj_center(lblNein);
  lv_obj_add_event_cb(btnNein, cbPopupSchliessen, LV_EVENT_CLICKED, nullptr);
}

static void cbUpdateBadgeTap(lv_event_t*) { zeigeUpdatePopup(); }

void erstelleUpdateBadge() {
  LvLock lock;
  if (updateBadge || !objects.screen_1) return;
  // Freie Fläche links oben (über dem Pollenfeld: x 0–190, y 0–86); der Regen-/Frost-/UV-Hinweis liegt unter der Uhr
  updateBadge = lv_btn_create(objects.screen_1);
  lv_obj_set_size(updateBadge, 160, 56);
  lv_obj_set_pos(updateBadge, 14, 14);
  lv_obj_set_style_bg_color(updateBadge, lv_color_hex(0xf5a623), 0);
  lv_obj_set_style_bg_opa(updateBadge, LV_OPA_COVER, 0);
  lv_obj_set_style_radius(updateBadge, 17, 0);
  lv_obj_set_style_border_width(updateBadge, 0, 0);
  lv_obj_set_style_shadow_width(updateBadge, 0, 0);
  lv_obj_t* lbl = lv_label_create(updateBadge);
  lv_label_set_text(lbl, LV_SYMBOL_DOWNLOAD " Update");   // Symbol und ASCII: eingebaute Schrift
  lv_obj_set_style_text_font(lbl, &lv_font_montserrat_22, 0);
  lv_obj_set_style_text_color(lbl, lv_color_hex(0x1a1a1a), 0);
  lv_obj_center(lbl);
  lv_obj_add_flag(updateBadge, LV_OBJ_FLAG_HIDDEN);
  lv_obj_add_event_cb(updateBadge, cbUpdateBadgeTap, LV_EVENT_CLICKED, nullptr);
}

void aktualisiereUpdateBadge() {
  LvLock lock;
  if (!updateBadge) return;
  // Der Hinweis am Display erscheint nur im Modus 2 (Display und Web-Oberflaeche)
  if (updateVerfuegbar && cfg.update_modus == 2) lv_obj_clear_flag(updateBadge, LV_OBJ_FLAG_HIDDEN);
  else                                           lv_obj_add_flag(updateBadge, LV_OBJ_FLAG_HIDDEN);
}

// Nach dem Umstellen des Update-Modus: Modus 0 loescht den Stand, sonst wird bald (nach 20 s) neu geprueft
void updateModusGeaendert() {
  if (cfg.update_modus == 0) {
    updateVerfuegbar = false;
  } else {
    letzterUpdateCheck   = millis();
    updateCheckIntervall = 20000UL;
  }
  aktualisiereUpdateBadge();
}

// ── Update-Fenster mit Fortschrittsbalken ────────────────────────────────────
static lv_obj_t* updScreen  = nullptr;
static lv_obj_t* updTitel   = nullptr;
static lv_obj_t* updText    = nullptr;
static lv_obj_t* updWarn    = nullptr;
static lv_obj_t* updBalken  = nullptr;
static lv_obj_t* updProzent = nullptr;
static lv_obj_t* updListe   = nullptr;   // "Was ist neu?" waehrend der Installation
static int       updLetztesProzent = -1;

static void zeigeUpdateScreen(const char* titel, uint32_t titelFarbe, const char* warnung, const char* text, bool mitBalken) {
  LvLock lock;
  if (!updScreen) {
    updScreen = lv_obj_create(nullptr);
    lv_obj_set_style_bg_color(updScreen, lv_color_hex(0x1a1a2e), 0);
    lv_obj_set_style_bg_opa(updScreen, LV_OPA_COVER, 0);
    lv_obj_clear_flag(updScreen, LV_OBJ_FLAG_SCROLLABLE);

    updTitel = lv_label_create(updScreen);
    lv_obj_set_style_text_font(updTitel, &font_montserrat_48, 0);

    updText = lv_label_create(updScreen);
    lv_label_set_long_mode(updText, LV_LABEL_LONG_WRAP);
    lv_obj_set_width(updText, 860);
    lv_obj_set_style_text_font(updText, &font_montserrat_22, 0);
    lv_obj_set_style_text_color(updText, lv_color_hex(0xffffff), 0);
    lv_obj_set_style_text_align(updText, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(updText, LV_ALIGN_TOP_MID, 0, 300);

    // Große Warnzeile: das Flackern ist normal, das Gerät darf nicht vom Strom getrennt werden
    updWarn = lv_label_create(updScreen);
    lv_label_set_long_mode(updWarn, LV_LABEL_LONG_WRAP);
    lv_obj_set_width(updWarn, 900);
    lv_obj_set_style_text_font(updWarn, &font_montserrat_32, 0);
    lv_obj_set_style_text_color(updWarn, lv_color_hex(0xffa500), 0);
    lv_obj_set_style_text_align(updWarn, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(updWarn, LV_ALIGN_TOP_MID, 0, 160);

    updBalken = lv_bar_create(updScreen);
    lv_obj_set_size(updBalken, 700, 28);
    lv_obj_align(updBalken, LV_ALIGN_BOTTOM_MID, 0, -120);
    lv_bar_set_range(updBalken, 0, 100);
    lv_obj_set_style_bg_color(updBalken, lv_color_hex(0x333355), LV_PART_MAIN);
    lv_obj_set_style_bg_color(updBalken, lv_color_hex(0x4cd964), LV_PART_INDICATOR);

    updProzent = lv_label_create(updScreen);
    lv_obj_set_style_text_font(updProzent, &font_montserrat_32, 0);
    lv_obj_set_style_text_color(updProzent, lv_color_hex(0xffffff), 0);
    lv_obj_align(updProzent, LV_ALIGN_BOTTOM_MID, 0, -60);
  }
  lv_label_set_text(updTitel, titel);
  lv_obj_set_style_text_color(updTitel, lv_color_hex(titelFarbe), 0);
  lv_label_set_text(updWarn, warnung);
  lv_label_set_text(updText, text);
  // Waehrend der Installation (Balken sichtbar) die Aenderungsliste zeigen: auch wenn das Update aus dem Web oder aus Control kommt,
  // sieht man am Geraet, was es bringt. Ohne Liste bleibt die alte Anordnung.
  if (updListe) { lv_obj_del(updListe); updListe = nullptr; }
  if (mitBalken) updListe = aenderungenKasten(updScreen, 900, 150, 0x222244);
  if (updListe) {
    lv_obj_align(updTitel, LV_ALIGN_TOP_MID, 0, 24);
    lv_obj_align(updWarn, LV_ALIGN_TOP_MID, 0, 92);
    lv_obj_align(updText, LV_ALIGN_TOP_MID, 0, 196);
    lv_obj_align(updListe, LV_ALIGN_TOP_MID, 0, 270);
    lv_obj_align(updBalken, LV_ALIGN_BOTTOM_MID, 0, -90);
    lv_obj_align(updProzent, LV_ALIGN_BOTTOM_MID, 0, -36);
  } else {
    lv_obj_align(updTitel, LV_ALIGN_TOP_MID, 0, 50);
    lv_obj_align(updWarn, LV_ALIGN_TOP_MID, 0, 160);
    lv_obj_align(updText, LV_ALIGN_TOP_MID, 0, 300);
    lv_obj_align(updBalken, LV_ALIGN_BOTTOM_MID, 0, -120);
    lv_obj_align(updProzent, LV_ALIGN_BOTTOM_MID, 0, -60);
  }
  if (mitBalken) { lv_obj_clear_flag(updBalken, LV_OBJ_FLAG_HIDDEN); lv_obj_clear_flag(updProzent, LV_OBJ_FLAG_HIDDEN); }
  else           { lv_obj_add_flag(updBalken, LV_OBJ_FLAG_HIDDEN);   lv_obj_add_flag(updProzent, LV_OBJ_FLAG_HIDDEN); }
  updLetztesProzent = -1;
  lv_bar_set_value(updBalken, 0, LV_ANIM_OFF);
  lv_label_set_text(updProzent, "0 %");
  lv_scr_load(updScreen);
}

// Fortschrittsanzeige (Netzwerk-Task), nach jedem geschriebenen Block
static void updateFortschritt(size_t done, size_t total) {
  if (!updBalken || total == 0) return;
  int p = (int)((uint64_t)done * 100 / total);
  if (p == updLetztesProzent) return;
  updLetztesProzent = p;
  LvLock lock;
  lv_bar_set_value(updBalken, p, LV_ANIM_OFF);
  lv_label_set_text_fmt(updProzent, "%d %%", p);
}

static String installiereUpdateVon() {
  if (updateNeueVersion.length()) aenderungenLaden(updateNeueVersion);   // fuer den Update-Bildschirm (falls noch nicht geladen)
  WiFi.setSleep(false);   // schneller Datenstrom waehrend des Updates (danach Neustart oder unten wieder an)
  const char* binUrl = s_otaQuelle ? OTA_BIN_URL2 : OTA_BIN_URL;
  logDiag("[OTA] Lade %s", binUrl);
  zeigeUpdateScreen("Update wird installiert", 0xf5a623,
#if UPDATE_DISPLAY_FLACKERT
                    "Achtung: Das Display flackert gleich wild!\nDas ist normal. Gerät NICHT vom Strom trennen!",
#else
                    "Gerät NICHT vom Strom trennen!",
#endif
                    "Das Update dauert ca. 1 Minute, danach startet das Gerät selbst neu.", true);

  WiFiClientSecure client;
  HTTPClient http;
  http.begin(client, binUrl);
  http.setTimeout(30000);
  int code = http.GETStream();
  if (code != 200) {
    char e[100] = ""; if (code < 0) client.lastError(e, sizeof(e));
    http.end();
    logDiag("[OTA] Fehler: HTTP %d %s", code, e);
    return "download error " + String(code);
  }
  int contentLen = http.getSize();
  if (!g_ota.begin()) { http.end(); logDiag("[OTA] Fehler: %s", g_ota.fehler.c_str()); return g_ota.fehler; }
  uint8_t* buf = (uint8_t*)heap_caps_malloc(4096, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
  if (!buf) { g_ota.abbrechen(); http.end(); return "Zu wenig Speicher für das Update"; }
  unsigned long letzteDaten = millis(), startMs = millis(), letzterBericht = millis();
  bool ok = true;
  for (;;) {
    int n = http.read(buf, 4096);
    netHerzschlag();
    if (millis() - letzterBericht > 5000) { letzterBericht = millis(); printf("[OTA] %u von %d Bytes nach %lu s\n", (unsigned)g_ota.geschrieben, contentLen, (millis() - startMs) / 1000); }
    if (n > 0) {
      letzteDaten = millis();
      if (!g_ota.write(buf, (size_t)n)) { ok = false; break; }
      updateFortschritt(g_ota.geschrieben, contentLen > 0 ? (size_t)contentLen : g_ota.geschrieben + 1);
    } else if (n == 0) break;                                     // Ende
    else if (millis() - letzteDaten > 20000) { g_ota.fehler = "Die Verbindung ist abgebrochen"; logDiag("[OTA] Abbruch nach %u von %d Bytes, %lu s, read=%d", (unsigned)g_ota.geschrieben, contentLen, (millis() - startMs) / 1000, n); ok = false; break; }
    else delay(20);                                               // gerade nichts angekommen: kurz warten
  }
  heap_caps_free(buf);
  http.end();
  if (ok && contentLen > 0 && g_ota.geschrieben != (size_t)contentLen) { g_ota.fehler = "Die Datei ist unvollständig angekommen"; ok = false; }
  if (ok) ok = g_ota.end();
  if (!ok) {
    g_ota.abbrechen();
    logDiag("[OTA] Fehler: %s", g_ota.fehler.c_str());
    return g_ota.fehler.length() ? g_ota.fehler : String("unknown error");
  }
  logDiag("[OTA] %u Bytes geschrieben, Neustart", (unsigned)g_ota.geschrieben);
  return "";
}

// Erst vom Webspace; antwortet er nicht (HTTP-Fehler, TLS), ein zweiter Versuch ueber GitHub
String installiereUpdateIntern() {
  String r = installiereUpdateVon();
  if (s_otaQuelle == 0 && r.startsWith("download error")) {
    s_otaQuelle = 1;
    logDiag("[OTA] Webspace antwortet nicht, neuer Versuch ueber GitHub");
    r = installiereUpdateVon();
  }
  return r;
}

// Update mit freiem Speicher: der MQTT-Client wird solange beendet (er haelt Puffer im knappen internen RAM); schlaegt das Update fehl, verbindet er wieder
// Ein Update kommt oft ueber die Weboberflaeche (ohne Beruehrung): Bildschirm aufwecken, Leerlaufzaehler zuruecksetzen und das Umschalten auf
// Bilderrahmen/Nachtuhr/Warnbildschirme sperren, sonst ist das Update-Fenster nicht zu sehen. Gilt fuer den Weg ueber das Netz und fuer "Firmware aus Datei".
void updateAnzeigeSichern() {
  updateLaeuft = true;
  { LvLock lock; lv_disp_trig_activity(NULL); }
  setBrightness(cfg.brightness);
}

String installiereUpdate() {
  updateAnzeigeSichern();
  logDiag("[OTA] Interner Speicher vor dem Update: frei %u, groesster Block %u", (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL), (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
  sensorenMqttPause(true);
  logDiag("[OTA] MQTT pausiert: frei %u, groesster Block %u", (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL), (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
  String f = installiereUpdateIntern();
  if (f.length()) { sensorenMqttPause(false); updateLaeuft = false; }
  return f;
}

void updateErfolgNeustart() {
  zeigeUpdateScreen("Update installiert", 0x4cd964, "", "Das Gerät startet jetzt neu ...", false);
  delay(1500);
  ESP.restart();
}

// Zeigt den Fehler kurz und springt zurück zum Hauptscreen
void updateFehlerAnzeigen(const String& fehler) {
  WiFi.setSleep(true);
  String text = "Das Update ist fehlgeschlagen:\n" + bereinigeText(fehler) + "\n\nDas Gerät läuft mit der alten Version weiter.";
  zeigeUpdateScreen("Update fehlgeschlagen", 0xff5555, "", text.c_str(), false);
  delay(6000);
  LvLock lock;
  nav_goto(SCREEN_ID_SCREEN_1);
}

// ── Rollback-Schutz ──────────────────────────────────────────────────────────
// Mit aktiviertem Rollback gilt eine frisch installierte Firmware erst als gültig, wenn sie gesund gestartet ist. Wird sie nie als
// gültig gemeldet (Absturz, Hänger, Strom gezogen), startet nach dem nächsten Neustart die vorherige Version.
#include "esp_ota_ops.h"
#include "esp_app_format.h"

static bool   s_wartetAufGueltig = false;
static String s_rollbackVersion;     // Version der Firmware, die nicht gestartet ist (leer = kein Rollback)

void otaStartPruefen() {
  const esp_partition_t* lauf = esp_ota_get_running_partition();
  esp_ota_img_states_t st;
  if (lauf && esp_ota_get_state_partition(lauf, &st) == ESP_OK && st == ESP_OTA_IMG_PENDING_VERIFY) {
    s_wartetAufGueltig = true;
    logDiag("[OTA] Neue Firmware, wird nach gesundem Start als gueltig markiert");
  }
  const esp_partition_t* ungueltig = esp_ota_get_last_invalid_partition();
  if (ungueltig) {
    esp_app_desc_t d;
    s_rollbackVersion = (esp_ota_get_partition_description(ungueltig, &d) == ESP_OK) ? String(d.version) : String("?");
    logDiag("[OTA] Rollback: Version %s ist nicht gestartet, die vorherige laeuft", s_rollbackVersion.c_str());
  }
}

// Regelmäßig aufrufen: 60 s nach dem Start ohne Absturz gilt die Firmware als gesund
void otaGesundPruefen(unsigned long jetzt) {
  static bool erledigt = false;
  if (erledigt || jetzt < 60000UL) return;
  erledigt = true;
  notfallGesund();                       // 60 s ohne Absturz: Absturzzähler zurücksetzen
  if (!s_wartetAufGueltig) return;
  s_wartetAufGueltig = false;
  if (esp_ota_mark_app_valid_cancel_rollback() == ESP_OK) logDiag("[OTA] Start gesund: Firmware v" FIRMWARE_VERSION " als gueltig markiert");
}

bool otaWartetAufGueltig() { return s_wartetAufGueltig; }

// Vor einem Neustart aus der Weboberflaeche (Sicherung einspielen, Einstellungen, Neustart-Knopf): wer die Weboberflaeche
// bedienen kann, hat eine laufende Firmware. Ohne das galt ein Neustart in der ersten Minute nach einem Update als Fehlstart,
// und der Bootloader kehrte zur vorigen Version zurueck (13.11.: Sicherung eingespielt, Fusion wieder auf rc27).
void otaJetztGueltig() {
  if (!s_wartetAufGueltig) return;
  s_wartetAufGueltig = false;
  if (esp_ota_mark_app_valid_cancel_rollback() == ESP_OK) logDiag("[OTA] Firmware v" FIRMWARE_VERSION " vor Neustart aus der Weboberflaeche als gueltig markiert");
}

bool otaAktuellGueltig() {
  const esp_partition_t* lauf = esp_ota_get_running_partition();
  esp_ota_img_states_t st;
  if (!lauf || esp_ota_get_state_partition(lauf, &st) != ESP_OK) return true;   // Zustand nicht gesetzt: per USB geflasht, gilt als gültig
  return st == ESP_OTA_IMG_VALID || st == ESP_OTA_IMG_UNDEFINED;
}

// Einmalige Meldung auf dem Display, wenn das letzte Update nicht gestartet ist (und die vorherige Version läuft)
void otaRollbackAnzeigen() {
  if (s_rollbackVersion.isEmpty()) return;
  Preferences p; p.begin("wcfota", false);
  String gemerkt = p.getString("rb_ver", "");
  if (gemerkt == s_rollbackVersion) { p.end(); return; }
  p.putString("rb_ver", s_rollbackVersion); p.end();
  String text = "Die neue Version " + s_rollbackVersion + " hat nicht gestartet.\nDie vorherige Version (" FIRMWARE_VERSION ") läuft wieder.\n\n"
                "Das Gerät funktioniert normal. Du kannst das Update später erneut versuchen.";
  zeigeUpdateScreen("Update zurückgenommen", 0xf5a623, "", text.c_str(), false);
  delay(9000);
  LvLock lock;
  nav_goto(SCREEN_ID_SCREEN_1);
}

// Kurzbeschreibung der Slots für das /log
String otaSlotInfo() {
  const esp_partition_t* lauf = esp_ota_get_running_partition();
  String s = String("Firmware-Slot: ") + (lauf ? lauf->label : "?");
  esp_ota_img_states_t st;
  if (lauf && esp_ota_get_state_partition(lauf, &st) == ESP_OK) {
    s += st == ESP_OTA_IMG_VALID ? " (gueltig)" : st == ESP_OTA_IMG_PENDING_VERIFY ? " (neu, wartet auf gesunden Start)" : st == ESP_OTA_IMG_NEW ? " (neu)" : " (Zustand ungesetzt)";
  }
  const esp_partition_t* andere = esp_ota_get_next_update_partition(lauf);
  esp_app_desc_t d;
  if (andere && esp_ota_get_partition_description(andere, &d) == ESP_OK) s += String(", andere Version im Slot ") + andere->label + ": " + d.version;
  else if (andere) s += String(", Slot ") + andere->label + " ohne gueltige Firmware";
  return s;
}

// ── Firmware aus einer Datei (Upload über die Web-Oberfläche) ─────────────────
static size_t s_dateiGesamt = 0, s_dateiGeschrieben = 0;

String otaDateiStart(size_t gesamt) {
  s_dateiGesamt = gesamt; s_dateiGeschrieben = 0;
  WiFi.setSleep(false);   // schneller Upload; bei einem Fehler schaltet otaDateiAbbrechen() / updateFehlerAnzeigen() den Sparmodus wieder ein
  zeigeUpdateScreen("Update wird installiert", 0xf5a623, "Gerät NICHT vom Strom trennen!",
                    "Die Firmware wird aus der hochgeladenen Datei installiert. Danach startet das Gerät selbst neu.", true);
  updLetztesProzent = -1;
  if (!g_ota.begin()) return g_ota.fehler;
  return "";
}

String otaDateiSchreiben(uint8_t* buf, size_t len) {
  if (s_dateiGeschrieben == 0) {
    // Kopf prüfen: Firmware-Abbild, richtiger Chip, richtiges Projekt (schützt vor Dateien aus anderen Projekten)
    if (len < 112 || buf[0] != ESP_IMAGE_HEADER_MAGIC) { g_ota.abbrechen(); return "Das ist keine Firmware-Datei (.bin)."; }
    uint16_t chip = buf[12] | (buf[13] << 8);
    if (chip != CONFIG_IDF_FIRMWARE_CHIP_ID) { g_ota.abbrechen(); return "Diese Firmware ist für einen anderen Chip gebaut."; }
    if (strncmp((const char*)buf + 80, "wettercube_fusion", 32) != 0) { g_ota.abbrechen(); return "Das ist keine WetterCube-Fusion-Firmware."; }
  }
  if (!g_ota.write(buf, len)) { String e = g_ota.fehler; g_ota.abbrechen(); return e; }
  s_dateiGeschrieben += len;
  if (s_dateiGesamt) updateFortschritt(s_dateiGeschrieben, s_dateiGesamt);
  return "";
}

void otaDateiAbbrechen() { g_ota.abbrechen(); WiFi.setSleep(true); }

String otaDateiEnde() {
  if (!g_ota.end()) return g_ota.fehler;
  const esp_partition_t* neu = esp_ota_get_boot_partition();
  esp_app_desc_t d;
  if (neu && esp_ota_get_partition_description(neu, &d) == ESP_OK) logDiag("[OTA] Aus Datei installiert: Version %s (Slot %s)", d.version, neu->label);
  return "";
}
