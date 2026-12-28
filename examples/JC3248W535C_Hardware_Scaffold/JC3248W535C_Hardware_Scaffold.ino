#include <Arduino.h>
#include <Arduino_GFX_Library.h>
#include <lvgl.h>
#include <NimBLEDevice.h>
#include <Preferences.h>
#include <ESP_I2S.h>
#include <SD_MMC.h>
#include <WebServer.h>
#include <WiFi.h>
#include <Wire.h>
#include <esp_heap_caps.h>
#include <esp_system.h>
#include <cstring>
#include <math.h>
#include <time.h>

namespace BoardPins {
constexpr int8_t backlight = 1;
constexpr int8_t batterySense = 5;

constexpr int8_t touchSda = 4;
constexpr int8_t touchScl = 8;

constexpr int8_t lcdCs = 45;
constexpr int8_t lcdSck = 47;
constexpr int8_t lcdD0 = 21;
constexpr int8_t lcdD1 = 48;
constexpr int8_t lcdD2 = 40;
constexpr int8_t lcdD3 = 39;

constexpr int8_t sdCmd = 11;
constexpr int8_t sdClk = 12;
constexpr int8_t sdD0 = 13;

constexpr int8_t speakerBclk = 42;
constexpr int8_t speakerLrclk = 2;
constexpr int8_t speakerData = 41;
} // namespace BoardPins

