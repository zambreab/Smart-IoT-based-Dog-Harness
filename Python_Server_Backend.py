
"""
=====================================================================
Smart IoT-Based Dog Harness – Python Gateway Server
---------------------------------------------------------------------
Features:
- Real-time data monitoring using Firebase Realtime Database
- Activity prediction using Machine Learning
- Health status analysis using an expert ML model
- Telegram alert notifications for abnormal conditions
- Geofence and safety monitoring
- Data preprocessing and filtering
=====================================================================
"""

import firebase_admin
from firebase_admin import credentials, db

import joblib
import pandas as pd
import datetime
import time
import requests
import warnings


# ================= TELEGRAM CONFIGURATION ================= #

TELEGRAM_TOKEN = "YOUR_TELEGRAM_TOKEN"


# ================= FIREBASE INITIALIZATION ================= #

print("🚀 Initializing Server...")

try:
    cred = credentials.Certificate("service_account.json")

    firebase_admin.initialize_app(cred, {
        'databaseURL': 'https://dog-harness-gps-tracker-default-rtdb.firebaseio.com/'
    })

    print("✅ Firebase Connected.")

except Exception as e:
    print(f"❌ Firebase Initialization Error: {e}")
    exit()


# ================= MACHINE LEARNING MODELS ================= #

warnings.filterwarnings(
    "ignore",
    category=UserWarning,
    module='sklearn.utils.parallel'
)

try:
    activity_model = joblib.load('moti_activity_model.pkl')
    health_model = joblib.load('dog_health_expert_model.pkl')

    print("✅ Machine Learning Models Loaded.")

except Exception as e:
    print(f"❌ Model Load Error: {e}")
    exit()


# ================= UTILITY FUNCTIONS ================= #

def send_telegram_alert(chat_id, message):
    """
    Sends alert messages to users via Telegram.
    """

    if not chat_id:
        return

    url = f"https://api.telegram.org/bot{TELEGRAM_TOKEN}/sendMessage"

    payload = {
        "chat_id": chat_id,
        "text": message,
        "parse_mode": "Markdown"
    }

    try:
        response = requests.post(
            url,
            json=payload,
            timeout=5
        )

        if response.status_code == 200:
            print(f"📩 Telegram Alert Sent to ID: {chat_id}")

    except Exception:
        pass


def safe_float(value, default=0.0):
    """
    Safely converts a value to float.
    """

    try:
        if value is None:
            return default

        return float(value)

    except (ValueError, TypeError):
        return default


# ================= CORE SYSTEM LOGIC ================= #

