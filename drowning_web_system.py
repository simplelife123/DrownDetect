# -*- coding: utf-8 -*-
"""
智泳守护：AI视觉与智能泳帽融合的防溺水预警系统
2026海峡两岸学生作品赛 | 答辩专用
支持ESP32真实硬件数据 + WebSocket实时通信
"""
from flask import Flask, render_template, jsonify, request
from flask_socketio import SocketIO, emit
import threading
import time
import random
import sqlite3
from datetime import datetime
import copy
import json

# ===================== 系统核心参数 =====================
DEPTH_THRESHOLD = 1.5  # 深水区阈值（米）
ALARM_DEPTH = 0.1      # 报警深度阈值（米，可配置）

# 预警/报警阈值（秒）
WARNING_TIME = 5       # 预警下沉时间阈值（秒，可配置）
ALARM_TIME = 11        # 报警弹窗阈值（秒）

CAP_COUNT = 13  # 13个智能泳帽

# 泳帽数据存储 - 初始化多样化状态
CAPS_DATA = []
for i in range(CAP_COUNT):
    # 根据泳帽编号分配不同的初始状态
    if i < 5:  # 前5个泳帽：安全状态（浅水区）
        CAPS_DATA.append({
            "id": i + 1,
            "depth": round(random.uniform(0.0, 1.4), 2),  # 浅水区深度
            "duration": 0,
            "status": "正常",
            "is_alarm": False,
            "is_warning": False,
            "in_deep_zone": False,
            "zone_timer": 0,
            "stay_duration": 0
        })
    elif i < 10:  # 中间5个泳帽：预警状态（深水区，停留5-10秒）
        CAPS_DATA.append({
            "id": i + 1,
            "depth": round(random.uniform(1.5, 2.0), 2),  # 深水区深度
            "duration": random.randint(5, 10),  # 预警时长
            "status": "预警",
            "is_alarm": False,
            "is_warning": True,
            "in_deep_zone": True,
            "zone_timer": random.randint(1, 2),
            "stay_duration": random.randint(5, 10)
        })
    else:  # 后3个泳帽：报警状态（深水区，停留10-15秒）
        CAPS_DATA.append({
            "id": i + 1,
            "depth": round(random.uniform(1.5, 2.0), 2),  # 深水区深度
            "duration": random.randint(10, 15),  # 报警时长
            "status": "报警",
            "is_alarm": True,
            "is_warning": False,
            "in_deep_zone": True,
            "zone_timer": random.randint(2, 3),
            "stay_duration": random.randint(10, 15)
        })

ALARM_LOG = []
WARNING_LOG = []  # 预警日志

# 线程锁，保护共享数据
data_lock = threading.Lock()

# ESP32连接状态
ESP32_CONNECTED = {}  # 记录每个泳帽的连接状态

# 模拟数据开关（默认关闭）
SIMULATION_ENABLED = False  # True: 开启模拟数据, False: 关闭模拟数据

# ===================== Flask + SocketIO 初始化 =====================
app = Flask(__name__)
app.config['JSON_ASCII'] = False
app.config['SECRET_KEY'] = 'smart-swim-secret-2026'

# 初始化SocketIO（支持WebSocket）
socketio = SocketIO(app, cors_allowed_origins="*", async_mode='threading')

# ===================== 数据库 =====================
def init_database():
    conn = sqlite3.connect('drowning_alarm.db')
    cursor = conn.cursor()
    
    # 报警记录表
    cursor.execute('''CREATE TABLE IF NOT EXISTS alarm_records
        (id INTEGER PRIMARY KEY AUTOINCREMENT,
         alarm_time TEXT NOT NULL,
         cap_id INT NOT NULL,
         depth REAL NOT NULL,
         alarm_type TEXT NOT NULL)''')
    
    # 报警深度配置表
    cursor.execute('''CREATE TABLE IF NOT EXISTS config
        (id INTEGER PRIMARY KEY AUTOINCREMENT,
         config_key TEXT UNIQUE NOT NULL,
         config_value REAL NOT NULL,
         update_time TEXT NOT NULL)''')
    
    # 初始化默认报警深度
    cursor.execute('''INSERT OR IGNORE INTO config VALUES 
        (1, 'alarm_depth', 0.1, '2026-01-01 00:00:00')''')
    
    conn.commit()
    conn.close()

def save_alarm(cap_id, depth, alarm_type="紧急报警"):
    now = datetime.now().strftime("%Y-%m-%d %H:%M:%S")
    conn = sqlite3.connect('drowning_alarm.db')
    conn.cursor().execute(
        "INSERT INTO alarm_records VALUES (NULL,?,?,?,?)",
        (now, cap_id, depth, alarm_type)
    )
    conn.commit()
    conn.close()

