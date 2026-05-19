// Attendex: Fingerprint-based Attendance System with SMS & Google Sheets Logging Rev-4
// Main code file: src/main.cpp
// Uses ESP32, R307s Fingerprint Sensor, SIM800L GSM Module, 16x2 I2C LCD


#include <HardwareSerial.h>
#include <WiFi.h>
#include <HTTPClient.h>
#include <Adafruit_Fingerprint.h>
#include <Wire.h>
#include <LiquidCrystal_I2C.h>
#include <WiFiUdp.h>
#include <NTPClient.h>
#include <time.h>
#include <SPIFFS.h>

// ---------------- CONFIG --------------------------------------------------------------------------------------------------------------------------
const char* ssid = "Neel's Device";
const char* password = "Miyuki@729";
const String GOOGLE_SCRIPT_URL = "https://script.google.com/macros/s/AKfycbyopV7eASY0vKRrCj6aJ28AVIVFkw3zjEqSguAfJ-AyR7Q9FDfJPtxUZ307w3yiLN0-/exec";

HardwareSerial fingerSerial(2);   // RX2=16, TX2=17
Adafruit_Fingerprint finger = Adafruit_Fingerprint(&fingerSerial);

HardwareSerial sim800(1);        // RX=27, TX=26
#define GSM_RESET 25

LiquidCrystal_I2C lcd(0x27, 16, 2);

#define BUZZER_PIN 19

WiFiUDP ntpUDP;
NTPClient timeClient(ntpUDP, "pool.ntp.org", 19800, 60000); // IST offset 19800s, update every 60s

// Parent numbers: index = fingerID
String parentNumbers[] = {
  "",                 // 0 (unused)
  "+917769906969",    // 1 Neel
  "+919960373277",    // 2 Subhan
  "+917499713565",     // 3 Nandish
};

// SPIFFS files
const char *OFFLINE_LOG_FILE = "/offline.txt";   // attendance entries to upload to Google Sheets
const char *SMS_QUEUE_FILE   = "/sms_queue.txt"; // SMS messages to retry

// Timers & state
unsigned long lastNTPUpdateMs = 0;
unsigned long lastIdleUpdateMs = 0;
const unsigned long IDLE_UPDATE_INTERVAL_MS = 1000; // check every second, redraw only on minute change
int lastDisplayedMinute = -1;

unsigned long lastOfflineSyncMs = 0;
const unsigned long OFFLINE_SYNC_INTERVAL_MS = 30 * 1000UL; // try sync every 30s

unsigned long lastGsmCheckMs = 0;
const unsigned long GSM_CHECK_INTERVAL_MS = 60 * 1000UL; // check GSM every 60s


// ---------------- Setup & Forward Declarations --------------------------------------------------------------------------------------------------------------------------
uint8_t getFingerprintID();
void initSPIFFS();
void connectWiFi();
void showStatus(const String &line1, const String &line2, int beepType = 0);
String getCurrentDateTime();     // "DD/MM/YYYY HH:MM"
String getDayName();             // "SUNDAY"
void lcdPrintCentered(int row, const String &text);
String urlEncode(const String &str);
bool sendToGoogle(const String &name, const String &timestamp, const String &day);
void saveOfflineLog(const String &id, const String &name, const String &timestamp, const String &day);
void syncOffline();
bool checkGSM();
bool sendSMSNow(const String &number, const String &message, unsigned long timeoutMs = 10000);
void queueSMS(const String &number, const String &message);
void processSMSQueue();
void beep(int type);
void serialMenu();