namespace {
constexpr uint8_t touchAddress = 0x3B;
constexpr uint16_t panelWidth = 320;
constexpr uint16_t panelHeight = 480;
constexpr uint16_t screenWidth = panelHeight;
constexpr uint16_t screenHeight = panelWidth;
constexpr uint32_t qspiFrequency = 32000000UL;
constexpr uint32_t sdFrequencyKhz = 20000;
constexpr uint32_t wifiRetryIntervalMs = 30000;
constexpr uint32_t wifiConnectTimeoutMs = 30000;
constexpr uint32_t blePairingWindowMs = 120000;
constexpr uint32_t audioSampleRate = 16000;
constexpr char bleName[] = "JC3248W535C-Scaffold";

constexpr uint8_t touchCommand[] = {0xB5, 0xAB, 0xA5, 0x5A, 0x00, 0x00, 0x00, 0x08, 0x00, 0x00, 0x00};
constexpr size_t maxWifiNetworks = 12;
constexpr size_t wifiSsidMaxLength = 32;
constexpr size_t wifiPasswordMaxLength = 64;
constexpr size_t lvglBufferLines = 32;
constexpr size_t audioFramesPerBlock = 128;
constexpr float twoPi = 6.28318530718f;
constexpr float speakerTestFrequencyHz = 440.0f;
constexpr float speakerTestAmplitude = 1400.0f;

struct WifiCredentialRecord {
  char ssid[wifiSsidMaxLength + 1];
  char password[wifiPasswordMaxLength + 1];
};

Arduino_GFX *displayPanel = nullptr;
uint16_t *displayFrame = nullptr;
I2SClass audioOut;
WebServer webServer(80);
Preferences wifiPreferences;

bool displayReady = false;
bool touchReady = false;
bool uiReady = false;
bool sdReady = false;
bool wifiConfigured = false;
bool wifiStoreReady = false;
bool webServerReady = false;
bool timeConfigured = false;
bool audioReady = false;
bool speakerTestActive = false;
bool wifiScanActive = false;
bool wifiConnectActive = false;
bool wifiConnectIsManual = false;
bool bleInitialized = false;
bool blePairingWindowActive = false;
volatile bool bleClientConnected = false;
volatile bool bleRestartAdvertising = false;
volatile bool bleAuthResultPending = false;
volatile bool bleAuthResultSuccess = false;

uint32_t blePairingPasskey = 0;
uint32_t blePairingDeadline = 0;
uint32_t wifiConnectDeadline = 0;
uint32_t lastWifiRetry = 0;
uint32_t lastLvTick = 0;
float audioPhase = 0.0f;
uint8_t wifiNetworkCount = 0;
wl_status_t lastWifiStatus = WL_IDLE_STATUS;
char scannedSsids[maxWifiNetworks][wifiSsidMaxLength + 1] = {};
char selectedSsid[wifiSsidMaxLength + 1] = {};
WifiCredentialRecord pendingWifiCredentials = {};

lv_display_t *lvDisplay = nullptr;
lv_indev_t *touchInput = nullptr;
lv_obj_t *wifiScreen = nullptr;
lv_obj_t *credentialsScreen = nullptr;
lv_obj_t *pairingScreen = nullptr;
lv_obj_t *networkList = nullptr;
lv_obj_t *wifiStatusLabel = nullptr;
lv_obj_t *credentialsStatusLabel = nullptr;
lv_obj_t *pairingStatusLabel = nullptr;
lv_obj_t *pairingPasskeyLabel = nullptr;
lv_obj_t *pairingTimerLabel = nullptr;
lv_obj_t *passwordField = nullptr;
lv_obj_t *selectedNetworkLabel = nullptr;
lv_obj_t *scanButton = nullptr;
lv_obj_t *pairingButton = nullptr;

NimBLEServer *bleServer = nullptr;
NimBLEAdvertising *bleAdvertising = nullptr;

void serviceWifiProvisioning();
void serviceBlePairing();
bool startBlePairing();
void stopBlePairing(const char *status);
void beginWifiConnection();
void startWifiScan();
bool readTouch(uint16_t &x, uint16_t &y);

void displayFlush(lv_display_t *display, const lv_area_t *area, uint8_t *pixels) {
  if (displayPanel != nullptr && displayFrame != nullptr) {
    const uint16_t *source = reinterpret_cast<const uint16_t *>(pixels);
    for (int32_t y = area->y1; y <= area->y2; ++y) {
      for (int32_t x = area->x1; x <= area->x2; ++x) {
        displayFrame[x * panelWidth + (panelWidth - 1 - y)] = *source++;
      }
    }
    // The QSPI panel requires a complete frame rather than partial row updates.
    if (lv_display_flush_is_last(display)) {
      displayPanel->draw16bitRGBBitmap(0, 0, displayFrame, panelWidth, panelHeight);
    }
  }
  lv_display_flush_ready(display);
}

void touchRead(lv_indev_t *, lv_indev_data_t *data) {
  uint16_t x = 0;
  uint16_t y = 0;
  if (!readTouch(x, y)) {
    data->state = LV_INDEV_STATE_RELEASED;
    return;
  }

  data->point.x = y;
  data->point.y = panelWidth - 1 - x;
  data->state = LV_INDEV_STATE_PRESSED;
}

lv_obj_t *createLabel(lv_obj_t *parent, int x, int y, int width, int height, const char *text) {
  lv_obj_t *label = lv_label_create(parent);
  lv_obj_set_pos(label, x, y);
  lv_obj_set_size(label, width, height);
  lv_label_set_text(label, text);
  lv_obj_set_style_text_color(label, lv_color_hex(0xF2F4F8), 0);
  return label;
}

lv_obj_t *createButton(lv_obj_t *parent, int x, int y, int width, int height, const char *text,
                       lv_event_cb_t callback) {
  lv_obj_t *button = lv_button_create(parent);
  lv_obj_set_pos(button, x, y);
  lv_obj_set_size(button, width, height);
  lv_obj_add_event_cb(button, callback, LV_EVENT_CLICKED, nullptr);
  lv_obj_t *label = lv_label_create(button);
  lv_label_set_text(label, text);
  lv_obj_center(label);
  return button;
}

void setStatus(lv_obj_t *label, const char *text) {
  if (label != nullptr) {
    lv_label_set_text(label, text);
  }
}

void updateWifiHomeStatus() {
  if (WiFi.status() == WL_CONNECTED) {
    setStatus(wifiStatusLabel, "Wi-Fi connected.");
  } else if (wifiConnectActive) {
    setStatus(wifiStatusLabel, "Connecting to Wi-Fi...");
  } else if (wifiConfigured) {
    setStatus(wifiStatusLabel, "Trying saved Wi-Fi settings...");
  } else {
    setStatus(wifiStatusLabel, "Not connected. Scan to choose a network.");
  }
}

void showWifiScreen(lv_event_t *) {
  lv_screen_load(wifiScreen);
}

void showCredentialsScreen(lv_event_t *event) {
  const char *ssid = static_cast<const char *>(lv_event_get_user_data(event));
  if (ssid == nullptr || ssid[0] == '\0') {
    return;
  }

  strncpy(selectedSsid, ssid, sizeof(selectedSsid) - 1);
  selectedSsid[sizeof(selectedSsid) - 1] = '\0';
  lv_label_set_text(credentialsStatusLabel,
                    "Password is masked; LVGL briefly reveals the newest character.");
  lv_textarea_set_text(passwordField, "");
  lv_label_set_text_fmt(selectedNetworkLabel, "Network: %s", selectedSsid);
  lv_screen_load(credentialsScreen);
}

void connectSelectedWifi(lv_event_t *) {
  beginWifiConnection();
}

void enableBlePairing(lv_event_t *) {
  if (!startBlePairing()) {
    setStatus(wifiStatusLabel, bleClientConnected
                                   ? "A Bluetooth client is already connected."
                                   : "Bluetooth could not start. Check the serial status.");
    return;
  }
  lv_label_set_text_fmt(pairingPasskeyLabel, "Code: %06lu",
                        static_cast<unsigned long>(blePairingPasskey));
  setStatus(pairingStatusLabel, "Read Device Information in a GATT client; enter this code when prompted.");
  lv_screen_load(pairingScreen);
}

void cancelBlePairing(lv_event_t *) {
  stopBlePairing("Pairing window closed.");
  lv_screen_load(wifiScreen);
}

void startWifiScan() {
  if (wifiScanActive || (wifiConnectActive && wifiConnectIsManual)) {
    setStatus(wifiStatusLabel, "Wait for the current Wi-Fi attempt to finish.");
    return;
  }

  if (wifiConnectActive) {
    WiFi.disconnect(false, false);
    wifiConnectActive = false;
  }
  WiFi.mode(WIFI_STA);
  lv_obj_clean(networkList);
  setStatus(wifiStatusLabel, "Scanning for Wi-Fi networks...");
  lv_obj_add_state(scanButton, LV_STATE_DISABLED);
  wifiScanActive = true;
  const int16_t result = WiFi.scanNetworks(true, false);
  if (result == WIFI_SCAN_FAILED) {
    wifiScanActive = false;
    lv_obj_clear_state(scanButton, LV_STATE_DISABLED);
    setStatus(wifiStatusLabel, "Wi-Fi scan failed. Tap Scan to retry.");
  }
}

void scanWifiClicked(lv_event_t *) {
  startWifiScan();
}

void addScannedNetworks(int16_t count) {
  lv_obj_clean(networkList);
  wifiNetworkCount = 0;

  for (int16_t i = 0; i < count && wifiNetworkCount < maxWifiNetworks; ++i) {
    const String ssid = WiFi.SSID(i);
    if (ssid.length() == 0) {
      continue;
    }

    char *storedSsid = scannedSsids[wifiNetworkCount];
    ssid.toCharArray(storedSsid, wifiSsidMaxLength + 1);
    lv_obj_t *row = lv_button_create(networkList);
    lv_obj_set_pos(row, 4, wifiNetworkCount * 40);
    lv_obj_set_size(row, 438, 36);
    lv_obj_add_event_cb(row, showCredentialsScreen, LV_EVENT_CLICKED, storedSsid);
    lv_obj_t *label = lv_label_create(row);
    lv_label_set_text(label, storedSsid);
    lv_obj_set_width(label, 426);
    lv_obj_center(label);
    ++wifiNetworkCount;
  }

  if (wifiNetworkCount == 0) {
    setStatus(wifiStatusLabel, "No visible networks found. Tap Scan to retry.");
  } else if (count > static_cast<int16_t>(wifiNetworkCount)) {
    setStatus(wifiStatusLabel, "Choose a network. Showing up to 12 results.");
  } else {
    setStatus(wifiStatusLabel, "Choose a Wi-Fi network.");
  }
}

bool initializeUi() {
  lv_init();
  displayFrame = static_cast<uint16_t *>(
      heap_caps_calloc(screenWidth * screenHeight, sizeof(uint16_t),
                       MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
  if (displayFrame == nullptr) {
    Serial.println("Display framebuffer allocation failed; enable OPI PSRAM.");
    return false;
  }
  const size_t bufferBytes = screenWidth * lvglBufferLines * sizeof(uint16_t);
  void *drawBuffer = heap_caps_malloc(bufferBytes, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
  if (drawBuffer == nullptr) {
    Serial.println("LVGL draw buffer allocation failed.");
    free(displayFrame);
    displayFrame = nullptr;
    return false;
  }

  lvDisplay = lv_display_create(screenWidth, screenHeight);
  if (lvDisplay == nullptr) {
    Serial.println("LVGL display allocation failed.");
    free(drawBuffer);
    free(displayFrame);
    displayFrame = nullptr;
    return false;
  }
  lv_display_set_color_format(lvDisplay, LV_COLOR_FORMAT_RGB565);
  lv_display_set_flush_cb(lvDisplay, displayFlush);
  lv_display_set_buffers(
      lvDisplay, drawBuffer, nullptr, bufferBytes, LV_DISPLAY_RENDER_MODE_PARTIAL);

  touchInput = lv_indev_create();
  if (touchInput == nullptr) {
    Serial.println("LVGL touch input allocation failed.");
    return false;
  }
  lv_indev_set_type(touchInput, LV_INDEV_TYPE_POINTER);
  lv_indev_set_read_cb(touchInput, touchRead);
  lv_indev_set_display(touchInput, lvDisplay);

  wifiScreen = lv_obj_create(nullptr);
  lv_obj_set_style_bg_color(wifiScreen, lv_color_hex(0x111820), 0);
  lv_obj_set_style_text_color(wifiScreen, lv_color_hex(0xF2F4F8), 0);
  createLabel(wifiScreen, 8, 8, 464, 28, "JC3248W535C Wi-Fi setup");
  wifiStatusLabel = createLabel(wifiScreen, 8, 40, 464, 28, "Starting...");
  scanButton = createButton(wifiScreen, 8, 76, 220, 38, "Scan Wi-Fi", scanWifiClicked);
  pairingButton = createButton(wifiScreen, 240, 76, 232, 38, "Pair Bluetooth", enableBlePairing);
  networkList = lv_obj_create(wifiScreen);
  lv_obj_set_pos(networkList, 8, 122);
  lv_obj_set_size(networkList, 464, 188);
  lv_obj_set_scroll_dir(networkList, LV_DIR_VER);
  lv_obj_set_scrollbar_mode(networkList, LV_SCROLLBAR_MODE_AUTO);

  credentialsScreen = lv_obj_create(nullptr);
  lv_obj_set_style_bg_color(credentialsScreen, lv_color_hex(0x111820), 0);
  lv_obj_set_style_text_color(credentialsScreen, lv_color_hex(0xF2F4F8), 0);
  createButton(credentialsScreen, 8, 7, 64, 34, "Back", showWifiScreen);
  createLabel(credentialsScreen, 80, 10, 392, 28, "Enter Wi-Fi password");
  selectedNetworkLabel = createLabel(credentialsScreen, 8, 45, 464, 27, "");
  passwordField = lv_textarea_create(credentialsScreen);
  lv_obj_set_pos(passwordField, 8, 78);
  lv_obj_set_size(passwordField, 344, 38);
  lv_textarea_set_one_line(passwordField, true);
  lv_textarea_set_max_length(passwordField, wifiPasswordMaxLength);
  lv_textarea_set_password_mode(passwordField, true);
  lv_textarea_set_placeholder_text(passwordField, "Wi-Fi password");
  lv_obj_t *keyboard = lv_keyboard_create(credentialsScreen);
  lv_obj_set_size(keyboard, 480, 164);
  lv_obj_align(keyboard, LV_ALIGN_TOP_LEFT, 0, 120);
  lv_keyboard_set_mode(keyboard, LV_KEYBOARD_MODE_TEXT_LOWER);
  lv_keyboard_set_textarea(keyboard, passwordField);
  credentialsStatusLabel = createLabel(credentialsScreen, 8, 289, 464, 24, "");
  createButton(credentialsScreen, 360, 78, 112, 38, "Connect", connectSelectedWifi);

  pairingScreen = lv_obj_create(nullptr);
  lv_obj_set_style_bg_color(pairingScreen, lv_color_hex(0x111820), 0);
  lv_obj_set_style_text_color(pairingScreen, lv_color_hex(0xF2F4F8), 0);
  createButton(pairingScreen, 8, 7, 72, 34, "Cancel", cancelBlePairing);
  createLabel(pairingScreen, 8, 54, 464, 30, "Secure Bluetooth pairing");
  pairingPasskeyLabel = createLabel(pairingScreen, 8, 100, 464, 40, "Code: ------");
  lv_obj_set_style_text_align(pairingPasskeyLabel, LV_TEXT_ALIGN_CENTER, 0);
  pairingStatusLabel = createLabel(pairingScreen, 12, 155, 456, 58,
                                   "Connect with a GATT client and read Device Information (0x180A) to trigger pairing.");
  lv_obj_set_style_text_align(pairingStatusLabel, LV_TEXT_ALIGN_CENTER, 0);
  pairingTimerLabel = createLabel(pairingScreen, 12, 245, 456, 58,
                                  "Pairing closes after 2 minutes. No Wi-Fi credentials or control commands are shared.");

  lv_screen_load(wifiScreen);
  lastLvTick = millis();
  updateWifiHomeStatus();
  return true;
}

bool readTouch(uint16_t &x, uint16_t &y) {
  if (!touchReady) {
    return false;
  }

  Wire.beginTransmission(touchAddress);
  const size_t queued = Wire.write(touchCommand, sizeof(touchCommand));
  if (queued != sizeof(touchCommand)) {
    Wire.endTransmission();
    return false;
  }
  if (Wire.endTransmission() != 0) {
    return false;
  }

  uint8_t response[8] = {};
  const size_t received = Wire.requestFrom(touchAddress, sizeof(response));
  if (received != sizeof(response)) {
    while (Wire.available()) {
      Wire.read();
    }
    return false;
  }

  for (size_t i = 0; i < sizeof(response); ++i) {
    response[i] = static_cast<uint8_t>(Wire.read());
  }

  if (response[1] != 1) {
    return false;
  }

  x = static_cast<uint16_t>(((response[2] & 0x0F) << 8) | response[3]);
  y = static_cast<uint16_t>(((response[4] & 0x0F) << 8) | response[5]);
  return x < panelWidth && y < panelHeight;
}

bool initializeDisplay() {
  Arduino_DataBus *qspi = new Arduino_ESP32QSPI(
      BoardPins::lcdCs,
      BoardPins::lcdSck,
      BoardPins::lcdD0,
      BoardPins::lcdD1,
      BoardPins::lcdD2,
      BoardPins::lcdD3);
  if (qspi == nullptr) {
    Serial.println("Display bus allocation failed.");
    return false;
  }

  Arduino_GFX *panel = new Arduino_AXS15231B(
      qspi,
      GFX_NOT_DEFINED,
      0,
      false,
      panelWidth,
      panelHeight,
      0, 0, 0, 0,
      axs15231b_320480_type1_init_operations,
      sizeof(axs15231b_320480_type1_init_operations));
  if (panel == nullptr) {
    Serial.println("Display panel allocation failed.");
    delete qspi;
    return false;
  }

  if (!panel->begin(qspiFrequency)) {
    Serial.println("Display initialization failed; continuing without the display.");
    delete panel;
    delete qspi;
    return false;
  }

  displayPanel = panel;
  pinMode(BoardPins::backlight, OUTPUT);
  digitalWrite(BoardPins::backlight, HIGH);
  displayPanel->fillScreen(0x0000);
  return true;
}

bool initializeTouch() {
  if (!Wire.begin(BoardPins::touchSda, BoardPins::touchScl, 400000)) {
    Serial.println("Touch I2C bus initialization failed.");
    return false;
  }

  Wire.beginTransmission(touchAddress);
  const bool present = Wire.endTransmission() == 0;
  Serial.println(present ? "Touch controller found at 0x3B."
                         : "Touch controller not found at 0x3B.");
  return present;
}

bool initializeSdCard() {
  if (!SD_MMC.setPins(BoardPins::sdClk, BoardPins::sdCmd, BoardPins::sdD0)) {
    Serial.println("TF card pin configuration failed.");
    return false;
  }
  if (!SD_MMC.begin("/sdcard", true, false, sdFrequencyKhz)) {
    Serial.println("TF card mount failed; insert a formatted card and reset to retry.");
    return false;
  }

  Serial.printf("TF card mounted (%.2f MiB).\n",
                static_cast<double>(SD_MMC.cardSize()) / (1024.0 * 1024.0));
  return true;
}

float readBatteryVoltage() {
  // The schematic shows a 33k:100k divider from battery positive to GPIO5.
  constexpr float dividerRatio = (33.0f + 100.0f) / 100.0f;
  return (static_cast<float>(analogReadMilliVolts(BoardPins::batterySense)) / 1000.0f) *
         dividerRatio;
}

void printSdRoot() {
  if (!sdReady) {
    Serial.println("TF card is not mounted.");
    return;
  }

  File root = SD_MMC.open("/");
  if (!root) {
    Serial.println("Could not open the TF card root directory.");
    return;
  }

  Serial.println("TF card root:");
  File entry = root.openNextFile();
  while (entry) {
    Serial.printf("  %s%s\n", entry.name(), entry.isDirectory() ? "/" : "");
    entry.close();
    entry = root.openNextFile();
  }
  root.close();
}

String makeStatusText() {
  String status;
  status.reserve(192);
  status += "board=JC3248W535C\n";
  status += "display=";
  status += displayReady ? "ready\n" : "unavailable\n";
  status += "touch=";
  status += touchReady ? "ready\n" : "unavailable\n";
  status += "sd=";
  status += sdReady ? "mounted\n" : "unavailable\n";
  status += "battery_v=";
  status += String(readBatteryVoltage(), 2);
  status += "\n";
  status += "speaker_test=";
  status += speakerTestActive ? "active\n" : "off\n";
  return status;
}

void startWebServer() {
  webServer.on("/", HTTP_GET, []() {
    webServer.send(200, "text/plain", "JC3248W535C hardware scaffold\nGET /status for device status\n");
  });
  webServer.on("/status", HTTP_GET, []() {
    webServer.send(200, "text/plain", makeStatusText());
  });
  webServer.begin();
  webServerReady = true;
  Serial.printf("Read-only status server: http://%s/status\n",
                WiFi.localIP().toString().c_str());
}

void initializeWifi() {
  WiFi.persistent(false);
  WiFi.setAutoReconnect(true);
  wifiStoreReady = wifiPreferences.begin("wifi-setup", false);
  if (!wifiStoreReady) {
    Serial.println("Wi-Fi credential storage is unavailable.");
    setStatus(wifiStatusLabel, "Credential storage unavailable. Wi-Fi can connect, but won't persist.");
    return;
  }

  if (wifiPreferences.getBytesLength("credentials") != sizeof(WifiCredentialRecord)) {
    setStatus(wifiStatusLabel, "Not connected. Scan to choose a network.");
    return;
  }

  WifiCredentialRecord savedCredentials = {};
  if (wifiPreferences.getBytes("credentials", &savedCredentials, sizeof(savedCredentials)) !=
          sizeof(savedCredentials) ||
      savedCredentials.ssid[0] == '\0' ||
      memchr(savedCredentials.ssid, '\0', sizeof(savedCredentials.ssid)) == nullptr ||
      memchr(savedCredentials.password, '\0', sizeof(savedCredentials.password)) == nullptr) {
    Serial.println("Saved Wi-Fi settings could not be read.");
    setStatus(wifiStatusLabel, "Saved settings are unreadable. Scan to set up Wi-Fi again.");
    return;
  }

  wifiConfigured = true;
  WiFi.mode(WIFI_STA);
  WiFi.begin(savedCredentials.ssid, savedCredentials.password);
  memset(savedCredentials.password, 0, sizeof(savedCredentials.password));
  lastWifiStatus = WiFi.status();
  wifiConnectActive = true;
  wifiConnectIsManual = false;
  wifiConnectDeadline = millis() + wifiConnectTimeoutMs;
  lastWifiRetry = millis();
  setStatus(wifiStatusLabel, "Connecting to saved Wi-Fi settings...");
}

void beginWifiConnection() {
  const char *password = lv_textarea_get_text(passwordField);
  const size_t ssidLength = strnlen(selectedSsid, sizeof(selectedSsid));
  const size_t passwordLength = strnlen(password, wifiPasswordMaxLength + 1);
  if (ssidLength == 0 || ssidLength > wifiSsidMaxLength ||
      passwordLength > wifiPasswordMaxLength) {
    setStatus(credentialsStatusLabel, "Network or password length is not supported.");
    return;
  }
  if (wifiConnectActive && wifiConnectIsManual) {
    setStatus(credentialsStatusLabel, "A Wi-Fi connection is already in progress.");
    return;
  }
  if (wifiConnectActive) {
    WiFi.disconnect(false, false);
    wifiConnectActive = false;
  }

  memset(&pendingWifiCredentials, 0, sizeof(pendingWifiCredentials));
  memcpy(pendingWifiCredentials.ssid, selectedSsid, ssidLength);
  memcpy(pendingWifiCredentials.password, password, passwordLength);
  lv_textarea_set_text(passwordField, "");

  WiFi.mode(WIFI_STA);
  WiFi.disconnect(false, false);
  WiFi.begin(pendingWifiCredentials.ssid, pendingWifiCredentials.password);
  lastWifiStatus = WiFi.status();
  wifiConnectActive = true;
  wifiConnectIsManual = true;
  wifiConnectDeadline = millis() + wifiConnectTimeoutMs;
  setStatus(credentialsStatusLabel, "Connecting... Password is not logged.");
}

void serviceWifiProvisioning() {
  if (wifiScanActive) {
    const int16_t result = WiFi.scanComplete();
    if (result != WIFI_SCAN_RUNNING) {
      wifiScanActive = false;
      lv_obj_clear_state(scanButton, LV_STATE_DISABLED);
      if (result == WIFI_SCAN_FAILED) {
        setStatus(wifiStatusLabel, "Wi-Fi scan failed. Tap Scan to retry.");
      } else {
        addScannedNetworks(result);
      }
      WiFi.scanDelete();
    }
  }

  if (!wifiConnectActive) {
    return;
  }

  if (WiFi.status() == WL_CONNECTED) {
    const bool manualConnection = wifiConnectIsManual;
    wifiConnectActive = false;
    wifiConnectIsManual = false;
    if (manualConnection) {
      const bool saved = wifiStoreReady &&
                         wifiPreferences.putBytes(
                             "credentials", &pendingWifiCredentials,
                             sizeof(pendingWifiCredentials)) == sizeof(pendingWifiCredentials);
      if (saved) {
        wifiConfigured = true;
        setStatus(credentialsStatusLabel, "Connected. Wi-Fi settings saved for future boots.");
      } else {
        setStatus(credentialsStatusLabel, "Connected, but settings could not be saved.");
      }
      memset(&pendingWifiCredentials, 0, sizeof(pendingWifiCredentials));
    } else {
      updateWifiHomeStatus();
    }
    return;
  }

  if (static_cast<int32_t>(millis() - wifiConnectDeadline) >= 0) {
    const bool manualConnection = wifiConnectIsManual;
    wifiConnectActive = false;
    wifiConnectIsManual = false;
    WiFi.disconnect(false, false);
    memset(&pendingWifiCredentials, 0, sizeof(pendingWifiCredentials));
    if (manualConnection) {
      setStatus(credentialsStatusLabel, "Connection timed out. Check the password and signal.");
      setStatus(wifiStatusLabel, "Wi-Fi connection failed. Scan to retry.");
    } else {
      setStatus(wifiStatusLabel, "Saved Wi-Fi connection timed out. Scan to retry.");
    }
  }
}

bool startSpeakerTest() {
  if (audioReady) {
    speakerTestActive = true;
    return true;
  }

  audioOut.setPins(BoardPins::speakerBclk, BoardPins::speakerLrclk, BoardPins::speakerData);
  if (!audioOut.begin(I2S_MODE_STD,
                      audioSampleRate,
                      I2S_DATA_BIT_WIDTH_16BIT,
                      I2S_SLOT_MODE_STEREO)) {
    Serial.println("I2S initialization failed; speaker output remains disabled.");
    return false;
  }

  audioReady = true;
  speakerTestActive = true;
  audioPhase = 0.0f;
  Serial.println("Speaker test started; send 't' again to stop.");
  return true;
}

void stopSpeakerTest() {
  speakerTestActive = false;
  if (audioReady) {
    audioOut.end();
    audioReady = false;
    Serial.println("Speaker test stopped.");
  }
}

void serviceSpeakerTest() {
  if (!speakerTestActive || !audioReady) {
    return;
  }

  int16_t samples[audioFramesPerBlock * 2];
  const float phaseStep = twoPi * speakerTestFrequencyHz /
                          static_cast<float>(audioSampleRate);

  for (size_t frame = 0; frame < audioFramesPerBlock; ++frame) {
    const int16_t sample = static_cast<int16_t>(sinf(audioPhase) * speakerTestAmplitude);
    samples[frame * 2] = sample;
    samples[frame * 2 + 1] = sample;
    audioPhase += phaseStep;
    if (audioPhase >= twoPi) {
      audioPhase -= twoPi;
    }
  }

  const size_t expectedBytes = sizeof(samples);
  const size_t written = audioOut.write(
      reinterpret_cast<const uint8_t *>(samples), expectedBytes);
  if (written != expectedBytes) {
    Serial.println("Short I2S write; stopping speaker test.");
    stopSpeakerTest();
  }
}

class SecurePairingCallbacks : public NimBLEServerCallbacks {
public:
  void onConnect(NimBLEServer *, NimBLEConnInfo &) override {
    bleClientConnected = true;
  }

  void onDisconnect(NimBLEServer *, NimBLEConnInfo &, int) override {
    bleClientConnected = false;
    bleRestartAdvertising = true;
  }

  uint32_t onPassKeyDisplay() override {
    return blePairingPasskey;
  }

  void onAuthenticationComplete(NimBLEConnInfo &connection) override {
    bleAuthResultSuccess =
        connection.isEncrypted() && connection.isAuthenticated() && connection.isBonded();
    bleAuthResultPending = true;
  }
};

bool initializeBleServer() {
  if (bleInitialized) {
    return true;
  }

  if (!NimBLEDevice::init(bleName)) {
    Serial.println("NimBLE initialization failed.");
    return false;
  }
  NimBLEDevice::setSecurityAuth(true, true, true);
  NimBLEDevice::setSecurityIOCap(BLE_HS_IO_DISPLAY_ONLY);

  bleServer = NimBLEDevice::createServer();
  if (bleServer == nullptr) {
    Serial.println("NimBLE server allocation failed.");
    return false;
  }
  bleServer->setCallbacks(new SecurePairingCallbacks());

  NimBLEService *deviceInfo = bleServer->createService("180A");
  if (deviceInfo == nullptr) {
    Serial.println("BLE Device Information service creation failed.");
    return false;
  }
  constexpr uint32_t secureRead =
      NIMBLE_PROPERTY::READ | NIMBLE_PROPERTY::READ_ENC | NIMBLE_PROPERTY::READ_AUTHEN;
  NimBLECharacteristic *manufacturer = deviceInfo->createCharacteristic("2A29", secureRead);
  NimBLECharacteristic *model = deviceInfo->createCharacteristic("2A24", secureRead);
  NimBLECharacteristic *firmware = deviceInfo->createCharacteristic("2A26", secureRead);
  if (manufacturer == nullptr || model == nullptr || firmware == nullptr) {
    Serial.println("BLE Device Information characteristic allocation failed.");
    return false;
  }
  manufacturer->setValue("Spotpear/Guition");
  model->setValue("JC3248W535C");
  firmware->setValue("Arduino scaffold");
  if (!deviceInfo->start()) {
    Serial.println("BLE Device Information service start failed.");
    return false;
  }

  bleAdvertising = NimBLEDevice::getAdvertising();
  if (bleAdvertising == nullptr) {
    Serial.println("NimBLE advertising object unavailable.");
    return false;
  }
  bleAdvertising->setName(bleName);
  bleAdvertising->addServiceUUID("180A");
  bleInitialized = true;
  return true;
}

bool startBlePairing() {
  if (bleClientConnected || !initializeBleServer()) {
    return false;
  }

  blePairingPasskey = esp_random() % 1000000U;
  NimBLEDevice::setSecurityPasskey(blePairingPasskey);
  bleAuthResultPending = false;
  bleAuthResultSuccess = false;
  bleRestartAdvertising = false;
  blePairingDeadline = millis() + blePairingWindowMs;
  if (!bleAdvertising->start()) {
    Serial.println("BLE pairing advertisement failed to start.");
    return false;
  }

  blePairingWindowActive = true;
  setStatus(pairingTimerLabel, "Pairing is open for 2 minutes.");
  return true;
}

void stopBlePairing(const char *status) {
  if (bleAdvertising != nullptr) {
    bleAdvertising->stop();
  }
  blePairingWindowActive = false;
  bleRestartAdvertising = false;
  blePairingPasskey = 0;
  NimBLEDevice::setSecurityPasskey(0);
  setStatus(pairingPasskeyLabel, "Code: ------");
  setStatus(pairingStatusLabel, status);
  setStatus(pairingTimerLabel, "Enable pairing again from the Wi-Fi setup screen to retry.");
}

void serviceBlePairing() {
  if (bleAuthResultPending) {
    const bool success = bleAuthResultSuccess;
    bleAuthResultPending = false;
    if (success) {
      stopBlePairing("Paired securely. The bonded phone can read Device Information.");
    } else {
      setStatus(pairingStatusLabel, "Pairing failed. Check the code and try again.");
    }
  }

  if (bleRestartAdvertising) {
    bleRestartAdvertising = false;
    if (blePairingWindowActive && !bleClientConnected &&
        static_cast<int32_t>(millis() - blePairingDeadline) < 0) {
      bleAdvertising->start();
    }
  }

  if (blePairingWindowActive) {
    const int32_t remainingMs = static_cast<int32_t>(blePairingDeadline - millis());
    if (remainingMs <= 0) {
      stopBlePairing("Pairing window expired.");
    } else {
      lv_label_set_text_fmt(pairingTimerLabel, "Pairing window: %lu seconds remaining.",
                            static_cast<unsigned long>((remainingMs + 999) / 1000));
    }
  }
}

void printCommands() {
  Serial.println("Commands: ? help | s list TF root | t toggle speaker tone");
}

void handleSerialCommands() {
  while (Serial.available()) {
    const char command = static_cast<char>(Serial.read());
    switch (command) {
      case '?':
        printCommands();
        break;
      case 's':
      case 'S':
        printSdRoot();
        break;
      case 't':
      case 'T':
        if (speakerTestActive) {
          stopSpeakerTest();
        } else {
          startSpeakerTest();
        }
        break;
      default:
        break;
    }
  }
}

void serviceLvgl() {
  if (!uiReady) {
    return;
  }
  const uint32_t now = millis();
  lv_tick_inc(now - lastLvTick);
  lastLvTick = now;
  lv_timer_handler();
}

void serviceWifi() {
  const wl_status_t status = WiFi.status();
  if (status != lastWifiStatus) {
    lastWifiStatus = status;
    if (!wifiScanActive && !wifiConnectActive) {
      if (status == WL_CONNECTED) {
        setStatus(wifiStatusLabel, "Wi-Fi connected.");
      } else if (wifiConfigured) {
        setStatus(wifiStatusLabel, "Wi-Fi disconnected; retrying saved settings.");
      }
    }
  }

  if (status == WL_CONNECTED) {
    if (!timeConfigured) {
      configTime(0, 0, "pool.ntp.org", "time.nist.gov");
      timeConfigured = true;
    }
    if (!webServerReady) {
      startWebServer();
    } else {
      webServer.handleClient();
    }
    return;
  }

  if (!wifiConfigured || wifiConnectActive) {
    return;
  }

  if (millis() - lastWifiRetry >= wifiRetryIntervalMs) {
    lastWifiRetry = millis();
    WiFi.reconnect();
  }
}
} // namespace

void setup() {
  Serial.begin(115200);
  delay(250);
  Serial.println("\nJC3248W535C Arduino hardware scaffold");
  printCommands();

  analogSetPinAttenuation(BoardPins::batterySense, ADC_11db);
  displayReady = initializeDisplay();
  touchReady = initializeTouch();
  sdReady = initializeSdCard();
  if (displayReady) {
    uiReady = initializeUi();
  }
  initializeWifi();
  if (!uiReady) {
    Serial.println("Touch Wi-Fi provisioning UI is unavailable.");
  }
}

void loop() {
  handleSerialCommands();
  serviceWifiProvisioning();
  serviceWifi();
  serviceSpeakerTest();
  serviceBlePairing();

  serviceLvgl();
  delay(1);
}
