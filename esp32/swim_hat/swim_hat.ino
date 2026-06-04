/*
 * 智泳守护 - 智能泳帽ESP32固件（解算板版本）
 * 功能：串口接收深度传感器解算板数据 + 分级报警 + Socket.IO通信
 * 
 * 硬件连接：
 * - 深度传感器解算板：TX → GPIO16 (RX2), RX → GPIO17 (TX2)
 * - 蜂鸣器：GPIO25
 * 
 * 解算板输出格式：T=XX.XXD=XX.XX\r\n
 * - T：温度（摄氏度）
 * - D：深度（米）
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

// ==================== 配置参数 ====================
const char* WIFI_SSID = "lIlIlIlI-2.4G";       // WiFi名称
const char* WIFI_PASSWORD = "18078993770";   // WiFi密码
const char* SERVER_IP = "192.168.5.94";      // 服务器IP地址
const int SERVER_PORT = 5000;                 // 服务器端口

// 泳帽编号（每个泳帽需要修改此值）
const int CAP_ID = 1;

// 报警深度配置（可从服务器同步）
float ALARM_DEPTH = 0.1;  // 默认0.1米

// 预警下沉时间配置（可从服务器同步，单位：秒）
int WARNING_TIME = 5;  // 默认5秒，超过此时间触发报警

// 深度零点校准：传感器在空气中可能有偏移（如0.12m）
// 低于此阈值的深度视为0（不在水中）
const float DEPTH_ZERO_POINT = 0.15;  // 0.15米以下视为空气中

// 液体密度配置（可通过解算板指令设置）
int FLUID_DENSITY = 997;  // 默认淡水密度997 kg/m³

// ==================== 硬件引脚 ====================
const int BUZZER_PIN = 25;  // 蜂鸣器引脚

// 串口引脚（Serial2）
#define RX2_PIN 16  // 解算板TX连接ESP32 RX2
#define TX2_PIN 17  // 解算板RX连接ESP32 TX2（可选）

// ==================== 全局变量 ====================
WebSocketsClient webSocket; // WebSocket客户端

float currentDepth = 0.0;   // 当前深度（米）
float currentTemp = 0.0;    // 当前温度（摄氏度）
int duration = 0;           // 深水区停留时长（秒）
String alarmLevel = "SAFE"; // 报警等级
bool inAlarmZone = false;   // 是否在报警区域

unsigned long lastUpdateTime = 0;    // 上次更新时间
unsigned long lastAlarmTime = 0;     // 报警开始时间
unsigned long lastBuzzerTime = 0;    // 上次蜂鸣器触发时间

String serialBuffer = "";  // 串口数据缓冲区

// Socket.IO连接状态
bool socketIOConnected = false;
unsigned long lastReconnectAttempt = 0;
const unsigned long RECONNECT_INTERVAL = 5000;  // 重连间隔5秒
int uploadFailCount = 0;  // 上传失败计数

// ==================== 初始化函数 ====================
void setup() {
  Serial.begin(115200);
  Serial.println("智泳守护 - 智能泳帽启动...");
  
  // 初始化串口2（与解算板通信）
  // 常见波特率：9600, 115200 - 如果收到乱码请切换
  Serial2.begin(115200, SERIAL_8N1, RX2_PIN, TX2_PIN);
  Serial.println("串口2初始化成功（解算板通信，波特率115200）");
  
  // 发送液体密度配置到解算板
  sendFluidDensityConfig();
  
  // 初始化蜂鸣器
  pinMode(BUZZER_PIN, OUTPUT);
  digitalWrite(BUZZER_PIN, LOW);
  Serial.println("蜂鸣器初始化成功");
  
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
  
  // 检查连接状态，断开时自动重连
  if (!webSocket.isConnected()) {
    socketIOConnected = false;
    unsigned long now = millis();
    if (now - lastReconnectAttempt >= RECONNECT_INTERVAL) {
      lastReconnectAttempt = now;
      Serial.println("尝试重新连接...");
      
      // 检查WiFi连接
      if (WiFi.status() != WL_CONNECTED) {
        Serial.println("WiFi断开，重新连接...");
        connectWiFi();
      }
      
      connectWebSocket();
    }
  }
  
  // 读取解算板串口数据
  readSerialData();
  
  // 每秒更新一次数据
  if (millis() - lastUpdateTime >= 1000) {
    lastUpdateTime = millis();
    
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
  
  int retry = 0;
  while (WiFi.status() != WL_CONNECTED && retry < 40) {
    delay(500);
    Serial.print(".");
    retry++;
  }
  
  if (WiFi.status() == WL_CONNECTED) {
    Serial.println();
    Serial.print("WiFi连接成功！IP地址: ");
    Serial.println(WiFi.localIP());
  } else {
    Serial.println();
    Serial.println("WiFi连接失败！");
  }
}

// ==================== WebSocket连接 ====================
void connectWebSocket() {
  Serial.println("连接WebSocket服务器...");
  
  // Socket.IO连接路径格式
  String socketIOPath = "/socket.io/?EIO=4&transport=websocket";
  
  webSocket.begin(SERVER_IP, SERVER_PORT, socketIOPath);
  
  // WebSocket事件处理
  webSocket.onEvent(webSocketEvent);
  
  // 禁用WebSocketsClient自带心跳，使用Socket.IO协议的心跳机制
  // Socket.IO通过"2"(PING)/"3"(PONG)文本消息维持连接
  // 不调用 enableHeartbeat()
  
  Serial.println("WebSocket连接初始化完成");
  Serial.print("服务器: ");
  Serial.print(SERVER_IP);
  Serial.print(":");
  Serial.println(SERVER_PORT);
  Serial.print("路径: ");
  Serial.println(socketIOPath);
}

// ==================== WebSocket事件处理 ====================
void webSocketEvent(WStype_t type, uint8_t * payload, size_t length) {
  switch(type) {
    case WStype_DISCONNECTED:
      Serial.println("WebSocket断开连接");
      socketIOConnected = false;
      lastReconnectAttempt = millis();
      break;
      
    case WStype_CONNECTED:
      Serial.println("WebSocket连接成功（等待Socket.IO握手...）");
      socketIOConnected = false;  // 等待Socket.IO协议确认
      break;
      
    case WStype_TEXT:
      // 处理Socket.IO协议数据包
      handleSocketIOPacket((char*)payload);
      break;
      
    case WStype_BIN:
      Serial.println("收到二进制数据（忽略）");
      break;
      
    case WStype_ERROR:
      Serial.println("WebSocket错误");
      socketIOConnected = false;
      break;
  }
}

// ==================== 处理Socket.IO协议数据包 ====================
void handleSocketIOPacket(char* payload) {
  String data = String(payload);
  
  if (data.length() == 0) return;
  
  // Socket.IO数据包类型由第一个字符决定
  char packetType = data.charAt(0);
  
  switch(packetType) {
    case '0':
      // CONNECT包：0{"sid":"xxx","upgrades":[],...}
      Serial.println("[Socket.IO] 收到CONNECT包，发送命名空间连接请求");
      // 发送命名空间连接请求：40
      webSocket.sendTXT("40");
      break;
      
    case '2':
      // PING包：服务器发送"2"，客户端需要回应"3"
      webSocket.sendTXT("3");
      // 不打印日志，避免刷屏
      break;
      
    case '3':
      // PONG包：客户端PONG回应（不需要处理）
      break;
      
    case '4':
      // MESSAGE包：4x格式
      if (data.length() > 1) {
        char subType = data.charAt(1);
        switch(subType) {
          case '0':
            // 40 = 命名空间连接确认
            Serial.println("[Socket.IO] 命名空间连接成功！");
            socketIOConnected = true;
            // 命名空间确认后才能发送事件
            sendRegistration();
            break;
            
          case '2': {
            // 42 = EVENT数据：42["event_name",{data}]
            // 也可能是 42<ack_id>["event_name",{data}]
            // 查找JSON数组起始位置
            int jsonStart = data.indexOf('[', 2);
            if (jsonStart > 0) {
              handleSocketIOEvent(data.substring(jsonStart));
            } else {
              Serial.print("[Socket.IO] EVENT格式异常: ");
              Serial.println(data);
            }
            break;
          }
            
          case '4':
            // 44 = ERROR
            Serial.print("[Socket.IO] 错误: ");
            Serial.println(data.substring(2));
            break;
            
          default:
            Serial.print("[Socket.IO] 未知MESSAGE子类型: 4");
            Serial.println(subType);
            break;
        }
      }
      break;
      
    default:
      Serial.print("[Socket.IO] 未知包类型: ");
      Serial.print(packetType);
      Serial.print(" 数据: ");
      Serial.println(data);
      break;
  }
}

// ==================== 处理Socket.IO EVENT数据 ====================
void handleSocketIOEvent(String eventData) {
  // Socket.IO EVENT格式：["event_name",{data}]
  
  StaticJsonDocument<512> doc;
  DeserializationError error = deserializeJson(doc, eventData);
  
  if (error) {
    Serial.print("[Socket.IO] JSON解析失败: ");
    Serial.println(error.c_str());
    Serial.print("[Socket.IO] 原始数据: ");
    Serial.println(eventData);
    return;
  }
  
  // 检查是否为数组格式
  if (!doc.is<JsonArray>() || doc.size() < 1) {
    Serial.print("[Socket.IO] 事件格式错误: ");
    Serial.println(eventData);
    return;
  }
  
  // 获取事件名称
  String eventName = doc[0].as<String>();
  
  Serial.print("[Socket.IO] 事件: ");
  Serial.println(eventName);
  
  // 根据事件名称处理数据
  if (eventName == "config") {
    // 配置事件
    if (doc.size() > 1 && doc[1].is<JsonObject>()) {
      JsonObject configData = doc[1].as<JsonObject>();
      if (configData.containsKey("alarm_depth")) {
        ALARM_DEPTH = configData["alarm_depth"];
        Serial.print("报警深度更新为: ");
        Serial.print(ALARM_DEPTH);
        Serial.println(" m");
      }
      if (configData.containsKey("warning_time")) {
        WARNING_TIME = configData["warning_time"];
        Serial.print("预警下沉时间更新为: ");
        Serial.print(WARNING_TIME);
        Serial.println(" 秒");
      }
    }
  } else if (eventName == "connected") {
    // 连接确认事件
    Serial.println("服务器确认连接成功！");
  }
}

// ==================== 发送泳帽注册信息 ====================
void sendRegistration() {
  // Socket.IO EVENT格式：42["event_name",{data}]
  StaticJsonDocument<200> doc;
  doc["type"] = "register";
  doc["cap_id"] = CAP_ID;
  
  String jsonData;
  serializeJson(doc, jsonData);
  
  // 构造Socket.IO EVENT包：42["register",{data}]
  String socketIOMessage = "42[\"register\"," + jsonData + "]";
  
  webSocket.sendTXT(socketIOMessage);
  Serial.println("泳帽注册信息已发送");
}

// ==================== 发送液体密度配置到解算板 ====================
void sendFluidDensityConfig() {
  String configCmd = "!F" + String(FLUID_DENSITY) + "\r\n";
  Serial2.print(configCmd);
  Serial.print("发送液体密度配置: ");
  Serial.println(configCmd);
  delay(100);  // 等待解算板处理
}

// 串口调试计数器
unsigned long lastSerialDebugTime = 0;
int serialDebugCount = 0;

// ==================== 读取解算板串口数据 ====================
void readSerialData() {
  while (Serial2.available()) {
    char c = Serial2.read();
    serialBuffer += c;
    serialDebugCount++;
    
    // 检查是否收到完整的数据包（以\r\n或\n结尾）
    if (serialBuffer.endsWith("\r\n") || serialBuffer.endsWith("\n")) {
      // 解析数据
      parseSensorData(serialBuffer);
      serialBuffer = "";  // 清空缓冲区
    }
    
    // 防止缓冲区溢出
    if (serialBuffer.length() > 100) {
      Serial.print("[串口] 缓冲区溢出，丢弃数据: ");
      Serial.println(serialBuffer);
      serialBuffer = "";
    }
  }
  
  // 每5秒打印一次串口调试信息
  unsigned long now = millis();
  if (now - lastSerialDebugTime >= 5000) {
    lastSerialDebugTime = now;
    if (serialDebugCount == 0) {
      Serial.println("[串口调试] Serial2未收到任何数据，请检查：");
      Serial.println("  1. 解算板是否已供电（VCC/GND已连接）");
      Serial.println("  2. 解算板TX是否连接到ESP32 GPIO16(RX2)");
      Serial.println("  3. 解算板波特率是否为9600");
    } else {
      Serial.print("[串口调试] 已收到 ");
      Serial.print(serialDebugCount);
      Serial.print(" 字节，当前缓冲区: [");
      Serial.print(serialBuffer);
      Serial.println("]");
      serialDebugCount = 0;
    }
  }
}

// ==================== 解析传感器数据 ====================
void parseSensorData(String data) {
  // 实际解算板输出格式：Depth:0.12m Temp:27.16C
  // 去掉末尾的\r和\n
  data.trim();
  
  Serial.print("收到解算板数据: ");
  Serial.println(data);
  
  // 查找 Depth: 和 Temp: 关键字
  int depthIndex = data.indexOf("Depth:");
  int tempIndex = data.indexOf("Temp:");
  
  if (depthIndex != -1 && tempIndex != -1) {
    // 提取深度值：Depth:0.12m
    String depthStr = data.substring(depthIndex + 6, tempIndex);
    depthStr.trim();
    depthStr.remove(depthStr.indexOf('m'));  // 去掉'm'单位
    currentDepth = depthStr.toFloat();
    
    // 提取温度值：Temp:27.16C
    String tempStr = data.substring(tempIndex + 5);
    tempStr.trim();
    tempStr.remove(tempStr.indexOf('C'));  // 去掉'C'单位
    currentTemp = tempStr.toFloat();
    
    // 过滤异常数据（深度范围：0-3米）
    if (currentDepth < 0 || currentDepth > 3) {
      currentDepth = 0.0;
    }
    
    // 零点校准：低于阈值的深度视为0（传感器在空气中）
    if (currentDepth < DEPTH_ZERO_POINT) {
      currentDepth = 0.0;
    }
    
    Serial.print("温度: ");
    Serial.print(currentTemp);
    Serial.print(" C | 深度: ");
    Serial.print(currentDepth);
    Serial.println(" m");
  } else {
    Serial.println("数据格式错误，无法解析");
  }
}

// ==================== 判断报警状态 ====================
void checkAlarmStatus() {
  // 判断是否在报警区域（深度 > 报警深度）
  if (currentDepth > ALARM_DEPTH) {
    if (!inAlarmZone) {
      // 刚进入报警区域
      inAlarmZone = true;
      lastAlarmTime = millis();
      duration = 1;  // 开始计时，至少1秒
    } else {
      // 已在报警区域，累计时间
      duration = (millis() - lastAlarmTime) / 1000;
      if (duration < 1) duration = 1;  // 确保至少1秒
    }
    
    // 根据预警下沉时间判断报警等级
    if (duration < WARNING_TIME) {
      alarmLevel = "LOW";    // 预警（下沉时间未超阈值）
    } else if (duration < WARNING_TIME * 2) {
      alarmLevel = "MEDIUM"; // 报警（下沉时间超过阈值1倍）
    } else {
      alarmLevel = "HIGH";   // 严重报警（下沉时间超过阈值2倍）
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
  if (alarmLevel == "SAFE" || alarmLevel == "LOW") {
    // 安全或仅预警（下沉时间未超阈值）：关闭蜂鸣器
    digitalWrite(BUZZER_PIN, LOW);
    return;
  }
  
  unsigned long currentTime = millis();
  
  if (alarmLevel == "MEDIUM") {
    // 报警（下沉时间超过阈值）：快速鸣叫（每1秒鸣叫0.3秒）
    if (currentTime - lastBuzzerTime >= 1000) {
      lastBuzzerTime = currentTime;
      tone(BUZZER_PIN, 1500, 300);  // 1.5kHz，持续0.3秒
    }
  } 
  else if (alarmLevel == "HIGH") {
    // 严重报警（下沉时间超过阈值2倍）：持续鸣叫
    tone(BUZZER_PIN, 2000);  // 2kHz持续鸣叫
  }
}

// ==================== 上传数据到服务器 ====================
void uploadData() {
  if (!socketIOConnected) {
    uploadFailCount++;
    // 每10秒打印一次，避免刷屏
    if (uploadFailCount % 10 == 1) {
      Serial.println("Socket.IO未连接，无法上传数据");
    }
    return;
  }
  
  uploadFailCount = 0;
  
  StaticJsonDocument<256> doc;
  doc["type"] = "data";
  doc["cap_id"] = CAP_ID;
  doc["depth"] = currentDepth;
  doc["temp"] = currentTemp;
  doc["alarm_level"] = alarmLevel;
  doc["duration"] = duration;
  
  String jsonData;
  serializeJson(doc, jsonData);
  
  // 构造Socket.IO EVENT包：42["data",{data}]
  String socketIOMessage = "42[\"data\"," + jsonData + "]";
  
  webSocket.sendTXT(socketIOMessage);
  
  Serial.print("数据已上传: depth=");
  Serial.print(currentDepth);
  Serial.print("m alarm=");
  Serial.println(alarmLevel);
}
