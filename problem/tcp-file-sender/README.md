# TCP 文件发送 — 完整记录

> 整理自多轮对话，涵盖 TCP 传输测试工具开发、协议对齐、FileSender 重构、Pipeline 停止死锁修复。

---

## 一、需求

1. 测试 TCP 连接性：持续监听端口，`lpd_client` 连接后将 `clips/` 下所有 MP4 发送出去
2. 每发送一个文件打印一条日志，退出时显示累计成功发送数量
3. 项目正式运行时：每当 MP4 文件生成（ALERT 录像结束），就发送给已连接的客户端
4. **连接保持不断开**：发完文件后 KeepAlive 心跳维持连接，有新文件继续发送
5. 程序退出时发送 Bye 消息，`lpd_client` 收到后也退出

---

## 二、实现过程

### 2.1 第一版：test_tcp_sender（自定义简单协议）

**文件**: [`test/test_tcp_sender.cpp`](../../test/test_tcp_sender.cpp)

自定协议：
```
[4B filename_len] [filename] [8B file_size] [file_data]
```

### 2.2 第二版：改用 LPD 协议

`lpd_client` 期望的是 LPD 二进制协议（magic `"LPDC"`），与自定协议不兼容。

**LPD 协议格式**（与 [`file_sender.cpp`](../../src/streaming/file_sender.cpp) / `lpd_client Protocol.h` 一致）：

```
┌─────────────────────────────────────────────────────────────┐
│ MessageHeader (12B)                                         │
│   head_id:     "LPDC" (4B)                                  │
│   message_type: kFileTransfer=1 / kKeepAlive=0 / kBye=2    │
│   sub_type:    0                                            │
│   payload_length: sizeof(FileMeta) + name_len + file_size   │
├─────────────────────────────────────────────────────────────┤
│ FileMeta (12B)                                              │
│   file_size: uint64                                         │
│   name_len:  uint32                                         │
├─────────────────────────────────────────────────────────────┤
│ filename (name_len bytes)                                   │
├─────────────────────────────────────────────────────────────┤
│ file_data (file_size bytes)                                 │
└─────────────────────────────────────────────────────────────┘
```

### 2.3 第三版：FileSender 正式集成

修改 [`file_sender.h`](../../src/streaming/file_sender.h) / [`file_sender.cpp`](../../src/streaming/file_sender.cpp)：

| 改动 | 说明 |
|------|------|
| 新增 `sendKeepAlive()` | 发送 KeepAlive 消息 (type=0) |
| 新增 `sendBye()` | 发送 Bye 消息 (type=2) |
| 新增 `clientReaderLoop()` | 后台线程，非阻塞 `recv()` 消费客户端发来的 KeepAlive |
| 重写 `clientSendLoop()` | 每 2s 发送 KeepAlive；扫描新文件并去重发送；`running_==false` 时自动发 Bye |
| 新增 `sent_files` set | 每个 Client 独立跟踪已发送文件名（basename），防止重复发送 |
| 重写 `stop()` | `alive=false` → `shutdown(sock)` → `join` → `close`，无阻塞 |

