/*
 * 智泳守护 - 智能泳帽ESP32固件
 * 功能：MS5837深度传感器读取 + 分级报警 + WebSocket通信
 * 
 * 硬件连接：
 * - MS5837传感器：SDA -> GPIO21, SCL -> GPIO22 (I2C)
 * - 蜂鸣器：GPIO25
 * 
 * 报警逻辑：
 * - 深度 > 报警深度(默认0.5m) 开始计时
 * - 5秒：初级警报(LOW) - 间隔鸣叫
 * - 10秒：中级警报(MEDIUM) - 快速鸣叫
 * - 15秒+：高级警报(HIGH) - 持续鸣叫
 */

#include <WiFi.h>
#include <WebSocketsClient.h>
#include <ArduinoJson.h>
#include <Wire.h>
#include <MS5837.h>

// ==================== 配置参数 ====================
const char* WIFI_SSID = "YourWiFiSSID";       // WiFi名称
const char* WIFI_PASSWORD = "YourWiFiPass";   // WiFi密码
const char* SERVER_IP = "192.168.1.100";      // 服务器IP地址
const int SERVER_PORT = 5000;                 // 服务器端口

// 泳帽编号（每个泳帽需要修改此值）
const int CAP_ID = 1;

// 报警深度配置（可从服务器同步）
float ALARM_DEPTH = 0.5;  // 默认0.5米

// ==================== 硬件引脚 ====================
const int BUZZER_PIN = 25;  // 蜂鸣器引脚

// ==================== 全局变量 ====================
MS5837 sensor;              // 深度传感器对象
WebSocketsClient webSocket; // WebSocket客户端

float currentDepth = 0.0;   // 当前深度
int duration = 0;           // 深水区停留时长（秒）
String alarmLevel = "SAFE"; // 报警等级
bool inAlarmZone = false;   // 是否在报警区域

unsigned long lastUpdateTime = 0;    // 上次更新时间
unsigned long lastAlarmTime = 0;     // 报警开始时间
unsigned long lastBuzzerTime = 0;    // 上次蜂鸣器触发时间

// ==================== 初始化函数 ====================
void setup() {
  Serial.begin(115200);
  Serial.println("智泳守护 - 智能泳帽启动...");
  
  // 初始化I2C
  Wire.begin(21, 22);  // SDA=GPIO21, SCL=GPIO22
  
  // 初始化MS5837传感器
  if (!sensor.init()) {
    Serial.println("MS5837传感器初始化失败！");
    while(1);  // 停止运行
  }
  sensor.setModel(MS5837::MS5837_30BA);  // 30巴型号
  sensor.setFluidDensity(997);           // 水密度
  Serial.println("MS5837传感器初始化成功");
  
  // 初始化蜂鸣器
  pinMode(BUZZER_PIN, OUTPUT);
  digitalWrite(BUZZER_PIN, LOW);
  
  // 连接WiFi
  connectWiFi();
  
  // 连接WebSocket服务器
  connectWebSocket();
  
  Serial.println("系统初始化完成！");
}

// ==================== 主循环 ====================
void loop() {
  // WebSocket循环处理
  webSocket.loop();
  
  // 每秒更新一次数据
  if (millis() - lastUpdateTime >= 1000) {
    lastUpdateTime = millis();
    
    // 读取深度数据
    readDepthSensor();
    
    // 判断报警状态
    checkAlarmStatus();
    
    // 控制蜂鸣器
    controlBuzzer();
    
    // 上传数据到服务器
    uploadData();
  }
}

// ==================== WiFi连接 ====================
void connectWiFi() {
  Serial.print("连接WiFi: ");
  Serial.println(WIFI_SSID);
  
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
  
  while (WiFi.status() != WL_CONNECTED) {
    delay(500);
    Serial.print(".");
  }
  
  Serial.println();
  Serial.print("WiFi连接成功！IP地址: ");
  Serial.println(WiFi.localIP());
}

// ==================== WebSocket连接 ====================
void connectWebSocket() {
  Serial.println("连接WebSocket服务器...");
  
  webSocket.begin(SERVER_IP, SERVER_PORT, "/ws");
  
  // WebSocket事件处理
  webSocket.onEvent(webSocketEvent);
  
  // 每5秒发送心跳
  webSocket.enableHeartbeat(5000);
  
  Serial.println("WebSocket连接初始化完成");
}

// ==================== WebSocket事件处理 ====================
void webSocketEvent(WStype_t type, uint8_t * payload, size_t length) {
  switch(type) {
    case WStype_DISCONNECTED:
      Serial.println("WebSocket断开连接");
      break;
      
    case WStype_CONNECTED:
      Serial.println("WebSocket连接成功");
      // 发送泳帽注册信息
      sendRegistration();
      break;
      
    case WStype_TEXT:
      // 接收服务器配置信息
      handleServerMessage((char*)payload);
      break;
      
    case WStype_ERROR:
      Serial.println("WebSocket错误");
      break;
  }
}

