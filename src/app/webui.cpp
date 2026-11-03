// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Jan Althaus (JPPeterson-lab)
// WLAN-Einrichtungsportal (Captive Portal) und Web-Konfiguration unter wettercube-fusion.local
#include "app_state.h"
#include "schimmel.h"
#include "marke_font.h"
#include "bilderrahmen.h"
#include "../platform/WebServer.h"
#include "../platform/DnsPortal.h"
#include "mdns.h"
#include <ArduinoJson.h>
#include "webui_html.h"
#include "navigation.h"
#include "../sensors/sensors.h"
#include "../sensors/schalter.h"
#include "homeassistant.h"
#include "api_next.h"
#include "next_geraete.h"
#include "tagebuch.h"
#include "../storage/storage.h"
#include <nvs_flash.h>
#include "ntfy.h"
#include "../board/board.h"
#include "wetteranim.h"
#include "esp_random.h"
#include "mbedtls/sha256.h"
#include "mbedtls/base64.h"

static void handleApiLog();   // unten definiert, auch im Einrichtungsmodus erreichbar

static WebServer server(80);

static String baueDwdRegionenOptions(int ausgewaehlt) {
  String html;
  for (int i = 0; DWD_REGIONS[i].name != nullptr; i++) {
    html += "<option value=\"" + String(DWD_REGIONS[i].id) + "\"";
    if (DWD_REGIONS[i].id == ausgewaehlt) html += " selected";
    html += ">" + String(DWD_REGIONS[i].name) + "</option>\n";
  }
  return html;
}

static const char* WS_CAT_NAMEN[] = {
  "Allg. Befinden", "Hypotonie", "Bluthochdruck", "Rheuma entz.", "Rheuma deg.", "Asthma", "Waermebelast."
};
static String baueWsCatOptions(int selected) {
  String out;
  for (int i = 0; i < 7; i++)
    out += "<option value='" + String(i) + "'" + (i == selected ? " selected" : "") + ">" + WS_CAT_NAMEN[i] + "</option>";
  return out;
}

static String baueBioZoneOptions(const String& sel) {
  static const struct { const char* id; const char* label; } zones[] = {
    {"A", "A – Schleswig-Holstein, Hamburg, nördl. Niedersachsen, Bremen"},
    {"B", "B – Mecklenburg-Vorpommern"},
    {"C", "C – SW-Niedersachsen, Nordrhein-Westfalen"},
    {"D", "D – Östl. und südl. Niedersachsen"},
    {"E", "E – Berlin, Brandenburg, nördl. Sachsen-Anhalt"},
    {"F", "F – Hessen, Rheinland-Pfalz, Saarland"},
    {"G", "G – Südl. Sachsen-Anhalt, Thüringen, Sachsen"},
    {"H", "H – Baden"},
    {"I", "I – Württemberg, Franken (ohne östl. Oberfranken)"},
    {"J", "J – Niederbayern, Oberpfalz, östl. Oberfranken"},
    {"K", "K – Schwaben, Oberbayern"},
  };
  String out;
  for (auto& z : zones)
    out += "<option value='" + String(z.id) + "'" + (sel == z.id ? " selected" : "") + ">" + z.label + "</option>";
  return out;
}

// Schalter für „Meine Allergene“ (Bit i = Allergen i, Reihenfolge wie POLLEN_ANZEIGE)
static String bauePollenAuswahl() {
  static const char* NAMEN_HTML[8] = {"Hasel", "Erle", "Esche", "Birke", "Gr&auml;ser", "Roggen", "Beifu&szlig;", "Ambrosia"};
  String out = "<input type=\"hidden\" name=\"pol_a_form\" value=\"1\">";
  for (int i = 0; i < 8; i++) {
    out += "<div class=\"row\"><span>" + String(NAMEN_HTML[i]) + "</span><label class=\"toggle\"><input type=\"checkbox\" name=\"pol_a" +
           String(i) + "\"" + (((cfg.pollen_auswahl >> i) & 1) ? " checked" : "") + "><span class=\"slider\"></span></label></div>";
  }
  return out;
}

// ── Captive Portal (WLAN-Ersteinrichtung) ────────────────────────────────────
// Auswahl der gefundenen Netze. Die erste Zeile ist leer: Ohne Auswahl und ohne Eingabe wird nichts gespeichert (frueher blieb dann still der alte Name).
// Eine Suche dauert rund 3 s, blockiert so lange den Web-Server und nimmt dem Einrichtungs-WLAN den Kanal. Ein iPhone ruft die Seite mehrmals
// hintereinander auf: darum gilt ein Ergebnis 20 s.
static String netzOptionen() {
  static String s_liste; static uint32_t s_listeZeit = 0;   // nur im Task des Web-Servers
  if (!s_liste.isEmpty() && millis() - s_listeZeit < 20000) return s_liste;
  int n = WiFi.scanNetworks();
  if (n <= 0) { delay(1500); n = WiFi.scanNetworks(); }   // waehrend eines Verbindungsversuchs geht keine Suche
  String o = n > 0 ? "<option value=\"\">Bitte w&auml;hlen ...</option>\n" : "<option value=\"\">Kein Netz gefunden: Seite neu laden oder Namen eintragen</option>\n";
  for (int i = 0; i < n; i++) {
    String s = WiFi.SSID(i);
    if (s.isEmpty()) continue;
    s.replace("&", "&amp;"); s.replace("\"", "&quot;"); s.replace("<", "&lt;");   // der Netzname kommt aus der Umgebung
    o += "<option value=\"" + s + "\">" + s + " (" + WiFi.RSSI(i) + " dBm)</option>\n";
  }
  logDiag("[WLAN] %d Netzwerke gefunden", n);
  s_liste = n > 0 ? o : String(); s_listeZeit = millis();
  return o;
}
// Gewaehltes oder von Hand eingetragenes Netz (die Eingabe geht vor); leer = nichts gewaehlt
static String netzAusFormular() {
  String s = server.arg("ssid_text"); s.trim();
  return s.isEmpty() ? server.arg("ssid") : s;
}
static void wlanFehlerSeite(const char* titel, const char* text, const char* zurueck) {
  server.send(400, "text/html; charset=utf-8", String("<!DOCTYPE html><html lang='de'><head><meta charset='UTF-8'><meta name='viewport' content='width=device-width,initial-scale=1'></head>"
    "<body style='background:#06203b;color:#fff;font-family:Arial;padding:30px'><h2>") + titel + "</h2><p>" + text + "</p><p><a style='color:#8fd0ff' href='" + zurueck + "'>Zur&uuml;ck</a></p></body></html>");
}
static const char* const T_KEIN_NETZ  = "Es wurde kein WLAN gew&auml;hlt. Bitte ein Netz aus der Liste w&auml;hlen oder den Namen eintragen. Es wurde nichts ge&auml;ndert.";
static const char* const T_NICHT_GESP = "Die WLAN-Daten konnten nicht gespeichert werden. Bitte noch einmal versuchen. Bleibt es dabei: Ger&auml;t neu starten und erneut speichern.";

static void handlePortalRoot() {
  logDiag("[Portal] GET /");
  String nets = netzOptionen();
  String html = FPSTR(PORTAL_HTML);
  html.replace("%NETZWERKE%", nets);
  html.replace("%LOCATION%", cfg.location);
  html.replace("%UPD%", cfg.update_modus != 0 ? "checked" : "");
  html.replace("%DWD_REGIONEN%", baueDwdRegionenOptions(cfg.dwd_region));
  server.send(200, "text/html", html);
}

static void handlePortalSave() {
  const String netz = netzAusFormular();
  if (netz.isEmpty()) { wlanFehlerSeite("Kein WLAN gew&auml;hlt", T_KEIN_NETZ, "/"); return; }
  if (server.hasArg("location"))   cfg.location   = server.arg("location");
  if (server.hasArg("dwd_region")) cfg.dwd_region = server.arg("dwd_region").toInt();
  if (server.hasArg("updates")) { if (cfg.update_modus == 0) cfg.update_modus = 2; }   // Haken gesetzt: Updates an (eine fruehere Wahl "nur Web" bleibt)
  else cfg.update_modus = 0;                                                         // kein Haken: Updates ganz aus
  cfg.lat = 0.0f; cfg.lon = 0.0f;   // erzwingt Geocoding beim nächsten Start
  if (!speichereWlan(netz, server.arg("pass"))) { wlanFehlerSeite("Nicht gespeichert", T_NICHT_GESP, "/"); return; }
  server.send(200, "text/html", FPSTR(PORTAL_OK_HTML));
  delay(2000);
  otaJetztGueltig(); ESP.restart();
}

// Passwort des Einrichtungs-WLANs: 8 Ziffern (WPA2 verlangt mindestens 8 Zeichen), bei jedem Einrichtungsmodus neu, steht am Display
char portalPasswort[12] = "";
void portalPasswortNeu() { snprintf(portalPasswort, sizeof(portalPasswort), "%08u", (unsigned)(esp_random() % 100000000UL)); }

void startePortal() {
  portal_modus = true;
  WiFi.disconnect(true); delay(100);
  WiFi.setAutoReconnect(false);   // kein Hintergrund-Scan, der das Portal-WLAN stört
  if (!portalPasswort[0]) portalPasswortNeu();
  if (!WiFi.mode(WIFI_AP) || !WiFi.softAP(PORTAL_SSID, portalPasswort)) {
    logDiag("[Portal] WLAN-Treiber startet nicht (freier SRAM %u, groesster Block %u)",
            (unsigned)ESP.getFreeHeap(), (unsigned)ESP.getMaxAllocHeap());
    uiHinweis("WLAN nicht verfügbar", "Der WLAN-Treiber konnte nicht gestartet werden\n(zu wenig freier Arbeitsspeicher).\n\nBitte das Gerät neu starten.");
    return;
  }
  dnsPortalStart(WiFi.softAPIP().raw());   // alle Namen auf das Gerät umleiten (Captive Portal)
  server.on("/",          HTTP_GET,  handlePortalRoot);
  server.on("/speichern", HTTP_POST, handlePortalSave);
  server.on("/log",       HTTP_GET,  handleApiLog);   // Diagnose auch im Einrichtungsmodus: http://192.168.4.1/log
  // Handy-Betriebssysteme prüfen per HTTP, ob "Internet" da ist; mit einer Weiterleitung auf eine
  // absolute Adresse öffnen sie das Portal-Fenster
  server.onNotFound([]() {
    logDiag("[Portal] Anfrage %s%s", server.hostHeader().c_str(), server.uri().c_str());
    server.sendHeader("Location", "http://" + WiFi.softAPIP().toString() + "/");
    server.send(302, "text/plain", "");
  });
  server.begin();
  logDiag("[Portal] AP gestartet: %s auf %s", PORTAL_SSID, WiFi.softAPIP().toString().c_str());
}

// ── Zugriffsschutz (Normalbetrieb) ───────────────────────────────────────────
// 1) Host-Pruefung (gegen DNS-Rebinding): Anfragen muessen an die IP-Adresse oder den Namen des Geraets gehen
// 2) Herkunftspruefung (gegen fremde Webseiten): schreibende Anfragen aus dem Browser nur von dieser Seite selbst
// 3) optionales Passwort (HTTP Basic, Benutzer admin); die Lese-Schnittstellen fuer Next, WetterAmpel und Home Assistant bleiben offen
static bool hostErlaubt(String h) {
  h.toLowerCase();
  if (h.isEmpty()) return true;
  if (h[0] == '[') return true;                               // IPv6-Adresse
  int dp = h.indexOf(':'); if (dp >= 0) h = h.substring(0, dp);
  bool nurZiffern = true;
  for (size_t i = 0; i < h.length(); i++) if (!isdigit((unsigned char)h[i]) && h[i] != '.') { nurZiffern = false; break; }
  if (nurZiffern) return true;                                // IP-Adresse
  return h.startsWith(MDNS_NAME) || h.endsWith(".local") || h == "localhost";
}

