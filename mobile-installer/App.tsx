import React, { useEffect, useRef, useState } from 'react';
import {
  ActivityIndicator,
  Alert,
  AppState,
  Modal,
  PermissionsAndroid,
  Platform,
  ScrollView,
  StatusBar as RNStatusBar,
  StyleSheet,
  Text,
  TextInput,
  TouchableOpacity,
  View,
} from 'react-native';
import { StatusBar } from 'expo-status-bar';
import * as DocumentPicker from 'expo-document-picker';
import * as Sharing from 'expo-sharing';
import {
  checkHeadUnitStatus,
  copyToClipboard,
  deleteLocalPackage,
  discoverHeadUnitSsh,
  downloadGitHubReleaseAsset,
  execOverEnet,
  extractBundledPayload,
  fetchGitHubReleases,
  getAutoConnectStatus,
  getBundledPayloadInfo,
  getCarLifeBridgeStatus,
  getOrCreateAppSshKey,
  launchVendorCarAppOnly,
  listLocalPackages,
  openNetworkSettings,
  requestBatteryExemption,
  requestOverlayPermission,
  saveBmwWifiSuggestion,
  setAutoConnectEnabled,
  startCarLifeWirelessBridge,
  stopCarLifeWirelessBridge,
  uploadBundleFilesOverEnet,
  uploadFileOverEnet,
  writeCacheTextFile,
  AutoConnectStatus,
  BundledPayloadInfo,
  CarLifeBridgeStatus,
  GitHubReleaseAsset,
  GitHubReleaseItem,
  HeadUnitStatus,
  LocalCachedPackage,
  SshConfig,
} from './modules/enet-ssh/src';

