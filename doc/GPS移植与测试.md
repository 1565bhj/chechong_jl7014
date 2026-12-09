# ATGM336H GPS 串口移植与测试

本项目移植自 `xianchong_jl7014` 已实测定位的独立接收程序，当前用于接收和打印，不向 GPS 发送命令、不控制模块供电。

## 当前配置

配置文件：`code/sdk/apps/watch/board/br28/board_7014f5_demo/board_7014f5_demo_cfg.h`。

- `TCFG_GPS_UART_TEST_ENABLE = 1`：开机通过 late_initcall 自动启动 UART2 GPS 接收任务。
- `TCFG_GPS_UART_TEST_RX_PORT = IO_PORTG_03`：沿用源项目实测 PG3，9600 baud、8N1，仅 RX。
- `TCFG_ASR_UART_ENABLE = (!TCFG_GPS_UART_TEST_ENABLE)`：测试期间离线语音不打开 UART2。
- `TCFG_XC_LCD_ENABLE = (!TCFG_GPS_UART_TEST_ENABLE)`：测试期间 LCD 不启动，不驱动 PG3 复位脚；背光关闭。开始和停止接口均保留。
- 目标项目调试串口保持 UART0 / USB DP TX、115200 baud；UART1 仍归 4G 模块使用。低功耗已由目标板配置关闭。

## 接线

1. 模块采用合适的 3.3 V 电源，与主控共地；模块需处于正常工作状态。
2. 模块 TXD0 接主控 PG3，模块 RXD0 可以不接。不得接 RS-232 电平。
3. UART2 测试期间停用离线语音。接线时确认没有将离线语音 TX 和 GPS TXD0 两个输出并接。
4. PG3 原用于 LCD RESET；本配置停用屏幕并关闭背光。若之后恢复屏幕，必须先移除 GPS 对 PG3 的驱动或重新选择空闲 RX 引脚。
5. 不照搬旧 GPS 驱动的 PA10 EN 配置：本项目 PA10 为 LCD DC；模块供电/使能需外部保证。

## 接收与解析

实现文件：`code/sdk/apps/watch/board/br28/board_7014f5_demo/xianchong_gps_uart.c`。

2048 字节 DMA 缓冲区，独立任务接收，按 `$` 和换行组帧。保留原始 NMEA 输出，校验 RMC/GGA 的 XOR 校验和并保留空字段，支持 GP/GN/BD/GB 前缀。任务主动让出 CPU，避免打印堵在中断/定时器中；串口忙时不会抢占其他使用者。

| 日志字段 | 含义 |
| --- | --- |
| `[GPS][RMC] fix=valid` | 已获得有效定位 |
| `fix=invalid` | 尚未定位，该条不能作为当前位置 |
| `lat` / `lon` | WGS84 十进制度纬度/经度，负值为南纬/西经 |
| `UTC` | 世界协调时间，北京时间需加 8 小时并处理跨日 |
| `speed` | 千米/小时 |
| `[GPS][GGA] quality=1` | 普通单点定位有效 |
| `satellites` | 参与解算的卫星数 |
| `HDOP` | 水平精度因子，无量纲，不等于米数，通常越小越好 |
| `altitude` | 平均海平面以上高度，单位米 |

启动应出现 `[GPS] UART2 RX pin=83 ready: 9600 8N1`，随后出现原始 NMEA 和解析结果。连续 5 秒无串口数据时先查供电、使能、TXD0 和 PG3 接线。若有报文但定位无效，应在室外天空开阔处等待；源项目首次实测约 5 分钟获得定位。

## 编译与恢复

Makefile 和 `AC701N.cbp` 均已加入独立 GPS 源文件，不依赖源项目的 JD4G/旧版 GPS 驱动。目标项目蓝牙任务保持原配置开启，没有复制源项目仅在蓝牙和音乐同时关闭时才需要的开机任务修复。

将 `TCFG_GPS_UART_TEST_ENABLE` 改为 `0` 后，GPS 不自动启动，离线语音和 LCD 自动恢复。恢复前先断开 GPS TXD0 与 PG3 的连接。原始接收入口 `xianchong_gps_uart_init(int uart_num, u16 rx_pin)` 保留；手动调用前需自行确保 UART 和 GPIO 空闲。

## 验证范围

本次已验证：

- 使用杰理 pi32v2 工具链完整编译、链接通过，ELF 为 `code/sdk/objs/gps-port-20261209/sdk.elf`，构建日志为同目录 `build.log`。
- GPS 开启和关闭两种状态下，GPS/ASR/LCD 三个文件均编译通过；预处理结果确认自动启动及恢复关系正确，启用 GPS 后 LCD 不驱动 PG3。
- 强制同时启用 ASR，或强制让 LCD 与 GPS 共用 PG3，编译会拒绝并给出明确错误。
- Makefile / Code::Blocks 的 GPS 源文件登记一致且无重复。
- 主机模拟覆盖 RMC/GGA 数值及单位、GP/GN/BD/GB 前缀、南西半球及极值、未定位与空字段、坏校验、异常日期时间坐标、分包组帧、初始化失败、溢出及无数据超时。
- 回放源项目提供的 `log(1).txt`：747 条 RMC/GGA 报文校验通过，解析得到 145 条有效 RMC 定位。

构建时存在 SDK 的 256 字节单函数栈帧阈值警告，其中 GPS 接收函数为 424 字节；GPS 任务配置栈为 512 个 u32（2048 字节）。该警告不表示已发生栈溢出，实际栈余量仍待实机确认。

验证使用独立构建目录，不运行自动下载脚本。尚未向目标板烧录；目标板实际接线、持续运行和定位结果需实机验证。