static String sha256Hex(const String& s) {
  unsigned char d[32];
  mbedtls_sha256_context c;
  mbedtls_sha256_init(&c); mbedtls_sha256_starts(&c, 0);
  mbedtls_sha256_update(&c, (const unsigned char*)s.c_str(), s.length());
  mbedtls_sha256_finish(&c, d); mbedtls_sha256_free(&c);
  char hex[65];
  for (int i = 0; i < 32; i++) snprintf(hex + 2 * i, 3, "%02x", d[i]);
  return String(hex);
}

static void webPwSetzen(const String& pw) {
  char salz[17]; snprintf(salz, sizeof(salz), "%08x%08x", (unsigned)esp_random(), (unsigned)esp_random());
  cfg.web_pw = String(salz) + ":" + sha256Hex(String(salz) + pw);
}

static bool webPwPruefen(const String& pw) {
  int d = cfg.web_pw.indexOf(':');
  if (d != 16) return false;
  String soll = cfg.web_pw.substring(d + 1), ist = sha256Hex(cfg.web_pw.substring(0, d) + pw);
  unsigned char diff = (unsigned char)(soll.length() ^ ist.length());
  for (size_t i = 0; i < soll.length() && i < ist.length(); i++) diff |= (unsigned char)(soll[i] ^ ist[i]);   // gleich lange Pruefung
  return diff == 0;
}

static bool anmeldungOk() {
  String a = server.header("Authorization");
  if (!a.startsWith("Basic ")) return false;
  String b64 = a.substring(6); b64.trim();
  unsigned char out[160]; size_t n = 0;
  if (mbedtls_base64_decode(out, sizeof(out) - 1, &n, (const unsigned char*)b64.c_str(), b64.length()) != 0) return false;
  out[n] = 0;
  String up = String((const char*)out);
  int c = up.indexOf(':');
  if (c < 0 || up.substring(0, c) != "admin") return false;
  return webPwPruefen(up.substring(c + 1));
}

// Wird vor jedem Handler aufgerufen; false = die Anfrage wurde schon abgelehnt
static bool zugriffErlaubt() {
  if (portal_modus) return true;                              // Einrichtungs-WLAN: eigenes Passwort, und das Portal braucht beliebige Namen
  String host = server.hostHeader();
  if (!hostErlaubt(host)) { server.send(403, "text/plain", "Zugriff abgelehnt: Das ist nicht die Adresse des Geraets."); return false; }
  if (!server.istGet()) {                                     // schreibende Anfragen: Browser melden ihre Herkunft
    String o = server.header("Origin");
    if (o.length() && !o.equalsIgnoreCase("http://" + host)) {
      logDiag("[Sicherheit] Anfrage von fremder Herkunft abgelehnt: %s", o.c_str());
      server.send(403, "text/plain", "Zugriff abgelehnt: Anfrage von einer fremden Seite.");
      return false;
    }
  }
  if (cfg.web_pw.isEmpty()) return true;
  String u = server.uri();
  if (u == "/api/next" || u == "/api/ampel" || u == "/api/status") return true;   // Lese-Schnittstellen fuer andere Geraete
  static unsigned long sperreBis = 0; static uint8_t fehl = 0;
  if (sperreBis && (long)(millis() - sperreBis) < 0) { server.send(429, "text/plain", "Zu viele falsche Anmeldungen. Bitte eine Minute warten."); return false; }
  if (anmeldungOk()) { fehl = 0; return true; }
  if (server.header("Authorization").length()) {              // Anmeldedaten waren falsch (nicht nur die erste Anfrage ohne Daten)
    vTaskDelay(pdMS_TO_TICKS(500));
    if (++fehl >= 8) { fehl = 0; sperreBis = millis() + 60000UL; logDiag("[Sicherheit] Zu viele falsche Anmeldungen, 60 s gesperrt"); }
  }
  server.sendHeader("WWW-Authenticate", "Basic realm=\"WetterCube Fusion\", charset=\"UTF-8\"");
  server.send(401, "text/plain", "Anmeldung erforderlich (Benutzer: admin)");
  return false;
}

// Passwort der Web-Oberflaeche setzen oder entfernen (nur erreichbar, wenn man schon angemeldet ist)
static void handleWebPwSave() {
  if (server.hasArg("pw_weg")) {
    cfg.web_pw = ""; speichereCfg();
    logDiag("[Sicherheit] Web-Passwort entfernt");
  } else {
    String p1 = server.arg("pw1"), p2 = server.arg("pw2");
    if (p1.length() < 6 || p1.length() > 64) { server.send(400, "text/plain; charset=utf-8", "Das Passwort muss 6 bis 64 Zeichen lang sein."); return; }
    if (p1 != p2) { server.send(400, "text/plain; charset=utf-8", "Die beiden Passwoerter sind nicht gleich."); return; }
    webPwSetzen(p1); speichereCfg();
    logDiag("[Sicherheit] Web-Passwort gesetzt");
  }
  server.sendHeader("Location", "/#system"); server.send(302);
}

// ── Web-Konfiguration (Normalbetrieb) ────────────────────────────────────────
static String htmlEsc(const String& t) {
  String o;
  for (size_t i = 0; i < t.length(); i++) { char c = t[i]; if (c == '&') o += "&amp;"; else if (c == '<') o += "&lt;"; else if (c == '>') o += "&gt;"; else if (c == '"') o += "&quot;"; else o += c; }
  return o;
}

static String updateInfoText();
static String standortStatusText();