def get_alarm_depth():
    """从数据库获取报警深度配置"""
    conn = sqlite3.connect('drowning_alarm.db')
    cursor = conn.cursor()
    cursor.execute("SELECT config_value FROM config WHERE config_key='alarm_depth'")
    result = cursor.fetchone()
    conn.close()
    return result[0] if result else 0.5

def update_alarm_depth(new_depth):
    """更新报警深度配置"""
    now = datetime.now().strftime("%Y-%m-%d %H:%M:%S")
    conn = sqlite3.connect('drowning_alarm.db')
    conn.cursor().execute(
        "UPDATE config SET config_value=?, update_time=? WHERE config_key='alarm_depth'",
        (new_depth, now)
    )
    conn.commit()
    conn.close()
    # 同步更新全局变量
    global ALARM_DEPTH
    ALARM_DEPTH = new_depth

# ===================== WebSocket事件处理 =====================
@socketio.on('connect')
def handle_connect():
    """客户端连接事件"""
    print(f"客户端连接: {request.sid}")
    emit('connected', {'status': 'ok'})

@socketio.on('disconnect')
def handle_disconnect():
    """客户端断开连接"""
    print(f"客户端断开: {request.sid}")
    # 清除ESP32连接记录
    for cap_id, sid in list(ESP32_CONNECTED.items()):
        if sid == request.sid:
            ESP32_CONNECTED.pop(cap_id)
            print(f"泳帽 {cap_id} 断开连接")

@socketio.on('register')
def handle_register(data):
    """ESP32泳帽注册"""
    cap_id = data.get('cap_id')
    if cap_id:
        ESP32_CONNECTED[cap_id] = request.sid
        print(f"泳帽 {cap_id} 注册成功")
        
        # 发送当前配置到ESP32
        emit('config', {'alarm_depth': ALARM_DEPTH, 'warning_time': WARNING_TIME})

@socketio.on('data')
def handle_data(data):
    """接收ESP32上传的深度数据"""
    try:
        cap_id = data.get('cap_id')
        depth = data.get('depth')
        alarm_level = data.get('alarm_level')
        duration = data.get('duration')
        
        print(f"收到泳帽 {cap_id} 数据: 深度={depth}m, 等级={alarm_level}, 时长={duration}s")
        
        # 更新泳帽数据
        with data_lock:
            if cap_id and 1 <= cap_id <= CAP_COUNT:
                cap = CAPS_DATA[cap_id - 1]
                cap['depth'] = depth
                
                # 根据ESP32上传的报警等级更新状态
                if alarm_level == 'SAFE':
                    cap['status'] = '正常'
                    cap['duration'] = 0
                    cap['is_alarm'] = False
                    cap['is_warning'] = False
                elif alarm_level == 'LOW':
                    cap['status'] = '预警'
                    cap['duration'] = duration
                    cap['is_alarm'] = False
                    cap['is_warning'] = True
                    
                    # 记录预警日志
                    warning_msg = {
                        "time": datetime.now().strftime("%H:%M:%S"),
                        "cap_id": cap_id,
                        "depth": depth,
                        "duration": duration,
                        "msg": f"泳帽{cap_id} 进入预警状态！"
                    }
                    WARNING_LOG.append(warning_msg)
                    save_alarm(cap_id, depth, "预警")
                    
                elif alarm_level == 'MEDIUM':
                    cap['status'] = '报警'
                    cap['duration'] = duration
                    cap['is_alarm'] = True
                    cap['is_warning'] = False
                    
                    # 记录报警日志
                    alarm_msg = {
                        "time": datetime.now().strftime("%H:%M:%S"),
                        "cap_id": cap_id,
                        "depth": depth,
                        "duration": duration,
                        "msg": f"泳帽{cap_id} 检测到溺水！"
                    }
                    ALARM_LOG.append(alarm_msg)
                    save_alarm(cap_id, depth, "紧急报警")
                    
                elif alarm_level == 'HIGH':
                    cap['status'] = '报警'
                    cap['duration'] = duration
                    cap['is_alarm'] = True
                    cap['is_warning'] = False
                    
                    # 记录严重报警日志
                    alarm_msg = {
                        "time": datetime.now().strftime("%H:%M:%S"),
                        "cap_id": cap_id,
                        "depth": depth,
                        "duration": duration,
                        "msg": f"泳帽{cap_id} 严重溺水警告！",
                        "critical": True
                    }
                    ALARM_LOG.append(alarm_msg)
                    save_alarm(cap_id, depth, "严重报警")
                
                # 广播更新到所有Web客户端
                broadcast_data = {
                    'caps': copy.deepcopy(CAPS_DATA),
                    'log': copy.deepcopy(ALARM_LOG[-20:]),
                    'warning_log': copy.deepcopy(WARNING_LOG[-20:]),
                    'simulation_enabled': SIMULATION_ENABLED
                }
                # 模拟数据关闭时，只广播ESP32连接的泳帽
                if not SIMULATION_ENABLED:
                    connected_ids = list(ESP32_CONNECTED.keys())
                    broadcast_data['caps'] = [cap for cap in broadcast_data['caps'] if cap["id"] in connected_ids]
                
                socketio.emit('caps_update', broadcast_data)
                
    except Exception as e:
        print(f"处理ESP32数据错误: {e}")