void setup() {
  Serial.begin(115200);
  delay(100);

  // Serials
  fingerSerial.begin(57600, SERIAL_8N1, 16, 17);
  sim800.begin(9600, SERIAL_8N1, 27, 26);

  // I2C & LCD
  Wire.begin(); // SDA=21, SCL=22 default on many ESP32 devkits
  lcd.init(); lcd.backlight();

  // Pins
  pinMode(BUZZER_PIN, OUTPUT);
  pinMode(GSM_RESET, OUTPUT);
  digitalWrite(GSM_RESET, HIGH);

  // UI boot
  lcd.clear();
  lcd.setCursor(0,0); lcd.print("Attendex System");
  lcd.setCursor(0,1); lcd.print("Initializing...");
  delay(800);

  // Storage
  initSPIFFS();

  // WiFi & NTP
  connectWiFi();

  // Fingerprint init
  finger.begin(57600);
  if (finger.verifyPassword()) {
    showStatus("Fingerprint", "Ready!", 1);
    Serial.println("Fingerprint sensor OK");
  } else {
    showStatus("Fingerprint", "Not Found!", 3);
    Serial.println("Fingerprint not found - halting.");
    while (1) delay(1000);
  }

  // SIM800 basic init
  sim800.println("AT");
  delay(200);
  sim800.println("AT+CMGF=1");
  delay(200);

  // Display ready
  showStatus("System Ready!", "", 1);
  delay(700);
  lcd.clear();

  // NTP initial update (if wifi connected)
  if (WiFi.status() == WL_CONNECTED) {
    timeClient.update();
    lastNTPUpdateMs = millis();
  }

  Serial.println("\n--- Attendex Fingerprint Menu ---");
  Serial.println("E = Enroll Fingerprint");
  Serial.println("D = Delete Fingerprint");
  Serial.println("L = List stored fingerprints");
  Serial.println("H = Help");
  Serial.println("---------------------------------");

}


// ---------------- Main Loop --------------------------------------------------------------------------------------------------------------------------
void loop() {

  // Serial menu for enroll/delete
  serialMenu();

  // Maintain WiFi (non-blocking reconnect attempts)
  static unsigned long lastWiFiTry = 0;
  if (WiFi.status() != WL_CONNECTED) {
    if (millis() - lastWiFiTry > 5000) {
      lastWiFiTry = millis();
      Serial.println("WiFi disconnected - trying...");
      connectWiFi();
    }
  } else {
    // refresh NTP every 60s
    if (millis() - lastNTPUpdateMs > 60000) {
      if (timeClient.update()) Serial.println("NTP updated");
      lastNTPUpdateMs = millis();
    }
  }

  // Idle display: update every second but redraw only when minute changes
  if (millis() - lastIdleUpdateMs > IDLE_UPDATE_INTERVAL_MS) {
    lastIdleUpdateMs = millis();
    unsigned long epoch = timeClient.getEpochTime();
    struct tm timeinfo;
    time_t rawtime = (time_t)epoch;
    gmtime_r(&rawtime, &timeinfo);
    int minute = timeinfo.tm_min;
    if (minute != lastDisplayedMinute) {
      lastDisplayedMinute = minute;
      String dateTime = getCurrentDateTime();
      String dayName = getDayName();
      lcd.clear(); // clear before showing date/time as requested
      lcd.setCursor(0,0); lcd.print(dateTime);
      lcdPrintCentered(1, "It's " + dayName);
    }
  }

  // Periodic offline sync (upload logs & resend SMS)
  if (millis() - lastOfflineSyncMs > OFFLINE_SYNC_INTERVAL_MS) {
    lastOfflineSyncMs = millis();
    syncOffline();       // attempts to upload offline Google logs
    processSMSQueue();   // attempts to resend queued SMS
  }

  // Periodic GSM basic check (log to serial)
  if (millis() - lastGsmCheckMs > GSM_CHECK_INTERVAL_MS) {
    lastGsmCheckMs = millis();
    bool gsmOk = checkGSM();
    Serial.printf("GSM check: %s\n", gsmOk ? "OK" : "FAIL");
  }

  // Fingerprint polling (non-blocking style)
  uint8_t res = finger.getImage();
  if (res == FINGERPRINT_OK) {
    // slight debounce
    delay(50);
    showStatus("Finger Detected", "Processing...", 1);

    res = finger.image2Tz();
    if (res != FINGERPRINT_OK) {
      showStatus("Image Error", "Try Again", 3);
      delay(500);
    } else {
      res = finger.fingerFastSearch();
      if (res == FINGERPRINT_OK) {
        uint16_t fid = finger.fingerID;
        uint16_t confidence = finger.confidence;
        Serial.printf("Matched ID=%u (conf=%u)\n", fid, confidence);

        String name;
        switch (fid) {
          case 1: name = "Neel Indalkar"; break;
          case 2: name = "Subhan Natraj"; break;
          case 3: name = "Nandish Agarawal"; break;
          case 4: name = "Hridhank"; break;
          case 5: name = "Aditya"; break;
          case 7: name = "Salman"; break;
          case 8: name = "Dake"; break;
          case 9: name = "Principal Ma'am"; break;
          case 10: name = "Mr. Ardeshir"; break;
          case 11: name = "Harshal"; break;
          case 12: name = "Ammara"; break;
          case 13: name = "Faiza"; break;
          case 14: name = "Kanak"; break;
          case 15: name = "Sarthak"; break;
          case 16: name = "Shumaiza"; break;
          case 17: name = "om"; break;
          case 18: name = "Mr. Khade"; break;
          case 19: name = "Shaurya "; break;
          case 20: name = "Ritvik"; break;
          case 21: name = "Shourya"; break;
          case 22: name = "Tejasvini"; break;
          case 23: name = "Sanyukta"; break;
          case 24: name = "Misbah"; break;
          case 25: name = "Krisha"; break;
          case 26: name = "Sakshi"; break;
          case 27: name = "Padma Mam"; break;

          default: name = "Unknown"; break;
        }
        
        showStatus("Good Afternoon", name, 2);
        delay(500);
        showStatus("You were", "Marked Present!", 2);

        // Prepare timestamp + day
        String timestamp = getCurrentDateTime();
        String dayName = getDayName();

        // Try log to Google; if fails, save offline
        bool logged = sendToGoogle(name, timestamp, dayName);
        if (!logged) {
          saveOfflineLog(String(fid), name, timestamp, dayName);
        }

        // Prepare SMS
        if (fid < (sizeof(parentNumbers) / sizeof(parentNumbers[0])) && parentNumbers[fid].length() > 0) {
          String sms = name + " was marked present " + timestamp + " (" + dayName + ")";
          // Check GSM health; if OK send now, else queue
          if (checkGSM()) {
            bool sent = sendSMSNow(parentNumbers[fid], sms);
            if (!sent) { 
              Serial.println("SMS send failed -> queueing");
              queueSMS(parentNumbers[fid], sms);
            }
          } else {
            Serial.println("GSM not OK -> queue SMS");
            queueSMS(parentNumbers[fid], sms);
          }
        } else {
          showStatus(name, "No Number Found", 3);
          Serial.println("No parent number for this ID.");
        }

        // After 500 ms clear and show date/time immediately (clear first)
        delay(500);
        String dateTime = getCurrentDateTime();
        String dayName2  = getDayName();
        lcd.clear();
        lcd.setCursor(0,0); lcd.print(dateTime);
        lcdPrintCentered(1, "It's " + dayName2);

        // short pause to allow user to see the confirmation
        delay(300);
      } else if (res == FINGERPRINT_NOTFOUND) {
        showStatus("Unrecognized", "Try Again!", 3);
        Serial.println("Fingerprint not found");
        delay(400);
      } else {
        showStatus("Scan Error", "Try Again", 3);
        Serial.printf("Fingerprint error: %d\n", res);
        delay(400);
      }
    }
  } else {
    // no finger or transient statuses; do nothing
  }

  // Slight yield to keep CPU cooperative
  delay(20);
}


