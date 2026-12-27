export const DEFAULT_CARLINK_INI = `[general]
device_name = BMW-CarLink
log_level = 2

[network]
wifi_iface = uap0
wifi_ssid = BMW_CARLINK_5G
wifi_psk = 12345678
control_port = 57219
rtsp_port = 7236

[display]
width = 0
height = 0
fps = 30
dpi = 0

[input]
knob_mode = 0

[audio]
audio_backend = 0
`;

export const CARLINK_DEPLOY_CMD = `
  set -eu
  for p in $(pidin -F '%a %A' 2>/dev/null | grep '[n]bt-carlinkd' | sed 's/ .*//' || true); do
    kill -TERM "$p" 2>/dev/null || true
  done
  sleep 1
  mount -o remount rw /fs/sda0 2>/dev/null || mount -uw /opt 2>/dev/null || true
  TS=$(date '+%Y%m%d-%H%M%S')
  mkdir -p /opt/nbt-carlink-backups/$TS /var/opt/nbt-carlink-backups/$TS
  [ -d /opt/carlink ] && cp -Rp /opt/carlink /opt/nbt-carlink-backups/$TS/ 2>/dev/null || true
  [ -d /opt/hmi/ID5/data/ro/Plugins/NbtCarlink ] && cp -Rp /opt/hmi/ID5/data/ro/Plugins/NbtCarlink /opt/nbt-carlink-backups/$TS/ 2>/dev/null || true
  [ -d /var/opt/carlink ] && cp -Rp /var/opt/carlink /var/opt/nbt-carlink-backups/$TS/ 2>/dev/null || true
  for bdir in /opt/nbt-carlink-backups /var/opt/nbt-carlink-backups; do
    [ -d "$bdir" ] || continue
    btot=0
    for d in "$bdir"/*; do [ -d "$d" ] || continue; btot=$((btot + 1)); done
    if [ "$btot" -gt 2 ]; then
      brem=$((btot - 2))
      bcnt=0
      for d in "$bdir"/*; do
        [ -d "$d" ] || continue
        if [ "$bcnt" -lt "$brem" ]; then rm -rf "$d" 2>/dev/null || true; bcnt=$((bcnt + 1)); fi
      done
    fi
  done
  mkdir -p /opt/carlink /opt/hmi/ID5/data/ro/Plugins/NbtCarlink /var/opt/carlink
  rm -f /opt/carlink/nbt-carlinkd /opt/carlink/pf_carlink /opt/carlink/app.disable /var/opt/carlink/hmi_boot_guard /var/opt/carlink/carlink.log
  rm -f /opt/hmi/ID5/data/ro/Plugins/NbtCarlink/*
  cp -f /var/opt/carlink-stage/opt/carlink/* /opt/carlink/
  cp -f /var/opt/carlink-stage/opt/hmi/ID5/data/ro/Plugins/NbtCarlink/* /opt/hmi/ID5/data/ro/Plugins/NbtCarlink/
  if [ ! -f /var/opt/carlink/carlink.ini ] && [ -f /var/opt/carlink-stage/var/opt/carlink/carlink.ini ]; then
    cp -f /var/opt/carlink-stage/var/opt/carlink/carlink.ini /var/opt/carlink/carlink.ini
  fi
  chmod 755 /opt/carlink /opt/carlink/nbt-carlinkd /opt/hmi/ID5/data/ro/Plugins/NbtCarlink
  chmod 644 /opt/hmi/ID5/data/ro/Plugins/NbtCarlink/*
  [ -f /opt/carlink/pf_carlink ] && chmod 755 /opt/carlink/pf_carlink && /opt/carlink/pf_carlink --install 2>&1 || true
  rm -rf /var/opt/carlink-stage /var/opt/nbt-carlink-bundle.tar.gz
  VER=$(/opt/carlink/nbt-carlinkd --version 2>&1 || echo "VERSION_CHECK_FAIL")
  echo "DAEMON_VER=$VER"
  MMR=$(/opt/carlink/nbt-carlinkd --probe-mmr 2>&1 || true)
  echo "MMR_CHECK=$MMR"
  MDEV=$(/opt/carlink/nbt-carlinkd --test-mdev 2>&1 || true)
  echo "MDEV_CHECK=$MDEV"
  USB=$(/opt/carlink/nbt-carlinkd --probe-usb 2>&1 || true)
  echo "USB_CHECK=$USB"
  /opt/carlink/nbt-carlinkd --config /var/opt/carlink/carlink.ini >/dev/null 2>&1 </dev/null &
  sleep 1
  PROC=$(pidin -F '%a %A' 2>/dev/null | grep '[n]bt-carlinkd' || true)
  echo "DAEMON_PROC=$PROC"
  echo "=== DAEMON_LOG ==="
  echo "(Production v1.3.0: 零磁盘日志模式已启用，不写入 carlink.log)"
  command -v sync >/dev/null 2>&1 && sync || true
  echo "INSTALL_OK"
`;

