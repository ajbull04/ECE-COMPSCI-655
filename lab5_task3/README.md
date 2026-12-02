# Lab 5 Task 3

This project combines the existing ESP32-S3-BOX-3 DHT11/LCD code from
`lab3_task1` with the Wi-Fi and HTTP client code from `lab4_task3`.

The ESP32 reads temperature in Celsius and relative humidity every 30 seconds,
updates the LCD in place, and sends this JSON to the Flask server:

```json
{"temp": 23.0, "humidity": 55.0}
```

## Flask and PostgreSQL

Create the database once:

```sh
createdb --host 127.0.0.1 --username postgres lab5
```

Then start the local server:

```sh
cd server
python3 -m venv .venv
source .venv/bin/activate
pip install -r requirements.txt
export DB_PASSWORD='your-postgres-password'
python app.py
```

The app creates the `sensor_readings` table automatically. It exposes:

- `POST /data` to store `temp` and `humidity`
- `GET /data?limit=100` to inspect recent readings
- `GET /health` to check the database connection

Test it locally with:

```sh
curl -X POST http://127.0.0.1:5000/data \
  -H 'Content-Type: application/json' \
  -d '{"temp":23.5,"humidity":55.2}'
```

## ESP32 configuration

Run `idf.py menuconfig`, open **Example Configuration**, and set:

- Wi-Fi SSID
- Wi-Fi password (leave empty for an open network such as DukeVisitor)
- Flask POST endpoint, for example `http://203.0.113.10/data`

The endpoint intentionally contains a placeholder until the AWS public IP is
known. No files or settings on the AWS server are changed by this project.
