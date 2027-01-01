// Copyright (c) Johan Böhlin
// SPDX-License-Identifier: MIT

#include "MQTTRemote.h"
#include <algorithm>
#include <vector>

#define RETRY_CONNECT_WAIT_MS 3000

namespace {

/**
 * If a topic matches a subscribed topic, which can have the wildcards + for one level and # for the rest.
 */
bool topicMatches(const std::string &subscribed, const std::string &topic) {
  // Topics like $SYS/uptime are only for who asks for them.
  if (!topic.empty() && topic[0] == '$' && !subscribed.empty() && (subscribed[0] == '+' || subscribed[0] == '#')) {
    return false;
  }

  size_t subscribed_start = 0;
  size_t topic_start = 0;
  while (true) {
    const auto subscribed_end = std::min(subscribed.find('/', subscribed_start), subscribed.length());
    const auto topic_end = std::min(topic.find('/', topic_start), topic.length());
    const auto level_length = subscribed_end - subscribed_start;
    if (subscribed.compare(subscribed_start, level_length, "#") == 0) {
      return true;
    }
    if (subscribed.compare(subscribed_start, level_length, "+") != 0 &&
        subscribed.compare(subscribed_start, level_length, topic, topic_start, topic_end - topic_start) != 0) {
      return false;
    }
    if (topic_end == topic.length()) {
      // "a/#" is also for "a".
      return subscribed_end == subscribed.length() || subscribed.compare(subscribed_end, std::string::npos, "/#") == 0;
    }
    if (subscribed_end == subscribed.length()) {
      return false;
    }
    subscribed_start = subscribed_end + 1;
    topic_start = topic_end + 1;
  }
}

} // namespace

MQTTRemote::MQTTRemote(std::string client_id, std::string host, int port, std::string username, std::string password,
                       Configuration configuration)
    : _client_id(client_id), _host(host), _username(username), _password(password),
      _receive_verbose(configuration.receive_verbose), _mqtt_client(configuration.buffer_size) {
  _mqtt_client.begin(_host.c_str(), port, _wifi_client);
  _mqtt_client.setKeepAlive(configuration.keep_alive_s);
  std::function<void(MQTTClient * client, char topic[], char bytes[], int length)> callback =
      std::bind(&MQTTRemote::onMessage, this, std::placeholders::_1, std::placeholders::_2, std::placeholders::_3,
                std::placeholders::_4);
  _mqtt_client.onMessageAdvanced(callback);
}

void MQTTRemote::handle() {
  auto now = millis();
  auto connected = _mqtt_client.connected();

  if (!connected && (now - _last_connection_attempt_timestamp_ms > RETRY_CONNECT_WAIT_MS)) {
    Serial.print("MQTTRemote: Client not connected. Trying to connect... ");
    setupWill();
    auto r = _mqtt_client.connect(_client_id.c_str(), _username.c_str(), _password.c_str());
    if (r) {
      Serial.println("success!");

      // And publish that we are now online.
      publishMessageVerbose(_client_id + "/status", "online", true, 1);

      // Subscribe to all topics.
      for (const auto &subscription : _subscriptions) {
        _mqtt_client.subscribe(subscription.first.c_str());
      }
    } else {
      Serial.println(("failed :(, rc=" + std::to_string(_mqtt_client.lastError())).c_str());
    }
    _last_connection_attempt_timestamp_ms = now;
  } else if (connected) {
    _mqtt_client.loop();
  }

  if (_on_connection_change && connected != _was_connected) {
    _on_connection_change(connected);
  }
  _was_connected = connected;
}

bool MQTTRemote::publishMessage(std::string topic, std::string message, bool retain, uint8_t qos) {
  if (!connected()) {
    Serial.println(("MQTTRemote: Wanted to publish to topic " + topic + ", but no connection to server.").c_str());
    return false;
  }
  return _mqtt_client.publish(topic.c_str(), message.c_str(), retain, qos);
}

bool MQTTRemote::publishMessageVerbose(std::string topic, std::string message, bool retain, uint8_t qos) {
  if (!connected()) {
    Serial.println(("MQTTRemote: Wanted to publish to topic " + topic + ", but no connection to server.").c_str());
    return false;
  }
  Serial.print(("MQTTRemote: About to publish message '" + message + "' on topic '" + topic + "'...: ").c_str());
  bool r = publishMessage(topic, message, retain, qos);
  Serial.println(std::to_string(r).c_str());
  return r;
}

bool MQTTRemote::subscribe(std::string topic, IMQTTRemote::SubscriptionCallback message_callback) {
  if (_subscriptions.count(topic) > 0) {
    Serial.println(("MQTTRemote: Warning: Topic " + topic + " is already subscribed to.").c_str());
    return false;
  }

  _subscriptions.emplace(topic, message_callback);

  if (!connected()) {
    Serial.println("MQTTRemote: Not connected. Will subscribe once connected.");
    return false;
  }

  return _mqtt_client.subscribe(topic.c_str());
}

bool MQTTRemote::unsubscribe(std::string topic) {
  _subscriptions.erase(topic);
  return _mqtt_client.unsubscribe(topic.c_str());
}

void MQTTRemote::onMessage(MQTTClient *client, char topic_cstr[], char message_cstr[], int message_size) {
  std::string topic = std::string(topic_cstr);
  if (_receive_verbose) {
    Serial.print(("Received message with topic " + topic).c_str());
  }
  // Copies, as a callback can subscribe and unsubscribe.
  std::vector<SubscriptionCallback> callbacks;
  for (const auto &subscription : _subscriptions) {
    if (subscription.second && topicMatches(subscription.first, topic)) {
      callbacks.push_back(subscription.second);
    }
  }
  if (_receive_verbose) {
    Serial.print(callbacks.empty() ? " (NO callback found) " : " (callback found) ");
  }
  // Use message_size explicitly, so binary payloads (or payloads containing '\0') are not truncated.
  const std::string message(message_cstr, message_size);
  for (const auto &callback : callbacks) {
    callback(topic, message);
  }
  if (_receive_verbose) {
    Serial.println(("and size: " + std::to_string(message_size)).c_str());
  }
}

void MQTTRemote::setupWill() { _mqtt_client.setWill(std::string(_client_id + "/status").c_str(), "offline", true, 1); }
