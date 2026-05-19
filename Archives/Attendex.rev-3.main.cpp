//v3

#include <HardwareSerial.h>
#include <WiFi.h>
#include <HTTPClient.h>
#include <Adafruit_Fingerprint.h>
#include <Wire.h>
#include <LiquidCrystal_I2C.h>
#include <WiFiUdp.h>
#include <NTPClient.h>
#include <time.h>

// ---------------- CONFIG ----------------
const char* ssid = "Neel's Device";
const char* password = "Miyuki@729";
String GOOGLE_SCRIPT_URL = "https://script.google.com/macros/s/AKfycbyopV7eASY0vKRrCj6aJ28AVIVFkw3zjEqSguAfJ-AyR7Q9FDfJPtxUZ307w3yiLN0-/exec";

// Fingerprint Sensor (UART2)
HardwareSerial fingerSerial(2); // RX2=16, TX2=17
Adafruit_Fingerprint finger = Adafruit_Fingerprint(&fingerSerial);

// SIM800L (UART1)
HardwareSerial sim800(1); // RX=27, TX=26
#define GSM_RESET 25

// LCD Display (16x2)
LiquidCrystal_I2C lcd(0x27, 16, 2);

// Buzzer
#define BUZZER_PIN 19

// NTP Client (for real-time clock)
WiFiUDP ntpUDP;
NTPClient timeClient(ntpUDP, "pool.ntp.org", 19800, 60000); // IST (+5:30) offset 19800 seconds, update every 60s

// Parent numbers: index = fingerID
String parentNumbers[] = {
  "",                 // 0 (unused)
  "+917769906969",    // 1 Neel
  "+919876543210",    // 2 Aarav
  "+917788990011"     // 3 Riya
};

// Timing & state
unsigned long lastNTPUpdateMs = 0;
unsigned long lastIdleDisplayUpdateMs = 0;
const unsigned long idleDisplayIntervalMs = 1000; // update every second (but only redraw when minute changes)

int lastDisplayedMinute = -1;

// ---------------- Helpers ----------------
String urlEncode(const String &str) {
  String encoded = "";
  char c;
  char hex[4];
  for (size_t i = 0; i < str.length(); i++) {
    c = str[i];
    if ( ('0' <= c && c <= '9') ||
         ('a' <= c && c <= 'z') ||
         ('A' <= c && c <= 'Z') ||
         c == '-' || c == '_' || c == '.' || c == '~' ) {
      encoded += c;
    } else {
      sprintf(hex, "%%%02X", (uint8_t)c);
      encoded += hex;
    }
  }
  return encoded;
}

void safePrintln(const String &s) {
  Serial.println(s);
}

// center text on 16-char line
void lcdPrintCentered(int row, const String &text) {
  int len = text.length();
  int start = 0;
  if (len < 16) start = (16 - len) / 2;
  lcd.setCursor(start, row);
  lcd.print(text);
  // clear rest of line if text shorter than last content
  for (int i = start + len; i < 16; ++i) lcd.print(' ');
}

// ---------------- WIFI ----------------
void connectWiFi() {
  lcd.clear();
  lcd.setCursor(0,0); lcd.print("WiFi Connecting");
  WiFi.mode(WIFI_STA);
  WiFi.begin(ssid, password);
  unsigned long start = millis();
  const unsigned long timeout = 15000; // 15s timeout

  while (WiFi.status() != WL_CONNECTED && millis() - start < timeout) {
    delay(200);
    Serial.print(".");
  }
  if (WiFi.status() == WL_CONNECTED) {
    lcd.clear();
    lcd.setCursor(0,0); lcd.print("WiFi Connected!");
    Serial.printf("\nConnected, IP: %s\n", WiFi.localIP().toString().c_str());
    delay(700);
    timeClient.begin();        // start NTP client
    timeClient.update();       // force initial update
  } else {
    lcd.clear();
    lcd.setCursor(0,0); lcd.print("WiFi Failed!");
    Serial.println("\nWiFi connect failed.");
    // keep trying in background; do not block forever here
  }
}

// ---------------- GOOGLE SHEET ----------------
void sendToGoogle(const String &name) {
  if (WiFi.status() != WL_CONNECTED) {
    Serial.println("→ Cannot log (no WiFi).");
    return;
  }
  HTTPClient http;
  String encodedName = urlEncode(name);
  String url = GOOGLE_SCRIPT_URL + "?name=" + encodedName;
  Serial.println("→ Logging to Sheet: " + url);
  http.begin(url);
  int httpCode = http.GET();
  if (httpCode > 0) {
    String payload = http.getString();
    Serial.printf("Google Response (%d): %s\n", httpCode, payload.c_str());
  } else {
    Serial.printf("Google: request failed, error: %s\n", http.errorToString(httpCode).c_str());
  }
  http.end();
}

