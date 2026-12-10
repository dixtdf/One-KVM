# C792 HDMI 断信号时保持视频输出

C792 桥接程序向 `/dev/video42` 持续写入 1920×1080、30 fps NV12。HDMI 断开、分辨率切换或没有新的有效帧时显示 `NO SIGNAL`，桥接程序只重开物理采集端。检测到新模式并取得有效帧后自动切回，较小的逐行输入按原宽高比缩放并补黑边。刷新率、输出尺寸和像素格式保持固定，WebRTC 与 RustDesk 共用的视频源无需重建。

这个可选组件适用于已有 C792、`unicam-image`、`/dev/video42` 与 `one-kvm-c792-bridge.service` 的 Raspberry Pi 安装。支持 C792 能采集且输入为 UYVY 的偶数尺寸逐行模式，最大 1920×1080。设备尚未枚举时仍由现有 systemd 服务重试启动。

## 构建和安装

在 Raspberry Pi 上使用 C 编译器、Linux V4L2 头文件和 libyuv 开发包。安装之前保存已有桥接服务的配置。如果同名安装文件已存在，先单独备份。

```sh
cd contrib/c792
cc -std=c11 -O2 -Wall -Wextra -Werror c792-nv12-bridge.c -o c792-continuous-nv12 -lyuv
sudo install -m 755 c792-continuous-nv12 /usr/local/libexec/c792-continuous-nv12
sudo install -m 755 launch.sh /usr/local/sbin/one-kvm-c792-continuous-launch
sudo install -D -m 644 90-continuous-output.conf \
  /etc/systemd/system/one-kvm-c792-bridge.service.d/90-continuous-output.conf
sudo systemctl daemon-reload
sudo systemctl restart one-kvm-c792-bridge
```

首次切换桥接程序会重新打开 loopback。之后在同一会话中测试断线和恢复，核对远程客户端未重新协商、画面依次为 HDMI、占位、HDMI，以及桥接 MainPID 未变化。查看状态切换可用 `journalctl -u one-kvm-c792-bridge -f`。

回滚时移出 `90-continuous-output.conf`，再执行 `daemon-reload` 和重启桥接服务。原来的桥接二进制、启动器、One-KVM 主服务和 EDID 配置仍可用。