static void handleWebRoot() {
  if (server.hostHeader().startsWith("wettercube-next")) { server.sendHeader("Location", "/next"); server.send(302); return; }   // Name der Next-Verwaltung
  String html = FPSTR(WEBUI_HTML);
  html.replace("%VERSION%",      FIRMWARE_VERSION);
#if UPDATE_DISPLAY_FLACKERT
  html.replace("%UPDATE_HINWEIS%", "Waehrend des Updates flackert das Display wild. Das ist normal.");
  html.replace("%UPDATE_CONFIRM%", "Das Display flackert waehrend des Updates. Das ist normal.");
  html.replace("%UPDATE_LAEUFT%",  "Display flackert, das ist normal.");
#else
  html.replace("%UPDATE_HINWEIS%", "Das Update dauert ca. 1 Minute, das Display zeigt dabei einen Fortschrittsbalken.");
  html.replace("%UPDATE_CONFIRM%", "Das Display zeigt waehrend des Updates einen Fortschrittsbalken.");
  html.replace("%UPDATE_LAEUFT%",  "Fortschritt auf dem Display.");
#endif
  html.replace("%NEXTS%",        nextGeraeteStatusText());
  html.replace("%IP%",           WiFi.localIP().toString());
  html.replace("%LOCATION%",     cfg.location);
  html.replace("%DWD_REGIONEN%", baueDwdRegionenOptions(cfg.dwd_region));
#if !FUSION_ZWEITER_STANDORT
  { int a = html.indexOf("<!--ST2-->"), b = html.indexOf("<!--/ST2-->"); if (a >= 0 && b > a) html.remove(a, b + 11 - a); }   // Karte "Zweiter Standort" nur wo die Funktion eingeschaltet ist
#endif
  html.replace("%LOCATION2%",    cfg.location2);
  html.replace("%DWD_REGIONEN2%", baueDwdRegionenOptions(cfg.dwd_region2));
  html.replace("%BIO_ZONE_OPTIONS2%", baueBioZoneOptions(cfg.bio_zone2));
  { String st = standortStatusText(); st.replace("&", "&amp;"); st.replace("<", "&lt;"); html.replace("%STANDORT_STATUS%", st); }
  html.replace("%PW%",           cfg.pollen_warn ? "checked" : "");
  html.replace("%WR%",           cfg.warn_region ? "checked" : "");
  html.replace("%HR%",           cfg.hinweis_regen ? "checked" : "");
  html.replace("%HF%",           cfg.hinweis_frost ? "checked" : "");
  html.replace("%VR%",           cfg.verlauf_regen ? "checked" : "");
  html.replace("%TBA%",          cfg.tagebuch_an ? "checked" : "");
#if SCHIMMEL_VERFUEGBAR
  html.replace("%SCHA%",         schimmelAn() ? "checked" : "");
#else
  { int a = html.indexOf("<!--SCH-->"), b = html.indexOf("<!--/SCH-->"); if (a >= 0 && b > a) html.remove(a, b + 11 - a); }   // Schimmelwaechter nur auf dem P4
#endif
  html.replace("%SD%",           speicherStatusText());
  { String nv; bool nb = notfallBereit(&nv);
    html.replace("%NOTFALL%", nb ? "Notfall-App Version " + nv + " ist installiert" : String("Notfall-App ist nicht installiert (nur per USB nachrüstbar)"));
    html.replace("%NOTFALL_KNOPF%", nb ? "" : "disabled");
    String sk = speicherSicherungLesen();
    html.replace("%SICHERUNG_KNOPF%", sk.isEmpty() ? "disabled" : "");
    html.replace("%SICHERUNG%", sk.isEmpty() ? String("Auf der Karte liegt keine Sicherung") : String("Sicherung auf der Karte vorhanden (ohne Passw&ouml;rter)")); }
  { char sz[200]; sensorenLogZeile(sz, sizeof(sz)); html.replace("%SENS%", sz); }
  html.replace("%HU%",           cfg.hinweis_uv    ? "checked" : "");
  html.replace("%HS%",           cfg.hinweis_sensor ? "checked" : "");
#if WC_P4   // nur P4: Sensor still, Frost-Waechter und Prognose-Check im Zusatzfeld, Handy-Meldungen dazu
  { static const int M[] = {0, 30, 60, 120, 240, 720}; static const char* const T[] = {"Aus", "30 Minuten", "1 Stunde", "2 Stunden", "4 Stunden", "12 Stunden"};
    String o = "  <label>Sensor meldet sich nicht mehr (MQTT-Sensoren): Hinweis, Log und Handy-Meldung nach</label>\n  <select name=\"sens_still\">";
    for (int i = 0; i < 6; i++) o += "<option value=\"" + String(M[i]) + "\"" + (cfg.sensor_still_min == M[i] ? " selected" : "") + ">" + T[i] + "</option>";
    o += "</select>\n  <p class=\"hint\">Liefert ein Sensor so lange keinen Wert, erscheint er rot in der Hinweis-Kachel (&bdquo;Sensor still&ldquo;, gilt mit dem Schalter Sensor-Grenzwerte) und im Log. Akku-Sensoren senden oft selten: dann eine l&auml;ngere Zeit w&auml;hlen.</p>\n";
    html.replace("%P4HINWEIS%", o); }
  { auto ort = [](const char* name, int v) {
      String o = String("<select name=\"") + name + "\">";
      static const char* const T[] = {"Nicht anzeigen", "Startscreen (Feld der Pollenbelastung)", "Startscreen (Feld des Biowetters)"};
      for (int i = 0; i < 3; i++) o += "<option value=\"" + String(i) + "\"" + (v == i ? " selected" : "") + ">" + T[i] + "</option>";
      return o + "</select>\n"; };
    String o = "  <label>Frost-W&auml;chter anzeigen (n&auml;chste Nacht, Rat f&uuml;r Pflanzen)</label>\n  " + ort("zf_frost", cfg.zf_frost);
    o += "  <label>Prognose-Check anzeigen (Vorhersage gegen Messung, braucht die Speicherkarte)</label>\n  " + ort("zf_prognose", cfg.zf_prognose);
    o += "  <div class=\"row\"><span>Frost-W&auml;chter: eigenen Au&szlig;ensensor einbeziehen (korrigiert die kommende Nacht nach der Messung und meldet gemessenen Frost: &bdquo;Pflanzen rein&ldquo;)</span>\n"
         "    <label class=\"toggle\"><input type=\"checkbox\" name=\"frost_sens\"" + String(cfg.frost_sensor ? " checked" : "") + "><span class=\"slider\"></span></label></div>\n";
    o += "  <div class=\"row\"><span>Prognose-Check: mit dem eigenen Au&szlig;ensensor vergleichen (sonst mit den Wetterdaten; braucht 3 Tage Messwerte)</span>\n"
         "    <label class=\"toggle\"><input type=\"checkbox\" name=\"prog_sens\"" + String(cfg.prognose_sensor ? " checked" : "") + "><span class=\"slider\"></span></label></div>\n";
    o += "  <p class=\"hint\">Als Au&szlig;ensensor z&auml;hlt ein Temperatursensor mit dem Ort &bdquo;au&szlig;en&ldquo; auf der Seite Sensoren (oder automatisch erkannt nach Raum und Name: Balkon, Garten, Terrasse, au&szlig;en). Ohne Au&szlig;ensensor oder mit Schalter aus rechnen beide nur mit den Wetterdaten. Frost-W&auml;chter und Prognose-Check: Open-Meteo (CC BY 4.0), eine Orientierung, keine Garantie.</p>\n";
    html.replace("%P4ZF%", o); }
  html.replace("%P4NTFY%", String("  <div class=\"row\"><span>Frost-W&auml;chter (abends, wenn die Nacht Frost oder Bodenfrost bringt, und bei gemessenem Frost)</span>\n"
    "    <label class=\"toggle\"><input type=\"checkbox\" name=\"ntfy_q_frost\"") + ((cfg.ntfy_quellen & NTFY_Q_FROST) ? " checked" : "") + "><span class=\"slider\"></span></label></div>\n"
    "  <div class=\"row\"><span>Sensor still (ein Sensor liefert keine Werte mehr, Zeit unter Hinweise)</span>\n"
    "    <label class=\"toggle\"><input type=\"checkbox\" name=\"ntfy_q_still\"" + ((cfg.ntfy_quellen & NTFY_Q_STILL) ? " checked" : "") + "><span class=\"slider\"></span></label></div>\n");
#else
  html.replace("%P4HINWEIS%", ""); html.replace("%P4ZF%", ""); html.replace("%P4NTFY%", "");
#endif
  html.replace("%HD%",           cfg.hinweis_druck ? "checked" : "");
  html.replace("%HSC%",          cfg.hinweis_schatten ? "checked" : "");
  html.replace("%STT%",          String(cfg.schatten_temp));
  html.replace("%HG%",           cfg.hinweis_giessen ? "checked" : "");
  html.replace("%HGF%",          cfg.hinweis_gefuehlt ? "checked" : "");
  html.replace("%RAH%", cfg.rahmen_an ? "checked" : "");
  html.replace("%RAN%", cfg.rahmen_nacht ? "checked" : "");
  for (int m : {1, 3, 5, 10, 15, 30, 60}) html.replace("%RMN" + String(m) + "%", cfg.rahmen_min == m ? "selected" : "");
  for (int m : {10, 30, 60, 120, 300}) html.replace("%RSK" + String(m) + "%", cfg.rahmen_sek == m ? "selected" : "");
#ifndef FUSION_BILDERRAHMEN
  { int a = html.indexOf("<!--RAH-->"), b = html.indexOf("<!--/RAH-->"); if (a >= 0 && b > a) html.remove(a, b + 11 - a); }   // Bilderrahmen nur auf dem P4
#endif
  html.replace("%HMU%",          cfg.hinweis_muell ? "checked" : "");
  html.replace("%ZL0%", cfg.zf_lueften == 0 ? "selected" : ""); html.replace("%ZL1%", cfg.zf_lueften == 1 ? "selected" : ""); html.replace("%ZL2%", cfg.zf_lueften == 2 ? "selected" : "");
  html.replace("%ZM0%", cfg.zf_muell == 0 ? "selected" : "");   html.replace("%ZM1%", cfg.zf_muell == 1 ? "selected" : "");   html.replace("%ZM2%", cfg.zf_muell == 2 ? "selected" : "");
  html.replace("%ZA1%", cfg.zf_auto ? "selected" : ""); html.replace("%ZA0%", cfg.zf_auto ? "" : "selected");
  html.replace("%MV0%", cfg.muell_vorlauf == 0 ? "selected" : ""); html.replace("%MV1%", cfg.muell_vorlauf == 1 ? "selected" : ""); html.replace("%MV2%", cfg.muell_vorlauf == 2 ? "selected" : "");
  html.replace("%MAB%", String(cfg.muell_ab)); html.replace("%MBI%", String(cfg.muell_bis));
  html.replace("%MUELL_AN%",     cfg.muell_aktiv ? "checked" : "");
  { String q = speicherKalenderVorhanden() ? (cfg.muell_url.isEmpty() ? "Quelle: Datei auf der Speicherkarte" : "Quelle: Link (die Datei auf der Karte wird nicht benutzt)") : (cfg.muell_url.isEmpty() ? "Noch keine Quelle: Link eintragen oder Datei hochladen" : "Quelle: Link"); if (muellLinkNeu) q += " | Neuer Link wird geprüft, das dauert bis zu einer Minute"; else if (muellAbgelehnt.length()) q += " | ✗ Letzter Link nicht angenommen: " + muellAbgelehnt; html.replace("%MUELL_QUELLE%", q); }
  { String u = cfg.muell_url; u.replace("&", "&amp;"); u.replace("\"", "&quot;"); u.replace("<", "&lt;"); html.replace("%MUELL_URL%", u); }
  html.replace("%UST1%", cfg.update_intervall_h == 1  ? "selected" : "");
  html.replace("%UST6%", cfg.update_intervall_h == 6  ? "selected" : "");
  html.replace("%UST24%", cfg.update_intervall_h == 24 ? "selected" : "");
  html.replace("%LK%",           cfg.lueft_kuehlen ? "checked" : "");
  html.replace("%LH%",           String(cfg.lueft_hitze));
  html.replace("%NA%",           cfg.ntfy_aktiv ? "checked" : "");
  html.replace("%HAA%",          cfg.ha_aktiv ? "checked" : "");
  html.replace("%HAP%",          cfg.ha_praefix);
  html.replace("%HAS%",          haStatusText());
  html.replace("%NSRV%",         htmlEsc(cfg.ntfy_server));
  html.replace("%NTOP%",         htmlEsc(cfg.ntfy_topic));
  html.replace("%NTOKPH%",       cfg.ntfy_token.length() ? "(gespeichert)" : "nur bei geschützten Topics");
  html.replace("%NQS%",          (cfg.ntfy_quellen & NTFY_Q_SENSOR) ? "checked" : "");
  html.replace("%NQL%",          (cfg.ntfy_quellen & NTFY_Q_LUEFTEN) ? "checked" : "");
  html.replace("%NQD%",          (cfg.ntfy_quellen & NTFY_Q_DWD) ? "checked" : "");
  html.replace("%LA%",           cfg.lueft_ampel ? "checked" : "");
  html.replace("%LW%",           cfg.lueft_warnung ? "checked" : "");
  html.replace("%LF%",           String(cfg.lueft_feuchte));
  html.replace("%NEN%",          cfg.ntfy_entwarnung ? "checked" : "");
  html.replace("%POL_AUSWAHL%",  bauePollenAuswahl());
  html.replace("%BRIGHT%",       String(cfg.brightness));
  html.replace("%DTT%", (cfg.dim_timeout == -1) ? "selected" : "");
  for (int i = 0; i <= 10; i++) html.replace("%DT" + String(i) + "%", (cfg.dim_timeout == i) ? "selected" : "");
  for (int i = 0; i <= 3; i++)  html.replace("%PS" + String(i) + "%", (cfg.pollen_schwelle == i) ? "selected" : "");
  for (int i = 0; i < 3; i++) html.replace("%NMO" + String(i) + "%", cfg.night_modus == i ? "selected" : "");
  html.replace("%NSA%", String(cfg.night_sonne_ab));
  html.replace("%NSB%", String(cfg.night_sonne_bis));
  html.replace("%NT%",  cfg.night_theme ? "checked" : "");
  for (int i = 0; i < 3; i++) html.replace("%NDE" + String(i) + "%", cfg.night_design == i ? "selected" : "");
  html.replace("%NU%",  cfg.night_uhr ? "checked" : "");
  html.replace("%ANIMD%", wetterAnimVerfuegbar() ? "block" : "none");   // Schalter nur zeigen, wenn diese Firmware Animationen enthaelt (P4)
  html.replace("%KS8%", cfg.kacheln_seite <= 8 ? "selected" : "");
  html.replace("%KS12%", cfg.kacheln_seite > 8 ? "selected" : "");
  html.replace("%AS%",  cfg.anim_symbole ? "checked" : "");
  html.replace("%AH%",  cfg.anim_stunden ? "checked" : "");
  html.replace("%UMS0%", cfg.update_modus == 0 ? "checked" : "");
  html.replace("%UMS1%", cfg.update_modus == 1 ? "checked" : "");
  html.replace("%UMS2%", cfg.update_modus == 2 ? "checked" : "");
  html.replace("%UMHIDE%", cfg.update_modus == 0 ? "style=\"display:none\"" : "");
  html.replace("%UINFO%", updateInfoText());
  html.replace("%WPSTATUS%", cfg.web_pw.isEmpty() ? "Es ist kein Passwort gesetzt: Jeder im Heimnetz kann die Einstellungen &auml;ndern." : "Ein Passwort ist gesetzt (Benutzername: <b>admin</b>).");
  {
    int von, bis; bool sonne = nachtGrenzen(&von, &bis);
    char b1[8], b2[8]; snprintf(b1, sizeof(b1), "%02d:%02d", von / 60, von % 60); snprintf(b2, sizeof(b2), "%02d:%02d", bis / 60, bis % 60);
    String info;
    if (cfg.night_modus == 0) info = "Der Nachtmodus ist aus: die Helligkeit &auml;ndert sich nur durch den Dimm-Timeout.";
    else if (cfg.night_modus == 2 && sonne) info = "Heute: Sonnenaufgang " + wetter.sunrise + ", Sonnenuntergang " + wetter.sunset + ". Die Nacht dauert von " + b1 + " bis " + b2 + " Uhr.";
    else if (cfg.night_modus == 2) info = "Die Sonnenzeiten sind noch nicht geladen, bis dahin gelten die festen Uhrzeiten (" + String(b1) + " bis " + b2 + " Uhr).";
    else info = String("Die Nacht dauert von ") + b1 + " bis " + b2 + " Uhr.";
    html.replace("%NIGHT_INFO%", info);
  }
  html.replace("%NBR%", String(cfg.night_brightness));
  for (int i = 0; i < 3; i++) html.replace("%RMO" + String(i) + "%", cfg.ruhe_modus == i ? "selected" : "");
  {
    String optVon, optBis;
    for (int m = 0; m < 24 * 60; m += 15) {
      char buf[8]; snprintf(buf, sizeof(buf), "%02d:%02d", m / 60, m % 60);
      optVon += "<option value='" + String(m) + "'" + (m == cfg.ruhe_von ? " selected" : "") + ">" + buf + "</option>";
      optBis += "<option value='" + String(m) + "'" + (m == cfg.ruhe_bis ? " selected" : "") + ">" + buf + "</option>";
    }
    html.replace("%RUHE_VON_OPTIONS%", optVon);
    html.replace("%RUHE_BIS_OPTIONS%", optBis);
    String ri;
    if (cfg.ruhe_modus == 0) ri = "Die Ruhezeit ist aus: Warnungen erscheinen jederzeit auf dem Display.";
    else {
      int v, b;
      if (cfg.ruhe_modus == 2) { nachtGrenzen(&v, &b); } else { v = cfg.ruhe_von; b = cfg.ruhe_bis; }
      char c1[8], c2[8]; snprintf(c1, sizeof(c1), "%02d:%02d", v / 60, v % 60); snprintf(c2, sizeof(c2), "%02d:%02d", b / 60, b % 60);
      ri = String("Ruhezeit von ") + c1 + " bis " + c2 + " Uhr";
      if (cfg.ruhe_modus == 2 && cfg.night_modus == 0) ri += ", gilt aber nicht, solange der Nachtmodus aus ist";
      ri += warnRuheAktiv() ? ". Gerade ist Ruhezeit." : ".";
    }
    html.replace("%RUHE_INFO%", ri);
  }
  {
    String optFrom, optTo;   // 96 Einträge je, 15-Minuten-Schritte
    for (int m = 0; m < 24 * 60; m += 15) {
      char buf[8]; snprintf(buf, sizeof(buf), "%02d:%02d", m / 60, m % 60);
      optFrom += "<option value='" + String(m) + "'" + (m == cfg.night_from ? " selected" : "") + ">" + buf + "</option>";
      optTo   += "<option value='" + String(m) + "'" + (m == cfg.night_to   ? " selected" : "") + ">" + buf + "</option>";
    }
    html.replace("%NIGHT_FROM_OPTIONS%", optFrom);
    html.replace("%NIGHT_TO_OPTIONS%",   optTo);
  }
  html.replace("%AMP_GN_MIN%", String(cfg.ampel_gruen_min));
  html.replace("%AMP_GN_MAX%", String(cfg.ampel_gruen_max));
  html.replace("%AMP_GE_MIN%", String(cfg.ampel_gelb_min));
  html.replace("%AMP_GE_MAX%", String(cfg.ampel_gelb_max));
  html.replace("%AMP_RO_MIN%", String(cfg.ampel_rot_min));
  html.replace("%AMP_RO_MAX%", String(cfg.ampel_rot_max));
  for (int i = 0; i < 3; i++) html.replace("%AMP_M" + String(i) + "%", cfg.ampel_modus == i ? "selected" : "");
  html.replace("%BIO_ZONE_OPTIONS%", baueBioZoneOptions(cfg.bio_zone));
  html.replace("%WS_CAT_OPTIONS0%", baueWsCatOptions(cfg.ws_cat0));
  html.replace("%WS_CAT_OPTIONS1%", baueWsCatOptions(cfg.ws_cat1));
  html.replace("%WS_CAT_OPTIONS2%", baueWsCatOptions(cfg.ws_cat2));
  html.replace("%WS_CAT_OPTIONS3%", baueWsCatOptions(cfg.ws_cat3));
  { String o; for (int i = 0; i < BOARD_AUDIO_TOENE; i++) o += "<option value='" + String(i) + "'" + (i == cfg.timer_ton ? " selected" : "") + ">" + BOARD_AUDIO_TONNAMEN[i] + "</option>";
    html.replace("%TIMER_TON_OPTIONS%", o); html.replace("%TIMER_LAUT%", String(cfg.timer_laut)); }
  { String o; for (int i = 0; i < BOARD_AUDIO_TOENE; i++) o += "<option value='" + String(i) + "'" + (i == cfg.warn_ton ? " selected" : "") + ">" + BOARD_AUDIO_TONNAMEN[i] + "</option>";
    html.replace("%WARN_TON_OPTIONS%", o); html.replace("%WARN_LAUT%", String(cfg.warn_laut)); html.replace("%WTA%", cfg.warn_ton_an ? "checked" : ""); }
  if (!boardAudioVorhanden()) { html.replace("id=\"tw_test_zeile\"", "id=\"tw_test_zeile\" style=\"display:none\""); html.replace("id=\"tt_test_zeile\"", "id=\"tt_test_zeile\" style=\"display:none\""); html.replace("id=\"tt_kein\" style=\"display:none\"", "id=\"tt_kein\""); }
  server.send(200, "text/html", html);
}