def run_system_logic(harness_id, data):
    """
    Processes incoming data from Firebase and performs:
    - Activity Prediction
    - Health Analysis
    - Safety Monitoring
    - Alert Generation
    """

    if not isinstance(data, dict):
        return

    sensors = data.get('Sensors')

    if not isinstance(sensors, dict):
        return

    profile = data.get('Profile', {})
    users_node = data.get('Users', {})

    dog_name = (
        profile.get('Name', harness_id)
        if isinstance(profile, dict)
        else harness_id
    )

    try:

        # ---------------- SENSOR DATA EXTRACTION ---------------- #

        bpm = safe_float(sensors.get('BPM'), 80.0)
        battery = safe_float(sensors.get('Bat'), 100.0)

        loop_status = str(
            sensors.get('Loop', 'OK')
        ).strip().upper()

        ax = safe_float(sensors.get('ax')) / 16384.0
        ay = safe_float(sensors.get('ay')) / 16384.0
        az = safe_float(sensors.get('az', 16384.0)) / 16384.0

        rol = safe_float(sensors.get('rol')) / 131.0
        pch = safe_float(sensors.get('pch')) / 131.0


        # ---------------- ACTIVITY PREDICTION ---------------- #

        accel_df = pd.DataFrame(
            [[ax, ay, az, rol, pch, 0]],
            columns=[
                'ABack_x',
                'ABack_y',
                'ABack_z',
                'GBack_x',
                'GBack_y',
                'GBack_z'
            ]
        )

        activity_pred = activity_model.predict(accel_df)[0]

        activity_str = str(activity_pred).upper()


        # ---------------- HEALTH PREDICTION ---------------- #

        activity_map = {
            "RESTING": 0,
            "WALKING": 1,
            "RUNNING": 2
        }

        act_id = activity_map.get(activity_str, 1)

        health_df = pd.DataFrame(
            [[1, 3.0, act_id, bpm]],
            columns=[
                'Size',
                'Age',
                'Activity_ID',
                'BPM'
            ]
        )

        health_idx = health_model.predict(health_df)[0]

        health_str = [
            "HEALTHY",
            "STRESSED",
            "CRITICAL"
        ][health_idx]


        # ---------------- SAFETY MONITORING ---------------- #

        active_issues = []

        if loop_status == "ALERT":
            active_issues.append("LOOP_BROKEN")

        if battery < 20:
            active_issues.append("BATTERY_LOW")

        current_state = (
            "_".join(active_issues)
            if active_issues
            else "ALL_OK"
        )

        last_state = profile.get(
            'Last_Reported_State',
            'UNKNOWN'
        )


        # ---------------- TELEGRAM ALERTS ---------------- #

        if current_state != last_state:

            print(
                f"🔔 ALERT: {dog_name} changed from "
                f"{last_state} to {current_state}"
            )

            icon = (
                "⚠️"
                if current_state != "ALL_OK"
                else "✅"
            )

            alert_msg = (
                f"{icon} *{dog_name} STATUS:* "
                f"`{current_state.replace('_', ' ')}`"
            )

            if isinstance(users_node, dict):

                for uid, udata in users_node.items():

                    if isinstance(udata, dict):

                        telegram_id = udata.get('Telegram_ID')

                        if telegram_id:
                            send_telegram_alert(
                                telegram_id,
                                alert_msg
                            )

            db.reference(
                f"DogTracker/Dogs/{harness_id}/Profile"
            ).update({
                "Last_Reported_State": current_state
            })


        # ---------------- UPDATE ML RESULTS ---------------- #

        db.reference(
            f"DogTracker/Dogs/{harness_id}/ML"
        ).update({
            "Activity": activity_str,
            "Health": health_str,
            "Timestamp": datetime.datetime.now().strftime('%H:%M:%S')
        })


        print(
            f"📊 {dog_name}: {activity_str} | {health_str} | "
            f"Battery: {battery}% | Loop: {loop_status}"
        )

    except Exception as e:
        print(f"❌ Logic Error: {e}")


# ================= FIREBASE EVENT FILTER ================= #

last_process_time = {}


def global_input_filter(event):
    """
    Listens for Firebase changes and processes new data.
    """

    global last_process_time

    path = event.path.strip("/")


    # Initial data load
    if not path:

        if isinstance(event.data, dict):

            for hid, hdata in event.data.items():
                run_system_logic(hid, hdata)

        return


    harness_id = path.split("/")[0]


    # Ignore unnecessary updates
    if any(
        x in path
        for x in [
            "ML",
            "Last_Reported_State",
            "Live_Distance"
        ]
    ):
        return


    now = time.time()


    # Prevent rapid duplicate processing
    if (
        harness_id in last_process_time
        and now - last_process_time[harness_id] < 2
    ):
        return

    last_process_time[harness_id] = now


    try:

        fresh_data = db.reference(
            f"DogTracker/Dogs/{harness_id}"
        ).get()

        if isinstance(fresh_data, dict):
            run_system_logic(harness_id, fresh_data)

    except Exception:
        pass


# ================= MAIN FUNCTION ================= #

if __name__ == "__main__":

    print("📡 Gateway Online. Listening for Firebase changes...")

    try:

        db.reference("DogTracker/Dogs").listen(global_input_filter)

        while True:
            time.sleep(1)

    except KeyboardInterrupt:
        print("\n🛑 System Offline.")
