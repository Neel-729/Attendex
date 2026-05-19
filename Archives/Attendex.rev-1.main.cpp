#include <HardwareSerial.h>
#include <WiFi.h>
#include <HTTPClient.h>
#include <Adafruit_Fingerprint.h>

// ---------- CONFIGURATION ----------
const char* ssid = "Neel's Device";
const char* password = "Miyuki@729";

// Your Google Apps Script web app URL
String GOOGLE_SCRIPT_URL = "https://script.google.com/macros/s/AKfycbyopV7eASY0vKRrCj6aJ28AVIVFkw3zjEqSguAfJ-AyR7Q9FDfJPtxUZ307w3yiLN0-/exec";

// ---------- FINGERPRINT SETUP ----------
HardwareSerial fingerSerial(2); // UART2 (GPIO 16 RX2, GPIO 17 TX2)
Adafruit_Fingerprint finger = Adafruit_Fingerprint(&fingerSerial);

// ---------- FUNCTIONS ----------
void connectWiFi() {
  WiFi.begin(ssid, password);
  Serial.print("Connecting to WiFi");
  while (WiFi.status() != WL_CONNECTED) {
    delay(500);
    Serial.print(".");
  }
  Serial.println("\nWiFi connected!");
  Serial.println(WiFi.localIP());
}

void sendToGoogle(String name) {
  if (WiFi.status() == WL_CONNECTED) {
    HTTPClient http;
    String url = GOOGLE_SCRIPT_URL + "?name=" + name;
    Serial.println("Sending to Google Sheet: " + url);
    http.begin(url);
    int httpCode = http.GET();
    String payload = http.getString();
    Serial.printf("Response (%d): %s\n", httpCode, payload.c_str());
    http.end();
  } else {
    Serial.println("WiFi not connected!");
  }
}

uint8_t getFingerprintID();

void setup() {
  Serial.begin(9600);
  connectWiFi();

  finger.begin(57600);
  if (finger.verifyPassword()) {
    Serial.println("Fingerprint sensor detected!");
  } else {
    Serial.println("Fingerprint sensor not found :(");
    while (1) delay(1);
  }

  
}

void loop() {
  getFingerprintID();
  delay(50);  // Small delay to avoid busy loop
}

// ---------- FINGERPRINT SCAN ----------
uint8_t getFingerprintID() {
  uint8_t p = finger.getImage();
  if (p != FINGERPRINT_OK) return p;

  p = finger.image2Tz();
  if (p != FINGERPRINT_OK) return p;

  p = finger.fingerFastSearch();
  if (p == FINGERPRINT_OK) {
    Serial.printf("✅ Fingerprint ID %d matched, Confidence: %d\n", finger.fingerID, finger.confidence);
    // You can map IDs to names:
    String name;
    switch (finger.fingerID) {
      case 1: name = "Neel"; break;
      case 2: name = "Aarav"; break;
      case 3: name = "Riya"; break;
      default: name = "Unknown"; break;
    }
    sendToGoogle(name);
  } else if (p == FINGERPRINT_NOTFOUND) {
    Serial.println("❌ Finger not recognized");
  }
  return p;
}
