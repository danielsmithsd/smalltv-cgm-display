// SPDX-License-Identifier: GPL-3.0-or-later
// smalltv-cgm-display installer.
//
// The stock GeekMagic firmware only has room to install an image of about 520 KB,
// and the full firmware is bigger. This installer is small. It:
//   1. joins the WiFi network the stock firmware saved (or opens "CGM-Setup"),
//   2. downloads the latest release from GitHub and checks its signature
//      (a .bin uploaded by hand is installed without that check),
//   3. installs it and restarts into it.
// If the download fails, the screen shows an address where a release .bin can be
// uploaded by hand. It never touches the settings area of the flash.

#include <Arduino.h>
#include <ESP8266WiFi.h>
#include <ESP8266WebServer.h>
#include <ESP8266HTTPUpdateServer.h>
#include <ESP8266httpUpdate.h>
#include <DNSServer.h>
#include <WiFiClientSecureBearSSL.h>
#include <Adafruit_GFX.h>
#include <Adafruit_ST7789.h>
#include "../src/signing_key.h"

#ifndef INSTALLER_VERSION
#define INSTALLER_VERSION "dev"
#endif
#define GH_URL "https://github.com/danielsmithsd/smalltv-cgm-display/releases/latest/download/smalltv-cgm-display.bin"
#define PIN_DC 0
#define PIN_RST 2
#define PIN_BL 5

Adafruit_ST7789 tft(-1, PIN_DC, PIN_RST);
ESP8266WebServer server(80);
ESP8266HTTPUpdateServer httpUpdater;
DNSServer dns;
bool portal = false;
String status = "Starting";
uint32_t nextTry = 0;

void show(const String &a, const String &b = "", const String &c = "", const String &d = "") {
  tft.fillScreen(ST77XX_BLACK);
  tft.setTextWrap(false);
  tft.setTextColor(ST77XX_WHITE);
  tft.setTextSize(2);
  tft.setCursor(12, 20); tft.print("CGM Display");
  tft.setTextSize(1);
  tft.setTextColor(0x8410);
  tft.setCursor(12, 44); tft.print("installer v" INSTALLER_VERSION);
  tft.setTextColor(ST77XX_WHITE);
  tft.setTextSize(2);
  const String *l[] = {&a, &b, &c, &d};
  for (int i = 0; i < 4; i++) { tft.setCursor(12, 90 + i * 30); tft.print(*l[i]); }
}

void requireSigned() {
  static BearSSL::PublicKey *key = nullptr;
  static BearSSL::HashSHA256 hash;
  static BearSSL::SigningVerifier *verifier = nullptr;
  if (!key) {
    String pem = FPSTR(SIGNING_PUBKEY);
    key = new BearSSL::PublicKey(pem.c_str());
    verifier = new BearSSL::SigningVerifier(key);
  }
  Update.installSignature(&hash, verifier);
}

bool install() {
  String ip = WiFi.localIP().toString();
  show("Downloading the", "latest firmware", "from GitHub...", ip);
  status = "Downloading";
  BearSSL::WiFiClientSecure client;
  client.setInsecure();               // the signature check protects the image
  client.setBufferSizes(16384, 512);  // GitHub sends full-size TLS records
  ESPhttpUpdate.setFollowRedirects(HTTPC_FORCE_FOLLOW_REDIRECTS);
  ESPhttpUpdate.rebootOnUpdate(false);
  requireSigned();  // downloads from GitHub must be signed
  t_httpUpdate_return r = ESPhttpUpdate.update(client, GH_URL);
  Update.installSignature(nullptr, nullptr);  // manual uploads stay open
  if (r == HTTP_UPDATE_OK) {
    show("Installed!", "Restarting into", "CGM Display...");
    delay(1500);
    ESP.restart();
  }
  status = "Download failed: " + ESPhttpUpdate.getLastErrorString();
  show("Download failed.", "Retrying in 5 min,", "or upload a .bin:", ip + "/update");
  return false;
}

const char PAGE[] PROGMEM =
  "<!doctype html><meta name=viewport content='width=device-width,initial-scale=1'>"
  "<style>body{font:16px -apple-system,sans-serif;background:#0e1013;color:#e8eaed;max-width:480px;margin:auto;padding:16px}"
  "input,button{font:inherit;width:100%;padding:10px;margin:6px 0;border-radius:8px;border:1px solid #333;background:#171a1f;color:#e8eaed}"
  "button{background:#4f9dff;border:0;color:#fff}a{color:#4f9dff}</style><h2>CGM Display installer</h2>";

void handleRoot() {
  String h = FPSTR(PAGE);
  if (portal) {
    h += "<p>Join your 2.4 GHz WiFi so the installer can download the firmware.</p>"
         "<form method=post action=/wifi><input name=s placeholder='Network name' required>"
         "<input name=p type=password placeholder=Password><button>Connect</button></form>";
  } else {
    h += "<p>Status: " + status + "</p><form method=post action=/retry><button>Try the download again</button></form>"
         "<p>Or upload a release <b>.bin</b> by hand at <a href=/update>/update</a>.</p>";
  }
  h += "<p style='color:#8b929c'>Installer v" INSTALLER_VERSION "</p>";
  server.send(200, "text/html", h);
}

void setup() {
  pinMode(PIN_BL, OUTPUT);
  analogWriteRange(1023);
  analogWrite(PIN_BL, 512);  // 50% looks the same with either backlight polarity
  tft.init(240, 240, SPI_MODE3);
  show("Joining WiFi...");

  WiFi.persistent(true);  // save the network so the full firmware can use it
  WiFi.mode(WIFI_STA);
  WiFi.begin();           // whatever the stock firmware (or we) saved
  for (int i = 0; i < 40 && WiFi.status() != WL_CONNECTED; i++) delay(500);

  httpUpdater.setup(&server, "/update");  // manual uploads: any firmware
  server.on("/", handleRoot);
  server.on("/retry", HTTP_POST, []() { nextTry = millis(); server.sendHeader("Location", "/"); server.send(303); });
  server.on("/wifi", HTTP_POST, []() {
    String ss = server.arg("s"), pw = server.arg("p");
    server.send(200, "text/html", String(FPSTR(PAGE)) + "<p>Joining " + ss + "... watch the display.</p>");
    delay(500);
    show("Joining", ss);
    WiFi.softAPdisconnect(true);
    WiFi.mode(WIFI_STA);
    WiFi.begin(ss.c_str(), pw.c_str());
    for (int i = 0; i < 40 && WiFi.status() != WL_CONNECTED; i++) delay(500);
    ESP.restart();  // start over: either connected now, or back to CGM-Setup
  });

  if (WiFi.status() != WL_CONNECTED) {
    portal = true;
    WiFi.mode(WIFI_AP);
    WiFi.softAP("CGM-Setup");
    dns.start(53, "*", WiFi.softAPIP());
    server.onNotFound([]() { server.sendHeader("Location", "http://192.168.4.1/"); server.send(302); });
    show("Join WiFi network", "\"CGM-Setup\"", "then open", "192.168.4.1");
  }
  server.begin();
  nextTry = millis();
}

void loop() {
  server.handleClient();
  if (portal) { dns.processNextRequest(); return; }
  if ((int32_t)(millis() - nextTry) >= 0) {
    nextTry = millis() + 300000UL;
    install();
  }
}
