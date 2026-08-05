# lpd_client

LPD 文件接收客户端 — 连接 `lowpower_detection`，接收 ALERT 录制产生的 MP4 文件。

- x86 Linux 运行，无图形界面
- 零外部依赖（仅 pthread + BSD socket）
- 自动重连，支持 Ctrl+C 优雅退出

## 构建

```bash
cd ~/project/lpd_client
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j$(nproc)
```

## 运行

```bash
./build/lpd_client --host 192.168.1.100 --port 19100 --output-dir ./received
```

或使用脚本：

```bash
./scripts/run.sh 192.168.1.100 19100 ./received
```

## CLI 参数

| 参数 | 默认值 | 说明 |
|------|--------|------|
| `--host` | `127.0.0.1` | 服务器 IP (RK3588 地址) |
| `--port` | `19100` | 服务器端口 |
| `--output-dir` | `./received` | 文件保存目录 |

## 协议

与 `lowpower_detection` 的 `FileSender` 使用自定义二进制协议：

```
MessageHeader(12B) + FileMeta(12B) + file_name + file_data
```

魔数: `"LPDC"`，使用 TCP 可靠传输。
