import os
from numbers import Real

import psycopg2
from flask import Flask, jsonify, request
from psycopg2.extras import RealDictCursor


app = Flask(__name__)


def database_config():
    return {
        "dbname": "lab5",
        "user": "postgres",
        "password": "PASSWORD",
        "host": "127.0.0.1",
        "port": "5432",
    }


def connect_database():
    return psycopg2.connect(**database_config())


def create_table():
    with connect_database() as connection:
        with connection.cursor() as cursor:
            cursor.execute(
                """
                CREATE TABLE IF NOT EXISTS TEMP (
                    timestamp TIMESTAMP DEFAULT NOW(),
                    temp FLOAT NOT NULL,
                    humidity FLOAT NOT NULL
                )
                """
            )


def valid_number(value):
    return isinstance(value, Real) and not isinstance(value, bool)


@app.get("/health")
def health():
    try:
        with connect_database() as connection:
            with connection.cursor() as cursor:
                cursor.execute("SELECT 1")
        return jsonify(status="ok", database=database_config()["dbname"])
    except psycopg2.Error as error:
        app.logger.error("Database health check failed: %s", error)
        return jsonify(status="error", message="database unavailable"), 503


@app.post("/data")
def store_reading():
    payload = request.get_json(silent=True)
    if not isinstance(payload, dict):
        return jsonify(error="request body must be a JSON object"), 400

    temp = payload.get("temp")
    humidity = payload.get("humidity")
    if not valid_number(temp) or not valid_number(humidity):
        return jsonify(error="temp and humidity must be numbers"), 400

    try:
        with connect_database() as connection:
            with connection.cursor(cursor_factory=RealDictCursor) as cursor:
                cursor.execute(
                    """
                    INSERT INTO TEMP (temp, humidity)
                    VALUES (%s, %s)
                    RETURNING timestamp, temp, humidity
                    """,
                    (float(temp), float(humidity)),
                )
                reading = cursor.fetchone()
        return jsonify(reading), 201
    except psycopg2.Error as error:
        app.logger.error("Could not insert sensor reading: %s", error)
        return jsonify(error="database insert failed"), 500


@app.get("/data")
def recent_readings():
    try:
        limit = min(max(int(request.args.get("limit", 100)), 1), 1000)
    except ValueError:
        return jsonify(error="limit must be an integer"), 400

    try:
        with connect_database() as connection:
            with connection.cursor(cursor_factory=RealDictCursor) as cursor:
                cursor.execute(
                    """
                    SELECT timestamp, temp, humidity
                    FROM TEMP
                    ORDER BY timestamp DESC
                    LIMIT %s
                    """,
                    (limit,),
                )
                readings = cursor.fetchall()
        return jsonify(readings)
    except psycopg2.Error as error:
        app.logger.error("Could not query sensor readings: %s", error)
        return jsonify(error="database query failed"), 500


if __name__ == "__main__":
    create_table()
    app.run(
        host="0.0.0.0",
        port=int("5000"),
        debug=False,
    )
