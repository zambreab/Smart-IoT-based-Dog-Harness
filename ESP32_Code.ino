
/***************************************************************
 * Project: Smart IoT-Based Dog Harness
 *
 * Features:
 * - Heart Rate Monitoring (MAX30102)
 * - Motion and Activity Detection (MPU6050)
 * - GPS Tracking (NEO-6M)
 * - Wi-Fi Connectivity with GSM Backup (SIM800L)
 * - Firebase Realtime Database Integration
 * - Battery Monitoring
 * - Tamper Detection using Wire Loop
 ***************************************************************/

#include <WiFi.h>
#include <FirebaseESP32.h>
#include <Wire.h>
#include "MAX30105.h"
#include "heartRate.h"
#include <MPU6050.h>
#include <TinyGPS++.h>

#define TINY_GSM_MODEM_SIM800
#include <TinyGsmClient.h>

/******************** PIN DEFINITIONS *************************/

#define GSM_RST_PIN 13
#define LOOP_PIN 4
#define BATTERY_ADC 34

/******************** SERIAL CONFIGURATION ********************/

HardwareSerial SerialGSM(1);
HardwareSerial neogps(2);

/******************** GSM CONFIGURATION ************************/

TinyGsm modem(SerialGSM);
TinyGsmClient gsmClient(modem);

const char apn[] = "internet";

/******************** FIREBASE CONFIGURATION *******************/

#define FIREBASE_HOST "https://dog-harness-gps-tracker-default-rtdb.firebaseio.com/"
#define FIREBASE_AUTH "YOUR_FIREBASE_KEY"

String dogID = "HARNESS_001";
String parentPath = "/DogTracker/Dogs/" + dogID + "/Sensors/";

FirebaseData fbdo;
FirebaseConfig config;
FirebaseAuth auth;

/******************** SENSOR OBJECTS ***************************/

MAX30105 particleSensor;
MPU6050 mpu(0x68);
TinyGPSPlus gps;

/******************** GLOBAL VARIABLES *************************/

bool isGsmMode = false;
String currentSSID = "None";

unsigned long lastMasterReport = 0;

int stepCount = 0;
bool peakLock = false;

long maxImpact = 0;

float totalIntensity = 0;
int sampleCount = 0;

float pitch = 0;
float roll = 0;

float bpmSum = 0;
int validReadCount = 0;

unsigned long lastBeatTime = 0;
unsigned long contactStartTime = 0;

/******************** CONSTANTS ********************************/

const float CAL_FACTOR = 1.12;
const long CONTACT_THRESHOLD = 50000;

/***************************************************************
 * Function: verifyFirebase()
 * Description: Connects ESP32 to Firebase after Wi-Fi connection.
 ***************************************************************/

bool verifyFirebase()
{
    unsigned long start = millis();

    while (WiFi.status() != WL_CONNECTED &&
           millis() - start < 10000)
    {
        delay(500);
        Serial.print(".");
    }

    if (WiFi.status() == WL_CONNECTED)
    {
        Firebase.begin(&config, &auth);
        Firebase.reconnectWiFi(true);

        return Firebase.ready();
    }

    return false;
}

/***************************************************************
 * Function: manageConnectivity()
 * Description: Connects to Wi-Fi or switches to GSM backup.
 ***************************************************************/

void manageConnectivity()
{
    Serial.println("\n--- Starting Network Scan ---");

    WiFi.mode(WIFI_STA);
    WiFi.disconnect();

    delay(1000);

    int n = WiFi.scanNetworks();

    delay(5000);

    Serial.printf("Scan finished. Found %d networks.\n", n);

    bool connected = false;

    // Connect to priority Wi-Fi
    for (int i = 0; i < n; ++i)
    {
        if (WiFi.SSID(i) == "YOUR_WIFI")
        {
            Serial.println("Connecting to Priority Wi-Fi...");

            WiFi.begin("YOUR_WIFI", "YOUR_PASSWORD");

            if (verifyFirebase())
            {
                connected = true;
                isGsmMode = false;
                currentSSID = "YOUR_WIFI";

                break;
            }
        }
    }

    // Connect to open networks
    if (!connected)
    {
        for (int i = 0; i < n; ++i)
        {
            if (WiFi.encryptionType(i) == WIFI_AUTH_OPEN)
            {
                Serial.print("Connecting to Public Network: ");
                Serial.println(WiFi.SSID(i));

                WiFi.begin(WiFi.SSID(i).c_str());

                if (verifyFirebase())
                {
                    connected = true;
                    isGsmMode = false;
                    currentSSID = WiFi.SSID(i);

                    break;
                }
            }
        }
    }

    // Activate GSM if Wi-Fi fails
    if (!connected)
    {
        Serial.println("Wi-Fi Failed. Activating GSM...");

        digitalWrite(GSM_RST_PIN, HIGH);

        delay(10000);

        SerialGSM.begin(9600, SERIAL_8N1, 26, 27);

        if (modem.restart() && modem.gprsConnect(apn))
        {
            isGsmMode = true;
            currentSSID = "GSM_MODE";

            Firebase.begin(&config, &auth);
            fbdo.setExternalClient(&gsmClient);
        }
    }
    else
    {
        digitalWrite(GSM_RST_PIN, LOW);
    }
}

/***************************************************************
 * Function: readBatteryVoltage()
 * Description: Reads and calculates battery voltage.
 ***************************************************************/