export const CARLINK_UNINSTALL_CMD = `
  set -eu
  for p in $(pidin -F '%a %A' 2>/dev/null | grep '[n]bt-carlinkd' | sed 's/ .*//' || true); do
    kill -TERM "$p" 2>/dev/null || true
  done
  sleep 1
  mount -o remount rw /fs/sda0 2>/dev/null || mount -uw /opt 2>/dev/null || true
  [ -x /opt/carlink/pf_carlink ] && /opt/carlink/pf_carlink --uninstall || true
  rm -rf /opt/carlink /opt/hmi/ID5/data/ro/Plugins/NbtCarlink /var/opt/carlink /dev/shmem/nbt-carlink.log /dev/shmem/nbt-carlink-state
  command -v sync >/dev/null 2>&1 && sync || true
  echo "UNINSTALL_OK"
`;

export const CARLINK_DIAG_CMD = `
  echo "=== WIFI_IF ==="
  ifconfig uap0 2>&1 || true
  ifconfig wfd0 2>&1 || true
  ifconfig -l 2>&1 || true
  echo "=== MMR_LIBS ==="
  /opt/carlink/nbt-carlinkd --probe-mmr 2>&1 || true
  /opt/carlink/nbt-carlinkd --test-mdev 2>&1 || true
  /opt/carlink/nbt-carlinkd --probe-usb 2>&1 || true
  /opt/carlink/nbt-carlinkd --test-carlife 2>&1 || true
  echo "=== BMW_WIFI_AP ==="
  for f in /var/opt/conn/carplay/iap2.cfg /fs/sda1/opt/conn/carplay/iap2.cfg /var/opt/conn/carplay/iap2_Wifi.cfg; do
    if [ -f "$f" ]; then echo "FILE=$f"; cat "$f" 2>&1; break; fi
  done
  echo "=== WIFI_HOTSPOT ==="
  pidin -F '%a %A' 2>&1 | grep '[n]bt-carlinkd' || true
  cat /var/opt/conn/dhcpd.wfd0.leases 2>&1 || true
  echo "=== PLUGINS ==="
  ls -la /opt/hmi/ID5/data/ro/Plugins 2>&1 || true
  echo "=== HMI_LOG ==="
  cat /dev/shmem/nbt-carlink-hmi.log 2>&1 || echo "(HMI 插件尚未重启加载)"
  cat /dev/shmem/nbt-carlink-state 2>&1 || true
  echo "=== PF_CHECK ==="
  /opt/carlink/pf_carlink --check 2>&1 || true
  echo "=== CARLINK_LOG ==="
  cat /var/opt/carlink/carlink.log 2>&1 || true
`;

/**
 * Universal smart QNX head-unit package deployer:
 * 1. If the package includes `install.sh` or `deploy.sh` at root -> runs it with stageDir as $1.
 * 2. Else if the package mirrors QNX root trees (`opt/`, `var/opt/`, `etc/`) -> backs up & merges into `/`.
 * 3. Else -> installs into targetDir (default `/opt/custom-app`).
 */