**Pipeline 集成**（[`pipeline.cpp`](../../src/pipeline/pipeline.cpp#L258-L261)）：
```cpp
// exitAlert() 中：录像结束后自动发送
if (!saved_path.empty() && file_sender_ && file_sender_->isRunning()) {
    file_sender_->sendFile(saved_path);
}
```

### 2.4 第四版：修复 Pipeline 停止死锁

修改 [`pipeline.cpp`](../../src/pipeline/pipeline.cpp) `stop()` 执行顺序。

---

## 三、现象日志

### 现象1：协议不匹配

```
[lpd_client] receive error: invalid protocol magic
[lpd_client] reconnecting (1/10)...
```

**原因**：test_tcp_sender 使用自定协议，第一条消息以 `\x00\x00\x00\x1b`（name_len=27）开头，客户端期望 `LPDC` 魔数。

### 现象2：频繁断开重连

```
[TCP-Sender] ✓ 发送完成: 32/32 个文件
[TCP-Sender] 已发送 Bye，等待客户端确认关闭...
[TCP-Sender] 客户端断开 (fd=12), 本次发送 32/32 个文件
--- 4 秒后 ---
[TCP-Sender] 新连接: 192.168.10.50:38194     ← 又重连了
[TCP-Sender] 开始发送: alert_20260804_165457.mp4   ← 又发同样文件
```

**原因**：发完文件后发送了 Bye → 客户端断开 → 重连 → 重复发送已发过的文件。

**修复**：发完文件后不发 Bye，KeepAlive 保持连接，`std::set` 去重已发送文件。

### 现象3：项目停不下来

```
17:21:38  SIGINT → Pipeline 停止中...
17:21:46  新客户端连接 (8 秒后还在 accept)
^C^C^C^C  (反复 Ctrl+C 无效)
```

**原因**：Pipeline 停止顺序死锁（见第四节）。

### 现象4：新 mp4 没发出去

```
17:21:11  客户端已连接
17:21:21  录像已保存: clips/alert_20260805_172110.mp4
          ← 缺少 "文件发送任务已提交" 日志
```

**原因**：RK3588 上运行的二进制未包含最新代码。

---

## 四、原因分析

### 4.1 Pipeline 停止死锁

旧版 `Pipeline::stop()` 顺序：

```cpp
// 旧顺序
inference_->stop();      // 1. join infer_thread → 线程卡在 FrameBuffer::waitAndPop()
gyro_reader_->stop();    // 2. (未执行到)
capture_->stopAll();     // 3. FrameBuffer::shutdown() ← 永远执行不到！
```

**死锁链**：
```
inference_->stop()
  → infer_thread_.join()
    → 线程阻塞在 FrameBuffer::waitAndPop()  // 无超时 (-1)
      → waitAndPop 等待 shutdown_ 或新数据
        → capture_->stopAll() 还没调用     // 在 inference stop 之后
          → FrameBuffer::shutdown() 没触发
            → 线程永远阻塞 → join 永远不返回
```

### 4.2 客户端 5s 收超时

`lpd_client` 设置 `SO_RCVTIMEO = 5s`，连续 6 次超时（30s）断开。旧版 `clientSendLoop` 在轮询文件队列时，最长 30s 不发送任何数据 → 客户端超时断开。

### 4.3 文件重复发送

旧版 `clientSendLoop` 用 `pending_files_.back()` 取文件但**不删除**，导致同一文件反复发送，且新客户端重连后把所有历史文件重发一遍。

---

## 五、修改结果

### 修改文件清单

| 文件 | 改动 |
|------|------|
| [test/test_tcp_sender.cpp](../../test/test_tcp_sender.cpp) | 新建 TCP 测试工具，使用 LPD 协议，支持 KeepAlive |
| [test/CMakeLists.txt](../../test/CMakeLists.txt) | 注册 `test_tcp_sender` 测试目标 |
| [src/streaming/file_sender.h](../../src/streaming/file_sender.h) | 新增 reader_thread、sent_files、sendKeepAlive/sendBye |
| [src/streaming/file_sender.cpp](../../src/streaming/file_sender.cpp) | 完全重写 clientSendLoop/stop，新增 clientReaderLoop |
| [src/pipeline/pipeline.cpp](../../src/pipeline/pipeline.cpp) | 修复 stop() 顺序：capture → inference（防死锁） |
| [CMakeLists.txt](../../CMakeLists.txt) | 移除 `-DDEBUG`（与 `LogLevel::DEBUG` 冲突） |

### 最终行为

```
启动 → FileSender 监听 19100
         ↓
lpd_client 连接 → 发送已有 MP4 → 连接保持 (KeepAlive 2s)
         ↓
新 ALERT 触发 → 录像结束 → sendFile() → 即时发送
         ↓
Ctrl+C → Pipeline::stop()
         1. exitAlert (保存最后录像)
         2. capture_->stopAll() (shutdown FrameBuffer)
         3. inference_->stop() (线程已唤醒)
         4. file_sender_->stop() (发 Bye → 客户端退出)
```

### 配置

```ini
# config/default.config
enable_file_sender = true    # 启用 TCP 文件传输
file_sender_port = 19100     # 监听端口
```