# ===================== 模拟数据生成（无ESP32时使用） =====================
def monitor_caps_simulation():
    """模拟泳帽数据生成（当没有真实ESP32连接时）"""
    global SIMULATION_ENABLED
    while True:
        # 检查是否开启模拟数据
        if not SIMULATION_ENABLED:
            # 模拟数据关闭，跳过生成
            time.sleep(5)
            continue
        
        # 检查是否有真实ESP32连接
        if len(ESP32_CONNECTED) > 0:
            # 有真实硬件连接，跳过模拟
            time.sleep(5)
            continue
        
        with data_lock:
            for idx in range(CAP_COUNT):
                cap = CAPS_DATA[idx]
                
                # 判断当前在哪个区域
                if cap["in_deep_zone"]:
                    # 当前在深水区（右半区）
                    cap["zone_timer"] += 1
                    
                    # 检查是否离开深水区（40%概率回到浅水区）
                    if random.random() < 0.40:
                        cap["in_deep_zone"] = False
                        cap["zone_timer"] = 0
                        cap["duration"] = 0
                        current_depth = round(random.uniform(0.0, 1.4), 2)
                    else:
                        # 继续留在深水区
                        current_depth = round(random.uniform(1.5, 2.0), 2)
                        cap["duration"] += 5
                else:
                    # 当前在浅水区（左半区）
                    if random.random() < 0.03:
                        cap["in_deep_zone"] = True
                        cap["zone_timer"] = 0
                        cap["duration"] = 0
                        current_depth = round(random.uniform(1.5, 2.0), 2)
                    else:
                        current_depth = round(random.uniform(0.0, 1.4), 2)
                        cap["duration"] = 0

                cap["depth"] = current_depth

                # 溺水判定逻辑
                if not cap["in_deep_zone"]:
                    cap["duration"] = 0
                    cap["status"] = "正常"
                    cap["is_alarm"] = False
                    cap["is_warning"] = False
                else:
                    duration = cap["duration"]
                    
                    if duration < WARNING_TIME:
                        cap["status"] = "预警"
                        if not cap["is_warning"]:
                            cap["is_warning"] = True
                            warning_msg = {
                                "time": datetime.now().strftime("%H:%M:%S"),
                                "cap_id": cap["id"],
                                "depth": current_depth,
                                "duration": duration,
                                "msg": f"泳帽{cap['id']} 进入预警状态！"
                            }
                            WARNING_LOG.append(warning_msg)
                            save_alarm(cap["id"], current_depth, "预警")
                    elif duration < ALARM_TIME:
                        cap["status"] = "报警"
                        cap["is_warning"] = False
                        if not cap["is_alarm"]:
                            cap["is_alarm"] = True
                            alarm_msg = {
                                "time": datetime.now().strftime("%H:%M:%S"),
                                "cap_id": cap["id"],
                                "depth": current_depth,
                                "duration": duration,
                                "msg": f"泳帽{cap['id']} 检测到溺水！"
                            }
                            ALARM_LOG.append(alarm_msg)
                            save_alarm(cap["id"], current_depth, "紧急报警")
                    else:
                        cap["status"] = "报警"
                        cap["is_warning"] = False
                        if not cap["is_alarm"]:
                            cap["is_alarm"] = True
                            alarm_msg = {
                                "time": datetime.now().strftime("%H:%M:%S"),
                                "cap_id": cap["id"],
                                "depth": current_depth,
                                "duration": duration,
                                "msg": f"泳帽{cap['id']} 严重溺水警告！",
                                "critical": True
                            }
                            ALARM_LOG.append(alarm_msg)
                            save_alarm(cap["id"], current_depth, "严重报警")
        
        time.sleep(5)

# ===================== Web路由 =====================
@app.route('/')
def root():
    return render_template('login.html')