// ---------------- ALL FUNCTIONS BELOW (moved after loop) --------------------------------------------------------------------------------------------------------------------------

// Initialize SPIFFS
void initSPIFFS() {
  if (!SPIFFS.begin(true)) {
    Serial.println("SPIFFS Mount Failed");
  } else {
    Serial.println("SPIFFS mounted");
  }
}


// WiFi connect (non-blocking attempts handled in loop)
void connectWiFi() {
  lcd.clear();
  lcd.setCursor(0,0); lcd.print("WiFi Connecting");
  WiFi.mode(WIFI_STA);
  WiFi.begin(ssid, password);

  unsigned long start = millis();
  const unsigned long timeout = 15000;
  while (WiFi.status() != WL_CONNECTED && millis() - start < timeout) {
    delay(200);
    Serial.print(".");
  }

  if (WiFi.status() == WL_CONNECTED) {
    lcd.clear();
    lcd.setCursor(0,0); lcd.print("WiFi Connected!");
    Serial.printf("\nConnected, IP: %s\n", WiFi.localIP().toString().c_str());
    delay(500);
    timeClient.begin();
    timeClient.update();
    lastNTPUpdateMs = millis();
  } else {
    lcd.clear();
    lcd.setCursor(0,0); lcd.print("WiFi Failed!");
    Serial.println("\nWiFi connect failed");
  }
}