static String standortStatusText() {
  String t = "Angezeigt wird: " + (stdName().length() ? stdName() : String("-")) + (standortAktiv == 1 && hatStandort2() ? " (Standort 2)" : " (Standort 1)");
  if (!cfg.location2.isEmpty() && cfg.lat2 == 0.0f) t += ". Der zweite Ort wird beim nächsten Datenabruf gesucht.";
  return t;
}

static void handleWebSave() {
  String prevLocation = cfg.location;
  int prevRegion = cfg.dwd_region;
  String prevZone = cfg.bio_zone;
  String prevLocation2 = cfg.location2;
  int prevRegion2 = cfg.dwd_region2;
  String prevZone2 = cfg.bio_zone2;
  if (server.hasArg("location2"))    { cfg.location2 = server.arg("location2"); cfg.location2.trim(); }
  if (server.hasArg("dwd_region2"))  cfg.dwd_region2     = server.arg("dwd_region2").toInt();
  if (server.hasArg("bio_zone2"))    cfg.bio_zone2       = server.arg("bio_zone2");
  if (server.hasArg("location"))     cfg.location        = server.arg("location");
  if (server.hasArg("dwd_region"))   cfg.dwd_region      = server.arg("dwd_region").toInt();
  cfg.pollen_warn = server.hasArg("pollen_warn");
  cfg.warn_region = server.hasArg("warn_region");
  cfg.hinweis_regen = server.hasArg("hw_regen");
  cfg.hinweis_frost = server.hasArg("hw_frost");
  cfg.verlauf_regen = server.hasArg("vl_regen");
  cfg.hinweis_uv    = server.hasArg("hw_uv");
  cfg.hinweis_sensor = server.hasArg("hw_sens");
#if WC_P4
  if (server.hasArg("sens_still"))  cfg.sensor_still_min = constrain(server.arg("sens_still").toInt(), 0, 1440);
  if (server.hasArg("zf_frost"))    cfg.zf_frost    = constrain(server.arg("zf_frost").toInt(), 0, 2);
  if (server.hasArg("zf_prognose")) cfg.zf_prognose = constrain(server.arg("zf_prognose").toInt(), 0, 2);
  if (server.hasArg("zf_auto")) { cfg.frost_sensor = server.hasArg("frost_sens"); cfg.prognose_sensor = server.hasArg("prog_sens"); }   // nur mit der Zusatzfeld-Karte gesendet
#endif
  cfg.hinweis_druck = server.hasArg("hw_druck");
  cfg.hinweis_schatten = server.hasArg("hw_schat");
  if (server.hasArg("schatten_temp")) cfg.schatten_temp = constrain(server.arg("schatten_temp").toInt(), 22, 35);
  cfg.hinweis_giessen = server.hasArg("hw_giess");
  cfg.hinweis_gefuehlt = server.hasArg("hw_gef");
  const String vorMuell = cfg.muell_url; const bool vorMuellAn = cfg.muell_aktiv;
  cfg.hinweis_muell = server.hasArg("hw_muell");
  if (server.hasArg("rahmen_form"))     { cfg.rahmen_an = server.hasArg("rahmen_an"); cfg.rahmen_nacht = server.hasArg("rahmen_nacht"); }
  if (server.hasArg("rahmen_min"))      cfg.rahmen_min      = constrain(server.arg("rahmen_min").toInt(), 1, 60);
  if (server.hasArg("rahmen_sek"))      cfg.rahmen_sek      = constrain(server.arg("rahmen_sek").toInt(), 10, 600);
  if (server.hasArg("zf_lueften")) cfg.zf_lueften = constrain(server.arg("zf_lueften").toInt(), 0, 2);
  if (server.hasArg("zf_muell"))   cfg.zf_muell   = constrain(server.arg("zf_muell").toInt(), 0, 2);
  if (server.hasArg("zf_auto"))    cfg.zf_auto    = server.arg("zf_auto").toInt() != 0;
  if (server.hasArg("muell_vorlauf")) cfg.muell_vorlauf = constrain(server.arg("muell_vorlauf").toInt(), 0, 2);
  if (server.hasArg("muell_ab"))      cfg.muell_ab      = constrain(server.arg("muell_ab").toInt(), 0, 23);
  if (server.hasArg("muell_bis"))     cfg.muell_bis     = constrain(server.arg("muell_bis").toInt(), 0, 23);
  { String u = server.arg("muell_url"); u.trim(); if (u.length() <= 300 && (u.isEmpty() || u.startsWith("https://") || u.startsWith("webcal://"))) cfg.muell_url = u; if (cfg.muell_url != vorMuell && !cfg.muell_url.isEmpty()) { if (!muellLinkNeu) muellUrlAlt = vorMuell; muellLinkNeu = true; muellAbgelehnt = ""; } }   // bei zwei schnellen Aenderungen bleibt der zuletzt geprueft angenommene Link als Rueckfall
  cfg.muell_aktiv = server.hasArg("muell_aktiv") && muellQuelleDa();
  cfg.lueft_kuehlen = server.hasArg("lueft_kuehlen");
  if (server.hasArg("lueft_hitze")) cfg.lueft_hitze = constrain(server.arg("lueft_hitze").toInt(), 20, 30);
  cfg.lueft_ampel   = server.hasArg("lueft_ampel");
  cfg.lueft_warnung = server.hasArg("lueft_warnung");
  if (server.hasArg("lueft_feuchte")) cfg.lueft_feuchte = constrain(server.arg("lueft_feuchte").toInt(), 50, 80);
  if (server.hasArg("pol_a_form")) {   // Marker: nur auswerten, wenn die Allergen-Schalter wirklich mitgesendet wurden
    int m = 0;
    for (int i = 0; i < 8; i++) if (server.hasArg("pol_a" + String(i))) m |= (1 << i);
    cfg.pollen_auswahl = m;
  }
  if (server.hasArg("night_modus"))     cfg.night_modus     = constrain(server.arg("night_modus").toInt(), 0, 2);
  if (server.hasArg("night_sonne_ab"))  cfg.night_sonne_ab  = constrain(server.arg("night_sonne_ab").toInt(), -180, 180);
  if (server.hasArg("night_sonne_bis")) cfg.night_sonne_bis = constrain(server.arg("night_sonne_bis").toInt(), -180, 180);
  if (server.hasArg("night_modus"))     cfg.night_theme     = server.hasArg("night_theme");   // Schalter gehoert zum Formular (Haken fehlt, wenn aus)
  if (server.hasArg("night_modus"))     cfg.night_uhr       = server.hasArg("night_uhr");
  if (server.hasArg("kacheln_seite"))   cfg.kacheln_seite   = server.arg("kacheln_seite").toInt() <= 8 ? 8 : 12;
  if (server.hasArg("night_modus"))     cfg.anim_symbole    = server.hasArg("anim_symbole");
  if (server.hasArg("night_modus"))     cfg.anim_stunden    = server.hasArg("anim_stunden");
  if (server.hasArg("night_from"))   cfg.night_from       = server.arg("night_from").toInt();
  if (server.hasArg("night_to"))     cfg.night_to         = server.arg("night_to").toInt();
  if (server.hasArg("night_design")) cfg.night_design = constrain(server.arg("night_design").toInt(), 0, 2);
  if (server.hasArg("night_bright")) cfg.night_brightness = server.arg("night_bright").toInt();
  if (server.hasArg("ruhe_modus"))   cfg.ruhe_modus       = constrain(server.arg("ruhe_modus").toInt(), 0, 2);
  if (server.hasArg("ruhe_von"))     cfg.ruhe_von         = constrain(server.arg("ruhe_von").toInt(), 0, 1439);
  if (server.hasArg("ruhe_bis"))     cfg.ruhe_bis         = constrain(server.arg("ruhe_bis").toInt(), 0, 1439);
  if (server.hasArg("pol_schw"))     cfg.pollen_schwelle  = server.arg("pol_schw").toInt();
  if (server.hasArg("brightness"))   cfg.brightness       = server.arg("brightness").toInt();
  if (server.hasArg("dim_time"))     cfg.dim_timeout      = server.arg("dim_time").toInt();
  if (server.hasArg("bio_zone"))     cfg.bio_zone         = server.arg("bio_zone");
  if (server.hasArg("ws_cat0"))      cfg.ws_cat0          = server.arg("ws_cat0").toInt();
  if (server.hasArg("ws_cat1"))      cfg.ws_cat1          = server.arg("ws_cat1").toInt();
  if (server.hasArg("ws_cat2"))      cfg.ws_cat2          = server.arg("ws_cat2").toInt();
  if (server.hasArg("ws_cat3"))      cfg.ws_cat3          = server.arg("ws_cat3").toInt();
  if (server.hasArg("tagebuch_form")) cfg.tagebuch_an = server.hasArg("tagebuch_an");
  if (server.hasArg("schimmel_form") && server.hasArg("schimmel_an") != schimmelAn()) {   // Schimmelwaechter (nur P4) liegt im eigenen Speicher
    std::string fe; schimmelEinstellungSetzen(server.hasArg("schimmel_an") ? "{\"an\":true}" : "{\"an\":false}", &fe);
  }
  if (server.hasArg("warn_ton"))     { cfg.warn_ton_an = server.hasArg("warn_ton_an"); cfg.warn_ton = constrain(server.arg("warn_ton").toInt(), 0, BOARD_AUDIO_TOENE - 1); }
  if (server.hasArg("warn_laut"))    cfg.warn_laut        = constrain(server.arg("warn_laut").toInt(), 0, 100);
  if (server.hasArg("timer_ton"))    cfg.timer_ton        = constrain(server.arg("timer_ton").toInt(), 0, BOARD_AUDIO_TOENE - 1);
  if (server.hasArg("timer_laut"))   cfg.timer_laut       = constrain(server.arg("timer_laut").toInt(), 0, 100);
  if (cfg.location != prevLocation) {   // Geocoding neu anstoßen
    cfg.lat = 0.0f; cfg.lon = 0.0f;
    logDiag("[Config] Standort geaendert: '%s' -> '%s'", prevLocation.c_str(), cfg.location.c_str());
  }
  if (cfg.location2 != prevLocation2) {
    cfg.lat2 = 0.0f; cfg.lon2 = 0.0f;   // Geocoding im Netzwerk-Task
    if (cfg.location2.isEmpty() && standortAktiv == 1) standortAktiv = 0;
  }
  speichereCfg();
  logDiag("[Config] gespeichert");
  setBrightness(cfg.brightness);
  // Neuer Ort, Region oder Biowetter-Zone → Daten sofort neu abrufen (macht der Netzwerk-Task)
  if (cfg.location != prevLocation || cfg.dwd_region != prevRegion || cfg.bio_zone != prevZone) datenNeuLaden = true;
  if (standortAktiv == 1 && (cfg.location2 != prevLocation2 || cfg.dwd_region2 != prevRegion2 || cfg.bio_zone2 != prevZone2)) datenNeuLaden = true;
  if (cfg.location2 != prevLocation2) datenNeuLaden = true;   // neuen zweiten Ort aufloesen
  if (cfg.muell_aktiv && (!vorMuellAn || cfg.muell_url != vorMuell)) muellNeuLaden = true;
  if (!cfg.muell_aktiv) { LvLock l; muell = MuellDaten(); }
  aktualisiereStandort();
  aktualisiereUI();
  server.sendHeader("Location", "/"); server.send(302);
}