// ==================== 发送泳帽注册信息 ====================
void sendRegistration() {
  StaticJsonDocument<200> doc;
  doc["type"] = "register";
  doc["cap_id"] = CAP_ID;
  
  String message;
  serializeJson(doc, message);
  
  webSocket.sendTXT(message);
  Serial.println("泳帽注册信息已发送");
}

// ==================== 处理服务器消息 ====================
void handleServerMessage(char* message) {
  StaticJsonDocument<200> doc;
  DeserializationError error = deserializeJson(doc, message);
  
  if (error) {
    Serial.println("JSON解析失败");
    return;
  }
  
  // 接收报警深度配置
  if (doc.containsKey("alarm_depth")) {
    ALARM_DEPTH = doc["alarm_depth"];
    Serial.print("报警深度更新为: ");
    Serial.print(ALARM_DEPTH);
    Serial.println(" 米");
  }
}

// ==================== 读取深度传感器 ====================
void readDepthSensor() {
  sensor.read();
  
  // 获取深度（单位：米）
  currentDepth = sensor.depth();
  
  // 过滤异常数据（深度范围：0-3米）
  if (currentDepth < 0 || currentDepth > 3) {
    currentDepth = 0.0;
  }
  
  Serial.print("当前深度: ");
  Serial.print(currentDepth);
  Serial.println(" 米");
}

// ==================== 判断报警状态 ====================
void checkAlarmStatus() {
  // 判断是否在报警区域（深度 > 报警深度）
  if (currentDepth > ALARM_DEPTH) {
    if (!inAlarmZone) {
      // 刚进入报警区域
      inAlarmZone = true;
      lastAlarmTime = millis();
      duration = 0;
    } else {
      // 已在报警区域，累计时间
      duration = (millis() - lastAlarmTime) / 1000;
    }
    
    // 根据时间判断报警等级
    if (duration < 5) {
      alarmLevel = "SAFE";  // 安全状态（刚进入）
    } else if (duration >= 5 && duration < 10) {
      alarmLevel = "LOW";   // 初级警报
    } else if (duration >= 10 && duration < 15) {
      alarmLevel = "MEDIUM"; // 中级警报
    } else {
      alarmLevel = "HIGH";  // 高级警报
    }
  } else {
    // 离开报警区域，重置状态
    inAlarmZone = false;
    duration = 0;
    alarmLevel = "SAFE";
    lastAlarmTime = 0;
  }
  
  Serial.print("报警状态: ");
  Serial.print(alarmLevel);
  Serial.print(" | 持续时间: ");
  Serial.print(duration);
  Serial.println(" 秒");
}

// ==================== 控制蜂鸣器 ====================
void controlBuzzer() {
  if (alarmLevel == "SAFE") {
    // 安全状态：关闭蜂鸣器
    digitalWrite(BUZZER_PIN, LOW);
    return;
  }
  
  unsigned long currentTime = millis();
  
  if (alarmLevel == "LOW") {
    // 初级警报：间隔鸣叫（每2秒鸣叫0.5秒）
    if (currentTime - lastBuzzerTime >= 2000) {
      lastBuzzerTime = currentTime;
      tone(BUZZER_PIN, 1000, 500);  // 1kHz，持续0.5秒
    }
  } 
  else if (alarmLevel == "MEDIUM") {
    // 中级警报：快速鸣叫（每1秒鸣叫0.3秒）
    if (currentTime - lastBuzzerTime >= 1000) {
      lastBuzzerTime = currentTime;
      tone(BUZZER_PIN, 1500, 300);  // 1.5kHz，持续0.3秒
    }
  } 
  else if (alarmLevel == "HIGH") {
    // 高级警报：持续鸣叫
    tone(BUZZER_PIN, 2000);  // 2kHz持续鸣叫
  }
}

// ==================== 上传数据到服务器 ====================
void uploadData() {
  if (webSocket.isConnected()) {
    StaticJsonDocument<200> doc;
    doc["type"] = "data";
    doc["cap_id"] = CAP_ID;
    doc["depth"] = currentDepth;
    doc["alarm_level"] = alarmLevel;
    doc["duration"] = duration;
    
    String message;
    serializeJson(doc, message);
    
    webSocket.sendTXT(message);
    
    Serial.println("数据已上传: " + message);
  } else {
    Serial.println("WebSocket未连接，无法上传数据");
  }
}