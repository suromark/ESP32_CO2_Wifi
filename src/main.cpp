#include <Arduino.h>
#include <WiFi.h>
#include <WiFiManager.h>
#include <Preferences.h>
#include <AsyncMqttClient.h>
#include <WebServer.h>
#include <TM1637Display.h>
#include <MHZ19.h>

// --- Hardware Pins ---
#define CLK_PIN 18
#define DIO_PIN 19
#define MHZ_RX  16
#define MHZ_TX  17

// --- Globals ---
TM1637Display display(CLK_PIN, DIO_PIN);
MHZ19 myMHZ19;
HardwareSerial mhzSerial(1); 
AsyncMqttClient mqttClient;
Preferences prefs;
TimerHandle_t mqttReconnectTimer;

// Minimal HTTP server to expose current measurement as JSON
WebServer server(80);

char mqtt_server[40];
char mqtt_topic[80];
  char mqttClientId[32];
uint32_t mqtt_interval = 5;
bool shouldSaveConfig = false;

// Callback: WiFiManager notifies us to save new custom parameters
void saveConfigCallback() {
  shouldSaveConfig = true;
}

void connectToMqtt() {
  Serial.println("Connecting to MQTT...");
  mqttClient.connect();
}

void WiFiEvent(WiFiEvent_t event) {
  if (event == ARDUINO_EVENT_WIFI_STA_GOT_IP) {
    connectToMqtt();
  }
}

// HTTP handler: returns current CO2 measurement as JSON
void handleGetCo2() {
  int co2 = myMHZ19.getCO2();
  unsigned long up = millis();
  String payload = "{\"co2\":" + String(co2) + ",\"uptime\":" + String(up) + "}";
  server.send(200, "application/json", payload);
}

// HTTP handler: reset WiFiManager and restart into setup mode
void handleResetAll() {
  server.send(200, "text/plain", "Resetting WiFiManager and restarting...");
  delay(500); // Give time for response to be sent
  
  WiFiManager wm;
  wm.resetSettings();
  
  delay(500);
  ESP.restart();
}

void setup() {
  Serial.begin(115200);
  display.setBrightness(0x08);
  display.showNumberDec(0); // Status: Booting
  display.setSegments((const uint8_t[]){0b01111100, 0b01011100, 0b01011100, 0b01111000}); // Status: Booting (b, o, o, t)
Serial.println("Starting CO2 Sensor...");


// Create a unique MQTT client ID from the MAC address and set it
  uint8_t mac[6];
  WiFi.macAddress(mac);
  snprintf(mqttClientId, sizeof(mqttClientId), "CO2-%02X%02X%02X%02X", mac[2], mac[3], mac[4], mac[5]);
  Serial.print("MQTT Client ID: ");
  Serial.println(mqttClientId);


  // 1. Load MQTT Parameters from Preferences
  prefs.begin("app-settings", false);
  String savedServer = prefs.getString("mqtt_server", "192.168.1.100");
  String savedTopic = prefs.getString("mqtt_topic", "home/sensors/co2");
  uint32_t savedInterval = prefs.getUInt("mqtt_interval", 5);
  
  strcpy(mqtt_server, savedServer.c_str());
  strcpy(mqtt_topic, savedTopic.c_str());
  mqtt_interval = savedInterval;

  // 2. Setup WiFiManager with Custom Parameters
  WiFiManager wm;
  wm.setSaveConfigCallback(saveConfigCallback);
  
  WiFiManagerParameter custom_mqtt_server("server", "MQTT Broker IP", mqtt_server, 40);
  WiFiManagerParameter custom_mqtt_topic("topic", "MQTT Topic", mqtt_topic, 80);
  
  char intervalStr[6];
  snprintf(intervalStr, sizeof(intervalStr), "%lu", mqtt_interval);
  WiFiManagerParameter custom_mqtt_interval("interval", "Measurement Interval (seconds)", intervalStr, 6);
  
  wm.addParameter(&custom_mqtt_server);
  wm.addParameter(&custom_mqtt_topic);
  wm.addParameter(&custom_mqtt_interval);

  if (!wm.autoConnect("CO2-Sensor-Setup")) {
    Serial.println("Failed to connect; restarting...");
    ESP.restart();
  }

  // 3. Save new params if changed in Portal
  if (shouldSaveConfig) {
    strcpy(mqtt_server, custom_mqtt_server.getValue());
    strcpy(mqtt_topic, custom_mqtt_topic.getValue());
    mqtt_interval = atoi(custom_mqtt_interval.getValue());
    
    prefs.putString("mqtt_server", mqtt_server);
    prefs.putString("mqtt_topic", mqtt_topic);
    prefs.putUInt("mqtt_interval", mqtt_interval);
    
    Serial.println("New MQTT Config Saved!");
  }
  prefs.end();
Serial.println("Connecting to Co2 Sensor...");

  // 4. Initialize Sensors & MQTT
  mhzSerial.begin(9600, SERIAL_8N1, MHZ_RX, MHZ_TX);
  myMHZ19.begin(mhzSerial);
  myMHZ19.autoCalibration();

  WiFi.onEvent(WiFiEvent);
  mqttClient.setServer(mqtt_server, 1883);
    mqttClient.setClientId(mqttClientId);
    mqttClient.onConnect([](bool sessionPresent) {
    Serial.println("Connected to Mosquitto!");
  });

  // Ensure we start MQTT now that WiFi is connected
  connectToMqtt();

  // Setup minimal HTTP API
  server.on("/co2", HTTP_GET, handleGetCo2);
  server.on("/reset_all", HTTP_GET, handleResetAll);
  server.on("/", HTTP_GET, []() {
    server.send(200, "text/plain", "CO2 Sensor API. Call /co2 for current measurement. Call /reset_all to reset WiFi settings and restart into AP mode.");
  });
  server.begin();
  Serial.println("HTTP server started");
}

void loop() {
  // handle incoming HTTP requests
  server.handleClient();
  static unsigned long lastDisplayUpdate = 0;
  static unsigned long lastMqttPublish = 0;
  unsigned long displayInterval = 5000; // Update display every 5 seconds
  unsigned long mqttInterval = mqtt_interval * 1000; // Convert seconds to milliseconds

  
if( WiFi.status() != WL_CONNECTED ) {
  Serial.println("WiFi not connected, attempting to reconnect...");
  WiFi.reconnect();
    delay(1000);
    return;
  }

if(mqttClient.connected() == false) {
  Serial.println("MQTT not connected, attempting to reconnect...");
  connectToMqtt();
    delay(1000);
    return;
  }


  unsigned long currentTime = millis();
  
  // Update display every 5 seconds
  if (currentTime - lastDisplayUpdate > displayInterval) {
    lastDisplayUpdate = currentTime;
    int co2 = myMHZ19.getCO2();
    display.showNumberDec(co2);
    Serial.println("Updated display with CO2: " + String(co2));
  }
  
  // Publish to MQTT according to configured interval
  if (lastMqttPublish == 0 || currentTime - lastMqttPublish > mqttInterval) {
    lastMqttPublish = currentTime;
    int co2 = myMHZ19.getCO2();
    
    if (mqttClient.connected()) {
      String payload = "{\"co2\":" + String(co2) + ",\"uptime\":" + String(currentTime) + "}";
      mqttClient.publish(mqtt_topic, 1, true, payload.c_str());
     Serial.print("Published to ");
        Serial.println(mqtt_topic);
      }
      else
      {
        Serial.println("MQTT not connected, cannot publish");
      }    
  }
}