// ── Einstellungen sichern und wiederherstellen (ohne WLAN-Passwort) ──────────
static const char* SICHERUNG_TYP    = "WetterCube-Fusion-Einstellungen";
static const char* SICHERUNG_TYP_CUBE = "WetterCubePlus-Einstellungen";      // Sicherungen des WetterCubePlus werden ebenfalls akzeptiert
static const char* SICHERUNG_TYP_XL   = "WetterCubePlus-XL-Einstellungen";   // ... und die der XL

String webuiSicherungJson() {   // Einstellungen als JSON (ohne WLAN- und MQTT-Passwort), für den Download und die Sicherung auf der Karte
  JsonDocument doc;
  doc["typ"]              = SICHERUNG_TYP;
  doc["firmware"]         = FIRMWARE_VERSION;
  doc["location"]         = cfg.location;
  doc["lat"]              = cfg.lat;
  doc["lon"]              = cfg.lon;
  doc["dwd_region"]       = cfg.dwd_region;
  doc["location2"]        = cfg.location2;
  doc["lat2"]             = cfg.lat2;
  doc["lon2"]             = cfg.lon2;
  doc["dwd_region2"]      = cfg.dwd_region2;
  doc["bio_zone2"]        = cfg.bio_zone2;
  doc["pollen_warn"]      = cfg.pollen_warn;
  doc["pollen_schwelle"]  = cfg.pollen_schwelle;
  doc["pollen_auswahl"]   = cfg.pollen_auswahl;
  doc["hinweis_regen"]    = cfg.hinweis_regen;
  doc["hinweis_frost"]    = cfg.hinweis_frost;
  doc["verlauf_regen"]    = cfg.verlauf_regen;
  doc["hinweis_uv"]       = cfg.hinweis_uv;
  doc["hinweis_sensor"]   = cfg.hinweis_sensor;
#if WC_P4
  doc["sensor_still_min"] = cfg.sensor_still_min;
  doc["frost_sensor"]     = cfg.frost_sensor;
  doc["prognose_sensor"]  = cfg.prognose_sensor;
  doc["zf_frost"]         = cfg.zf_frost;
  doc["zf_prognose"]      = cfg.zf_prognose;
#endif
  doc["hinweis_druck"]    = cfg.hinweis_druck;
  doc["hinweis_schatten"] = cfg.hinweis_schatten;
  doc["schatten_temp"]    = cfg.schatten_temp;
  doc["hinweis_giessen"]  = cfg.hinweis_giessen;
  doc["hinweis_gefuehlt"] = cfg.hinweis_gefuehlt;
  doc["hinweis_muell"]    = cfg.hinweis_muell;
  doc["muell_vorlauf"]    = cfg.muell_vorlauf; doc["muell_ab"] = cfg.muell_ab; doc["muell_bis"] = cfg.muell_bis;
  doc["muell_aktiv"]      = cfg.muell_aktiv;
  doc["muell_url"]        = cfg.muell_url;
  doc["rahmen_an"]        = cfg.rahmen_an; doc["rahmen_min"] = cfg.rahmen_min; doc["rahmen_sek"] = cfg.rahmen_sek; doc["rahmen_nacht"] = cfg.rahmen_nacht;
  doc["zf_lueften"]       = cfg.zf_lueften; doc["zf_muell"] = cfg.zf_muell; doc["zf_auto"] = cfg.zf_auto;
  doc["update_intervall_h"] = cfg.update_intervall_h;
  doc["lueft_kuehlen"]    = cfg.lueft_kuehlen;
  doc["lueft_hitze"]      = cfg.lueft_hitze;
  doc["ha_aktiv"]         = cfg.ha_aktiv;
  doc["ha_praefix"]       = std::string(cfg.ha_praefix.c_str());
  doc["ntfy_aktiv"]       = cfg.ntfy_aktiv;   // Server, Topic und Token stehen bewusst nicht in der Sicherung
  doc["ntfy_quellen"]     = cfg.ntfy_quellen;
  doc["lueft_ampel"]      = cfg.lueft_ampel;
  doc["lueft_warnung"]    = cfg.lueft_warnung;
  doc["lueft_feuchte"]    = cfg.lueft_feuchte;
  doc["ntfy_entwarnung"]  = cfg.ntfy_entwarnung;
  doc["warn_region"]      = cfg.warn_region;
  doc["dim_timeout"]      = cfg.dim_timeout;
  doc["brightness"]       = cfg.brightness;
  doc["night_mode"]       = cfg.night_modus != 0;   // fuer aeltere Firmware
  doc["night_modus"]      = cfg.night_modus;
  doc["night_sonne_ab"]   = cfg.night_sonne_ab;
  doc["night_sonne_bis"]  = cfg.night_sonne_bis;
  doc["night_theme"]      = cfg.night_theme;
  doc["night_design"]     = cfg.night_design;
  doc["night_uhr"]        = cfg.night_uhr;
  doc["kacheln_seite"]    = cfg.kacheln_seite;
  doc["anim_symbole"]     = cfg.anim_symbole;
  doc["anim_stunden"]     = cfg.anim_stunden;
  doc["update_modus"]     = cfg.update_modus;
  doc["night_from"]       = cfg.night_from;
  doc["night_to"]         = cfg.night_to;
  doc["night_brightness"] = cfg.night_brightness;
  doc["ruhe_modus"]       = cfg.ruhe_modus;
  doc["ruhe_von"]         = cfg.ruhe_von;
  doc["ruhe_bis"]         = cfg.ruhe_bis;
  doc["ampel_gruen_min"]  = cfg.ampel_gruen_min;
  doc["ampel_gruen_max"]  = cfg.ampel_gruen_max;
  doc["ampel_gelb_min"]   = cfg.ampel_gelb_min;
  doc["ampel_gelb_max"]   = cfg.ampel_gelb_max;
  doc["ampel_rot_min"]    = cfg.ampel_rot_min;
  doc["ampel_rot_max"]    = cfg.ampel_rot_max;
  doc["ampel_modus"]      = cfg.ampel_modus;
  doc["bio_zone"]         = cfg.bio_zone;
  doc["ws_cat0"]          = cfg.ws_cat0;
  doc["ws_cat1"]          = cfg.ws_cat1;
  doc["ws_cat2"]          = cfg.ws_cat2;
  doc["ws_cat3"]          = cfg.ws_cat3;
  doc["warn_ton_an"]      = cfg.warn_ton_an;
  doc["tagebuch_an"]      = cfg.tagebuch_an;
  doc["warn_ton"]         = cfg.warn_ton;
  doc["warn_laut"]        = cfg.warn_laut;
  doc["timer_ton"]        = cfg.timer_ton;
  doc["timer_laut"]       = cfg.timer_laut;
  { JsonDocument sd; deserializeJson(sd, sensorenSicherungJson().c_str()); doc["sensorik"] = sd; }   // ohne MQTT-Passwort
  { JsonDocument sw; deserializeJson(sw, schalterSicherungJson().c_str()); doc["schalterliste"] = sw; }
  String out;
  serializeJsonPretty(doc, out);
  return out;
}

static void handleWebBackup() {
  server.sendHeader("Content-Disposition", "attachment; filename=wettercube-fusion-einstellungen.json");
  server.send(200, "application/json; charset=utf-8", webuiSicherungJson());
}

static int rsKlemme(int v, int lo, int hi) { return v < lo ? lo : (v > hi ? hi : v); }