const DEFAULT_CARLINK_INI = `[general]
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

function localTimeStr(): string {
  const d = new Date();
  const pad = (n: number) => String(n).padStart(2, '0');
  return `${pad(d.getHours())}:${pad(d.getMinutes())}:${pad(d.getSeconds())}`;
}

export default function App() {
  return (
    <CrashBoundary>
      <InstallerScreen />
    </CrashBoundary>
  );
}

class CrashBoundary extends React.Component<
  { children: React.ReactNode },
  { error: Error | null }
> {
  constructor(props: { children: React.ReactNode }) {
    super(props);
    this.state = { error: null };
  }
  static getDerivedStateFromError(error: Error) {
    return { error };
  }
  render() {
    if (this.state.error) {
      return (
        <View style={[styles.container, styles.topInset]}>
          <ScrollView contentContainerStyle={styles.content} keyboardShouldPersistTaps="handled">
            <Text style={styles.title}>启动保护捕获到异常</Text>
            <Text selectable style={[styles.logLine, { color: '#fca5a5', marginTop: 12 }]}>
              {this.state.error.message}
              {'\n\n'}
              {this.state.error.stack || ''}
            </Text>
          </ScrollView>
        </View>
      );
    }
    return this.props.children;
  }
}

function InstallerScreen() {
  const [host, setHost] = useState('169.254.199.99');
  const [portText, setPortText] = useState('22');
  const [username, setUsername] = useState('root');
  const [password, setPassword] = useState('');
  const [showPassword, setShowPassword] = useState(false);
  const [privateKeyPath, setPrivateKeyPath] = useState('');
  const [privateKeyName, setPrivateKeyName] = useState('');
  const [appPublicKey, setAppPublicKey] = useState('');
  const [appPrivateKeyPath, setAppPrivateKeyPath] = useState('');
  const [connected, setConnected] = useState(false);
  const [loading, setLoading] = useState(false);
  const [status, setStatus] = useState<HeadUnitStatus | null>(null);
  const [bundleInfo, setBundleInfo] = useState<BundledPayloadInfo | null>(null);
  const [bundleCompiled, setBundleCompiled] = useState(false);
  const [bundleVersion, setBundleVersion] = useState('未知');
  const [configModalOpen, setConfigModalOpen] = useState(false);
  const [configText, setConfigText] = useState(DEFAULT_CARLINK_INI);
  const [wirelessHuIp, setWirelessHuIp] = useState('');
  const [bridgeStatus, setBridgeStatus] = useState<CarLifeBridgeStatus | null>(null);
  const [bmwWifiSsid, setBmwWifiSsid] = useState('');
  const [bmwWifiPass, setBmwWifiPass] = useState('');
  const [autoStatus, setAutoStatus] = useState<AutoConnectStatus | null>(null);
  const lastBridgeDetailRef = useRef('');
  const [fetchingReleases, setFetchingReleases] = useState(false);
  const [downloadingKey, setDownloadingKey] = useState('');
  const [releases, setReleases] = useState<GitHubReleaseItem[]>([]);
  const [localPackages, setLocalPackages] = useState<LocalCachedPackage[]>([]);
  const [selectedLocalPkgPath, setSelectedLocalPkgPath] = useState('');
  const [logs, setLogs] = useState<string[]>([
    `[${localTimeStr()}] 已就绪（v1.0.0）：中控屏原厂风格 CarLife+ 图标 + 车机开机自启自动上屏 + 手机上车无感自动连接守护！`,
  ]);

  const appendLog = (line: string) => {
    setLogs((prev) => [`[${localTimeStr()}] ${line}`, ...prev]);
  };

  useEffect(() => {
    getBundledPayloadInfo()
      .then((info) => {
        setBundleInfo(info);
        try {
          const meta = JSON.parse(info.metaJson || '{}');
          setBundleCompiled(Boolean(meta.compiled));
          if (meta.version) setBundleVersion(String(meta.version));
        } catch {
          setBundleCompiled(false);
        }
        if (info.available) {
          appendLog(
            `已加载内置离线包：${info.assetName} (${(info.size / 1024).toFixed(1)} KB)`
          );
        } else {
          appendLog('提示：未检测到内置离线包资源。');
        }
      })
      .catch((err: unknown) => {
        const msg = err instanceof Error ? err.message : String(err);
        appendLog(`读取内置包信息失败：${msg}`);
      });

    getOrCreateAppSshKey(false)
      .then((kp) => {
        setAppPublicKey(kp.publicKey);
        setAppPrivateKeyPath(kp.privateKeyPath);
        appendLog(`本机 SSH 公钥已就绪（${kp.algorithm}），可一键复制用于其他应用授权。`);
      })
      .catch((err: unknown) => {
        const msg = err instanceof Error ? err.message : String(err);
        appendLog(`初始化本机 SSH 密钥失败：${msg}`);
      });

    getCarLifeBridgeStatus()
      .then((st) => {
        setBridgeStatus(st);
        appendLog(
          `手机车联检测：${st.vendorName}${st.vendorVersion ? ` (${st.vendorVersion})` : ''} | CarLife+组件：${st.carlifeComponent}${st.wifiIp ? ` | 当前Wi-Fi：${st.wifiIp}` : ''}`
        );
      })
      .catch(() => {});

    getAutoConnectStatus()
      .then((as) => {
        setAutoStatus(as);
        if (as.savedSsid) setBmwWifiSsid(as.savedSsid);
        if (as.savedPass) setBmwWifiPass(as.savedPass);
        if (as.enabled && !as.serviceRunning) {
          void setAutoConnectEnabled(true, '').then(setAutoStatus).catch(() => {});
        }
      })
      .catch(() => {});

    const appStateSub = AppState.addEventListener('change', (nextState) => {
      if (nextState === 'active') {
        getAutoConnectStatus().then(setAutoStatus).catch(() => {});
        getCarLifeBridgeStatus().then(setBridgeStatus).catch(() => {});
      }
    });

    listLocalPackages()
      .then((list) => {
        setLocalPackages(list);
        if (list.length > 0) {
          setSelectedLocalPkgPath(list[0].localPath);
          appendLog(`发现 ${list.length} 个已提前下载的离线车机包（最新：${list[0].tagName}）。`);
        }
      })
      .catch(() => {});

    // 启动时静默检查一次在线车机包（地库断网时自动跳过，不影响离线使用）
    fetchGitHubReleases()
      .then((list) => {
        if (list.length > 0) {
          setReleases(list);
          appendLog(`已同步在线车机包版本（共 ${list.length} 个），可直接点击提前下载到本地。`);
        }
      })
      .catch(() => {});

    return () => {
      appStateSub.remove();
    };
  }, []);

  // 当无线投屏或自动连接守护处于激活态时，每 2 秒同步一次状态与通道流量
  useEffect(() => {
    if (!bridgeStatus?.running && !autoStatus?.serviceRunning) return;
    const timer = setInterval(() => {
      getCarLifeBridgeStatus()
        .then((st) => {
          setBridgeStatus(st);
          if (st.detail && st.detail !== lastBridgeDetailRef.current) {
            lastBridgeDetailRef.current = st.detail;
            appendLog(`[CarLife+无线] ${st.detail}`);
          }
        })
        .catch(() => {});
      getAutoConnectStatus()
        .then(setAutoStatus)
        .catch(() => {});
    }, 2000);
    return () => clearInterval(timer);
  }, [bridgeStatus?.running, autoStatus?.serviceRunning]);

  const handleToggleAutoConnect = async () => {
    try {
      const next = !(autoStatus?.enabled ?? false);
      if (next && Platform.OS === 'android') {
        await requestAutoRuntimePerms();
      }
      const st = await setAutoConnectEnabled(next, wirelessHuIp.trim());
      setAutoStatus(st);
      appendLog(
        next
          ? '已开启「上车自动连接 CarLife+」常驻守护！上车连入宝马热点或蓝牙后将自动全屏投屏。'
          : '已关闭上车自动连接守护。'
      );
      if (next && (!st.overlayGranted || !st.batteryUnrestricted)) {
        Alert.alert(
          '建议开启后台无感拉起权限',
          '为确保手机锁屏或在后台时也能上车自动拉起 CarLife+，请点下方「悬浮窗后台拉起」与「电池无限制」完成一次性授权。'
        );
      }
    } catch (err: unknown) {
      appendLog(`切换自动连接守护失败：${err instanceof Error ? err.message : String(err)}`);
    }
  };

  const requestAutoRuntimePerms = async () => {
    if (Platform.OS !== 'android') return;
    try {
      const perms: Array<Parameters<typeof PermissionsAndroid.request>[0]> = [];
      if (Number(Platform.Version) >= 31) {
        perms.push('android.permission.BLUETOOTH_CONNECT' as Parameters<typeof PermissionsAndroid.request>[0]);
      }
      if (Number(Platform.Version) >= 33) {
        perms.push('android.permission.POST_NOTIFICATIONS' as Parameters<typeof PermissionsAndroid.request>[0]);
      }
      if (perms.length > 0) {
        await PermissionsAndroid.requestMultiple(perms);
      }
      const st = await getAutoConnectStatus();
      setAutoStatus(st);
    } catch {
      // Ignore if ROM skips runtime dialog
    }
  };

  const handleRegisterWifiAutoJoin = async (ssidArg?: string, passArg?: string) => {
    const s = (ssidArg ?? bmwWifiSsid).trim();
    const p = (passArg ?? bmwWifiPass).trim();
    if (!s) {
      Alert.alert('请先读取或填写宝马热点', '可连接车机 SSH 点「读取宝马热点」，或手动输入车机 5GHz Wi-Fi 名称与密码后再注册。');
      return;
    }
    try {
      const res = await saveBmwWifiSuggestion(s, p);
      appendLog(res.detail);
      const st = await getAutoConnectStatus();
      setAutoStatus(st);
    } catch (err: unknown) {
      appendLog(`注册自动连热点失败：${err instanceof Error ? err.message : String(err)}`);
    }
  };

  const decodeBmwWfdHexPass = (rawText: string): string => {
    const hex = rawText.replace(/[^0-9a-fA-F]/g, '');
    if (hex.length < 16 || hex.length % 2 !== 0) return '';
    const key = 'NBTEvo0715';
    let out = '';
    for (let i = 0; i < hex.length; i += 2) {
      const b = parseInt(hex.slice(i, i + 2), 16);
      const ch = b ^ key.charCodeAt((i / 2) % key.length);
      if (ch < 0x20 || ch > 0x7e) return '';
      out += String.fromCharCode(ch);
    }
    return out;
  };

  const handleReadBmwWifiAp = async () => {
    setLoading(true);
    try {
      const cmd = `
        echo "===WFD_PASS==="
        for f in /var/opt/conn/WFDPass.conf /fs/sda1/opt/conn/WFDPass.conf; do
          if [ -f "$f" ]; then cat "$f" 2>&1; echo ""; break; fi
        done
        echo "===IAP2_CFG==="
        for f in /var/opt/conn/carplay/iap2.cfg /fs/sda1/opt/conn/carplay/iap2.cfg /var/opt/conn/carplay/iap2_Wifi.cfg; do
          if [ -f "$f" ]; then cat "$f" 2>&1; break; fi
        done
      `;
      const res = await execOverEnet(sshCfg(), cmd);
      const fullOut = res.stdout || '';
      const wfdPart = fullOut.split('===WFD_PASS===')[1]?.split('===IAP2_CFG===')[0] || '';
      const iap2Part = fullOut.split('===IAP2_CFG===')[1] || '';

      let cpSsid = '';
      let cpPass = '';
      let inWifi = false;
      for (const raw of iap2Part.split('\n')) {
        const l = raw.trim();
        if (l.startsWith('[')) {
          inWifi = /^\[wifi\]$/i.test(l);
          continue;
        }
        if (!inWifi) continue;
        const idx = l.indexOf('=');
        if (idx < 0) continue;
        const k = l.slice(0, idx).trim();
        const v = l.slice(idx + 1).trim();
        if (k === 'SSID') cpSsid = v;
        if (k === 'Passphrase') cpPass = v;
      }

      const wfdPass = decodeBmwWfdHexPass(wfdPart);
      // Derive DIRECT-03-BMWxxxxx from BMWxxxxx CarPlay if present
      const vinMatch = cpSsid.match(/(BMW\d{5}|MINI\d{5}|SUPRA\d{5})/i);
      const wfdSsid = vinMatch ? `DIRECT-03-${vinMatch[1].toUpperCase()}` : 'DIRECT-03-BMW';

      if (wfdPass) {
        setBmwWifiSsid(wfdSsid);
        setBmwWifiPass(wfdPass);
        appendLog(
          `已解码宝马常驻直连热点（wfd0，无需 CarPlay）：名称=${wfdSsid} | 密码=${wfdPass}`
        );
        if (cpSsid) {
          appendLog(`同时读到原车 CarPlay 热点（uap0）：名称=${cpSsid} | 密码=${cpPass || '(无)'}`);
        }
        const sug = await saveBmwWifiSuggestion(wfdSsid, wfdPass);
        appendLog(sug.detail);
        const st = await getAutoConnectStatus();
        setAutoStatus(st);
      } else if (cpSsid) {
        setBmwWifiSsid(cpSsid);
        setBmwWifiPass(cpPass);
        appendLog(`已读取宝马 5GHz 热点：名称=${cpSsid} | 密码=${cpPass || '(无)'}`);
        const sug = await saveBmwWifiSuggestion(cpSsid, cpPass);
        appendLog(sug.detail);
        const st = await getAutoConnectStatus();
        setAutoStatus(st);
      } else {
        appendLog('未在车机找到 WFDPass.conf 或 iap2.cfg 热点配置，请确认车机车载 WiFi 已开启。');
      }
    } catch (err: unknown) {
      appendLog(`读取宝马热点失败（请先连接车机 SSH）：${err instanceof Error ? err.message : String(err)}`);
    } finally {
      setLoading(false);
    }
  };

  const handleStartWirelessCarPlus = async (killFirst = false) => {
    try {
      appendLog(
        `正在启动零硬件无线投屏（目标车机：${wirelessHuIp.trim() || '自动识别 Wi-Fi 网关 172.16.224.1 / 172.16.222.1'}）...`
      );
      const res = await startCarLifeWirelessBridge(wirelessHuIp.trim(), killFirst);
      if (res.launch?.detail) {
        appendLog(`厂商车联拉起：${res.launch.detail}`);
      }
      appendLog(res.detail);
      const st = await getCarLifeBridgeStatus();
      setBridgeStatus(st);
    } catch (err: unknown) {
      appendLog(`启动无线投屏失败：${err instanceof Error ? err.message : String(err)}`);
    }
  };

  const handleStopWirelessCarPlus = async () => {
    try {
      const res = await stopCarLifeWirelessBridge();
      appendLog(res.detail);
      const st = await getCarLifeBridgeStatus();
      setBridgeStatus(st);
    } catch (err: unknown) {
      appendLog(`停止无线投屏失败：${err instanceof Error ? err.message : String(err)}`);
    }
  };

  const handleLaunchCarPlusOnly = async () => {
    try {
      const res = await launchVendorCarAppOnly(false);
      appendLog(`车联拉起结果：${res.detail}`);
    } catch (err: unknown) {
      appendLog(`拉起车联失败：${err instanceof Error ? err.message : String(err)}`);
    }
  };

  // 刷新在线车机包版本列表（直连 chooleys/nbt-car）
  const handleFetchReleases = async () => {
    setFetchingReleases(true);
    try {
      appendLog('正在从在线仓库（chooleys/nbt-car）获取最新车机包版本列表...');
      const list = await fetchGitHubReleases();
      setReleases(list);
      const cached = await listLocalPackages();
      setLocalPackages(cached);
      if (list.length === 0) {
        appendLog('仓库已连通，但暂未发现包含 .tar.gz / .tgz 车机包的 Release。');
      } else {
        appendLog(`成功获取 ${list.length} 个在线车机包版本，可点击「提前下载」缓存到手机本地。`);
      }
    } catch (err: unknown) {
      const msg = err instanceof Error ? err.message : String(err);
      appendLog(`获取在线版本失败：${msg}`);
      Alert.alert('拉取在线车机包失败', msg);
    } finally {
      setFetchingReleases(false);
    }
  };

  // 提前下载指定 Release 车机包到手机持久化本地目录（上车断网随时可刷）
  const handleDownloadReleaseAsset = async (rel: GitHubReleaseItem, asset: GitHubReleaseAsset) => {
    const key = `${rel.tagName}:${asset.name}`;
    setDownloadingKey(key);
    try {
      appendLog(
        `正在下载 ${rel.tagName} / ${asset.name}（${(asset.size / 1024).toFixed(1)} KB）到手机本地离线仓库...`
      );
      const res = await downloadGitHubReleaseAsset(
        rel.tagName,
        rel.name,
        asset.name,
        asset.browserDownloadUrl
      );
      const cached = await listLocalPackages();
      setLocalPackages(cached);
      setSelectedLocalPkgPath(res.localPath);
      setReleases((prev) =>
        prev.map((r) =>
          r.tagName !== rel.tagName
            ? r
            : {
                ...r,
                assets: r.assets.map((a) =>
                  a.name === asset.name ? { ...a, isDownloaded: true, localPath: res.localPath } : a
                ),
              }
        )
      );
      appendLog(
        `已提前下载完成并校验通过：${rel.tagName} (${(res.size / 1024).toFixed(1)} KB, SHA256=${res.sha256.slice(0, 12)}...)`
      );
    } catch (err: unknown) {
      const msg = err instanceof Error ? err.message : String(err);
      appendLog(`下载车机包失败：${msg}`);
      Alert.alert('下载失败', msg);
    } finally {
      setDownloadingKey('');
    }
  };

  const handleFlashLocalPackage = async (pkg: LocalCachedPackage) => {
    if (pkg.tagName === 'v0.9.1' || pkg.fileName.includes('v0.9.1')) {
      Alert.alert(
        '已安全拦截问题版本 v0.9.1',
        'v0.9.1 存在 ID6 插件描述符兼容性缺陷，已下架拦截。请删除该本地缓存包并刷入 v0.9.2 或更高版本！'
      );
      appendLog('已安全拦截刷入 v0.9.1，请改用 v0.9.2+ 安全版本。');
      return;
    }
    setLoading(true);
    try {
      await deployLocalBundleUri(pkg.localPath, `已下载离线包 ${pkg.tagName} (${pkg.assetName})`);
    } catch (err: unknown) {
      appendLog(`刷入本地包失败：${err instanceof Error ? err.message : String(err)}`);
    } finally {
      setLoading(false);
    }
  };

  const handleDeleteLocalPackage = async (pkg: LocalCachedPackage) => {
    try {
      await deleteLocalPackage(pkg.localPath);
      const cached = await listLocalPackages();
      setLocalPackages(cached);
      if (selectedLocalPkgPath === pkg.localPath) {
        setSelectedLocalPkgPath(cached[0]?.localPath || '');
      }
      setReleases((prev) =>
        prev.map((r) => ({
          ...r,
          assets: r.assets.map((a) =>
            a.localPath === pkg.localPath ? { ...a, isDownloaded: false, localPath: '' } : a
          ),
        }))
      );
      appendLog(`已删除本地离线包：${pkg.tagName} (${pkg.assetName})`);
    } catch (err: unknown) {
      appendLog(`删除本地包失败：${err instanceof Error ? err.message : String(err)}`);
    }
  };

  const sshCfg = (overrideHost?: string, overridePort?: number): SshConfig => ({
    host: (overrideHost ?? host).trim(),
    port: overridePort ?? (parseInt(portText, 10) || 22),
    username: username.trim() || 'root',
    password,
    privateKeyPath: privateKeyPath || undefined,
    timeoutMs: 12000,
  });

  // 一键复制本机 ECDSA 公钥（用于其他应用的 SSH from other apps -> Add a key）
  const handleCopyAppPublicKey = async () => {
    try {
      let pub = appPublicKey;
      let priv = appPrivateKeyPath;
      if (!pub || !priv) {
        const kp = await getOrCreateAppSshKey(false);
        pub = kp.publicKey;
        priv = kp.privateKeyPath;
        setAppPublicKey(pub);
        setAppPrivateKeyPath(priv);
      }
      await copyToClipboard(pub);
      setPrivateKeyPath(priv);
      setPrivateKeyName('本机内置密钥 (ecdsa-sha2-nistp256)');
      appendLog(`已复制本机 SSH 公钥并自动启用本机私钥认证：${pub.slice(0, 42)}...`);
      Alert.alert(
        '公钥已复制到剪贴板',
        '接下来只需 3 步即可免密授权连接：\n\n1. 切回授权工具的「SSH from other apps」→ 点「Add a key」→ 将剪贴板内容粘贴到「Public key」并保存。\n2. 打开「Let other apps connect」开关，记住页面显示的 Port（端口号）。\n3. 回到本 App 点「填入本机转发 127.0.0.1」，填好端口号后点「直接连接当前地址」即可！'
      );
    } catch (err: unknown) {
      appendLog(`复制本机公钥失败：${err instanceof Error ? err.message : String(err)}`);
    }
  };

  // 一键填入本机转发模式（127.0.0.1 + 本机私钥）
  const handleUseLocalBridgeMode = async () => {
    try {
      let priv = appPrivateKeyPath;
      if (!priv) {
        const kp = await getOrCreateAppSshKey(false);
        setAppPublicKey(kp.publicKey);
        setAppPrivateKeyPath(kp.privateKeyPath);
        priv = kp.privateKeyPath;
      }
      setHost('127.0.0.1');
      if (!portText.trim() || portText.trim() === '22') {
        setPortText('2222');
      }
      setPrivateKeyPath(priv);
      setPrivateKeyName('本机内置密钥 (ecdsa-sha2-nistp256)');
      appendLog('已切换为本机授权转发模式（127.0.0.1:2222 + 本机 ECDSA 私钥），核对端口号后点「直接连接当前地址」即可。');
    } catch (err: unknown) {
      appendLog(`切换本机转发模式失败：${err instanceof Error ? err.message : String(err)}`);
    }
  };

  // 选择 SSH 私钥文件（若车机使用公钥/私钥方式登录）
  const handlePickPrivateKey = async () => {
    try {
      const picked = await DocumentPicker.getDocumentAsync({
        type: ['*/*'],
        copyToCacheDirectory: true,
      });
      if (picked.canceled || !picked.assets?.length) return;
      const asset = picked.assets[0];
      setPrivateKeyPath(asset.uri);
      setPrivateKeyName(asset.name);
      appendLog(`已加载 SSH 私钥文件：${asset.name}`);
    } catch (err: unknown) {
      appendLog(`选择私钥失败：${err instanceof Error ? err.message : String(err)}`);
    }
  };

  // 一键自动扫描全网段寻找车机 IP 并尝试连接 SSH
  const handleAutoConnect = async () => {
    setLoading(true);
    setConnected(false);
    try {
      appendLog('正在枚举所有网卡并扫描宝马车机地址（支持直连 169.254 与以太网共享 /24 网段）...');
      const disc = await discoverHeadUnitSsh(host.trim(), parseInt(portText, 10) || 22);

      if (disc.routes.length > 0) {
        appendLog(`检测到本机网络接口：${disc.routes.join(' | ')}`);
      } else {
        appendLog('未检测到任何有线或 Wi-Fi 网络接口，请检查 ENET 线与转接头。');
        return;
      }

      if (disc.discoveredHosts.length > 0) {
        appendLog(`宝马 ENET 广播应答地址：${disc.discoveredHosts.join(', ')}`);
      }
      if (disc.bmwGatewayHosts.length > 0) {
        appendLog(`发现宝马车机网关（端口 6801 在线）：${disc.bmwGatewayHosts.join(', ')}`);
      }

      if (disc.sshFound && disc.sshHost) {
        const candidates =
          disc.sshCandidates && disc.sshCandidates.length > 0
            ? disc.sshCandidates
            : [
                {
                  host: disc.sshHost,
                  port: disc.sshPort,
                  banner: disc.sshBanner,
                  interfaceName: disc.sshInterface,
                },
              ];

        appendLog(
          `扫描成功！共发现 ${candidates.length} 个车机 SSH 节点：${candidates
            .map((c) => `${c.host}:${c.port}`)
            .join(', ')}`
        );

        let lastErr: unknown = null;
        for (const cand of candidates) {
          setHost(cand.host);
          setPortText(String(cand.port));
          appendLog(
            `正在尝试登录节点 ${username}@${cand.host}:${cand.port}（网卡 ${cand.interfaceName ?? disc.interfaceName}，认证模式：${privateKeyPath ? '私钥' : `密码(${password.length}字符)`}）...`
          );
          try {
            const hu = await checkHeadUnitStatus(sshCfg(cand.host, cand.port));
            setStatus(hu);
            setConnected(true);
            appendLog(`自动连接成功！节点：${hu.hostname} (${cand.host}) | ${hu.uname}`);
            appendLog(
              `共存检查：NBT-AAD(${hu.nbtAadBinary && hu.nbtAadPlugin ? '已安装，互不冲突' : '未安装'}) | ` +
                `CarLink(${hu.carlinkBinary ? '已部署' : '未部署'}，服务${hu.carlinkRunning ? '运行中' : '未运行'})`
            );
            return;
          } catch (candErr: unknown) {
            lastErr = candErr;
            if (candidates.length > 1) {
              appendLog(
                `节点 ${cand.host}:${cand.port} 未通过认证（可能为网关协处理器 hu-jacinto），自动继续尝试下一个主机节点...`
              );
            }
          }
        }
        throw lastErr ?? new Error('所有扫描到的 SSH 节点均未通过登录认证');
      }

      // 若发现了宝马网关（6801），但没扫到 22/31 端口
      if (disc.bmwGatewayHosts.length > 0) {
        const gw = disc.bmwGatewayHosts[0];
        setHost(gw);
        appendLog(
          `已找到车机地址 ${gw}（诊断端口 6801 正常），但 SSH 端口 22/31 未开放。若您此前使用的是临时 SSH（重启后会关闭），请先重新开启车机 SSH 后再点连接。`
        );
        return;
      }

      // 既没扫到 SSH 也没扫到 6801 网关
      if (!disc.isLinkLocalSubnet) {
        appendLog(
          '在当前有线网段未扫描到车机：若您未开启“以太网共享”，请点上方“网络设置”将有线静态 IP 设为 169.254.1.1（掩码 255.255.0.0），然后重新扫描。'
        );
      } else {
        appendLog(
          '已在 169.254.x.x 网段扫描完毕，未发现车机响应。请确认车辆已点火通电、OBD 口 ENET 线插紧且车机 SSH 已开启。'
        );
      }
    } catch (err: unknown) {
      setConnected(false);
      appendLog(`连接失败：${err instanceof Error ? err.message : String(err)}`);
    } finally {
      setLoading(false);
    }
  };

  // 直接连接当前填写的地址与端口（适用于 127.0.0.1 本机授权转发或已知 IP）
  const handleDirectConnect = async () => {
    setLoading(true);
    try {
      const targetHost = host.trim();
      const targetPort = parseInt(portText, 10) || 22;
      appendLog(
        `正在直接连接 ${username.trim() || 'root'}@${targetHost}:${targetPort}（认证模式：${privateKeyPath ? 'SSH私钥' : `密码(${password.length}字符)`}）...`
      );
      const hu = await checkHeadUnitStatus(sshCfg(targetHost, targetPort));
      setStatus(hu);
      setConnected(true);
      appendLog(`直连成功！通道：${hu.interfaceName} | 节点：${hu.hostname} | ${hu.uname}`);
      appendLog(
        `共存检查：NBT-AAD(${hu.nbtAadBinary && hu.nbtAadPlugin ? '已安装，互不冲突' : '未安装'}) | ` +
          `CarLink(${hu.carlinkBinary ? '已部署' : '未部署'}，服务${hu.carlinkRunning ? '运行中' : '未运行'})`
      );
    } catch (err: unknown) {
      setConnected(false);
      appendLog(`直连失败：${err instanceof Error ? err.message : String(err)}`);
    } finally {
      setLoading(false);
    }
  };

  // 刷新车机状态
  const handleCheckStatus = async () => {
    setLoading(true);
    try {
      appendLog(`正在检测车机状态 (${host}:${portText})...`);
      const hu = await checkHeadUnitStatus(sshCfg());
      setStatus(hu);
      setConnected(true);
      appendLog(`状态刷新成功：节点=${hu.hostname}`);
      appendLog(
        `NBT-AAD：${hu.nbtAadBinary && hu.nbtAadPlugin ? '已安装' : '未安装'} | ` +
          `CarLink：${hu.carlinkBinary ? '已部署' : '未部署'}（${hu.carlinkRunning ? '运行中' : '未运行'}）`
      );
    } catch (err: unknown) {
      setConnected(false);
      appendLog(`状态检测失败：${err instanceof Error ? err.message : String(err)}`);
    } finally {
      setLoading(false);
    }
  };

  // 复制全部日志
  const handleCopyAllLogs = async () => {
    try {
      const fullText = logs.slice().reverse().join('\n');
      await copyToClipboard(fullText);
      Alert.alert('已复制', '全部运行日志已复制到手机剪贴板，您可以直接粘贴发送。');
    } catch (err: unknown) {
      appendLog(`复制失败：${err instanceof Error ? err.message : String(err)}`);
    }
  };

  // 通用部署流程（在手机端解包 .tgz 并逐文件上传至 /var/opt/carlink-stage，完全不依赖车机 tar/gzip）
  const deployLocalBundleUri = async (localUri: string, displayName: string) => {
    appendLog(`正在手机端解包 ${displayName} 并直传至车机 /var/opt/carlink-stage ...`);
    const up = await uploadBundleFilesOverEnet(sshCfg(), localUri, '/var/opt/carlink-stage');
    appendLog(
      `已上传 ${up.fileCount} 个文件（${(up.bytes / 1024).toFixed(1)} KB，通道 ${up.interfaceName} -> ${up.stageDir}），正在备份并部署...`
    );

    const deployCmd = `
      set -eu
      for p in $(pidin -F '%a %A' 2>/dev/null | grep nbt-carlinkd | sed 's/ .*//' || true); do
        kill -TERM "$p" 2>/dev/null || true
      done
      sleep 1
      mount -o remount rw /fs/sda0 2>/dev/null || mount -uw /opt 2>/dev/null || true
      TS=$(date '+%Y%m%d-%H%M%S')
      mkdir -p /opt/nbt-carlink-backups/$TS /var/opt/nbt-carlink-backups/$TS
      [ -d /opt/carlink ] && cp -Rp /opt/carlink /opt/nbt-carlink-backups/$TS/ 2>/dev/null || true
      [ -d /opt/hmi/ID5/data/ro/Plugins/NbtCarlink ] && cp -Rp /opt/hmi/ID5/data/ro/Plugins/NbtCarlink /opt/nbt-carlink-backups/$TS/ 2>/dev/null || true
      [ -d /var/opt/carlink ] && cp -Rp /var/opt/carlink /var/opt/nbt-carlink-backups/$TS/ 2>/dev/null || true
      mkdir -p /opt/carlink /opt/hmi/ID5/data/ro/Plugins/NbtCarlink /var/opt/carlink
      rm -f /opt/carlink/nbt-carlinkd /opt/carlink/pf_carlink /opt/carlink/app.disable /var/opt/carlink/hmi_boot_guard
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
      /opt/carlink/nbt-carlinkd --config /var/opt/carlink/carlink.ini >/var/opt/carlink/carlink.log 2>&1 </dev/null &
      sleep 1
      PROC=$(pidin -F '%a %A' 2>/dev/null | grep nbt-carlinkd || true)
      echo "DAEMON_PROC=$PROC"
      echo "=== DAEMON_LOG ==="
      cat /var/opt/carlink/carlink.log 2>/dev/null || true
      command -v sync >/dev/null 2>&1 && sync || true
      echo "INSTALL_OK"
    `;
    const res = await execOverEnet(sshCfg(), deployCmd);
    if (res.stdout.includes('INSTALL_OK')) {
      const lines = res.stdout.split('\n');
      const verLine = lines.find((l) => l.startsWith('DAEMON_VER=')) || '';
      const mmrLine = lines.find((l) => l.startsWith('MMR_CHECK=')) || '';
      const mdevLine = lines.find((l) => l.startsWith('MDEV_CHECK=')) || '';
      const usbLine = lines.find((l) => l.startsWith('USB_CHECK=')) || '';
      const procLine = lines.find((l) => l.startsWith('DAEMON_PROC=')) || '';
      const logIdx = lines.indexOf('=== DAEMON_LOG ===');
      const daemonLog =
        logIdx >= 0
          ? lines
              .slice(logIdx + 1)
              .filter((l) => l.trim() && l.trim() !== 'INSTALL_OK')
              .slice(0, 15)
              .join('\n')
          : '';
      appendLog('安装 / 更新成功！旧文件已隔离备份。');
      if (verLine) appendLog(`车机实测运行验证：${verLine.replace('DAEMON_VER=', '')}`);
      if (mmrLine) appendLog(`原车硬解库检测：${mmrLine.replace('MMR_CHECK=', '')}`);
      if (mdevLine) appendLog(`IVA-HD mdev 通道实测：${mdevLine.replace('MDEV_CHECK=', '')}`);
      if (usbLine) appendLog(`扶手箱 USB 通道检测：${usbLine.replace('USB_CHECK=', '')}`);
      if (procLine) {
        appendLog(`守护进程状态：${procLine.replace('DAEMON_PROC=', '') || '未检测到常驻进程'}`);
      }
      if (daemonLog) appendLog(`守护进程启动日志：\n${daemonLog}`);
      appendLog('如需立即刷新中控屏「CarLife+」原厂风格菜单图标，请点「重启车机」→「仅重启界面」。');
    } else {
      appendLog(`部署返回异常（退出码 ${res.exitStatus}）：${res.stderr || res.stdout}`);
    }
  };

  // 一键安装 / 更新
  const handleInstallOrUpdate = () => {
    const selectedCached = localPackages.find((p) => p.localPath === selectedLocalPkgPath);
    const buttons: Array<{ text: string; style?: 'cancel' | 'default' | 'destructive'; onPress?: () => void }> = [
      { text: '取消', style: 'cancel' },
    ];

    if (selectedCached) {
      buttons.push({
        text: `刷入已选离线包（${selectedCached.tagName}）`,
        onPress: () => {
          void handleFlashLocalPackage(selectedCached);
        },
      });
    }

    buttons.push({
      text: `使用 APK 内置包（${bundleVersion}）`,
      onPress: async () => {
        if (!bundleInfo?.available) {
          appendLog('错误：当前安装包内未检测到离线车机包。');
          return;
        }
        if (!bundleCompiled) {
          Alert.alert(
            '当前内置包仅为界面资源包',
            '当前内置的离线包尚无 QNX 编译产物，为保护车机已拦截写入。'
          );
          appendLog('已安全拦截：当前内置包尚无 QNX 编译产物（compiled=false）。');
          return;
        }
        setLoading(true);
        try {
          appendLog(`正在解包内置离线车机包（版本 ${bundleVersion}）...`);
          const extracted = await extractBundledPayload();
          await deployLocalBundleUri(extracted.localPath, `内置离线包 ${bundleVersion}`);
        } catch (err: unknown) {
          appendLog(`内置离线安装失败：${err instanceof Error ? err.message : String(err)}`);
        } finally {
          setLoading(false);
        }
      },
    });

    buttons.push({
      text: '从手机文件管理器选包',
      onPress: async () => {
        setLoading(true);
        try {
          const picked = await DocumentPicker.getDocumentAsync({
            type: ['application/gzip', 'application/x-gzip', 'application/octet-stream', '*/*'],
            copyToCacheDirectory: true,
          });
          if (picked.canceled || !picked.assets?.length) {
            appendLog('已取消选择本地安装包。');
            return;
          }
          const asset = picked.assets[0];
          await deployLocalBundleUri(asset.uri, asset.name);
        } catch (err: unknown) {
          appendLog(`本地安装失败：${err instanceof Error ? err.message : String(err)}`);
        } finally {
          setLoading(false);
        }
      },
    });

    Alert.alert(
      '选择要刷入车机的安装包',
      selectedCached
        ? `当前已选定提前下载的版本：${selectedCached.tagName}（${selectedCached.assetName}），也可使用 APK 内置包或手动选文件：`
        : '可在下方「在线车机包版本与离线缓存」提前下载任意版本到本地，或直接使用 APK 内置离线包：',
      buttons
    );
  };

  // 编辑车机配置
  const handleOpenConfigEditor = async () => {
    setLoading(true);
    try {
      const res = await execOverEnet(
        sshCfg(),
        '[ -f /var/opt/carlink/carlink.ini ] && cat /var/opt/carlink/carlink.ini || echo "__MISSING__"'
      );
      if (res.stdout.trim() !== '__MISSING__' && res.stdout.trim().length > 0) {
        setConfigText(res.stdout);
        appendLog('已读取车机当前配置文件。');
      } else {
        setConfigText(DEFAULT_CARLINK_INI);
        appendLog('车机尚无配置文件，已加载默认配置模板。');
      }
      setConfigModalOpen(true);
    } catch (err: unknown) {
      appendLog(`读取配置失败：${err instanceof Error ? err.message : String(err)}`);
    } finally {
      setLoading(false);
    }
  };

  const handleSaveConfig = async () => {
    setLoading(true);
    try {
      const saved = await writeCacheTextFile('carlink.ini', configText);
      await execOverEnet(sshCfg(), 'mkdir -p /var/opt/carlink');
      await uploadFileOverEnet(sshCfg(), saved.localPath, '/var/opt/carlink/carlink.ini');
      await execOverEnet(sshCfg(), 'command -v sync >/dev/null 2>&1 && sync || true');
      appendLog('车机配置已保存并写入完成。');
      setConfigModalOpen(false);
    } catch (err: unknown) {
      appendLog(`保存配置失败：${err instanceof Error ? err.message : String(err)}`);
    } finally {
      setLoading(false);
    }
  };

  // 卸载还原
  const handleUninstall = () => {
    Alert.alert(
      '确认卸载 CarLink 车机端',
      '将仅删除 CarLink 相关目录、插件和防火墙规则，绝不会影响您原有的 NBT-AAD（Android Auto）。',
      [
        { text: '取消', style: 'cancel' },
        {
          text: '确认卸载',
          style: 'destructive',
          onPress: async () => {
            setLoading(true);
            try {
              const cmd = `
                set -eu
                for p in $(pidin -F '%a %A' | grep nbt-carlinkd | sed 's/ .*//' || true); do
                  kill -TERM "$p" 2>/dev/null || true
                done
                sleep 1
                mount -o remount rw /fs/sda0
                [ -x /opt/carlink/pf_carlink ] && /opt/carlink/pf_carlink --uninstall || true
                rm -rf /opt/carlink /opt/hmi/ID5/data/ro/Plugins/NbtCarlink /var/opt/carlink /dev/shmem/nbt-carlink.log /dev/shmem/nbt-carlink-state
                command -v sync >/dev/null 2>&1 && sync || true
                echo "UNINSTALL_OK"
              `;
              const res = await execOverEnet(sshCfg(), cmd);
              appendLog(
                res.stdout.includes('UNINSTALL_OK')
                  ? '卸载完成，原有 NBT-AAD 保持完好，请重启车机。'
                  : `卸载输出：${res.stdout} ${res.stderr}`
              );
            } catch (err: unknown) {
              appendLog(`卸载失败：${err instanceof Error ? err.message : String(err)}`);
            } finally {
              setLoading(false);
            }
          },
        },
      ]
    );
  };

  // 重启车机
  const handleRebootHu = () => {
    Alert.alert(
      '重启车机',
      '优先推荐“软重启车机界面”快速加载插件；如需彻底重启可选择“整机冷重启”。',
      [
        { text: '取消', style: 'cancel' },
        {
          text: '软重启车机界面（推荐）',
          onPress: async () => {
            setLoading(true);
            try {
              await execOverEnet(
                sshCfg(),
                'command -v sync >/dev/null 2>&1 && sync || true; OnOffDSICommander appreset'
              );
              appendLog('已发送车机界面软重启指令，请等待屏幕刷新...');
            } catch (err: unknown) {
              appendLog(`界面软重启指令已下发（${err instanceof Error ? err.message : String(err)}）`);
            } finally {
              setLoading(false);
            }
          },
        },
        {
          text: '整机冷重启',
          style: 'destructive',
          onPress: async () => {
            setLoading(true);
            try {
              await execOverEnet(
                sshCfg(),
                'command -v sync >/dev/null 2>&1 && sync || true; shutdown -b 2>/dev/null || reboot'
              );
              appendLog('已发送整机重启指令，请等待中控屏重新点亮。');
            } catch (err: unknown) {
              appendLog(`整机重启指令已下发（${err instanceof Error ? err.message : String(err)}）`);
            } finally {
              setLoading(false);
            }
          },
        },
      ]
    );
  };

  // 采集车机硬件/蓝牙/Wi-Fi/插件环境诊断（100% 只读，过滤全部放在手机端，避免 QNX grep 差异）
  const handleCollectHuDiag = async () => {
    setLoading(true);
    try {
      appendLog('正在采集车机无线网卡、蓝牙设备、mm-renderer 与插件列表（只读）...');
      const diagCmd = `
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
        pidin -F '%a %A' 2>&1 | grep nbt-carlinkd || true
        cat /var/opt/conn/dhcpd.wfd0.leases 2>&1 | tail -n 15 || true
        echo "=== HMI_LOG ==="
        cat /dev/shmem/nbt-carlink-hmi.log 2>&1 || echo "(HMI 插件尚未重启加载)"
        cat /dev/shmem/nbt-carlink-state 2>&1 || true
        echo "=== PF_CHECK ==="
        /opt/carlink/pf_carlink --check 2>&1 || true
        echo "=== CARLINK_LOG ==="
        cat /var/opt/carlink/carlink.log 2>&1 || true
      `;
      const res = await execOverEnet(sshCfg(), diagCmd);
      const raw = res.stdout || res.stderr || '';
      const sections: Record<string, string[]> = {};
      let cur = 'RAW';
      for (const line of raw.split('\n')) {
        const m = line.match(/^=== ([A-Z_]+) ===$/);
        if (m) {
          cur = m[1];
          sections[cur] = [];
        } else {
          if (!sections[cur]) sections[cur] = [];
          sections[cur].push(line);
        }
      }
      const wifiIf = (sections['WIFI_IF'] || []).filter((l) => l.trim());
      const mmrLibs = (sections['MMR_LIBS'] || []).filter((l) =>
        /MMR_PROBE|MDEV_PROBE|USB_PROBE|CARLIFE_CRYPTO|mmr|strm/i.test(l)
      );
      const bmwWifiAp = (sections['BMW_WIFI_AP'] || []).filter((l) =>
        /FILE=|\[WiFi\]|SSID|Passphrase|BSSID|Channel/i.test(l)
      );
      const wifiHotspot = (sections['WIFI_HOTSPOT'] || []).filter((l) => l.trim()).slice(0, 15);
      const hmiLog = (sections['HMI_LOG'] || []).filter((l) => l.trim()).slice(-15);
      const pfLines = (sections['PF_CHECK'] || []).filter((l) => l.trim());
      const logLines = (sections['CARLINK_LOG'] || []).filter((l) => l.trim()).slice(-20);

      const summary = [
        `[无线网卡 uap0 / wfd0]\n${wifiIf.join('\n') || '(无)'}`,
        `[宝马车机 5GHz 热点信息（手机 Wi-Fi 连这里）]\n${bmwWifiAp.join('\n') || '(未找到 iap2.cfg)'}`,
        `[守护进程与热点租约]\n${wifiHotspot.join('\n') || '(无)'}`,
        `[原车 IVA-HD 硬解 / USB / CarLife+ 加密自检]\n${mmrLibs.slice(0, 25).join('\n') || '(无)'}`,
        `[ID6 中控菜单插件日志]\n${hmiLog.join('\n') || '(无)'}`,
        `[防火墙状态]\n${pfLines.join('\n') || '(无)'}`,
        `[CarLink 实时日志]\n${logLines.join('\n') || '(无)'}`,
      ].join('\n\n');
      appendLog(`车机诊断完成：\n${summary}`);
    } catch (err: unknown) {
      appendLog(`车机诊断失败：${err instanceof Error ? err.message : String(err)}`);
    } finally {
      setLoading(false);
    }
  };

  // 导出诊断日志
  const handleExportLogs = async () => {
    try {
      const saved = await writeCacheTextFile(
        `carlink-log-${Date.now()}.txt`,
        logs.slice().reverse().join('\n')
      );
      if (await Sharing.isAvailableAsync()) {
        await Sharing.shareAsync(saved.fileUri, { mimeType: 'text/plain' });
      }
    } catch (err: unknown) {
      appendLog(`导出日志失败：${err instanceof Error ? err.message : String(err)}`);
    }
  };

  return (
    <View style={[styles.container, styles.topInset]}>
      <StatusBar style="light" />
      <ScrollView contentContainerStyle={styles.content} keyboardShouldPersistTaps="handled">
        <View style={styles.headerRow}>
          <View style={{ flex: 1 }}>
            <Text style={styles.title}>宝马 CarLife+ 部署助手</Text>
            <Text style={styles.subtitle}>宝马 ID6 原厂风格菜单 • 上车无感自动无线互联</Text>
          </View>
          <View style={[styles.badge, connected ? styles.badgeOk : styles.badgeIdle]}>
            <Text style={styles.badgeText}>{connected ? 'SSH已连' : 'SSH未连'}</Text>
          </View>
        </View>

        <View style={styles.wirelessCard}>
          <View style={styles.pwdHeader}>
            <Text style={styles.wirelessTitle}>CarLife+ 上车自动无线互联</Text>
            <View
              style={[
                styles.badge,
                bridgeStatus?.state === 'bridging'
                  ? styles.badgeOk
                  : autoStatus?.serviceRunning
                    ? { backgroundColor: '#0284c7' }
                    : styles.badgeIdle,
              ]}
            >
              <Text style={styles.badgeText}>
                {bridgeStatus?.state === 'bridging'
                  ? `投屏中 ${bridgeStatus.activeChannels}/${bridgeStatus.totalChannels}`
                  : bridgeStatus?.running
                    ? '连接中...'
                    : autoStatus?.serviceRunning
                      ? '自动守护中'
                      : '待开启'}
              </Text>
            </View>
          </View>
          <Text style={styles.meta}>
            本机车联：{bridgeStatus?.vendorName || '检测中...'}
            {bridgeStatus?.vendorVersion ? ` (${bridgeStatus.vendorVersion})` : ''} | Wi-Fi：
            {bridgeStatus?.wifiIp || '未连车机热点'}
          </Text>
          <Text style={styles.meta}>
            状态：{bridgeStatus?.detail && bridgeStatus.detail !== '未启动'
              ? bridgeStatus.detail
              : autoStatus?.lastEvent || '开启下方自动连接守护后，上车连入车机热点即可自动全屏投屏'}
          </Text>
          {bridgeStatus && bridgeStatus.totalBytes > 0 ? (
            <Text style={styles.meta}>
              实时流量：视频 {(bridgeStatus.videoBytes / 1048576).toFixed(2)} MB / 总计{' '}
              {(bridgeStatus.totalBytes / 1048576).toFixed(2)} MB
            </Text>
          ) : null}

          <View style={[styles.keyBox, { marginTop: 8 }]}>
            <View style={styles.pwdHeader}>
              <Text style={styles.keyBoxTitle}>
                1. 上车无感自动连接守护：{autoStatus?.enabled ? '已开启（开机自启）' : '未开启'}
              </Text>
              <TouchableOpacity
                style={[
                  styles.pkgActionBtn,
                  autoStatus?.enabled ? styles.btnDanger : styles.btnSuccess,
                ]}
                onPress={handleToggleAutoConnect}
              >
                <Text style={styles.pkgActionText}>
                  {autoStatus?.enabled ? '关闭自动守护' : '开启上车自连'}
                </Text>
              </TouchableOpacity>
            </View>
            <Text style={[styles.hint, { marginTop: 4 }]}>
              一次性授予以下 3 项后台权限后，手机放在兜里上车即可自动唤醒车联并投屏到宝马中控：
            </Text>
            <View style={[styles.row, { marginTop: 8, gap: 6 }]}>
              <TouchableOpacity
                style={[
                  styles.subBtn,
                  { flex: 1, paddingVertical: 8 },
                  autoStatus?.overlayGranted && { borderColor: '#10b981', borderWidth: 1 },
                ]}
                onPress={() => void requestOverlayPermission()}
              >
                <Text style={[styles.subBtnText, { fontSize: 11 }]}>
                  {autoStatus?.overlayGranted ? '✓ 悬浮窗已开' : '开悬浮窗拉起'}
                </Text>
              </TouchableOpacity>
              <TouchableOpacity
                style={[
                  styles.subBtn,
                  { flex: 1, paddingVertical: 8 },
                  autoStatus?.batteryUnrestricted && { borderColor: '#10b981', borderWidth: 1 },
                ]}
                onPress={() => void requestBatteryExemption()}
              >
                <Text style={[styles.subBtnText, { fontSize: 11 }]}>
                  {autoStatus?.batteryUnrestricted ? '✓ 电池无限制' : '开电池无限制'}
                </Text>
              </TouchableOpacity>
              <TouchableOpacity
                style={[
                  styles.subBtn,
                  { flex: 1, paddingVertical: 8 },
                  autoStatus?.bluetoothGranted && { borderColor: '#10b981', borderWidth: 1 },
                ]}
                onPress={() => void requestAutoRuntimePerms()}
              >
                <Text style={[styles.subBtnText, { fontSize: 11 }]}>
                  {autoStatus?.bluetoothGranted ? '✓ 蓝牙已授权' : '开蓝牙唤醒'}
                </Text>
              </TouchableOpacity>
            </View>
          </View>

          <View style={[styles.keyBox, { marginTop: 8 }]}>
            <Text style={styles.keyBoxTitle}>2. 宝马 5GHz 热点自动连入配置（4G/5G 流量同时在线）</Text>
            <View style={[styles.row, { marginTop: 6, gap: 8 }]}>
              <View style={{ flex: 1 }}>
                <Text style={styles.label}>车机热点名称 (SSID)</Text>
                <TextInput
                  style={styles.input}
                  value={bmwWifiSsid}
                  onChangeText={setBmwWifiSsid}
                  autoCapitalize="none"
                  autoCorrect={false}
                  placeholder="连 SSH 点读取或手动填"
                  placeholderTextColor="#64748b"
                />
              </View>
              <View style={{ flex: 1 }}>
                <Text style={styles.label}>热点密码</Text>
                <TextInput
                  style={styles.input}
                  value={bmwWifiPass}
                  onChangeText={setBmwWifiPass}
                  autoCapitalize="none"
                  autoCorrect={false}
                  placeholder="车机 Wi-Fi 密码"
                  placeholderTextColor="#64748b"
                />
              </View>
            </View>
            <View style={[styles.row, { marginTop: 6, gap: 8 }]}>
              <TouchableOpacity
                style={[styles.subBtn, { flex: 1 }]}
                onPress={handleReadBmwWifiAp}
                disabled={loading}
              >
                <Text style={styles.subBtnText}>从车机读取热点</Text>
              </TouchableOpacity>
              <TouchableOpacity
                style={[styles.keyBtn, { flex: 1.1 }]}
                onPress={() => void handleRegisterWifiAutoJoin()}
              >
                <Text style={styles.keyBtnText}>注册系统自动连热点</Text>
              </TouchableOpacity>
              <TouchableOpacity
                style={[styles.subBtn, { flex: 0.9 }]}
                onPress={async () => {
                  if (bmwWifiPass) await copyToClipboard(bmwWifiPass);
                  await openNetworkSettings();
                }}
              >
                <Text style={styles.subBtnText}>系统 Wi-Fi</Text>
              </TouchableOpacity>
            </View>
          </View>

          <View style={{ marginTop: 8 }}>
            <Text style={styles.label}>车机无线 IP（留空即可，自动通过 17239 信标识别 172.16.224.1 / 172.16.222.1）</Text>
            <TextInput
              style={styles.input}
              value={wirelessHuIp}
              onChangeText={setWirelessHuIp}
              autoCapitalize="none"
              autoCorrect={false}
              placeholder={bridgeStatus?.huIp || '自动识别（默认留空）'}
              placeholderTextColor="#64748b"
            />
          </View>

          <View style={[styles.row, { marginTop: 10, gap: 8 }]}>
            <TouchableOpacity
              style={[styles.wirelessBtn, { flex: 1.4 }]}
              onPress={() => handleStartWirelessCarPlus(false)}
            >
              <Text style={styles.connectBtnText}>立即无线连接 CarLife+</Text>
            </TouchableOpacity>
            {bridgeStatus?.running ? (
              <TouchableOpacity
                style={[styles.btnDanger, styles.wirelessStopBtn, { flex: 0.7 }]}
                onPress={handleStopWirelessCarPlus}
              >
                <Text style={styles.connectBtnText}>断开</Text>
              </TouchableOpacity>
            ) : (
              <TouchableOpacity
                style={[styles.subBtn, { flex: 0.7, justifyContent: 'center' }]}
                onPress={handleLaunchCarPlusOnly}
              >
                <Text style={styles.subBtnText}>唤醒车联</Text>
              </TouchableOpacity>
            )}
          </View>
          <Text style={styles.hint}>
            全自动流程：车辆点火 → 车机 8 秒自动拉起 CarLife+ 服务并广播 17239 信标 → 手机自动连入宝马 5GHz 热点 → 守护服务自动唤醒手机车联（OPPO Car+ / 小米 / vivo / 荣耀 / 百度 CarLife+）并全屏硬解投屏上屏！
          </Text>
        </View>

        <View style={styles.card}>
          <Text style={styles.cardTitle}>有线连接设置（自动扫描全网段）</Text>
          <View style={styles.row}>
            <View style={{ flex: 2, marginRight: 8 }}>
              <Text style={styles.label}>车机地址（扫描后自动填入）</Text>
              <TextInput
                style={styles.input}
                value={host}
                onChangeText={setHost}
                autoCapitalize="none"
                autoCorrect={false}
                placeholder="自动扫描或手动输入"
                placeholderTextColor="#64748b"
              />
            </View>
            <View style={{ flex: 1 }}>
              <Text style={styles.label}>端口</Text>
              <TextInput
                style={styles.input}
                value={portText}
                onChangeText={setPortText}
                keyboardType="number-pad"
                placeholder="22"
                placeholderTextColor="#64748b"
              />
            </View>
          </View>

          <View style={styles.row}>
            <View style={{ flex: 1, marginRight: 8 }}>
              <Text style={styles.label}>登录账号</Text>
              <TextInput
                style={styles.input}
                value={username}
                onChangeText={setUsername}
                autoCapitalize="none"
                autoCorrect={false}
                placeholder="root"
                placeholderTextColor="#64748b"
              />
            </View>
            <View style={{ flex: 1.5 }}>
              <View style={styles.pwdHeader}>
                <Text style={styles.label}>SSH 密码</Text>
                <TouchableOpacity onPress={() => setShowPassword((v) => !v)}>
                  <Text style={styles.toggleText}>{showPassword ? '隐藏' : '显示'}</Text>
                </TouchableOpacity>
              </View>
              <TextInput
                style={styles.input}
                value={password}
                onChangeText={setPassword}
                placeholder="请输入车机 root 密码"
                placeholderTextColor="#64748b"
                autoCapitalize="none"
                autoCorrect={false}
                secureTextEntry={!showPassword}
              />
            </View>
          </View>

          <View style={styles.keyBox}>
            <View style={styles.pwdHeader}>
              <Text style={styles.keyBoxTitle}>第三方应用 SSH 公钥授权（推荐免密）</Text>
              {privateKeyPath ? (
                <TouchableOpacity
                  onPress={() => {
                    setPrivateKeyPath('');
                    setPrivateKeyName('');
                    appendLog('已清除当前私钥，切回密码认证模式。');
                  }}
                >
                  <Text style={styles.toggleText}>切回密码</Text>
                </TouchableOpacity>
              ) : null}
            </View>
            <Text style={styles.keyStatusText}>
              当前认证：{privateKeyName ? privateKeyName : '密码认证'}
            </Text>
            <View style={[styles.row, { marginTop: 8, gap: 8 }]}>
              <TouchableOpacity
                style={[styles.keyBtn, { flex: 1.15 }]}
                onPress={handleCopyAppPublicKey}
              >
                <Text style={styles.keyBtnText}>1. 复制本机公钥</Text>
              </TouchableOpacity>
              <TouchableOpacity
                style={[styles.bridgeBtn, { flex: 1 }]}
                onPress={handleUseLocalBridgeMode}
              >
                <Text style={styles.keyBtnText}>2. 填入本机转发</Text>
              </TouchableOpacity>
            </View>
          </View>

          <View style={[styles.row, { marginTop: 10, gap: 8 }]}>
            <TouchableOpacity
              style={[styles.subBtn, { flex: 1 }]}
              onPress={handlePickPrivateKey}
            >
              <Text style={styles.subBtnText}>导入外部私钥文件</Text>
            </TouchableOpacity>
            <TouchableOpacity
              style={[styles.subBtn, { flex: 0.8 }]}
              onPress={() => openNetworkSettings()}
            >
              <Text style={styles.subBtnText}>手机网络设置</Text>
            </TouchableOpacity>
          </View>

          <View style={[styles.row, { marginTop: 10, gap: 8 }]}>
            <TouchableOpacity
              style={[styles.directBtn, { flex: 1 }, loading && styles.btnDisabled]}
              onPress={handleDirectConnect}
              disabled={loading}
            >
              {loading ? (
                <ActivityIndicator color="#fff" />
              ) : (
                <Text style={styles.connectBtnText}>直接连接当前地址</Text>
              )}
            </TouchableOpacity>
            <TouchableOpacity
              style={[styles.scanBtn, { flex: 1 }, loading && styles.btnDisabled]}
              onPress={handleAutoConnect}
              disabled={loading}
            >
              <Text style={styles.connectBtnText}>扫描全网段并连接</Text>
            </TouchableOpacity>
          </View>
          <Text style={styles.hint}>
            若已通过其他应用开启「SSH from other apps」：点「1. 复制本机公钥」粘入对方授权页 → 点「2. 填入本机转发」→ 填好对方显示的端口号 → 点「直接连接当前地址」。
          </Text>
        </View>

        <View style={styles.grid}>
          <TouchableOpacity
            style={[styles.btn, styles.btnPrimary]}
            onPress={handleCheckStatus}
            disabled={loading}
          >
            <Text style={styles.btnText}>刷新车机状态</Text>
          </TouchableOpacity>
          <TouchableOpacity
            style={[styles.btn, styles.btnSuccess]}
            onPress={handleInstallOrUpdate}
            disabled={loading}
          >
            <Text style={styles.btnText}>一键安装 / 更新</Text>
          </TouchableOpacity>
          <TouchableOpacity style={styles.btn} onPress={handleOpenConfigEditor} disabled={loading}>
            <Text style={styles.btnText}>编辑车机配置</Text>
          </TouchableOpacity>
          <TouchableOpacity style={styles.btn} onPress={handleCollectHuDiag} disabled={loading}>
            <Text style={styles.btnText}>车机硬件诊断</Text>
          </TouchableOpacity>
          <TouchableOpacity style={styles.btn} onPress={handleExportLogs}>
            <Text style={styles.btnText}>导出诊断日志</Text>
          </TouchableOpacity>
          <TouchableOpacity style={[styles.btn, styles.btnWarn]} onPress={handleRebootHu} disabled={loading}>
            <Text style={styles.btnText}>重启车机</Text>
          </TouchableOpacity>
          <TouchableOpacity style={[styles.btn, styles.btnDanger]} onPress={handleUninstall} disabled={loading}>
            <Text style={styles.btnText}>卸载还原</Text>
          </TouchableOpacity>
        </View>

        <View style={styles.card}>
          <Text style={styles.cardTitle}>应用内置离线车机包</Text>
          <Text selectable style={styles.meta}>
            状态：
            {!bundleInfo?.available
              ? '未检测到内置包'
              : bundleCompiled
                ? `已就绪（版本 ${bundleVersion}，${(bundleInfo.size / 1024).toFixed(1)} KB，可离线一键刷入）`
                : `已内置界面与脚本包（版本 ${bundleVersion}，${(bundleInfo.size / 1024).toFixed(1)} KB，待合入 QNX 编译程序）`}
          </Text>
          {bundleInfo?.sha256 ? (
            <Text selectable style={styles.meta}>
              校验指纹：{bundleInfo.sha256.substring(0, 16)}...
            </Text>
          ) : null}
        </View>

        <View style={styles.card}>
          <Text style={styles.cardTitle}>在线车机包版本与离线缓存</Text>
          <Text style={styles.meta}>云端源：github.com/chooleys/nbt-car（免配置直连）</Text>

          <TouchableOpacity
            style={[styles.repoFetchBtn, fetchingReleases && styles.btnDisabled]}
            onPress={handleFetchReleases}
            disabled={fetchingReleases}
          >
            {fetchingReleases ? (
              <ActivityIndicator color="#fff" />
            ) : (
              <Text style={styles.connectBtnText}>刷新在线车机包列表</Text>
            )}
          </TouchableOpacity>

          {releases.length > 0 ? (
            <View style={{ marginTop: 12 }}>
              <Text style={styles.pkgSectionTitle}>在线可下载版本（{releases.length} 个）</Text>
              {releases.map((rel) => (
                <View key={rel.tagName} style={styles.pkgItem}>
                  <View style={styles.pwdHeader}>
                    <Text style={styles.pkgTitle}>
                      {rel.tagName}
                      {rel.name && rel.name !== rel.tagName ? ` · ${rel.name}` : ''}
                    </Text>
                    <Text style={styles.pkgDate}>
                      {rel.publishedAt ? rel.publishedAt.slice(0, 10) : ''}
                    </Text>
                  </View>
                  {rel.notes ? (
                    <Text style={styles.pkgNotes} numberOfLines={2}>
                      {rel.notes}
                    </Text>
                  ) : null}
                  {rel.assets.map((asset) => {
                    const dlKey = `${rel.tagName}:${asset.name}`;
                    const isDownloading = downloadingKey === dlKey;
                    return (
                      <View key={asset.id || asset.name} style={styles.assetRow}>
                        <View style={{ flex: 1, marginRight: 8 }}>
                          <Text style={styles.assetName} numberOfLines={1}>
                            {asset.name}
                          </Text>
                          <Text style={styles.assetMeta}>
                            {(asset.size / 1024).toFixed(1)} KB
                            {asset.isDownloaded ? ' · 已提前下载到本地' : ''}
                          </Text>
                        </View>
                        <TouchableOpacity
                          style={[
                            styles.pkgActionBtn,
                            asset.isDownloaded ? styles.btnSuccess : styles.btnPrimary,
                            isDownloading && styles.btnDisabled,
                          ]}
                          onPress={() => handleDownloadReleaseAsset(rel, asset)}
                          disabled={Boolean(downloadingKey)}
                        >
                          <Text style={styles.pkgActionText}>
                            {isDownloading ? '下载中...' : asset.isDownloaded ? '重新下载' : '提前下载'}
                          </Text>
                        </TouchableOpacity>
                      </View>
                    );
                  })}
                </View>
              ))}
            </View>
          ) : null}

          <View style={{ marginTop: 12 }}>
            <Text style={styles.pkgSectionTitle}>
              已提前下载到本机的离线包（{localPackages.length} 个，地库断网可直接刷）
            </Text>
            {localPackages.length === 0 ? (
              <Text style={styles.hint}>
                暂无提前下载的车机包。在家用 Wi-Fi/5G 点上方「提前下载」后，上车无需网络即可直接选择刷入。
              </Text>
            ) : (
              localPackages.map((pkg) => {
                const isSelected = pkg.localPath === selectedLocalPkgPath;
                return (
                  <View
                    key={pkg.localPath}
                    style={[styles.pkgItem, isSelected && styles.pkgItemSelected]}
                  >
                    <View style={styles.pwdHeader}>
                      <Text style={styles.pkgTitle}>
                        {isSelected ? '★ ' : ''}
                        {pkg.tagName} · {pkg.assetName}
                      </Text>
                      <Text style={styles.pkgDate}>{(pkg.size / 1024).toFixed(1)} KB</Text>
                    </View>
                    {pkg.sha256 ? (
                      <Text style={styles.assetMeta}>SHA256: {pkg.sha256.slice(0, 16)}...</Text>
                    ) : null}
                    <View style={[styles.row, { marginTop: 8, gap: 6 }]}>
                      <TouchableOpacity
                        style={[
                          styles.pkgSmallBtn,
                          isSelected ? styles.btnSuccess : styles.subBtn,
                          { flex: 1 },
                        ]}
                        onPress={() => {
                          setSelectedLocalPkgPath(pkg.localPath);
                          appendLog(`已选定默认离线包：${pkg.tagName} (${pkg.assetName})`);
                        }}
                      >
                        <Text style={styles.pkgActionText}>
                          {isSelected ? '当前已选中' : '设为默认包'}
                        </Text>
                      </TouchableOpacity>
                      <TouchableOpacity
                        style={[styles.pkgSmallBtn, styles.btnPrimary, { flex: 1 }]}
                        onPress={() => handleFlashLocalPackage(pkg)}
                        disabled={loading}
                      >
                        <Text style={styles.pkgActionText}>刷入车机</Text>
                      </TouchableOpacity>
                      <TouchableOpacity
                        style={[styles.pkgSmallBtn, styles.btnDanger, { flex: 0.6 }]}
                        onPress={() => handleDeleteLocalPackage(pkg)}
                      >
                        <Text style={styles.pkgActionText}>删除</Text>
                      </TouchableOpacity>
                    </View>
                  </View>
                );
              })
            )}
          </View>
        </View>

        {status && (
          <View style={styles.card}>
            <Text style={styles.cardTitle}>
              已连接车机信息（{status.host}:{status.port} • {status.interfaceName}）
            </Text>
            <Text selectable style={styles.meta}>
              车机节点：{status.hostname}
            </Text>
            <Text selectable style={styles.meta}>
              系统版本：{status.uname}
            </Text>
            <Text selectable style={styles.meta}>
              原车 NBT-AAD 共存：{status.nbtAadBinary && status.nbtAadPlugin ? '已安装（完全隔离共存）' : '未安装'}
            </Text>
            <Text selectable style={styles.meta}>
              CarLink 车机端：{status.carlinkBinary ? '已部署' : '未部署'} / 后台服务：
              {status.carlinkRunning ? '运行中' : '未运行'}
            </Text>
          </View>
        )}

        <View style={styles.logBox}>
          <View style={styles.logHeader}>
            <Text style={[styles.cardTitle, { marginBottom: 0 }]}>运行日志（可长按选择）</Text>
            <TouchableOpacity style={styles.copyBtn} onPress={handleCopyAllLogs}>
              <Text style={styles.copyBtnText}>复制全部日志</Text>
            </TouchableOpacity>
          </View>
          <Text selectable style={styles.logLine}>
            {logs.join('\n')}
          </Text>
        </View>
      </ScrollView>

      <Modal visible={configModalOpen} animationType="slide" transparent>
        <View style={styles.modalBackdrop}>
          <View style={styles.modalCard}>
            <Text style={styles.cardTitle}>编辑车机配置文件（carlink.ini）</Text>
            <TextInput
              style={styles.configEditor}
              value={configText}
              onChangeText={setConfigText}
              multiline
              autoCapitalize="none"
              autoCorrect={false}
            />
            <View style={styles.row}>
              <TouchableOpacity
                style={[styles.btn, { flex: 1, marginRight: 8 }]}
                onPress={() => setConfigModalOpen(false)}
              >
                <Text style={styles.btnText}>取消</Text>
              </TouchableOpacity>
              <TouchableOpacity
                style={[styles.btn, styles.btnPrimary, { flex: 1 }]}
                onPress={handleSaveConfig}
                disabled={loading}
              >
                <Text style={styles.btnText}>保存并写入车机</Text>
              </TouchableOpacity>
            </View>
          </View>
        </View>
      </Modal>
    </View>
  );
}

const styles = StyleSheet.create({
  container: { flex: 1, backgroundColor: '#0f172a' },
  topInset: {
    paddingTop: Platform.OS === 'android' ? (RNStatusBar.currentHeight ?? 36) : 44,
  },
  content: { padding: 16, paddingBottom: 36 },
  headerRow: {
    flexDirection: 'row',
    alignItems: 'center',
    marginBottom: 14,
  },
  title: { fontSize: 21, fontWeight: '700', color: '#f8fafc' },
  subtitle: { fontSize: 12, color: '#94a3b8', marginTop: 4 },
  badge: {
    paddingHorizontal: 10,
    paddingVertical: 5,
    borderRadius: 999,
  },
  badgeOk: { backgroundColor: '#065f46' },
  badgeIdle: { backgroundColor: '#334155' },
  badgeText: { color: '#f8fafc', fontSize: 12, fontWeight: '600' },
  card: {
    backgroundColor: '#1e293b',
    borderRadius: 12,
    padding: 14,
    marginBottom: 12,
  },
  wirelessCard: {
    backgroundColor: '#0f2942',
    borderRadius: 12,
    padding: 14,
    marginBottom: 12,
    borderWidth: 1,
    borderColor: '#0284c7',
  },
  wirelessTitle: { fontSize: 15, fontWeight: '700', color: '#7dd3fc', marginBottom: 6 },
  wirelessBtn: {
    backgroundColor: '#0284c7',
    paddingVertical: 12,
    borderRadius: 10,
    alignItems: 'center',
  },
  wirelessStopBtn: {
    paddingVertical: 12,
    borderRadius: 10,
    alignItems: 'center',
  },
  repoFetchBtn: {
    marginTop: 10,
    backgroundColor: '#4f46e5',
    paddingVertical: 11,
    borderRadius: 10,
    alignItems: 'center',
  },
  pkgSectionTitle: {
    fontSize: 13,
    fontWeight: '600',
    color: '#93c5fd',
    marginBottom: 6,
  },
  pkgItem: {
    backgroundColor: '#0f172a',
    borderRadius: 10,
    padding: 10,
    marginBottom: 8,
    borderWidth: 1,
    borderColor: '#334155',
  },
  pkgItemSelected: {
    borderColor: '#10b981',
    backgroundColor: '#06281e',
  },
  pkgTitle: { fontSize: 13, fontWeight: '600', color: '#f8fafc', flex: 1 },
  pkgDate: { fontSize: 11, color: '#94a3b8' },
  pkgNotes: { fontSize: 11, color: '#cbd5e1', marginTop: 4, lineHeight: 15 },
  assetRow: {
    flexDirection: 'row',
    alignItems: 'center',
    marginTop: 8,
    paddingTop: 8,
    borderTopWidth: 1,
    borderTopColor: '#1e293b',
  },
  assetName: { fontSize: 12, color: '#e2e8f0', fontWeight: '500' },
  assetMeta: { fontSize: 11, color: '#94a3b8', marginTop: 2 },
  pkgActionBtn: {
    paddingHorizontal: 12,
    paddingVertical: 7,
    borderRadius: 8,
    alignItems: 'center',
  },
  pkgSmallBtn: {
    paddingVertical: 8,
    borderRadius: 8,
    alignItems: 'center',
    justifyContent: 'center',
  },
  pkgActionText: { color: '#fff', fontSize: 12, fontWeight: '600' },
  cardTitle: { fontSize: 15, fontWeight: '600', color: '#e2e8f0', marginBottom: 8 },
  label: { fontSize: 12, color: '#94a3b8', marginBottom: 4, marginTop: 6 },
  pwdHeader: {
    flexDirection: 'row',
    justifyContent: 'space-between',
    alignItems: 'center',
  },
  toggleText: { fontSize: 12, color: '#38bdf8', marginTop: 6, marginBottom: 4 },
  input: {
    backgroundColor: '#0f172a',
    color: '#f8fafc',
    borderRadius: 8,
    paddingHorizontal: 10,
    paddingVertical: 8,
    borderWidth: 1,
    borderColor: '#334155',
  },
  row: { flexDirection: 'row' },
  subBtn: {
    backgroundColor: '#0f172a',
    borderWidth: 1,
    borderColor: '#334155',
    paddingVertical: 8,
    paddingHorizontal: 10,
    borderRadius: 8,
    alignItems: 'center',
  },
  subBtnText: { color: '#cbd5e1', fontSize: 12, fontWeight: '500' },
  keyBox: {
    marginTop: 12,
    backgroundColor: '#0f172a',
    borderRadius: 10,
    padding: 10,
    borderWidth: 1,
    borderColor: '#1d4ed8',
  },
  keyBoxTitle: { fontSize: 13, fontWeight: '600', color: '#93c5fd' },
  keyStatusText: { fontSize: 11, color: '#94a3b8', marginTop: 4 },
  keyBtn: {
    backgroundColor: '#1d4ed8',
    paddingVertical: 9,
    paddingHorizontal: 10,
    borderRadius: 8,
    alignItems: 'center',
  },
  bridgeBtn: {
    backgroundColor: '#0369a1',
    paddingVertical: 9,
    paddingHorizontal: 10,
    borderRadius: 8,
    alignItems: 'center',
  },
  keyBtnText: { color: '#fff', fontSize: 12, fontWeight: '600' },
  directBtn: {
    backgroundColor: '#059669',
    paddingVertical: 12,
    borderRadius: 10,
    alignItems: 'center',
  },
  scanBtn: {
    backgroundColor: '#0ea5e9',
    paddingVertical: 12,
    borderRadius: 10,
    alignItems: 'center',
  },
  connectBtn: {
    marginTop: 10,
    backgroundColor: '#0ea5e9',
    paddingVertical: 13,
    borderRadius: 10,
    alignItems: 'center',
  },
  connectBtnText: { color: '#fff', fontWeight: '700', fontSize: 14 },
  btnDisabled: { opacity: 0.6 },
  hint: { color: '#94a3b8', fontSize: 11, marginTop: 8, lineHeight: 16 },
  grid: {
    flexDirection: 'row',
    flexWrap: 'wrap',
    justifyContent: 'space-between',
    marginBottom: 12,
    gap: 8,
  },
  btn: {
    width: '48.5%',
    backgroundColor: '#334155',
    paddingVertical: 12,
    borderRadius: 10,
    alignItems: 'center',
  },
  btnPrimary: { backgroundColor: '#2563eb' },
  btnSuccess: { backgroundColor: '#059669' },
  btnWarn: { backgroundColor: '#d97706' },
  btnDanger: { backgroundColor: '#dc2626' },
  btnText: { color: '#fff', fontWeight: '600', fontSize: 13 },
  meta: { color: '#cbd5e1', fontSize: 13, marginBottom: 4 },
  logBox: {
    backgroundColor: '#020617',
    borderRadius: 12,
    padding: 12,
    borderWidth: 1,
    borderColor: '#1e293b',
  },
  logHeader: {
    flexDirection: 'row',
    alignItems: 'center',
    justifyContent: 'space-between',
    marginBottom: 10,
  },
  copyBtn: {
    backgroundColor: '#1d4ed8',
    paddingHorizontal: 10,
    paddingVertical: 6,
    borderRadius: 8,
  },
  copyBtnText: { color: '#fff', fontSize: 12, fontWeight: '600' },
  logLine: { color: '#86efac', fontFamily: 'monospace', fontSize: 11, lineHeight: 17 },
  modalBackdrop: {
    flex: 1,
    backgroundColor: 'rgba(0,0,0,0.75)',
    justifyContent: 'center',
    padding: 16,
  },
  modalCard: {
    backgroundColor: '#1e293b',
    borderRadius: 14,
    padding: 16,
  },
  configEditor: {
    backgroundColor: '#020617',
    color: '#e2e8f0',
    fontFamily: 'monospace',
    fontSize: 12,
    minHeight: 240,
    borderRadius: 8,
    padding: 10,
    marginBottom: 12,
    textAlignVertical: 'top',
  },
});
