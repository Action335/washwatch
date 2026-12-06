#include "control.h"

#include <Arduino.h>
#include <DHT.h>

#include "persist.h"
#include "rain_watch.h"
#include "state.h"

// Pins as tested in Wokwi.
constexpr int PIN_PIR = 27;
constexpr int PIN_DHT = 4;
constexpr int PIN_RAIN = 34;  // ADC1 only: ADC2 pins stop working when Wi-Fi is on
constexpr int PIN_DIAL[WASHER_COUNT] = {13, 26};
constexpr int PIN_FLAG[WASHER_COUNT] = {14, 32};

// Each washer has its own paper dial face, scaled to its cycle (washer 2 runs ~83 min).
constexpr int DIAL_MAX_MIN[WASHER_COUNT] = {60, 90};
constexpr int FLAG_DOWN = 0, FLAG_UP = 90;
constexpr uint32_t LOOP_MS = 200;
// The real gateway uses the course kit's DHT11 (KY-015); Wokwi only has a DHT22, so
// gateway_sim sets -DDHT_TYPE=DHT22. Both are fine with one read every 2 s.
#ifndef DHT_TYPE
#define DHT_TYPE DHT11
#endif
constexpr uint32_t DHT_PERIOD_MS = 2000;

// Servos share the board's 5 V, and a servo starting to move pulls a current spike; with all four
// driven at once, plus Wi-Fi TX on a weak link, the gateway browned out (6 Dec 2026 10:53, reset
// mid-cycle). So only one servo moves at a time, and only when its angle changes; after
// SERVO_SETTLE_MS its pulses stop (the light dial and flag stay put on gear friction), so idle
// servos draw nothing and can't hum or jitter.
constexpr uint32_t SERVO_SETTLE_MS = 700;  // SG90: ~0.3 s for 180 deg, with margin
constexpr uint32_t SERVO_HZ = 50, SERVO_BITS = 16, SERVO_PERIOD_US = 20000;
constexpr int SERVO_MIN_US = 544, SERVO_MAX_US = 2400;  // the ESP32Servo defaults used until now
constexpr size_t SERVO_COUNT = 2 * WASHER_COUNT;  // index 2i = washer i's dial, 2i+1 its flag

constexpr UBaseType_t CONTROL_TASK_PRIO = 4;  // below receive, above cloud
constexpr uint32_t CONTROL_TASK_STACK = 4096;

static DHT dht(PIN_DHT, DHT_TYPE);
static RainWatch rain_watch;

static int servo_pin(size_t s) { return s % 2 == 0 ? PIN_DIAL[s / 2] : PIN_FLAG[s / 2]; }
static int servo_deg[SERVO_COUNT];  // last angle sent; -1 = unknown (after boot)
static int moving = -1;             // the servo being driven now, or -1
static uint32_t moving_since = 0;
static size_t next_servo = 0;       // round robin, so a busy dial can't starve a flag

static void servo_pulse(size_t s, int deg) {
  uint32_t us = map(deg, 0, 180, SERVO_MIN_US, SERVO_MAX_US);
  ledcWrite(s, us * ((1u << SERVO_BITS) - 1) / SERVO_PERIOD_US);
}

// Drives at most one servo towards its target; call every loop.
static void servo_step(const int target[SERVO_COUNT], uint32_t now) {
  if (moving >= 0) {
    if (now - moving_since < SERVO_SETTLE_MS) return;
    ledcWrite(moving, 0);  // no pulses: the servo stops driving
    moving = -1;
  }
  for (size_t k = 0; k < SERVO_COUNT; k++) {
    size_t s = (next_servo + k) % SERVO_COUNT;
    if (servo_deg[s] == target[s]) continue;
    servo_pulse(s, target[s]);
    servo_deg[s] = target[s];
    moving = s;
    moving_since = now;
    next_servo = (s + 1) % SERVO_COUNT;
    return;
  }
}

static int dial_angle(uint16_t minutes, int max_min) {
  return map(constrain(minutes, 0, max_min), 0, max_min, 180, 0);
}

static void control_task(void*) {
  uint32_t last_dht = millis() - DHT_PERIOD_MS;
  TickType_t wake = xTaskGetTickCount();
  for (;;) {
    vTaskDelayUntil(&wake, pdMS_TO_TICKS(LOOP_MS));
    uint32_t now = millis();

    // Slow sensor reads happen outside the lock.
    bool pir = digitalRead(PIN_PIR) == HIGH;
    uint16_t rain = analogRead(PIN_RAIN);
    if (rain_watch.update(rain, now)) {
      Notice n = {0, CycleEvent::None, true};
      xQueueSend(q_notices, &n, 0);  // a full queue drops it rather than stall the servos
    }
    bool read_dht = now - last_dht >= DHT_PERIOD_MS;
    float t = NAN, h = NAN;
    if (read_dht) {
      last_dht = now;
      t = dht.readTemperature();
      h = dht.readHumidity();
    }

    int target[SERVO_COUNT];
    xSemaphoreTake(g_state_mtx, portMAX_DELAY);
    g_env.pir = pir;
    g_env.rain_raw = rain;
    if (read_dht) {
      g_env.temp_c = t;
      g_env.rh = h;
    }
    for (size_t i = 0; i < WASHER_COUNT; i++) {
      const WasherCycle& c = g_washers[i].cycle;
      target[2 * i] = dial_angle(c.minutes_left(now), DIAL_MAX_MIN[i]);
      target[2 * i + 1] = c.state() == WasherState::Done ? FLAG_UP : FLAG_DOWN;
    }
    xSemaphoreGive(g_state_mtx);

    servo_step(target, now);
    persist_tick(now);
  }
}

void control_start() {
  pinMode(PIN_PIR, INPUT);
  analogReadResolution(12);
  dht.begin();
  for (size_t s = 0; s < SERVO_COUNT; s++) {
    ledcSetup(s, SERVO_HZ, SERVO_BITS);
    ledcWrite(s, 0);
    ledcAttachPin(servo_pin(s), s);
    servo_deg[s] = -1;  // unknown: each one is driven to its target once, one after another
  }
  xTaskCreate(control_task, "control", CONTROL_TASK_STACK, nullptr, CONTROL_TASK_PRIO, nullptr);
}