// Sicherung einspielen (Datei aus dem Browser oder von der Speicherkarte); Rückgabe: Anzahl übernommener Einstellungen, -1 = ungültig
static int wendeSicherungAn(const String& body) {
  JsonDocument doc;
  if (body.length() == 0 || deserializeJson(doc, body) != DeserializationError::Ok) return -1;
  String typ = String((const char*)(doc["typ"] | ""));
  if (typ != SICHERUNG_TYP && typ != SICHERUNG_TYP_CUBE && typ != SICHERUNG_TYP_XL) return -1;
  int n = 0;
  // Nur bekannte Schlüssel übernehmen, Zahlen auf sinnvolle Bereiche begrenzen
  #define RS_INT(key, feld, lo, hi)  if (!doc[key].isNull()) { cfg.feld = rsKlemme(doc[key].as<int>(), lo, hi); n++; }
  #define RS_BOOL(key, feld)         if (!doc[key].isNull()) { cfg.feld = doc[key].as<bool>(); n++; }
  RS_INT ("dwd_region",       dwd_region,       0, 255);
  RS_INT ("dwd_region2",      dwd_region2,      0, 255);
  RS_BOOL("pollen_warn",      pollen_warn);
  RS_INT ("pollen_schwelle",  pollen_schwelle,  0, 3);
  RS_INT ("pollen_auswahl",   pollen_auswahl,   0, 255);
  RS_BOOL("hinweis_regen",    hinweis_regen);
  RS_BOOL("hinweis_frost",    hinweis_frost);
  RS_BOOL("verlauf_regen",    verlauf_regen);
  RS_BOOL("hinweis_uv",       hinweis_uv);
  RS_BOOL("hinweis_sensor",   hinweis_sensor);
#if WC_P4
  RS_INT ("sensor_still_min", sensor_still_min, 0, 1440);
  RS_BOOL("frost_sensor",     frost_sensor);
  RS_BOOL("prognose_sensor",  prognose_sensor);
  RS_INT ("zf_frost",         zf_frost,         0, 2);
  RS_INT ("zf_prognose",      zf_prognose,      0, 2);
#endif
  RS_BOOL("hinweis_druck",    hinweis_druck);
  RS_BOOL("hinweis_schatten", hinweis_schatten);
  RS_INT ("schatten_temp",    schatten_temp,    22, 35);
  RS_BOOL("hinweis_giessen",  hinweis_giessen);
  RS_BOOL("hinweis_gefuehlt", hinweis_gefuehlt);
  RS_BOOL("hinweis_muell",    hinweis_muell);
  RS_INT ("muell_vorlauf",    muell_vorlauf,    0, 2);
  RS_INT ("muell_ab",         muell_ab,         0, 23);
  RS_INT ("muell_bis",        muell_bis,        0, 23);
  RS_BOOL("muell_aktiv",      muell_aktiv);
  RS_BOOL("rahmen_an",        rahmen_an);
  RS_INT ("rahmen_min",       rahmen_min,       1, 60);
  RS_INT ("rahmen_sek",       rahmen_sek,       10, 600);
  RS_BOOL("rahmen_nacht",     rahmen_nacht);
  RS_INT ("zf_lueften",       zf_lueften,       0, 2);
  RS_INT ("zf_muell",         zf_muell,         0, 2);
  RS_BOOL("zf_auto",          zf_auto);
  { String u = String((const char*)(doc["muell_url"] | "")); if (u.length() <= 300 && (u.isEmpty() || u.startsWith("https://") || u.startsWith("webcal://"))) { cfg.muell_url = u; n++; } }
  { int h = doc["update_intervall_h"] | 0; if (h == 1 || h == 6 || h == 24) { cfg.update_intervall_h = h; n++; } }
  RS_BOOL("lueft_kuehlen",    lueft_kuehlen);
  RS_INT ("lueft_hitze",      lueft_hitze,      20, 30);
  RS_BOOL("ha_aktiv",         ha_aktiv);
  if (doc["ha_praefix"].is<const char*>()) { cfg.ha_praefix = String(doc["ha_praefix"].as<const char*>()); n++; }
  RS_BOOL("ntfy_aktiv",       ntfy_aktiv);
  RS_INT ("ntfy_quellen",     ntfy_quellen,     0, 255);
  RS_BOOL("lueft_ampel",      lueft_ampel);
  RS_BOOL("lueft_warnung",    lueft_warnung);
  RS_INT ("lueft_feuchte",    lueft_feuchte,    50, 80);
  RS_BOOL("ntfy_entwarnung",  ntfy_entwarnung);
  RS_BOOL("warn_region",      warn_region);
  RS_INT ("dim_timeout",      dim_timeout,      -1, 10);
  RS_INT ("brightness",       brightness,       3, 100);
  if (!doc["night_mode"].isNull() && doc["night_modus"].isNull()) { cfg.night_modus = doc["night_mode"].as<bool>() ? 1 : 0; n++; }   // aeltere Sicherung
  RS_INT ("night_modus",      night_modus,      0, 2);
  RS_INT ("night_sonne_ab",   night_sonne_ab,   -180, 180);
  RS_INT ("night_sonne_bis",  night_sonne_bis,  -180, 180);
  RS_BOOL("night_theme",      night_theme);
  RS_INT ("night_design",     night_design,     0, 2);
  RS_BOOL("night_uhr",        night_uhr);
  RS_INT ("kacheln_seite",    kacheln_seite,    8, 12);
  RS_BOOL("anim_symbole",     anim_symbole);
  RS_INT ("update_modus",     update_modus,     0, 2);
  RS_BOOL("anim_stunden",     anim_stunden);
  RS_INT ("night_from",       night_from,       0, 1439);
  RS_INT ("night_to",         night_to,         0, 1439);
  RS_INT ("night_brightness", night_brightness, 3, 50);
  RS_INT ("ruhe_modus",       ruhe_modus,       0, 2);
  RS_INT ("ruhe_von",         ruhe_von,         0, 1439);
  RS_INT ("ruhe_bis",         ruhe_bis,         0, 1439);
  RS_INT ("ampel_gruen_min",  ampel_gruen_min,  -50, 120);
  RS_INT ("ampel_gruen_max",  ampel_gruen_max,  -50, 120);
  RS_INT ("ampel_gelb_min",   ampel_gelb_min,   -50, 120);
  RS_INT ("ampel_gelb_max",   ampel_gelb_max,   -50, 120);
  RS_INT ("ampel_rot_min",    ampel_rot_min,    -50, 120);
  RS_INT ("ampel_rot_max",    ampel_rot_max,    -50, 120);
  RS_INT ("ampel_modus",      ampel_modus,      0, 2);
  RS_INT ("ws_cat0",          ws_cat0,          0, 6);
  RS_INT ("ws_cat1",          ws_cat1,          0, 6);
  RS_INT ("ws_cat2",          ws_cat2,          0, 6);
  RS_INT ("ws_cat3",          ws_cat3,          0, 6);
  RS_BOOL("warn_ton_an",      warn_ton_an);
  RS_BOOL("tagebuch_an",      tagebuch_an);
  RS_INT ("warn_ton",         warn_ton,         0, BOARD_AUDIO_TOENE - 1);
  RS_INT ("warn_laut",        warn_laut,        0, 100);
  RS_INT ("timer_ton",        timer_ton,        0, BOARD_AUDIO_TOENE - 1);
  RS_INT ("timer_laut",       timer_laut,       0, 100);
  if (doc["sensorik"].is<JsonObject>()) { String sj; serializeJson(doc["sensorik"], sj); if (sensorenAusJson(sj.c_str(), true) >= 0) n++; }
  if (doc["schalterliste"].is<JsonObject>()) { String sj; serializeJson(doc["schalterliste"], sj); if (schalterAusJson(sj.c_str()) >= 0) n++; }
  #undef RS_INT
  #undef RS_BOOL
  String zone = String((const char*)(doc["bio_zone"] | ""));
  if (zone.length() == 1 && zone[0] >= 'A' && zone[0] <= 'K') { cfg.bio_zone = zone; n++; }
  String zone2 = String((const char*)(doc["bio_zone2"] | ""));
  if (zone2.length() == 1 && zone2[0] >= 'A' && zone2[0] <= 'K') { cfg.bio_zone2 = zone2; n++; }
  if (doc["location2"].is<const char*>()) {
    String ort2 = String((const char*)doc["location2"]);
    if (ort2.length() <= 60) {
      cfg.location2 = ort2; n++;
      float la = doc["lat2"] | 0.0f, lo = doc["lon2"] | 0.0f;
      bool koordOk = !ort2.isEmpty() && (la != 0.0f || lo != 0.0f) && la >= -90.0f && la <= 90.0f && lo >= -180.0f && lo <= 180.0f;
      cfg.lat2 = koordOk ? la : 0.0f;
      cfg.lon2 = koordOk ? lo : 0.0f;
    }
  }
  String ort = String((const char*)(doc["location"] | ""));
  if (ort.length() > 0 && ort.length() <= 60) {
    cfg.location = ort; n++;
    float la = doc["lat"] | 0.0f, lo = doc["lon"] | 0.0f;
    bool koordOk = (la != 0.0f || lo != 0.0f) && la >= -90.0f && la <= 90.0f && lo >= -180.0f && lo <= 180.0f;
    cfg.lat = koordOk ? la : 0.0f;   // 0 = beim nächsten Start per Geocoding neu bestimmen
    cfg.lon = koordOk ? lo : 0.0f;
  }
  speichereCfg();
  updateModusGeaendert();
  logDiag("[Sicherung] %d Einstellungen wiederhergestellt", n);
  return n;
}

static void handleWebRestore() {
  int n = wendeSicherungAn(server.arg("plain"));
  if (n < 0) { server.send(400, "text/plain", "Keine gueltige Sicherungsdatei"); return; }
  server.send(200, "text/plain", "ok " + String(n));
  delay(1500);
  otaJetztGueltig(); ESP.restart();
}

// Einstellungen von der Speicherkarte (notfall/einstellungen.json) wiederherstellen
static void handleWebRestoreKarte() {
  String json = speicherSicherungLesen();
  if (json.isEmpty()) { server.send(404, "text/plain", "Keine Sicherung auf der Karte gefunden"); return; }
  int n = wendeSicherungAn(json);
  if (n < 0) { server.send(400, "text/plain", "Die Sicherung auf der Karte ist nicht lesbar"); return; }
  server.send(200, "text/plain", "ok " + String(n));
  delay(1500);
  otaJetztGueltig(); ESP.restart();
}

// ── WetterAmpel-Addon (ESP32-C3): Temperatur, Ampelfarbe, DWD-Status ─────────
static void handleApiAmpel() {
  letzteAmpelAnfrage = millis();
  float t = wetter.temp;
  const char* active; const char* modus; String detail;
  ampelBerechnen(active, modus, detail);
  bool dwd_warn = (anzahl_warnungen > 0 && !dwdWarnBestaetigt);
  long dataAgeMin = (letzterWetterFetchErfolg == 0) ? -1 : (long)((millis() - letzterWetterFetchErfolg) / 60000UL);

  String json = "{";
  json += "\"temperature\":"  + String(t, 1) + ",";
  json += "\"data_age_min\":" + String(dataAgeMin) + ",";
  json += "\"dwd_warning\":"  + String(dwd_warn ? "true" : "false") + ",";
  json += "\"active\":\""     + String(active) + "\",";
  json += "\"mode\":\""       + String(modus) + "\",";
  json += "\"detail\":\""     + detail + "\",";
  json += "\"thresholds\":{";
  json += "\"green\":{\"min\":"  + String(cfg.ampel_gruen_min) + ",\"max\":" + String(cfg.ampel_gruen_max) + "},";
  json += "\"yellow\":{\"min\":" + String(cfg.ampel_gelb_min)  + ",\"max\":" + String(cfg.ampel_gelb_max)  + "},";
  json += "\"red\":{\"min\":"    + String(cfg.ampel_rot_min)   + ",\"max\":" + String(cfg.ampel_rot_max)   + "}";
  json += "}}";
  server.sendHeader("Access-Control-Allow-Origin", "*");
  server.send(200, "application/json; charset=utf-8", json);
}

static void handleApiAmpelSave() {
  if (server.hasArg("amp_gn_min")) cfg.ampel_gruen_min = server.arg("amp_gn_min").toInt();
  if (server.hasArg("amp_gn_max")) cfg.ampel_gruen_max = server.arg("amp_gn_max").toInt();
  if (server.hasArg("amp_ge_min")) cfg.ampel_gelb_min  = server.arg("amp_ge_min").toInt();
  if (server.hasArg("amp_ge_max")) cfg.ampel_gelb_max  = server.arg("amp_ge_max").toInt();
  if (server.hasArg("amp_ro_min")) cfg.ampel_rot_min   = server.arg("amp_ro_min").toInt();
  if (server.hasArg("amp_ro_max")) cfg.ampel_rot_max   = server.arg("amp_ro_max").toInt();
  if (server.hasArg("amp_modus"))  cfg.ampel_modus     = constrain(server.arg("amp_modus").toInt(), 0, 2);
  speichereCfg();
  server.sendHeader("Location", "/"); server.send(302);
}

// Home Assistant: Einstellungen speichern, Entitaeten neu melden
static void handleHaSave() {
  const bool war = cfg.ha_aktiv; const String altP = cfg.ha_praefix;
  cfg.ha_aktiv = server.hasArg("ha_aktiv");
  String p = server.arg("ha_praefix"); p.trim();
  if (p.length() == 0) p = "wettercube-fusion";
  if (p.length() > 30) p = p.substring(0, 30);
  cfg.ha_praefix = p;
  speichereCfg();
  if (war != cfg.ha_aktiv || altP != cfg.ha_praefix) haKonfigGeaendert();
  server.sendHeader("Location", "/#ampel"); server.send(302);
}
static void handleHaNeu() { haNeuMelden(); server.sendHeader("Location", "/#ampel"); server.send(302); }

// ntfy: Einstellungen speichern, Testnachricht, letztes Ergebnis
// Update-Modus speichern (Reiter System): 0 = aus, 1 = nur Web-Oberflaeche, 2 = Display und Web-Oberflaeche
static void handleUpdateModusSave() {
  cfg.update_modus = constrain(server.arg("update_modus").toInt(), 0, 2);
  { int h = server.arg("update_std").toInt(); cfg.update_intervall_h = (h == 1 || h == 24) ? h : 6; }
  speichereCfg();
  updateModusGeaendert();
  logDiag("[Update] Modus: %d (0 = aus, 1 = nur Web, 2 = Display und Web)", cfg.update_modus);
  server.sendHeader("Location", "/#system"); server.send(302);
}