@app.route('/login')
def login():
    return render_template('login.html')

@app.route('/index')
def index():
    return render_template('index.html')

@app.route('/dashboard')
def dashboard():
    return render_template('dashboard.html')

@app.route('/api/data')
def get_data():
    """获取泳帽数据（HTTP接口，兼容原有前端）"""
    with data_lock:
        caps_copy = copy.deepcopy(CAPS_DATA)
        log_copy = copy.deepcopy(ALARM_LOG[-20:])
        warning_log_copy = copy.deepcopy(WARNING_LOG[-20:])
    
    # 模拟数据关闭时，只返回ESP32连接的泳帽
    if not SIMULATION_ENABLED:
        connected_ids = list(ESP32_CONNECTED.keys())
        caps_copy = [cap for cap in caps_copy if cap["id"] in connected_ids]
    
    critical_alarms = [cap for cap in caps_copy 
                      if cap["status"] == "报警" and cap["duration"] > ALARM_TIME]
    
    return jsonify({
        "caps": caps_copy,
        "log": log_copy,
        "warning_log": warning_log_copy,
        "critical_alarms": critical_alarms,
        "alarm_threshold": ALARM_TIME,
        "alarm_depth": ALARM_DEPTH,
        "warning_time": WARNING_TIME,
        "esp32_connected": len(ESP32_CONNECTED),
        "simulation_enabled": SIMULATION_ENABLED
    })

@app.route('/api/config', methods=['GET', 'POST'])
def handle_config():
    """报警深度和预警下沉时间配置接口"""
    global WARNING_TIME
    if request.method == 'GET':
        # 获取当前配置
        return jsonify({
            "alarm_depth": get_alarm_depth(),
            "depth_threshold": DEPTH_THRESHOLD,
            "warning_time": WARNING_TIME,
            "alarm_time": ALARM_TIME
        })
    
    elif request.method == 'POST':
        # 更新配置
        data = request.get_json()
        config_changed = {}
        
        # 更新报警深度
        new_depth = data.get('alarm_depth')
        if new_depth is not None and 0.05 <= new_depth <= 2.0:
            update_alarm_depth(new_depth)
            config_changed['alarm_depth'] = new_depth
        
        # 更新预警下沉时间
        new_warning_time = data.get('warning_time')
        if new_warning_time is not None and 1 <= new_warning_time <= 60:
            WARNING_TIME = int(new_warning_time)
            config_changed['warning_time'] = WARNING_TIME
        
        # 如果有配置变更，通知所有ESP32设备
        if config_changed:
            socketio.emit('config', config_changed)
            return jsonify({
                "success": True,
                "alarm_depth": ALARM_DEPTH,
                "warning_time": WARNING_TIME,
                "message": "配置已更新"
            })
        else:
            return jsonify({
                "success": False,
                "message": "无效的配置参数"
            }), 400

@app.route('/api/simulation', methods=['GET', 'POST'])
def handle_simulation():
    """模拟数据开关控制接口"""
    global SIMULATION_ENABLED
    
    if request.method == 'GET':
        # 获取当前模拟数据状态
        return jsonify({
            "simulation_enabled": SIMULATION_ENABLED,
            "esp32_connected_count": len(ESP32_CONNECTED),
            "esp32_connected_ids": list(ESP32_CONNECTED.keys())
        })
    
    elif request.method == 'POST':
        # 更新模拟数据开关
        data = request.get_json()
        enabled = data.get('simulation_enabled')
        
        if enabled is not None:
            SIMULATION_ENABLED = bool(enabled)
            
            return jsonify({
                "success": True,
                "simulation_enabled": SIMULATION_ENABLED,
                "message": f"模拟数据已{'开启' if SIMULATION_ENABLED else '关闭'}"
            })
        else:
            return jsonify({
                "success": False,
                "message": "缺少simulation_enabled参数"
            }), 400

if __name__ == '__main__':
    init_database()
    
    # 加载报警深度配置
    ALARM_DEPTH = get_alarm_depth()
    
    # 启动模拟数据线程
    thread = threading.Thread(target=monitor_caps_simulation, daemon=True)
    thread.start()
    
    print("="*60)
    print("✅ 智泳守护系统启动成功")
    print("🌐 Web访问地址：http://127.0.0.1:5000")
    print("📡 WebSocket端口：5000")
    print(f"⚠️  报警深度阈值：{ALARM_DEPTH}米")
    print("="*60)
    
    # 使用SocketIO运行（支持WebSocket）
    socketio.run(app, host='0.0.0.0', port=5000, debug=True)