// ---------------- GSM SMS ----------------
bool sendSMS(const String &number, const String &message, unsigned long timeoutMs = 8000) {
  Serial.println("→ Sending SMS to " + number);
  // Basic AT command sequence. Reading responses is better, but many SIM800L libraries exist.
  sim800.setTimeout(2000);
  sim800.println("AT");
  delay(200);
  sim800.println("AT+CMGF=1"); // Text mode
  delay(200);

  sim800.print("AT+CMGS=\"");
  sim800.print(number);
  sim800.println("\"");
  delay(200);
  sim800.print(message);
  delay(200);
  sim800.write(26); // Ctrl+Z
  unsigned long start = millis();
  String resp = "";
  while (millis() - start < timeoutMs) {
    if (sim800.available()) {
      char c = sim800.read();
      resp += c;
      // Serial.print(c); // uncomment for low-level debug
      if (resp.indexOf("OK") != -1 || resp.indexOf("ERROR") != -1) break;
    }
  }
  Serial.println("SMS response: " + resp);
  return resp.indexOf("OK") != -1;
}

// ---------------- LCD + BUZZER ----------------
void beep(int type) {
  if (type == 1) { digitalWrite(BUZZER_PIN, HIGH); delay(80); digitalWrite(BUZZER_PIN, LOW); }
  else if (type == 2) { digitalWrite(BUZZER_PIN, HIGH); delay(400); digitalWrite(BUZZER_PIN, LOW); }
  else if (type == 3) { for (int i=0;i<2;i++){ digitalWrite(BUZZER_PIN, HIGH); delay(120); digitalWrite(BUZZER_PIN, LOW); delay(80); } }
}

void showStatus(const String &line1, const String &line2, int beepType = 0) {
  lcd.clear();
  lcd.setCursor(0,0); lcd.print(line1); // line1 should fit 16 chars
  lcd.setCursor(0,1); lcd.print(line2);
  if (beepType) beep(beepType);
}

String getCurrentDateTime() {
  unsigned long epoch = timeClient.getEpochTime();
  struct tm timeinfo;
  time_t rawtime = (time_t)epoch;
  gmtime_r(&rawtime, &timeinfo);

  char buffer[25];
  snprintf(buffer, sizeof(buffer), "%02d/%02d/%04d %02d:%02d",
           timeinfo.tm_mday,
           timeinfo.tm_mon + 1,
           timeinfo.tm_year + 1900,
           timeinfo.tm_hour,
           timeinfo.tm_min);

  return String(buffer);
}

String getDayName() {
  const char *dayNames[] = {"SUNDAY","MONDAY","TUESDAY","WEDNESDAY","THURSDAY","FRIDAY","SATURDAY"};
  unsigned long epoch = timeClient.getEpochTime();
  struct tm timeinfo;
  time_t rawtime = (time_t)epoch;
  gmtime_r(&rawtime, &timeinfo);
  return String(dayNames[timeinfo.tm_wday]);
}


// ---------------- SETUP ----------------
uint8_t getFingerprintID();

void setup() {
  Serial.begin(115200);
  delay(100);

  fingerSerial.begin(57600, SERIAL_8N1, 16, 17);
  sim800.begin(9600, SERIAL_8N1, 27, 26);
  Wire.begin(); // I2C pins default (SDA=21, SCL=22 on many ESP32 devkits)

  pinMode(BUZZER_PIN, OUTPUT);
  pinMode(GSM_RESET, OUTPUT);
  digitalWrite(GSM_RESET, HIGH);

  lcd.init(); lcd.backlight();
  lcd.clear();
  lcd.setCursor(0,0); lcd.print("Attendex System");
  lcd.setCursor(0,1); lcd.print("Initializing...");
  delay(800);

  connectWiFi();

  // Fingerprint init
  finger.begin(57600);
  if (finger.verifyPassword()) {
    showStatus("Fingerprint", "Ready!", 1);
    Serial.println("Fingerprint sensor detected.");
  } else {
    showStatus("Fingerprint", "Not Found!", 3);
    Serial.println("Fingerprint sensor not found; halting.");
    while (1) delay(1000);
  }

  // Initialize SIM800L (best-effort)
  sim800.println("AT");
  delay(200);
  sim800.println("AT+CMGF=1");
  delay(200);

  showStatus("SIM800L Ready", "", 1);
  delay(700);

  showStatus("System Ready!", "", 1);
  delay(700);
  lcd.clear();

  // Ensure NTPClient has been started earlier in connectWiFi() if WiFi connected
  if (WiFi.status() == WL_CONNECTED) {
    timeClient.update();
    lastNTPUpdateMs = millis();
  }
}