static void handleNtfySave() {
  cfg.ntfy_aktiv = server.hasArg("ntfy_aktiv");
  String srv = server.arg("ntfy_server"); srv.trim();
  if (srv.length() > 8 && (srv.startsWith("https://") || srv.startsWith("http://"))) cfg.ntfy_server = srv;
  else if (srv.length() == 0) cfg.ntfy_server = "https://ntfy.sh";
  String top = server.arg("ntfy_topic"); top.trim();
  cfg.ntfy_topic = top;
  String tok = server.arg("ntfy_token"); tok.trim();
  if (tok.length()) cfg.ntfy_token = tok;
  if (server.hasArg("ntfy_token_weg")) cfg.ntfy_token = "";
  cfg.ntfy_quellen = server.hasArg("ntfy_q_sensor") ? (cfg.ntfy_quellen | NTFY_Q_SENSOR) : (cfg.ntfy_quellen & ~NTFY_Q_SENSOR);
  cfg.ntfy_quellen = server.hasArg("ntfy_q_lueften") ? (cfg.ntfy_quellen | NTFY_Q_LUEFTEN) : (cfg.ntfy_quellen & ~NTFY_Q_LUEFTEN);
  cfg.ntfy_quellen = server.hasArg("ntfy_q_dwd") ? (cfg.ntfy_quellen | NTFY_Q_DWD) : (cfg.ntfy_quellen & ~NTFY_Q_DWD);
#if WC_P4
  cfg.ntfy_quellen = server.hasArg("ntfy_q_frost") ? (cfg.ntfy_quellen | NTFY_Q_FROST) : (cfg.ntfy_quellen & ~NTFY_Q_FROST);
  cfg.ntfy_quellen = server.hasArg("ntfy_q_still") ? (cfg.ntfy_quellen | NTFY_Q_STILL) : (cfg.ntfy_quellen & ~NTFY_Q_STILL);
#endif
  cfg.ntfy_entwarnung = server.hasArg("ntfy_ent");
  speichereCfg();
  server.sendHeader("Location", "/#ampel"); server.send(302);
}

// Diagnose-Log per Browser (http://<ip>/log), neuester Eintrag zuerst
static void handleApiLog() {
  String out = "WetterCube Fusion Diagnose-Log (neueste zuerst)\n";
  out += "Version: " FIRMWARE_VERSION "\n";
  out += "Freier Heap: " + String(ESP.getFreeHeap()) + " Bytes (intern, tiefster Stand seit Start: " + String(ESP.getMinFreeHeap()) +
         ", groesster Block " + String(ESP.getMaxAllocHeap()) + ")\n";
  out += "PSRAM: frei " + String(ESP.getFreePsram()) + " von " + String(ESP.getPsramSize()) + " Bytes (tiefster Stand seit Start: " +
         String(ESP.getMinFreePsram()) + ", groesster Block " + String(ESP.getMaxAllocPsram()) + ")\n";
  { // Bildrate des Displays seit der letzten Abfrage (Soll bei 15 MHz Pixeltakt: 16.4 Hz); weniger = Treiber musste wegen PSRAM-Engpass neu starten
    static uint32_t letzteBilder = 0, letzteMs = 0;
    uint32_t b = boardBilderGezaehlt(), t = millis();
    float hz = (t > letzteMs) ? (b - letzteBilder) * 1000.0f / (t - letzteMs) : 0;
    char z[80]; snprintf(z, sizeof(z), "Bildrate: %.2f Hz seit der letzten Abfrage (%u Bilder gesamt)\n", hz, (unsigned)b);
    out += z; letzteBilder = b; letzteMs = t;
  }
  { extern uint32_t lvglStatRenders, lvglStatGross, lvglStatLetzteMs, lvglStatLetztePx, lvglStatMaxMs;
    char z[160]; snprintf(z, sizeof(z), "LVGL-Neuzeichnen: %u gesamt, %u grosse (>20000 px), letzte grosse %u px in %u ms, laengste %u ms\n",
                          (unsigned)lvglStatRenders, (unsigned)lvglStatGross, (unsigned)lvglStatLetztePx, (unsigned)lvglStatLetzteMs, (unsigned)lvglStatMaxMs);
    out += z; }
  out += "Uptime: " + String(millis() / 60000UL) + " Minuten\n";
  { LvLock lock; lv_mem_monitor_t m; lv_mem_monitor(&m);
    out += "LVGL-Speicher: frei " + String((unsigned)m.free_size) + " von " + String((unsigned)m.total_size) +
           " Bytes (" + String((unsigned)m.used_pct) + " % belegt), groesster Block " + String((unsigned)m.free_biggest_size) + "\n"; }
  out += String("Speicherkarte: ") + speicherStatusText() + (speicherBereit() ? " (Dateien: /karte)" : "") + "\n";
  out += otaSlotInfo() + "\n";
  { String nv; out += notfallBereit(&nv) ? "Notfall-App: Version " + nv + " installiert\n" : String("Notfall-App: nicht installiert\n"); }
  out += "Notfall-Kopie der Firmware auf der Karte: " + speicherNotfallStatus() + "\n";
  out += "Letzter Neustart: " + (resetGrundText.length() ? resetGrundText : String("-")) + "\n";
  if (spurVorAbsturz.length()) out += "Zuletzt aktiv vor dem Neustart: " + spurVorAbsturz + "\n";
  out += "WLAN beim Start: " + (wifiStartInfo.length() ? wifiStartInfo : String("-")) + "\n";
  if (WiFi.status() == WL_CONNECTED)
    out += "WLAN jetzt: '" + WiFi.SSID() + "', Signal " + String(WiFi.RSSI()) + " dBm, IP " + WiFi.localIP().toString() + "\n";
  else
    out += "WLAN jetzt: nicht verbunden\n";
  out += "Standort: " + (cfg.location.length() ? cfg.location : String("-")) + " (" + String(cfg.lat, 4) + ", " + String(cfg.lon, 4) +
         (cfg.lat == 0.0f ? " = noch nicht gefunden" : "") + ")\n";
  out += "Letzter erfolgreicher Abruf: " + abrufErfolgText() + "\n";
  { nvs_stats_t st;
    String nvs = (nvs_get_stats(NULL, &st) == ESP_OK) ? String((unsigned)st.used_entries) + " von " + String((unsigned)st.total_entries) + " Eintraegen belegt" : String("nicht lesbar");
    out += "Einstellungen: WLAN-Zugangsdaten " + String(cfg.ssid.length() ? "gespeichert" : "NICHT gespeichert") + ", Ort '" + cfg.location + "', NVS " + nvs + "\n"; }
  if (letzteAmpelAnfrage == 0) out += "Letzte /api/ampel-Anfrage: noch keine seit dem letzten Neustart\n";
  else out += "Letzte /api/ampel-Anfrage: vor " + String((millis() - letzteAmpelAnfrage) / 1000UL) + "s (Poll-Intervall der Ampel: 30s)\n";
  out += "Update: installiert " + String(FIRMWARE_VERSION) + ", neueste bekannte " +
         (updateNeueVersion.length() ? updateNeueVersion : String("-")) + (updateVerfuegbar ? " (Update verfuegbar)" : "") +
         ", letzte Pruefung " + (letzterUpdateCheck ? "vor " + String((millis() - letzterUpdateCheck) / 60000UL) + " Min." : String("noch nicht")) + "\n";
  { char z[160]; sensorenLogZeile(z, sizeof(z)); out += String(z) + "\n"; }
  { char z[160]; schalterLogZeile(z, sizeof(z)); out += String(z) + "\n"; }
  out += String("Home Assistant: ") + (cfg.ha_aktiv ? haStatusText() : "aus") + "\n";
  out += "----------------------------------------\n";
  String eintraege = logHolen();
  out += eintraege.isEmpty() ? "Noch keine Diagnose-Einträge seit dem letzten Neustart.\n" : eintraege;
  server.send(200, "text/plain; charset=utf-8", out);
}

// ── OTA (Firmware von wettercube.de, Rueckfall GitHub Pages): Prüfung und Installation liegen in ota.cpp ──
// Zeitangabe fuer die Update-Info: "12 Min." oder "5 Std. 10 Min."
static String dauerText(unsigned long ms) {
  unsigned long min = ms / 60000UL;
  if (min < 90) return String(min) + " Min.";
  return String(min / 60) + " Std. " + String(min % 60) + " Min.";
}

// Stand der Update-Pruefung fuer den Reiter System (Version, letzte und naechste Pruefung)
static String updateInfoText() {
  if (cfg.update_modus == 0) return String("Updates sind ausgeschaltet: Das Ger&auml;t fragt nicht nach neuen Versionen und meldet keine Updates.");
  String s = updateVerfuegbar ? String("Neue Version verf&uuml;gbar: ") + updateNeueVersion : String("Keine neuere Version bekannt.");
  if (updateVerfuegbar && updateAenderungen.length() && updateAenderungenVersion == updateNeueVersion)
    s += "<details open style=\"margin:8px 0\"><summary><b>Was ist neu in " + htmlEsc(updateNeueVersion) + "?</b></summary><div style=\"white-space:pre-wrap;margin-top:6px\">" +
         htmlEsc(updateAenderungen) + "</div></details>";
  s += "<br>Letzte Pr&uuml;fung: ";
  if (letzterUpdateCheck == 0 || updateLetztesErgebnis == 0) s += "noch nicht";
  else {
    unsigned long seit = millis() - letzterUpdateCheck;
    s += "vor " + dauerText(seit) + (updateLetztesErgebnis == 2 ? " (fehlgeschlagen)" : "");
    unsigned long bis = updateCheckIntervall > seit ? updateCheckIntervall - seit : 0;
    s += ", n&auml;chste in " + dauerText(bis);
  }
  return s;
}

static void handleWebOtaCheck() {
  if (cfg.update_modus == 0) {      // Updates ganz aus: keine Anfrage an GitHub
    server.send(200, "application/json", "{\"aus\":true,\"current\":\"" FIRMWARE_VERSION "\",\"latest\":\"" FIRMWARE_VERSION "\",\"update_available\":false}");
    return;
  }
  // Ergebnis 5 Minuten merken: jede Anfrage startet sonst einen Abruf beim Webspace (TLS, bis 10 s), waehrenddessen wartet der ganze
  // Web-Server (eine Anfrage nach der anderen). Control fragt beim Oeffnen der Geraeteseite und vor jedem Update.
  static unsigned long s_zeit = 0; static bool s_ok = false; static String s_latest;
  String latest = FIRMWARE_VERSION;
  bool ok;
  // Die Weboberflaeche (Knopf "Pruefen") fragt mit ?frisch=1 immer direkt nach, sonst sah man ein neues Update erst nach bis zu 5 Minuten
  const bool frisch = server.hasArg("frisch");
  if (!frisch && s_zeit && millis() - s_zeit < 300000UL) { ok = s_ok; latest = s_latest; }
  else { ok = holeNeuesteVersion(latest); s_zeit = millis(); s_ok = ok; s_latest = latest; if (!ok) s_zeit -= 240000UL; }   // Fehler nur 1 Minute merken
  bool update_available = ok && versionNeuer(latest, FIRMWARE_VERSION);   // nur wenn die Version wirklich neuer ist
  if (ok) {
    updateVerfuegbar  = update_available;
    updateNeueVersion = latest;
    if (update_available) aenderungenLaden(latest);   // "Was ist neu?" fuer Web-Oberflaeche, Display und Control
    aktualisiereUpdateBadge();
  }
  JsonDocument d;
  d["current"] = FIRMWARE_VERSION;
  d["latest"] = latest;
  d["update_available"] = update_available;
  if (update_available && updateAenderungenVersion == latest && updateAenderungen.length()) d["aenderungen"] = updateAenderungen;
  String json;
  serializeJson(d, json);
  server.send(200, "application/json", json);
}

static void handleWebOtaDoUpdate() {
  if (cfg.update_modus == 0) { server.send(403, "text/plain", "Updates sind ausgeschaltet (Einstellung unter System). Eine Firmware-Datei laesst sich weiter installieren."); return; }
  String fehler = installiereUpdate();
  if (fehler.length() == 0) {
    server.send(200, "text/plain", "ok");
    updateErfolgNeustart();
  } else {
    server.send(500, "text/plain", fehler);
    updateFehlerAnzeigen(fehler);
  }
}