export function buildGenericBundleDeployCmd(
  stageDir: string,
  files: string[],
  customTargetDir = '/opt/custom-app'
): string {
  const safeStage = stageDir.replace(/'/g, '');
  const safeTarget = (customTargetDir.trim() || '/opt/custom-app').replace(/'/g, '');
  const hasInstallSh = files.some((f) => f === 'install.sh' || f === 'deploy.sh');
  const installScript = files.includes('install.sh') ? 'install.sh' : 'deploy.sh';
  const hasRootTree = files.some(
    (f) => f.startsWith('opt/') || f.startsWith('var/') || f.startsWith('etc/')
  );

  if (hasInstallSh) {
    return `
      set -eu
      mount -o remount rw /fs/sda0 2>/dev/null || mount -uw /opt 2>/dev/null || true
      chmod 755 '${safeStage}/${installScript}'
      echo "DEPLOY_MODE=script(${installScript})"
      cd '${safeStage}'
      /bin/sh '${safeStage}/${installScript}' '${safeStage}' 2>&1
      rm -rf '${safeStage}'
      command -v sync >/dev/null 2>&1 && sync || true
      echo "GENERIC_INSTALL_OK"
    `;
  }

  if (hasRootTree) {
    return `
      set -eu
      mount -o remount rw /fs/sda0 2>/dev/null || mount -uw /opt 2>/dev/null || true
      echo "DEPLOY_MODE=root_tree_merge"
      if [ -d '${safeStage}/opt' ]; then
        cp -Rp '${safeStage}/opt/.' /opt/
      fi
      if [ -d '${safeStage}/var' ]; then
        cp -Rp '${safeStage}/var/.' /var/
      fi
      if [ -d '${safeStage}/etc' ]; then
        cp -Rp '${safeStage}/etc/.' /etc/
      fi
      for f in '${safeStage}'/opt/*/bin/* '${safeStage}'/opt/*/*.sh; do
        [ -f "$f" ] || continue
        rel="\${f#${safeStage}}"
        chmod 755 "$rel" 2>/dev/null || true
      done
      rm -rf '${safeStage}'
      command -v sync >/dev/null 2>&1 && sync || true
      echo "GENERIC_INSTALL_OK"
    `;
  }

  return `
    set -eu
    mount -o remount rw /fs/sda0 2>/dev/null || mount -uw /opt 2>/dev/null || true
    echo "DEPLOY_MODE=target_dir(${safeTarget})"
    mkdir -p '${safeTarget}'
    cp -Rp '${safeStage}/.' '${safeTarget}/'
    for f in '${safeTarget}'/*.sh '${safeTarget}'/bin/*; do
      [ -f "$f" ] && chmod 755 "$f" 2>/dev/null || true
    done
    rm -rf '${safeStage}'
    ls -la '${safeTarget}' 2>&1 || true
    command -v sync >/dev/null 2>&1 && sync || true
    echo "GENERIC_INSTALL_OK"
  `;
}

export interface QuickShellPreset {
  label: string;
  cmd: string;
}

export const QUICK_SHELL_PRESETS: QuickShellPreset[] = [
  { label: '已装插件', cmd: 'ls -la /opt/hmi/ID5/data/ro/Plugins' },
  { label: '磁盘空间', cmd: 'df -k /opt /var/opt' },
  { label: '/opt 目录', cmd: 'ls -la /opt' },
  { label: '运行进程', cmd: "pidin -F '%a %A' | grep -E 'carlink|nbt|mm-renderer|HmiMain'" },
  { label: '无线网卡', cmd: 'ifconfig uap0; ifconfig wfd0' },
  { label: '防火墙状态', cmd: '/opt/carlink/pf_carlink --check 2>&1 || cat /fs/sda0/etc/pf.conf | sed -n "1,30p"' },
];
