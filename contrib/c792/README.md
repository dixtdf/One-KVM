# C792 HDMI 断信号时保持视频输出

C792 桥接程序向 `/dev/video42` 持续写入 1920×1080、30 fps NV12。HDMI 断开、分辨率切换或没有新的有效帧时显示 `NO SIGNAL`，桥接程序只重开物理采集端。检测到新模式并取得有效帧后自动切回，较小的逐行输入按原宽高比缩放并补黑边。刷新率、输出尺寸和像素格式保持固定，WebRTC 与 RustDesk 共用的视频源无需重建。

安装包适用于 64 位 Raspberry Pi OS（Debian 12 或 13）和通过 CSI 接入的 C792／TC358743。桥接支持设备能采集的偶数尺寸 UYVY 逐行模式，最大 1920×1080。

## 重装后安装

1. 在 Raspberry Pi 的 `/boot/firmware/config.txt` 中启用 TC358743 CSI overlay。本次验证的布线使用 `dtoverlay=tc358743,media-controller=0`。重启后用 `v4l2-ctl --list-devices` 确认出现 `unicam-image`。为当前内核安装相应的 Raspberry Pi 内核头文件，并确认 `modinfo v4l2loopback` 能找到模块。缺少模块时可用 `v4l2loopback-dkms` 构建。
2. 从 [C792 Release](https://github.com/dixtdf/One-KVM/releases/tag/c792-bridge-v1.0) 下载 One-KVM 主程序 DEB、C792 桥接 DEB 和 `SHA256SUMS`。主程序是此前通过实机验证的 `0.2.8+custom.3.platform.4`。该自定义版本的 Web UI 只应放在受信任的局域网。校验两个安装包后，先安装桥接并让 `/dev/video42` 就绪，再安装主程序。

```sh
sha256sum --check --ignore-missing SHA256SUMS
sudo apt install ./one-kvm-c792-bridge_1.0_arm64.deb
sudo systemctl daemon-reload
sudo systemctl enable --now one-kvm-c792-continuity.service
sudo apt install './one-kvm_0.2.8+custom.3.platform.4_arm64.deb'
```

3. 把 One-KVM 视频源选为 `/dev/video42`（`C792-NV12`），并将输入像素格式设为 NV12。若 One-KVM 的服务用户读取设备时报权限错误，检查该用户是否属于 `video` 组。

桥接服务会在 One-KVM 前启动。采集端没有 EDID 时，服务加载包内的默认 EDID，首选模式为 720p60，另声明支持 1080p50。可将本机验证过的 EDID 放在 `/etc/one-kvm/c792-edid.hex`，服务启动时优先使用该文件。如果 v4l2loopback 已由另一项服务加载，且没有名为 `C792-NV12` 的 `/dev/video42`，请检查现有模块参数。此设备需要 `video_nr=42 exclusive_caps=1 card_label=C792-NV12`。

重装前若要保留原来的 RustDesk 身份、One-KVM 设置或自定义 EDID，请私下备份本机配置与数据库。Unraid 端另行保存匹配本卡的 GOP ROM、VM XML、OpenCore EFI 与 OVMF NVRAM。

## 从空白 SD 卡重建 Pi 4

1. 用 Raspberry Pi Imager 写入 64 位 Raspberry Pi OS Lite，在 Imager 中设置本次部署使用的账户、网络和 SSH。旧镜像的首次启动脚本绑定了当时的设备配置。
2. 如果使用 Pi 4 的 Type-C 口向被控主机提供 USB 键鼠，在 SD 卡启动分区的 `config.txt` 中，在适用于 Pi 4 的配置段加入以下设置。系统启动后，该文件位于 `/boot/firmware/config.txt`。

   ```ini
   dtoverlay=tc358743,media-controller=0
   dtoverlay=dwc2,dr_mode=peripheral
   ```

3. 启动 Pi，按上面的顺序安装 C792 桥接包和 One-KVM 主程序。待 One-KVM 启用 OTG 后，用 `ls /sys/class/udc` 检查 USB 设备控制器，再在被控主机上确认键盘和鼠标均已枚举，并实际测试输入。用 `v4l2-ctl -d /dev/video42 --get-fmt-video` 核对桥接输出格式。

已验证的 `one-kvm_0.2.8+custom.3.platform.4_arm64.deb` 来自 [构建 44924415304](https://github.com/dixtdf/One-KVM/actions/runs/44924415304)，SHA-256 为 `ef218bb4b9b91432f1d3eefedf54726a8c3391404d2e667c5e0f519f37da95a6`。安装包及对应源码可从 [C792 Release](https://github.com/dixtdf/One-KVM/releases/tag/c792-bridge-v1.0) 获取。

## 从手工部署迁移

在维护窗口备份旧的 `one-kvm-c792-bridge.service`、`one-kvm-c792-init.service`、One-KVM 对应的 systemd drop-in 和 EDID。执行 `systemctl cat one-kvm`，把用于拉起旧桥接和旧 EDID 初始化服务的 drop-in 移出 `/etc/systemd/system/one-kvm.service.d`，再停用两个旧服务。安装并启用上面的新服务后重启 One-KVM，使它重新打开 loopback。回滚时停用新服务，恢复备份的 drop-in 与原服务，再重启 One-KVM。

## 构建与验证

[ARM64 构建](https://github.com/dixtdf/One-KVM/actions/workflows/c792-bridge.yml) 在 Debian 12 ARM64 上编译和打包。目录内的构建脚本也能在安装了 `build-essential dpkg-dev libyuv-dev` 的 ARM64 Debian 上运行。

```sh
sh contrib/c792/package-deb.sh 1.0 out
```

用 `journalctl -u one-kvm-c792-continuity -f` 观察状态。验收时用同一 WebRTC 或 RustDesk 会话观察 HDMI 断开和接回，核对画面依次为 HDMI、`NO SIGNAL`、HDMI，客户端无需重新连接，桥接 MainPID 保持不变。已经用手工部署的同一桥接程序实测 WebRTC 穿过 macOS 冷启动和显示接管。RustDesk 共用编码源，其客户端需要单独验收。