// Simple beep patterns
void beep(int type) {
  if (type == 1) { digitalWrite(BUZZER_PIN, HIGH); delay(80); digitalWrite(BUZZER_PIN, LOW); }
  else if (type == 2) { digitalWrite(BUZZER_PIN, HIGH); delay(400); digitalWrite(BUZZER_PIN, LOW); }
  else if (type == 3) { for (int i=0;i<2;i++){ digitalWrite(BUZZER_PIN, HIGH); delay(120); digitalWrite(BUZZER_PIN, LOW); delay(80); } }
}


// Show status on LCD and optionally beep
void showStatus(const String &line1, const String &line2, int beepType) {
  lcd.clear();
  lcd.setCursor(0,0); lcd.print(line1);
  lcd.setCursor(0,1); lcd.print(line2);
  if (beepType) beep(beepType);
}


// Center text on 16-char line
void lcdPrintCentered(int row, const String &text) {
  int len = text.length();
  int start = 0;
  if (len < 16) start = (16 - len) / 2;
  lcd.setCursor(start, row);
  lcd.print(text);
  for (int i = start + len; i < 16; ++i) lcd.print(' ');
}


// Return "DD/MM/YYYY HH:MM"
String getCurrentDateTime() {
  unsigned long epoch = timeClient.getEpochTime();
  struct tm timeinfo;
  time_t rawtime = (time_t)epoch;
  gmtime_r(&rawtime, &timeinfo);
  char buf[25];
  snprintf(buf, sizeof(buf), "%02d/%02d/%04d %02d:%02d",
           timeinfo.tm_mday,
           timeinfo.tm_mon + 1,
           timeinfo.tm_year + 1900,
           timeinfo.tm_hour,
           timeinfo.tm_min);
  return String(buf);
}


// Return uppercase day name like "SUNDAY"
String getDayName() {
  const char *dayNames[] = {"SUNDAY","MONDAY","TUESDAY","WEDNESDAY","THURSDAY","FRIDAY","SATURDAY"};
  unsigned long epoch = timeClient.getEpochTime();
  struct tm timeinfo;
  time_t rawtime = (time_t)epoch;
  gmtime_r(&rawtime, &timeinfo);
  return String(dayNames[timeinfo.tm_wday]);
}