// ---------------- LOOP ----------------
void loop() {
  // keep WiFi alive; reconnect if disconnected
  if (WiFi.status() != WL_CONNECTED) {
    static unsigned long lastWiFiCheck = 0;
    if (millis() - lastWiFiCheck > 5000) {
      lastWiFiCheck = millis();
      Serial.println("WiFi disconnected. Reconnecting...");
      connectWiFi();
    }
  } else {
    // Update NTP every 60s (timeClient internal does this too, but we keep local time sync)
    if (millis() - lastNTPUpdateMs > 60000) {
      if (timeClient.update()) {
        Serial.println("NTP updated.");
      } else {
        Serial.println("NTP failed to update.");
      }
      lastNTPUpdateMs = millis();
    }
  }

  // Idle display: show date/time and weekday when not busy
  if (millis() - lastIdleDisplayUpdateMs > idleDisplayIntervalMs) {
    lastIdleDisplayUpdateMs = millis();

    // get epoch (already includes offset we passed to NTPClient)
    unsigned long epoch = timeClient.getEpochTime();
    // Convert to tm struct using gmtime (since epoch already offset to IST)
    struct tm timeinfo;
    time_t rawtime = (time_t)epoch;
    gmtime_r(&rawtime, &timeinfo);

    int day = timeinfo.tm_mday;
    int month = timeinfo.tm_mon + 1;
    int year = timeinfo.tm_year + 1900;
    int hour = timeinfo.tm_hour;
    int minute = timeinfo.tm_min;
    int wday = timeinfo.tm_wday; // 0 = Sunday

    if (minute != lastDisplayedMinute) {
      lastDisplayedMinute = minute;

      char firstLine[17];
      snprintf(firstLine, sizeof(firstLine), "%02d/%02d/%04d %02d:%02d", day, month, year, hour, minute); // fits 16 chars

      const char *dayNames[] = {"SUNDAY","MONDAY","TUESDAY","WEDNESDAY","THURSDAY","FRIDAY","SATURDAY"};
      String secondLine = String("It's ") + dayNames[wday]; // e.g. "It's TUESDAY"

      lcd.setCursor(0,0); lcd.print(firstLine);
      lcdPrintCentered(1, secondLine);
    }
  }

  // Poll fingerprint - only proceed if finger present
  uint8_t res = finger.getImage();
  if (res == FINGERPRINT_OK) {
    // debounce small pause
    delay(50);
    showStatus("Finger Detected", "Processing...", 1);

    // convert image
    res = finger.image2Tz();
    if (res != FINGERPRINT_OK) {
      showStatus("Image Error", "Try Again", 3);
      delay(700);
    } else {
      res = finger.fingerFastSearch();
      if (res == FINGERPRINT_OK) {
        uint16_t fid = finger.fingerID;
        uint16_t confidence = finger.confidence;
        Serial.printf("✅ Fingerprint ID %d matched! Confidence: %d\n", fid, confidence);

        String name;
        switch (fid) {
          case 1: name = "Neel Indalkar"; break;
          case 2: name = "Aarav"; break;
          case 3: name = "Riya"; break;
          default: name = "Unknown";
        }

        // Show attendance success
        showStatus(name, "Marked Present!", 2);

        // Get formatted time for logs + SMS
        String dateTime = getCurrentDateTime();
        String dayName = getDayName();

        // Log to Google Sheets
        sendToGoogle(name);

        // Prepare SMS with timestamp
        if (fid < (sizeof(parentNumbers) / sizeof(parentNumbers[0])) && parentNumbers[fid].length() > 0) {
  String sms = name + " was marked present @ " + dateTime + " (" + dayName + ")";
  bool ok = sendSMS(parentNumbers[fid], sms);
  if (!ok) {
    Serial.println("SMS failed, retrying once...");
    delay(1000);
    sendSMS(parentNumbers[fid], sms, 10000);
  }
        } else {
          showStatus(name, "No Number Found", 3);
          Serial.println("No parent number for this ID.");
        }

        // Wait only 500 ms before returning to idle time display
        delay(500); 
        lcd.clear();

        // Display date & time again immediately
        lcd.setCursor(0, 0);
        lcd.print(dateTime);
        lcdPrintCentered(1, "It's " + dayName);

      } 
      else if (res == FINGERPRINT_NOTFOUND) {
        showStatus("Unrecognized", "Try Again!", 3);
        Serial.println("Fingerprint not found.");
        delay(500);
      } 
      else {
        showStatus("Scan Error", "Try Again", 3);
        Serial.printf("Fingerprint error: %d\n", res);
        delay(500);
      }
    }
  } 
  else if (res == FINGERPRINT_NOFINGER) {
    // no finger - continue idle
    // small non-blocking wait
  } 
  else {
    // other transient statuses - ignore or log
    // Serial.printf("finger.getImage returned %d\n", res);
  }

  // tiny yield to avoid watchdog triggers
  delay(50);
}