// Firmware aus einer Datei: der Rumpf der Anfrage ist die Datei selbst, Block für Block in den freien Slot schreiben, am Ende neu starten
static void handleWebUpdateDatei() {
  size_t gesamt = server.clientContentLength();
  logDiag("[OTA] Datei-Upload: %u Bytes", (unsigned)gesamt);
  updateAnzeigeSichern();
  String fehler = otaDateiStart(gesamt);
  uint8_t* buf = (uint8_t*)heap_caps_malloc(4096, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
  if (!buf && fehler.isEmpty()) { fehler = "Zu wenig Speicher für den Upload"; otaDateiAbbrechen(); }
  size_t rest = gesamt;
  while (fehler.isEmpty() && rest > 0) {
    netHerzschlag();
    size_t fuell = 0;                                        // einen Block füllen (der erste braucht den Firmware-Kopf in einem Stück)
    while (fuell < 4096 && fuell < rest) {
      int n = server.bodyLesen(buf + fuell, (rest < 4096 ? rest : 4096) - fuell);
      if (n <= 0) break;
      fuell += (size_t)n;
    }
    if (fuell == 0) { fehler = "Der Upload ist abgebrochen"; otaDateiAbbrechen(); break; }
    fehler = otaDateiSchreiben(buf, fuell);
    rest -= fuell;
  }
  if (buf) heap_caps_free(buf);
  if (fehler.isEmpty()) fehler = otaDateiEnde();
  if (fehler.isEmpty()) {
    server.send(200, "text/plain", "ok");
    updateErfolgNeustart();
  } else {
    logDiag("[OTA] Datei-Update fehlgeschlagen: %s", fehler.c_str());
    updateLaeuft = false;   // sonst bliebe die Navigation gesperrt
    server.send(500, "text/plain", fehler);
    updateFehlerAnzeigen(fehler);
  }
}

// ── WLAN ändern ──────────────────────────────────────────────────────────────
static void handleWebWlanAendern() {
  String nets = netzOptionen();
  String html = FPSTR(WLAN_HTML);
  html.replace("%NETZWERKE%", nets);
  server.send(200, "text/html", html);
}

static void handleWebWlanSave() {
  const String netz = netzAusFormular();
  if (netz.isEmpty()) { wlanFehlerSeite("Kein WLAN gew&auml;hlt", T_KEIN_NETZ, "/wlan"); return; }
  cfg.lat = 0.0f; cfg.lon = 0.0f;
  if (!speichereWlan(netz, server.arg("pass"))) { wlanFehlerSeite("Nicht gespeichert", T_NICHT_GESP, "/wlan"); return; }
  logDiag("[WLAN] Netzwerk gewechselt zu '%s', Neustart", cfg.ssid.c_str());
  server.send(200, "text/html",
    "<!DOCTYPE html><html><body style='background:#0d1117;color:#e6edf3;font-family:Arial;padding:30px'>"
    "<h2 style='color:#0fa64a'>WLAN gespeichert</h2><p>Neustart…</p></body></html>");
  delay(2000);
  otaJetztGueltig(); ESP.restart();
}

void starteWebUI() {
  if (mdns_init() == ESP_OK && mdns_hostname_set(MDNS_NAME) == ESP_OK) {
    mdns_instance_name_set("WetterCube Fusion");
    mdns_service_add(nullptr, "_http", "_tcp", 80, nullptr, 0);
    // Dienst fuer WetterCube Next: die Zusatzdisplays suchen die Fusion im Netz ueber _wettercube._tcp (Format, Adresse der Daten, Version)
    mdns_txt_item_t txt[] = {{"v", "1"}, {"api", "/api/next"}, {"ver", FIRMWARE_VERSION}, {"modell", "fusion"}};
    mdns_service_add("WetterCube Fusion", "_wettercube", "_tcp", 80, txt, 4);
    logDiag("[Start] mDNS: %s.local", MDNS_NAME);
  } else {
    logDiag("[Start] mDNS konnte nicht gestartet werden (Zugriff nur per IP-Adresse)");
  }
  server.on("/",               HTTP_GET,  handleWebRoot);
  server.on("/speichern",      HTTP_POST, handleWebSave);
  server.on("/ota_check",      HTTP_GET,  handleWebOtaCheck);
  server.on("/aenderungen",    HTTP_GET,  []() {   // "Was ist neu?" einer Version fuer WetterCube Control (?version=0.2.0), Markdown
    String v = server.arg("version");
    String t = (v.length() && v == updateAenderungenVersion) ? updateAenderungenMd : holeAenderungen(v);
    if (t.isEmpty()) { server.send(404, "text/plain", "keine Aenderungsliste"); return; }
    server.send(200, "text/plain; charset=utf-8", t);
  });
  server.on("/ota_update",     HTTP_POST, handleWebOtaDoUpdate);
  server.on("/update_datei",   HTTP_POST, handleWebUpdateDatei);
  server.on("/wlan",           HTTP_GET,  handleWebWlanAendern);
  server.on("/wlan_speichern", HTTP_POST, handleWebWlanSave);
  server.on("/api/tontest",    HTTP_POST, []() {   // Alarmton probehoeren (Einstellungen), ?aus=1 beendet ihn
    if (server.hasArg("aus")) { boardAudioStopp(); server.send(200, "text/plain", "ok"); return; }
    if (!boardAudioVorhanden()) { server.send(200, "text/plain", "Dieses Board hat keinen Lautsprecher"); return; }
    boardAudioTon(constrain(server.arg("ton").toInt(), 0, BOARD_AUDIO_TOENE - 1), constrain(server.arg("laut").toInt(), 0, 100));
    server.send(200, "text/plain", "ok");
  });
  server.on("/api/ampel",      HTTP_GET,  handleApiAmpel);
  server.on("/api/ampel_save", HTTP_POST, handleApiAmpelSave);
  server.on("/api/ntfy_save",  HTTP_POST, handleNtfySave);
  server.on("/api/update_modus_save", HTTP_POST, handleUpdateModusSave);
  server.on("/api/web_pw_save", HTTP_POST, handleWebPwSave);
  server.setZugriffsPruefer(zugriffErlaubt);
  apiNextRegistrieren(server);                       // Daten fuer WetterCube Next (CYD-Zusatzdisplays)
  server.on("/api/ha_save",    HTTP_POST, handleHaSave);
  server.on("/api/ha_neu",     HTTP_POST, handleHaNeu);
  server.on("/api/status",     HTTP_GET,  []() { std::string j = statusJson(); server.send(200, "application/json; charset=utf-8", j.c_str()); });
  // Pruefung der Absturz-Aufzeichnung: loest absichtlich einen Absturz aus (nur mit ja=1), danach steht die Ursache im /log
  server.on("/api/absturztest", HTTP_POST, []() {
    if (server.arg("ja") != "1") { server.send(400, "text/plain", "Zum Ausloesen ja=1 mitsenden. Das Geraet startet danach neu."); return; }
    server.send(200, "text/plain", "Absturz wird ausgeloest ...");
    delay(300);
    logDiag("[Test] Absichtlicher Absturz");
    volatile int* p = nullptr; *p = 1;
  });
  server.on("/api/ntfy_test",  HTTP_POST, []() { ntfyTest(); server.send(200, "text/plain", "ok"); });
  server.on("/api/ntfy_status", HTTP_GET, []() { server.send(200, "text/plain; charset=utf-8", ntfyStatusText()); });
  rahmenWebuiRegistrieren(server);
  server.on("/api/muell_datei", HTTP_POST, []() {   // Kalenderdatei (ICS) als Anfragekoerper: auf der Karte ablegen, Link entfernen, einschalten, lesen
    String fehler = muellDateiUebernehmen(server.arg("plain"));
    if (fehler.length()) { server.send(400, "text/plain; charset=utf-8", fehler); return; }
    cfg.muell_url = ""; muellLinkNeu = false; cfg.muell_aktiv = true; speichereCfg();
    fetchMuell(); aktualisiereHinweise(); aktualisiereUI();
    server.send(200, "text/plain; charset=utf-8", muellListe()); });
  server.on("/api/muell_datei_weg", HTTP_POST, []() {
    speicherKalenderLoeschen();
    if (cfg.muell_url.isEmpty()) { cfg.muell_aktiv = false; speichereCfg(); LvLock l; muell = MuellDaten(); }
    aktualisiereHinweise(); aktualisiereUI();
    server.send(200, "text/plain; charset=utf-8", "Die Datei wurde von der Karte gelöscht."); });
  server.on("/api/muell",      HTTP_POST, []() { fetchMuell(); aktualisiereHinweise(); aktualisiereUI(); server.send(200, "text/plain; charset=utf-8", muellListe()); });
  server.on("/api/standort",   HTTP_POST, []() {   // ?nr=0|1: zwischen Standort 1 und 2 umschalten (wie der Tipp auf den Ortsnamen am Display)
    if (!hatStandort2() && server.arg("nr").toInt() == 1) { server.send(200, "text/plain; charset=utf-8", "Es ist noch kein zweiter Standort eingerichtet (erst speichern)."); return; }
    standortWechseln(server.arg("nr").toInt() == 1 ? 1 : 0);
    server.send(200, "text/plain; charset=utf-8", standortStatusText());
  });
  server.on("/backup",         HTTP_GET,  handleWebBackup);
  server.on("/restore",        HTTP_POST, handleWebRestore);
  server.on("/restore_karte",  HTTP_POST, handleWebRestoreKarte);
  // Entwicklung/Bildschirmfotos: /demo?an=1&v=1 setzt Beispieldaten, /demo?an=0 stellt die echten Daten wieder her
  server.on("/demo", HTTP_GET, []() {
    if (server.arg("an") == "1") {
      demoDatenSetzen(server.arg("v").toInt());
      if (server.hasArg("wmo")) {   // Wettersymbole ansehen: wmo = Startposition in der Liste der Wettercodes, nacht=1 zeigt die Nachtsymbole
        static const int CODES[] = {0, 1, 2, 3, 45, 51, 53, 55, 61, 63, 65, 56, 71, 73, 75, 80, 82, 85, 95, 96};
        const int n = sizeof(CODES) / sizeof(CODES[0]); int k = ((server.arg("wmo").toInt() % n) + n) % n; bool tag = server.arg("nacht") != "1";
        LvLock l; wetter.wmo_code = CODES[k]; wetter.is_day = tag;
        for (int i = 0; i < 4; i++) { wetter.wmo_forecast[i] = CODES[(k + 1 + i) % n]; wetter.tag_forecast[i] = tag; }
      }
      aktualisiereUI(); aktualisiereWarnliste(); aktualisiereDwdWarnBtn(); aktualisiereUpdateBadge();
    }
    else { { LvLock l; anzahl_warnungen = 0; updateVerfuegbar = false; } tagebuchDemoEnde(); datenNeuLaden = true; }
    server.send(200, "text/plain", "ok");
  });
  server.on("/wiederherstellung", HTTP_POST, []() {
    if (!notfallBereit(nullptr)) { server.send(409, "text/plain", "Die Notfall-App ist nicht installiert."); return; }
    server.send(200, "text/plain", "ok");
    delay(500);
    notfallStarten(1);
  });
  server.on("/marke/montserrat.woff2", HTTP_GET, []() {   // Markenschrift, eingebettet (kein Internet noetig)
    server.sendHeader("Cache-Control", "public, max-age=31536000, immutable");
    server.sendBinary(200, "font/woff2", (const char*)MARKE_FONT, sizeof(MARKE_FONT));
  });
  server.on("/log",            HTTP_GET,  handleApiLog);
  sensorenWebuiRegistrieren(server);
  schalterWebuiRegistrieren(server);
  nextGeraeteWebuiRegistrieren(server);
  tagebuchWebuiRegistrieren(server);
  schimmelWebuiRegistrieren(server);   // nur P4 (beim S3 leer)
  speicherWebuiRegistrieren(server);
  screenshotRegistrieren(server);
  server.begin();
  logDiag("[WebUI] http://%s.local", MDNS_NAME);
}

void webuiBedienen() {}   // HTTP-Server und DNS-Antworter laufen in eigenen Tasks