// URL-encode (for GET parameters)
String urlEncode(const String &str) {
  String encoded = "";
  char hex[4];
  for (size_t i = 0; i < str.length(); i++) {
    char c = str[i];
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


// Send to Google - returns true if HTTP 200-399
bool sendToGoogle(const String &name, const String &timestamp, const String &day) {
  if (WiFi.status() != WL_CONNECTED) {
    Serial.println("No WiFi, cannot send to Google");
    return false;
  }
  HTTPClient http;
  String url = GOOGLE_SCRIPT_URL + "?name=" + urlEncode(name) + "&time=" + urlEncode(timestamp) + "&day=" + urlEncode(day);
  Serial.println("Logging to Google: " + url);
  http.begin(url);
  int code = http.GET();
  if (code > 0 && code >= 200 && code < 400) {
    String payload = http.getString();
    Serial.printf("Google OK (%d): %s\n", code, payload.c_str());
    http.end();
    return true;
  } else {
    Serial.printf("Google failed (%d) - %s\n", code, http.errorToString(code).c_str());
    http.end();
    return false;
  }
}


// Append attendance entry to SPIFFS offline file
void saveOfflineLog(const String &id, const String &name, const String &timestamp, const String &day) {
  File f = SPIFFS.open(OFFLINE_LOG_FILE, FILE_APPEND);
  if (!f) {
    Serial.println("Failed to open offline log file");
    return;
  }
  String line = id + "," + name + "," + timestamp + "," + day;
  f.println(line);
  f.close();
  Serial.println("Saved offline log: " + line);
}


// Try to upload all lines from offline log file to Google; stop on first failure
void syncOffline() {
  if (WiFi.status() != WL_CONNECTED) return;
  if (!SPIFFS.exists(OFFLINE_LOG_FILE)) return;

  File f = SPIFFS.open(OFFLINE_LOG_FILE, FILE_READ);
  if (!f) return;

  std::vector<String> lines;
  while (f.available()) {
    String line = f.readStringUntil('\n');
    line.trim();
    if (line.length() > 3) lines.push_back(line);
  }
  f.close();

  if (lines.empty()) {
    SPIFFS.remove(OFFLINE_LOG_FILE); // cleanup empty file
    return;
  }

  Serial.printf("Attempting sync of %u offline logs\n", (unsigned)lines.size());
  for (String &entry : lines) {
    // parse CSV: id,name,timestamp,day
    int p1 = entry.indexOf(',');
    int p2 = entry.indexOf(',', p1 + 1);
    int p3 = entry.indexOf(',', p2 + 1);
    if (p1 < 0 || p2 < 0 || p3 < 0) continue;

    String id = entry.substring(0, p1);
    String name = entry.substring(p1 + 1, p2);
    String timestamp = entry.substring(p2 + 1, p3);
    String day = entry.substring(p3 + 1);

    bool ok = sendToGoogle(name, timestamp, day);
    if (!ok) {
      Serial.println("Sync failed - will retry later");
      return; // keep file intact for next attempt
    }
  }

  // all entries uploaded; remove file
  SPIFFS.remove(OFFLINE_LOG_FILE);
  Serial.println("Offline logs synced and cleared");
}


// Basic GSM checks: responsiveness, SIM ready, signal strength, network registration
bool checkGSM() {
  // quick AT ping
  sim800.setTimeout(1000);
  sim800.println("AT");
  if (!sim800.find("OK")) {
    Serial.println("SIM800L not responding");
    return false;
  }

  // SIM ready?
  sim800.println("AT+CPIN?");
  if (sim800.find("READY")) {
    // ok
  } else {
    Serial.println("SIM not ready or locked");
    return false;
  }

  // signal strength
  sim800.println("AT+CSQ");
  String csqResp = "";
  unsigned long tstart = millis();
  while (millis() - tstart < 1000) {
    if (sim800.available()) csqResp += (char)sim800.read();
  }
  int idx = csqResp.indexOf("+CSQ:");
  if (idx != -1) {
    int comma = csqResp.indexOf(',', idx);
    if (comma != -1) {
      String rssiStr = csqResp.substring(idx + 5, comma);
      int rssi = rssiStr.toInt();
      // rssi ranges 0..31, 99=unknown. Consider acceptable >= 8
      if (rssi == 99 || rssi < 8) {
        Serial.printf("Weak signal CSQ=%d\n", rssi);
        return false;
      }
    }
  } else {
    Serial.println("CSQ not found");
  }

  // network registration
  sim800.println("AT+CREG?");
  String regResp = "";
  tstart = millis();
  while (millis() - tstart < 1000) {
    if (sim800.available()) regResp += (char)sim800.read();
  }
  if (regResp.indexOf("0,1") == -1 && regResp.indexOf("0,5") == -1 && regResp.indexOf("1,1") == -1 && regResp.indexOf("1,5") == -1) {
    Serial.println("Not registered to network: " + regResp);
    return false;
  }

  return true;
}


// Send SMS synchronously, returns true when "OK" received
bool sendSMSNow(const String &number, const String &message, unsigned long timeoutMs) {
  sim800.setTimeout(2000);
  sim800.println("AT");
  delay(100);
  sim800.println("AT+CMGF=1"); 
  delay(100);

  sim800.print("AT+CMGS=\"");
  sim800.print(number);
  sim800.println("\"");
  delay(200);
  sim800.print(message);
  delay(200);
  sim800.write(26); 

  unsigned long start = millis();
  String resp = "";
  while (millis() - start < timeoutMs) {
    while (sim800.available()) {
      char c = sim800.read();
      resp += c;
    }
    if (resp.indexOf("OK") != -1) break;
    if (resp.indexOf("ERROR") != -1) break;
  }
  Serial.println("SMS send response: " + resp);
  return resp.indexOf("OK") != -1;
}


// Append SMS to queue file
void queueSMS(const String &number, const String &message) {
  File f = SPIFFS.open(SMS_QUEUE_FILE, FILE_APPEND);
  if (!f) {
    Serial.println("Failed to open SMS queue file");
    return;
  }
  // store as: number|message
  String line = number + "|" + message;
  f.println(line);
  f.close();
  Serial.println("Queued SMS: " + number + " -> " + message);
}


// Attempt to process queued SMS file (send all then clear), stop if GSM or HTTP fail
void processSMSQueue() {
  if (!SPIFFS.exists(SMS_QUEUE_FILE)) return;
  if (!checkGSM()) {
    Serial.println("GSM not ready - will not process SMS queue now");
    return;
  }

  File f = SPIFFS.open(SMS_QUEUE_FILE, FILE_READ);
  if (!f) return;

  std::vector<String> lines;
  while (f.available()) {
    String l = f.readStringUntil('\n');
    l.trim();
    if (l.length() > 3) lines.push_back(l);
  }
  f.close();

  if (lines.empty()) {
    SPIFFS.remove(SMS_QUEUE_FILE);
    return;
  }

  Serial.printf("Attempting to resend %u queued SMS\n", (unsigned)lines.size());
  for (String &entry : lines) {
    int sep = entry.indexOf('|');
    if (sep <= 0) continue;
    String number = entry.substring(0, sep);
    String message = entry.substring(sep + 1);
    bool ok = sendSMSNow(number, message, 12000);
    if (!ok) {
      Serial.println("Failed to send queued SMS - leaving queue intact");
      return; // abort and keep file for next attempt
    }
  }

  // If all sent, remove queue file
  SPIFFS.remove(SMS_QUEUE_FILE);
  Serial.println("All queued SMS sent and queue cleared");
}


// Fingerprint helper (not used separately here but kept for completeness)
uint8_t getFingerprintID() {
  uint8_t p = finger.getImage();
  if (p == FINGERPRINT_NOFINGER) return p;
  if (p == FINGERPRINT_OK) {
    p = finger.image2Tz();
    if (p != FINGERPRINT_OK) return p;
    p = finger.fingerFastSearch();
    return p;
  }
  return p;
}


// ---------------- Fingerprint ENROLL + DELETE over Serial -----------------------
void enrollFingerprint() {
  Serial.println("\n=== ENROLL FINGERPRINT ===");
  Serial.println("Enter ID (1-127) to enroll:");
  while (!Serial.available());
  int id = Serial.parseInt();
  if (id <= 0) {
    Serial.println("Invalid ID");
    return;
  }
  Serial.print("Enrolling ID #"); Serial.println(id);

  // Step 1 - Wait for finger
  Serial.println("Place finger");
  while (finger.getImage() != FINGERPRINT_OK);

  if (finger.image2Tz(1) != FINGERPRINT_OK) {
    Serial.println("Error converting image");
    return;
  }
  Serial.println("Remove finger");
  delay(1500);

  // Step 2 - Second scan
  Serial.println("Place same finger again");
  while (finger.getImage() != FINGERPRINT_OK);

  if (finger.image2Tz(2) != FINGERPRINT_OK) {
    Serial.println("Error converting second image");
    return;
  }

  // Step 3 - Create model
  if (finger.createModel() == FINGERPRINT_OK) {
    Serial.println("Prints matched!");
  } else {
    Serial.println("Fingerprints did NOT match");
    return;
  }

  // Step 4 - Store model
  if (finger.storeModel(id) == FINGERPRINT_OK) {
    Serial.println("Stored successfully!");
  } else {
    Serial.println("Error storing fingerprint");
  }
}

void deleteFingerprint() {
  Serial.println("\n=== DELETE FINGERPRINT ===");
  Serial.println("Enter ID to delete:");
  while (!Serial.available());
  int id = Serial.parseInt();
  
  if (id <= 0) {
    Serial.println("Invalid ID");
    return;
  }

  if (finger.deleteModel(id) == FINGERPRINT_OK) {
    Serial.print("Deleted ID #");
    Serial.println(id);
  } else {
    Serial.println("Delete failed!");
  }
}

void serialMenu() {
  if (!Serial.available()) return;
  char cmd = Serial.read();

  if (cmd == 'e' || cmd == 'E') {
    enrollFingerprint();
  }
  else if (cmd == 'd' || cmd == 'D') {
    deleteFingerprint();
  }
  else if (cmd == 'l' || cmd == 'L') {
    Serial.println("\n=== FINGERPRINT TEMPLATE LIST ===");
    finger.getTemplateCount();
    Serial.print("Stored templates: ");
    Serial.println(finger.templateCount);
  }
  else if (cmd == 'h' || cmd == 'H') {
    Serial.println("\n--- Attendex Fingerprint Menu ---");
    Serial.println("E = Enroll Fingerprint");
    Serial.println("D = Delete Fingerprint");
    Serial.println("L = List stored fingerprints");
    Serial.println("H = Help");
    Serial.println("---------------------------------");
  }
}