float readBatteryVoltage()
{
    long sum = 0;

    for (int i = 0; i < 15; i++)
    {
        sum += analogRead(BATTERY_ADC);
        delay(1);
    }

    return (sum / 15.0 / 4095.0) * 3.3 * 2.0 * CAL_FACTOR;
}

/***************************************************************
 * Function: calculatePosture()
 * Description: Calculates pitch and roll from accelerometer.
 ***************************************************************/

void calculatePosture(int16_t ax, int16_t ay, int16_t az)
{
    roll = atan2(ay, az) * 180 / PI;

    pitch = atan2(-ax, sqrt(ay * ay + az * az)) * 180 / PI;
}

/***************************************************************
 * Function: setup()
 * Description: Initializes sensors and connectivity.
 ***************************************************************/

void setup()
{
    Serial.begin(115200);

    pinMode(GSM_RST_PIN, OUTPUT);
    digitalWrite(GSM_RST_PIN, LOW);

    pinMode(LOOP_PIN, INPUT_PULLUP);

    config.host = FIREBASE_HOST;
    config.signer.tokens.legacy_token = FIREBASE_AUTH;

    // Establish Connectivity
    manageConnectivity();

    // Initialize I2C Sensors
    Wire.begin(21, 22);
    Wire.setClock(400000);

    particleSensor.begin(Wire, I2C_SPEED_FAST);
    particleSensor.setup();

    mpu.initialize();

    // Initialize GPS
    neogps.begin(9600, SERIAL_8N1, 16, 17);
}

/***************************************************************
 * Function: loop()
 * Description: Collects and uploads sensor data.
 ***************************************************************/

void loop()
{
    unsigned long now = millis();

    // Read GPS Data
    while (neogps.available() > 0)
    {
        gps.encode(neogps.read());
    }

    // Read MPU6050 Data
    int16_t ax, ay, az, gx, gy, gz;

    mpu.getMotion6(&ax, &ay, &az, &gx, &gy, &gz);

    calculatePosture(ax, ay, az);

    // Activity Detection
    long magnitude = sqrt(pow(ax, 2) + pow(ay, 2) + pow(az, 2));

    long movement = abs(magnitude - 16384);

    if (movement > maxImpact)
    {
        maxImpact = movement;
    }

    totalIntensity += movement;
    sampleCount++;

    if (movement > 3500 && !peakLock)
    {
        stepCount++;
        peakLock = true;
    }
    else if (movement < 1500)
    {
        peakLock = false;
    }

    // Heart Rate Measurement
    long irValue = particleSensor.getIR();

    if (irValue > CONTACT_THRESHOLD)
    {
        if (contactStartTime == 0)
        {
            contactStartTime = now;
        }

        if (now - contactStartTime > 3000)
        {
            if (checkForBeat(irValue))
            {
                long delta = now - lastBeatTime;

                lastBeatTime = now;

                float bpm = 60 / (delta / 1000.0);

                if (bpm >= 45 && bpm <= 220)
                {
                    bpmSum += bpm;
                    validReadCount++;
                }
            }
        }
    }
    else
    {
        contactStartTime = 0;
    }

    /******************** DATA UPLOAD EVERY 10 SECONDS **********/

    if (now - lastMasterReport >= 10000)
    {
        // Reconnect if Wi-Fi is lost
        if (!isGsmMode && WiFi.status() != WL_CONNECTED)
        {
            manageConnectivity();
        }

        // Battery Calculation
        float vbat = readBatteryVoltage();

        int batPercent = constrain(
            (int)((vbat - 3.3) / (4.2 - 3.3) * 100),
            0,
            100
        );

        // Activity Classification
        float normIntensity = (sampleCount > 0) ?
            (totalIntensity / sampleCount / 6000.0) * 100.0 : 0;

        String activity = (normIntensity < 8) ? "Resting" :
                          (normIntensity < 35) ? "Walking" : "Running";

        // Prepare JSON Data
        FirebaseJson json;

        json.set("act", activity);
        json.set("pch", pitch);
        json.set("rol", roll);
        json.set("Bat", batPercent);

        json.set(
            "Loop",
            digitalRead(LOOP_PIN) == LOW ? "OK" : "ALERT"
        );

        json.set("cad", stepCount * 6);
        json.set("mode", currentSSID);

        // Upload to Firebase
        if (Firebase.updateNode(fbdo, parentPath, json))
        {
            Serial.println("✓ Sync Complete: " + currentSSID);
        }
        else
        {
            Serial.println("Sync Failed: " + fbdo.errorReason());
        }

        // Upload GPS Data
        if (gps.location.isValid() && gps.location.lat() != 0)
        {
            Firebase.setFloat(
                fbdo,
                parentPath + "Lat",
                gps.location.lat()
            );

            Firebase.setFloat(
                fbdo,
                parentPath + "Lon",
                gps.location.lng()
            );
        }

        // Upload Heart Rate Data
        if (validReadCount > 2)
        {
            float avgBpm = bpmSum / validReadCount;

            Firebase.setFloat(
                fbdo,
                parentPath + "BPM",
                avgBpm
            );
        }

        // Reset Variables
        stepCount = 0;
        maxImpact = 0;

        totalIntensity = 0;
        sampleCount = 0;

        bpmSum = 0;
        validReadCount = 0;

        lastMasterReport = now;
    }
}
