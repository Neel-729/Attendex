v2

#include <HardwareSerial.h>
#include <WiFi.h>
#include <HTTPClient.h>
#include <Adafruit_Fingerprint.h>

// ---------------- CONFIG ----------------
const char* ssid = "Neel's Device";
const char* password = "Miyuki@729";

// Google Apps Script web app URL
String GOOGLE_SCRIPT_URL = "https://script.google.com/macros/s/AKfycbyopV7eASY0vKRrCj6aJ28AVIVFkw3zjEqSguAfJ-AyR7Q9FDfJPtxUZ307w3yiLN0-/exec";

// Fingerprint (UART2)
HardwareSerial fingerSerial(2); // RX2=16, TX2=17
Adafruit_Fingerprint finger = Adafruit_Fingerprint(&fingerSerial);

// SIM800L (UART1)
HardwareSerial sim800(1); // RX=27, TX=26
#define GSM_RESET 25

// Parent numbers (map to finger IDs)
String parentNumbers[] = {
  "",              // index 0 not used
  "+917769906969", // ID 1 -> Neel
  
};

// ---------------- WIFI ----------------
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

// ---------------- GOOGLE SHEET ----------------
void sendToGoogle(String name) {
  if (WiFi.status() == WL_CONNECTED) {
    HTTPClient http;
    String url = GOOGLE_SCRIPT_URL + "?name=" + name;
    Serial.println("→ Sending to Google Sheet: " + url);
    http.begin(url);
    int httpCode = http.GET();
    String payload = http.getString();
    Serial.printf("Response (%d): %s\n", httpCode, payload.c_str());
    http.end();
  } else {
    Serial.println("WiFi not connected!");
  }
}

// ---------------- GSM SMS ----------------
void sendSMS(String number, String message) {
  Serial.println("→ Sending SMS to " + number);
  sim800.println("AT");
  delay(1000);
  sim800.println("AT+CMGF=1"); // Text mode
  delay(1000);
  sim800.print("AT+CMGS=\"");
  sim800.print(number);
  sim800.println("\"");
  delay(1000);
  sim800.print(message);
  delay(500);
  sim800.write(26); // Ctrl+Z to send
  delay(3000);
  Serial.println("SMS Sent!");
}

// ---------------- SETUP ----------------
uint8_t getFingerprintID(); // forward declaration

void setup() {
  Serial.begin(9600);
  fingerSerial.begin(57600, SERIAL_8N1, 16, 17);
  sim800.begin(9600, SERIAL_8N1, 27, 26);

  pinMode(GSM_RESET, OUTPUT);
  digitalWrite(GSM_RESET, HIGH);

  connectWiFi();

  finger.begin(57600);
  if (finger.verifyPassword()) {
    Serial.println("✅ Fingerprint sensor detected!");
  } else {
    Serial.println("❌ Fingerprint sensor not found!");
    while (1) delay(1);
  }

  Serial.println("SIM800L Initialized...");
  sim800.println("AT");
  delay(1000);
  sim800.println("AT+CMGF=1"); // set text mode
  delay(1000);
}

// ---------------- LOOP ----------------
void loop() {
  getFingerprintID();
  delay(100);
}

// ---------------- FINGERPRINT LOGIC ----------------
uint8_t getFingerprintID() {
  uint8_t p = finger.getImage();
  if (p != FINGERPRINT_OK) return p;

  p = finger.image2Tz();
  if (p != FINGERPRINT_OK) return p;

  p = finger.fingerFastSearch();
  if (p == FINGERPRINT_OK) {
    Serial.printf("✅ Fingerprint ID %d matched! Confidence: %d\n", finger.fingerID, finger.confidence);

    String name;
    switch (finger.fingerID) {
      case 1: name = "Neel"; break;
      case 2: name = "Aarav"; break;
      case 3: name = "Riya"; break;
      default: name = "Unknown"; break;
    }

    // Step 1: Log to Google Sheet
    sendToGoogle(name);

    // Step 2: Send SMS to parent
    if (finger.fingerID < (sizeof(parentNumbers) / sizeof(parentNumbers[0]))) {
      String sms = "Attendance marked for " + name + ".";
      sendSMS(parentNumbers[finger.fingerID], sms);
    } else {
      Serial.println("⚠️ No number mapped for this ID.");
    }
  } else if (p == FINGERPRINT_NOTFOUND) {
    Serial.println("❌ Finger not recognized");
  }
  return p;
}
