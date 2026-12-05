// Cloud path: NTP time + MQTT to NETPIE, publishing the node table every PUBLISH_PERIOD_MS (30 s).
#pragma once
#include <stdint.h>

// Call after Wi-Fi is started. Creates cloud_task (priority 2).
void cloud_start();

// The MQTT TLS session keeps NETPIE's whole certificate chain in RAM (8883 serves a public RSA chain),
// which leaves too little for a second TLS handshake. notify_task calls cloud_pause() before its
// Discord post: cloud_task closes MQTT and returns true once it is closed (false after timeout_ms).
// cloud_resume() lets it reconnect at once. A pause is not counted as an MQTT drop or offline time.
bool cloud_pause(uint32_t timeout_ms);
void cloud_resume();
