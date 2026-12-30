import React, { useEffect, useMemo, useRef, useState } from 'react';
import {
  ActivityIndicator,
  Alert,
  AppState,
  Modal,
  PermissionsAndroid,
  Platform,
  ScrollView,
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
  getAppPrefsJson,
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
  setAppPrefsJson,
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
import {
  buildGenericBundleDeployCmd,
  CARLINK_DEPLOY_CMD,
  CARLINK_DIAG_CMD,
  CARLINK_UNINSTALL_CMD,
  DEFAULT_CARLINK_INI,
  QUICK_SHELL_PRESETS,
} from './src/deployScripts';
import { styles } from './src/styles';
import {
  DEFAULT_PROGRAMS,
  DEFAULT_SSH_PROFILES,
  DeploySubTab,
  PREFS_KEY_PROGRAMS,
  PREFS_KEY_SSH,
  PREFS_KEY_SSH_V2,
  ProgramProfile,
  SavedSshPrefs,
  SavedSshPrefsV2,
  SshConnMode,
  SshModeProfile,
  TabId,
} from './src/types';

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
  // Navigation tabs
  const [activeTab, setActiveTab] = useState<TabId>('connect');
  const [deploySubTab, setDeploySubTab] = useState<DeploySubTab>('local');
  const [showAllReleases, setShowAllReleases] = useState(false);
  const [showAdvancedWifiIp, setShowAdvancedWifiIp] = useState(false);

  // SSH state (with per-connection-mode saved profiles: wifi / bridge / enet)
  const [sshMode, setSshMode] = useState<SshConnMode>('wifi');
  const [sshProfiles, setSshProfiles] = useState<Record<SshConnMode, SshModeProfile>>(() => ({
    wifi: { ...DEFAULT_SSH_PROFILES.wifi },
    bridge: { ...DEFAULT_SSH_PROFILES.bridge },
    enet: { ...DEFAULT_SSH_PROFILES.enet },
  }));
  const sshPrefsLoadedRef = useRef(false);
  const [host, setHost] = useState(DEFAULT_SSH_PROFILES.wifi.host);
  const [portText, setPortText] = useState(DEFAULT_SSH_PROFILES.wifi.portText);
  const [username, setUsername] = useState(DEFAULT_SSH_PROFILES.wifi.username);
  const [password, setPassword] = useState('');
  const [showPassword, setShowPassword] = useState(false);
  const [privateKeyPath, setPrivateKeyPath] = useState('');
  const [privateKeyName, setPrivateKeyName] = useState('');
  const [appPublicKey, setAppPublicKey] = useState('');
  const [appPrivateKeyPath, setAppPrivateKeyPath] = useState('');
  const [connected, setConnected] = useState(false);
  const [loading, setLoading] = useState(false);
  const [status, setStatus] = useState<HeadUnitStatus | null>(null);

  // Bundled payload state
  const [bundleInfo, setBundleInfo] = useState<BundledPayloadInfo | null>(null);
  const [bundleCompiled, setBundleCompiled] = useState(false);
  const [bundleVersion, setBundleVersion] = useState('未知');

  // Wireless CarLife+ & Auto-Connect state
  const [wirelessHuIp, setWirelessHuIp] = useState('');
  const [bridgeStatus, setBridgeStatus] = useState<CarLifeBridgeStatus | null>(null);
  const [bmwWifiSsid, setBmwWifiSsid] = useState('');
  const [bmwWifiPass, setBmwWifiPass] = useState('');
  const [autoStatus, setAutoStatus] = useState<AutoConnectStatus | null>(null);
  const lastBridgeDetailRef = useRef('');

  // Multi-program / multi-repository deployer state
  const [programs, setPrograms] = useState<ProgramProfile[]>(DEFAULT_PROGRAMS);
  const [activeProgramId, setActiveProgramId] = useState<string>('carlink');
  const [releasesByRepo, setReleasesByRepo] = useState<Record<string, GitHubReleaseItem[]>>({});
  const [fetchingReleases, setFetchingReleases] = useState(false);
  const [downloadingKey, setDownloadingKey] = useState('');
  const [localPackages, setLocalPackages] = useState<LocalCachedPackage[]>([]);
  const [selectedLocalPkgPath, setSelectedLocalPkgPath] = useState('');
  const [genericTargetDir, setGenericTargetDir] = useState('/opt/custom-app');

  // Modals: carlink.ini editor, add program repo, single-file SFTP upload
  const [configModalOpen, setConfigModalOpen] = useState(false);
  const [configText, setConfigText] = useState(DEFAULT_CARLINK_INI);
  const [addRepoModalOpen, setAddRepoModalOpen] = useState(false);
  const [newRepoName, setNewRepoName] = useState('');
  const [newRepoSlug, setNewRepoSlug] = useState('');
  const [newRepoDesc, setNewRepoDesc] = useState('');

  const [uploadModalOpen, setUploadModalOpen] = useState(false);
  const [uploadLocalUri, setUploadLocalUri] = useState('');
  const [uploadLocalName, setUploadLocalName] = useState('');
  const [uploadRemotePath, setUploadRemotePath] = useState('/opt/');
  const [uploadChmodExec, setUploadChmodExec] = useState(true);

  // Remote QNX SSH quick terminal state
  const [shellCmd, setShellCmd] = useState('');
  const [shellOutput, setShellOutput] = useState('');

  const [logs, setLogs] = useState<string[]>([
    `[${localTimeStr()}] 已就绪（v1.3.0）：GPL-3.0 免费开源（github.com/chooleys/nbt-car），严禁倒卖，如付费购买请退款！已内置官方 ECDSA 验签。`,
  ]);

  const formatSigLabel = (st?: string): string => {
    if (st === 'verified') return '官方原版已验签';
    if (st === 'invalid') return '⛔ 签名校验失败（疑似篡改）';
    return '未签名（旧版/第三方）';
  };

  const appendLog = (line: string) => {
    setLogs((prev) => [`[${localTimeStr()}] ${line}`, ...prev]);
  };

  const activeProgram = useMemo(
    () => programs.find((p) => p.id === activeProgramId) || DEFAULT_PROGRAMS[0],
    [programs, activeProgramId]
  );

  const activeReleases = releasesByRepo[activeProgram.repoSlug] || [];

  const filteredLocalPackages = useMemo(
    () =>
      localPackages.filter(
        (pkg) => (pkg.repoSlug || 'chooleys/nbt-car') === activeProgram.repoSlug
      ),
    [localPackages, activeProgram.repoSlug]
  );

  const applyProfileToForm = (prof: SshModeProfile, builtInPrivPath: string) => {
    setHost(prof.host);
    setPortText(prof.portText || '22');
    setUsername(prof.username || 'root');
    setPassword(prof.password || '');
    if (prof.useAppKey && builtInPrivPath) {
      setPrivateKeyPath(builtInPrivPath);
      setPrivateKeyName('本机内置密钥 (ecdsa-sha2-nistp256)');
    } else if (prof.privateKeyPath) {
      setPrivateKeyPath(prof.privateKeyPath);
      setPrivateKeyName(prof.privateKeyName || '外部私钥');
    } else {
      setPrivateKeyPath('');
      setPrivateKeyName('');
    }
  };

  const buildCurrentModeProfile = (overrides?: Partial<SshModeProfile>): SshModeProfile => {
    const curUseAppKey =
      overrides?.useAppKey !== undefined
        ? overrides.useAppKey
        : Boolean(privateKeyPath && appPrivateKeyPath && privateKeyPath === appPrivateKeyPath);
    const nextPrivPath =
      overrides?.privateKeyPath !== undefined
        ? overrides.privateKeyPath
        : curUseAppKey
          ? ''
          : privateKeyPath;
    const nextPrivName =
      overrides?.privateKeyName !== undefined
        ? overrides.privateKeyName
        : curUseAppKey
          ? ''
          : privateKeyName;
    return {
      host: (overrides?.host ?? host).trim(),
      portText: (overrides?.portText ?? portText).trim() || '22',
      username: (overrides?.username ?? username).trim() || 'root',
      password: overrides?.password ?? password,
      useAppKey: curUseAppKey,
      privateKeyPath: nextPrivPath || undefined,
      privateKeyName: nextPrivName || undefined,
    };
  };

  const saveAllSshPrefs = (
    nextActiveMode: SshConnMode,
    nextProfiles: Record<SshConnMode, SshModeProfile>
  ) => {
    const payloadV2: SavedSshPrefsV2 = {
      activeMode: nextActiveMode,
      profiles: nextProfiles,
    };
    void setAppPrefsJson(PREFS_KEY_SSH_V2, JSON.stringify(payloadV2)).catch(() => {});
  };

  const persistSshPrefs = (
    nextHost: string,
    nextPort: string,
    nextUser: string,
    useAppKey: boolean,
    nextPassword?: string,
    modeOverride?: SshConnMode
  ) => {
    const targetMode = modeOverride ?? sshMode;
    const updatedProfile = buildCurrentModeProfile({
      host: nextHost,
      portText: nextPort,
      username: nextUser,
      password: nextPassword !== undefined ? nextPassword : password,
      useAppKey,
      privateKeyPath: useAppKey ? '' : undefined,
      privateKeyName: useAppKey ? '' : undefined,
    });
    const nextProfiles: Record<SshConnMode, SshModeProfile> = {
      ...sshProfiles,
      [targetMode]: updatedProfile,
    };
    setSshProfiles(nextProfiles);
    saveAllSshPrefs(targetMode, nextProfiles);
  };

  const handleSwitchSshMode = (nextMode: SshConnMode, customLog?: string) => {
    // Save current mode's parameters before switching
    const curProf = buildCurrentModeProfile();
    const nextProfiles: Record<SshConnMode, SshModeProfile> = {
      ...sshProfiles,
      [sshMode]: curProf,
    };
    setSshProfiles(nextProfiles);
    setSshMode(nextMode);
    const targetProf = nextProfiles[nextMode] || DEFAULT_SSH_PROFILES[nextMode];
    applyProfileToForm(targetProf, appPrivateKeyPath);
    saveAllSshPrefs(nextMode, nextProfiles);
    const labelMap: Record<SshConnMode, string> = {
      wifi: '车机 Wi-Fi 直连',
      bridge: '本机授权转发',
      enet: 'ENET 有线直连',
    };
    appendLog(
      customLog ||
        `已切换至「${labelMap[nextMode]}」（${targetProf.host}:${targetProf.portText}，${targetProf.useAppKey ? '本机私钥' : targetProf.password ? `已记住${targetProf.password.length}位密码` : '密码模式'}）。`
    );
  };

  // Auto-persist edits to the active SSH connection mode (IP, port, username, password, key)
  useEffect(() => {
    if (!sshPrefsLoadedRef.current) return;
    const curProf = buildCurrentModeProfile();
    setSshProfiles((prev) => {
      const next = { ...prev, [sshMode]: curProf };
      saveAllSshPrefs(sshMode, next);
      return next;
    });
  }, [host, portText, username, password, privateKeyPath, privateKeyName, sshMode]);

  useEffect(() => {
    let mounted = true;

    getBundledPayloadInfo()
      .then((info) => {
        if (!mounted) return;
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
        }
      })
      .catch(() => {});

    // Load app ECDSA key and restore per-mode saved SSH & custom program profiles
    Promise.all([
      getOrCreateAppSshKey(false).catch(() => null),
      getAppPrefsJson(PREFS_KEY_SSH_V2).catch(() => ''),
      getAppPrefsJson(PREFS_KEY_SSH).catch(() => ''),
      getAppPrefsJson(PREFS_KEY_PROGRAMS).catch(() => ''),
    ]).then(([kp, sshV2Json, sshV1Json, progJson]) => {
      if (!mounted) return;
      const builtInPriv = kp?.privateKeyPath || '';
      if (kp) {
        setAppPublicKey(kp.publicKey);
        setAppPrivateKeyPath(kp.privateKeyPath);
        appendLog(`本机 SSH 公钥已就绪（${kp.algorithm}）。`);
      }

      let restoredMode: SshConnMode = 'wifi';
      const restoredProfiles: Record<SshConnMode, SshModeProfile> = {
        wifi: { ...DEFAULT_SSH_PROFILES.wifi },
        bridge: { ...DEFAULT_SSH_PROFILES.bridge },
        enet: { ...DEFAULT_SSH_PROFILES.enet },
      };

      if (sshV2Json) {
        try {
          const savedV2 = JSON.parse(sshV2Json) as SavedSshPrefsV2;
          if (savedV2?.profiles) {
            (['wifi', 'bridge', 'enet'] as SshConnMode[]).forEach((m) => {
              if (savedV2.profiles[m]) {
                restoredProfiles[m] = {
                  ...DEFAULT_SSH_PROFILES[m],
                  ...savedV2.profiles[m],
                };
              }
            });
          }
          if (
            savedV2?.activeMode === 'wifi' ||
            savedV2?.activeMode === 'bridge' ||
            savedV2?.activeMode === 'enet'
          ) {
            restoredMode = savedV2.activeMode;
          }
        } catch {
          // ignore corrupted json
        }
      } else if (sshV1Json) {
        // Migrate legacy single-profile v1.1.0 saved config into the matching mode
        try {
          const old = JSON.parse(sshV1Json) as SavedSshPrefs;
          const h = (old.host || '').trim();
          const inferred: SshConnMode =
            h === '127.0.0.1' || h === 'localhost'
              ? 'bridge'
              : h.startsWith('172.16.')
                ? 'wifi'
                : 'enet';
          restoredMode = inferred;
          restoredProfiles[inferred] = {
            ...DEFAULT_SSH_PROFILES[inferred],
            host: h || DEFAULT_SSH_PROFILES[inferred].host,
            portText: old.portText || DEFAULT_SSH_PROFILES[inferred].portText,
            username: old.username || 'root',
            useAppKey: Boolean(old.useAppKey),
          };
        } catch {
          // ignore
        }
      }

      setSshProfiles(restoredProfiles);
      setSshMode(restoredMode);
      applyProfileToForm(restoredProfiles[restoredMode], builtInPriv);
      sshPrefsLoadedRef.current = true;

      if (progJson) {
        try {
          const custom = JSON.parse(progJson) as ProgramProfile[];
          if (Array.isArray(custom) && custom.length > 0) {
            const merged = [
              ...DEFAULT_PROGRAMS,
              ...custom.filter((c) => c && c.id !== 'carlink' && c.repoSlug),
            ];
            setPrograms(merged);
          }
        } catch {
          // ignore
        }
      }
    });

    getCarLifeBridgeStatus()
      .then((st) => {
        if (!mounted) return;
        setBridgeStatus(st);
        appendLog(
          `手机车联检测：${st.vendorName}${st.vendorVersion ? ` (${st.vendorVersion})` : ''} | CarLife+组件：${st.carlifeComponent}${st.wifiIp ? ` | 当前Wi-Fi：${st.wifiIp}` : ''}`
        );
      })
      .catch(() => {});

    getAutoConnectStatus()
      .then((as) => {
        if (!mounted) return;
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
        if (!mounted) return;
        setLocalPackages(list);
        if (list.length > 0) {
          setSelectedLocalPkgPath(list[0].localPath);
          appendLog(`发现 ${list.length} 个本地离线车机包（最新：${list[0].tagName}）。`);
        }
      })
      .catch(() => {});

    // Silent online check for default repo (skipped cleanly when offline in garage)
    fetchGitHubReleases('chooleys/nbt-car')
      .then((list) => {
        if (!mounted || list.length === 0) return;
        setReleasesByRepo((prev) => ({ ...prev, 'chooleys/nbt-car': list }));
        appendLog(`已同步 CarLife+ 在线版本（共 ${list.length} 个）。`);
      })
      .catch(() => {});

    return () => {
      mounted = false;
      appStateSub.remove();
    };
  }, []);

  // Poll wireless bridge / auto-connect daemon while active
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
      getAutoConnectStatus().then(setAutoStatus).catch(() => {});
    }, 2000);
    return () => clearInterval(timer);
  }, [bridgeStatus?.running, autoStatus?.serviceRunning]);

  const sshCfg = (overrideHost?: string, overridePort?: number): SshConfig => ({
    host: (overrideHost ?? host).trim(),
    port: overridePort ?? (parseInt(portText, 10) || 22),
    username: username.trim() || 'root',
    password,
    privateKeyPath: privateKeyPath || undefined,
    timeoutMs: 12000,
  });

  // ---- Tab 1: CarLife+ Wireless & Auto-Connect Handlers ----

  const requestAutoRuntimePerms = async () => {
    if (Platform.OS !== 'android') return;
    try {
      const perms: Array<Parameters<typeof PermissionsAndroid.request>[0]> = [];
      if (Number(Platform.Version) >= 31) {
        perms.push(
          'android.permission.BLUETOOTH_CONNECT' as Parameters<
            typeof PermissionsAndroid.request
          >[0]
        );
      }
      if (Number(Platform.Version) >= 33) {
        perms.push(
          'android.permission.POST_NOTIFICATIONS' as Parameters<
            typeof PermissionsAndroid.request
          >[0]
        );
      }
      if (perms.length > 0) {
        await PermissionsAndroid.requestMultiple(perms);
      }
      const st = await getAutoConnectStatus();
      setAutoStatus(st);
    } catch {
      // ignore
    }
  };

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
          ? '已开启「上车自动连接 CarLife+」常驻守护！'
          : '已关闭上车自动连接守护。'
      );
      if (next && (!st.overlayGranted || !st.batteryUnrestricted)) {
        Alert.alert(
          '建议开启后台无感拉起权限',
          '为确保手机锁屏或后台时能自动拉起 CarLife+，请点「开悬浮窗拉起」与「开电池无限制」完成一次性授权。'
        );
      }
    } catch (err: unknown) {
      appendLog(`切换自动连接守护失败：${err instanceof Error ? err.message : String(err)}`);
    }
  };

  const handleRegisterWifiAutoJoin = async (ssidArg?: string, passArg?: string) => {
    const s = (ssidArg ?? bmwWifiSsid).trim();
    const p = (passArg ?? bmwWifiPass).trim();
    if (!s) {
      Alert.alert(
        '请先读取或填写宝马热点',
        '可先在「车机」页连上 SSH 后点「从车机读取热点」，或手动输入 5GHz Wi-Fi 名称和密码。'
      );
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
      const vinMatch = cpSsid.match(/(BMW\d{5}|MINI\d{5}|SUPRA\d{5})/i);
      const wfdSsid = vinMatch ? `DIRECT-03-${vinMatch[1].toUpperCase()}` : 'DIRECT-03-BMW';

      if (wfdPass) {
        setBmwWifiSsid(wfdSsid);
        setBmwWifiPass(wfdPass);
        appendLog(`已解码宝马常驻直连热点（wfd0）：名称=${wfdSsid} | 密码=${wfdPass}`);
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
        appendLog('未在车机找到 WFDPass.conf 或 iap2.cfg 热点配置。');
      }
    } catch (err: unknown) {
      appendLog(
        `读取宝马热点失败（请先在「车机」页连接 SSH）：${err instanceof Error ? err.message : String(err)}`
      );
    } finally {
      setLoading(false);
    }
  };

  const handleStartWirelessCarPlus = async (killFirst = false) => {
    try {
      appendLog(
        `正在启动无线投屏（目标：${wirelessHuIp.trim() || '自动识别 172.16.224.1 / 172.16.222.1'}）...`
      );
      const res = await startCarLifeWirelessBridge(wirelessHuIp.trim(), killFirst);
      if (res.launch?.detail) appendLog(`厂商车联拉起：${res.launch.detail}`);
      appendLog(res.detail);
      setBridgeStatus(await getCarLifeBridgeStatus());
    } catch (err: unknown) {
      appendLog(`启动无线投屏失败：${err instanceof Error ? err.message : String(err)}`);
    }
  };

  const handleStopWirelessCarPlus = async () => {
    try {
      const res = await stopCarLifeWirelessBridge();
      appendLog(res.detail);
      setBridgeStatus(await getCarLifeBridgeStatus());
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

  // ---- Tab 2: Multi-Program Repository & Deployment Handlers ----

  const handleAddProgramRepo = async () => {
    const cleanSlug = newRepoSlug
      .trim()
      .replace(/^https?:\/\/github\.com\//i, '')
      .replace(/\.git$/i, '')
      .replace(/^\/+|\/+$/g, '');
    if (!/^[a-zA-Z0-9._-]+\/[a-zA-Z0-9._-]+$/.test(cleanSlug)) {
      Alert.alert('仓库格式不正确', '请输入 GitHub 仓库路径，例如：owner/repo 或完整链接。');
      return;
    }
    const name = newRepoName.trim() || cleanSlug.split('/')[1];
    const id = `repo_${cleanSlug.replace(/[^a-zA-Z0-9]/g, '_').toLowerCase()}`;
    if (programs.some((p) => p.repoSlug.toLowerCase() === cleanSlug.toLowerCase())) {
      Alert.alert('该仓库已存在', `仓库 ${cleanSlug} 已在列表中。`);
      return;
    }
    const nextProg: ProgramProfile = {
      id,
      name,
      repoSlug: cleanSlug,
      kind: 'generic',
      description: newRepoDesc.trim() || `GitHub 车机程序仓库（${cleanSlug}）`,
    };
    const nextList = [...programs, nextProg];
    setPrograms(nextList);
    setActiveProgramId(id);
    setAddRepoModalOpen(false);
    setNewRepoName('');
    setNewRepoSlug('');
    setNewRepoDesc('');
    const customOnly = nextList.filter((p) => p.id !== 'carlink');
    await setAppPrefsJson(PREFS_KEY_PROGRAMS, JSON.stringify(customOnly));
    appendLog(`已添加车机程序仓库：${name} (${cleanSlug})`);
    setDeploySubTab('online');
    void handleFetchReleases(cleanSlug);
  };

  const handleRemoveProgramRepo = (prog: ProgramProfile) => {
    if (prog.id === 'carlink') return;
    Alert.alert('移除车机程序源', `确定从列表移除「${prog.name} (${prog.repoSlug})」？已下载到本地的缓存包不会被删除。`, [
      { text: '取消', style: 'cancel' },
      {
        text: '移除',
        style: 'destructive',
        onPress: async () => {
          const nextList = programs.filter((p) => p.id !== prog.id);
          setPrograms(nextList);
          if (activeProgramId === prog.id) setActiveProgramId('carlink');
          const customOnly = nextList.filter((p) => p.id !== 'carlink');
          await setAppPrefsJson(PREFS_KEY_PROGRAMS, JSON.stringify(customOnly));
          appendLog(`已移除车机程序源：${prog.name}`);
        },
      },
    ]);
  };

  const handleFetchReleases = async (overrideRepo?: string) => {
    const repo = overrideRepo || activeProgram.repoSlug;
    setFetchingReleases(true);
    try {
      appendLog(`正在获取在线版本列表（${repo}）...`);
      const list = await fetchGitHubReleases(repo);
      setReleasesByRepo((prev) => ({ ...prev, [repo]: list }));
      setLocalPackages(await listLocalPackages());
      if (list.length === 0) {
        appendLog(`仓库 ${repo} 已连通，但暂未发现含 .tar.gz / .tgz 的 Release。`);
      } else {
        appendLog(`已获取 ${repo} 的 ${list.length} 个在线版本。`);
      }
    } catch (err: unknown) {
      const msg = err instanceof Error ? err.message : String(err);
      appendLog(`获取在线版本失败（${repo}）：${msg}`);
      Alert.alert('拉取在线版本失败', msg);
    } finally {
      setFetchingReleases(false);
    }
  };

  const handleDownloadReleaseAsset = async (
    rel: GitHubReleaseItem,
    asset: GitHubReleaseAsset
  ) => {
    const repo = rel.repoSlug || activeProgram.repoSlug;
    const key = `${repo}:${rel.tagName}:${asset.name}`;
    setDownloadingKey(key);
    try {
      appendLog(
        `正在下载 ${rel.tagName} / ${asset.name}（${(asset.size / 1024).toFixed(1)} KB）...`
      );
      const res = await downloadGitHubReleaseAsset(
        rel.tagName,
        rel.name,
        asset.name,
        asset.browserDownloadUrl,
        repo,
        asset.sigDownloadUrl || ''
      );
      const cached = await listLocalPackages();
      setLocalPackages(cached);
      setSelectedLocalPkgPath(res.localPath);
      setReleasesByRepo((prev) => ({
        ...prev,
        [repo]: (prev[repo] || []).map((r) =>
          r.tagName !== rel.tagName
            ? r
            : {
                ...r,
                assets: r.assets.map((a) =>
                  a.name === asset.name
                    ? {
                        ...a,
                        isDownloaded: true,
                        localPath: res.localPath,
                        sigStatus: res.sigStatus,
                      }
                    : a
                ),
              }
        ),
      }));
      appendLog(
        `下载校验完成：${rel.tagName} (${(res.size / 1024).toFixed(1)} KB, ${formatSigLabel(res.sigStatus)}, SHA256=${res.sha256.slice(0, 12)}...)`
      );
    } catch (err: unknown) {
      const msg = err instanceof Error ? err.message : String(err);
      appendLog(`下载失败：${msg}`);
      Alert.alert('下载失败', msg);
    } finally {
      setDownloadingKey('');
    }
  };

  const deployCarlinkBundleUri = async (localUri: string, displayName: string) => {
    appendLog(`正在手机端解包 ${displayName} 并直传至车机 /var/opt/carlink-stage ...`);
    const up = await uploadBundleFilesOverEnet(sshCfg(), localUri, '/var/opt/carlink-stage');
    appendLog(
      `已上传 ${up.fileCount} 个文件（${(up.bytes / 1024).toFixed(1)} KB，通道 ${up.interfaceName}），正在备份并部署...`
    );
    const res = await execOverEnet(sshCfg(), CARLINK_DEPLOY_CMD);
    if (res.stdout.includes('INSTALL_OK')) {
      const lines = res.stdout.split('\n');
      const verLine = lines.find((l) => l.startsWith('DAEMON_VER=')) || '';
      const mmrLine = lines.find((l) => l.startsWith('MMR_CHECK=')) || '';
      const mdevLine = lines.find((l) => l.startsWith('MDEV_CHECK=')) || '';
      const procLine = lines.find((l) => l.startsWith('DAEMON_PROC=')) || '';
      appendLog('CarLife+ 安装 / 更新成功！旧文件已隔离备份。');
      if (verLine) appendLog(`版本验证：${verLine.replace('DAEMON_VER=', '')}`);
      if (mmrLine) appendLog(`硬解库：${mmrLine.replace('MMR_CHECK=', '')}`);
      if (mdevLine) appendLog(`IVA-HD 实测：${mdevLine.replace('MDEV_CHECK=', '')}`);
      if (procLine) appendLog(`进程：${procLine.replace('DAEMON_PROC=', '') || '未检测到'}`);
      Alert.alert(
        '部署成功',
        `${verLine ? verLine.replace('DAEMON_VER=', '') + '\n' : ''}如需刷新中控屏菜单图标，请到「车机」页点「重启车机 → 软重启界面」。`
      );
    } else {
      appendLog(`部署返回异常（退出码 ${res.exitStatus}）：${res.stderr || res.stdout}`);
      Alert.alert('部署返回异常', '请切换到「日志」页查看详细输出。');
    }
  };

  const deployGenericBundleUri = async (localUri: string, displayName: string) => {
    const stageDir = `/var/opt/nbt-deploy-stage`;
    appendLog(`正在手机端解包通用车机包 ${displayName} 并上传至 ${stageDir} ...`);
    const up = await uploadBundleFilesOverEnet(sshCfg(), localUri, stageDir);
    appendLog(
      `已上传 ${up.fileCount} 个文件（${(up.bytes / 1024).toFixed(1)} KB，通道 ${up.interfaceName}）：${up.files.slice(0, 6).join(', ')}${up.files.length > 6 ? ' ...' : ''}`
    );

    const isCarlinkPayload =
      up.files.some((f) => f.includes('opt/carlink/nbt-carlinkd')) &&
      up.files.some((f) => f.includes('Plugins/NbtCarlink'));
    if (isCarlinkPayload) {
      appendLog('检测到该压缩包为 CarLife+ 标准结构，自动切换 CarLife+ 安全部署流程...');
      await deployCarlinkBundleUri(localUri, displayName);
      return;
    }

    const cmd = buildGenericBundleDeployCmd(up.stageDir, up.files, genericTargetDir);
    const res = await execOverEnet(sshCfg(), cmd);
    if (res.stdout.includes('GENERIC_INSTALL_OK')) {
      appendLog(`通用车机程序部署成功！\n${res.stdout.trim()}`);
      Alert.alert('通用车机包部署完成', `已成功部署 ${up.fileCount} 个文件，详细输出见「日志」页。`);
    } else {
      appendLog(`通用部署返回异常（退出码 ${res.exitStatus}）：\n${res.stderr || res.stdout}`);
      Alert.alert('部署异常', '请前往「日志」页查看具体报错。');
    }
  };

  const executeFlashLocalPackage = async (pkg: LocalCachedPackage) => {
    setLoading(true);
    try {
      const isCarlink = (pkg.repoSlug || 'chooleys/nbt-car') === 'chooleys/nbt-car';
      if (isCarlink) {
        await deployCarlinkBundleUri(pkg.localPath, `离线包 ${pkg.tagName} (${pkg.assetName})`);
      } else {
        await deployGenericBundleUri(pkg.localPath, `通用包 ${pkg.tagName} (${pkg.assetName})`);
      }
    } catch (err: unknown) {
      const msg = err instanceof Error ? err.message : String(err);
      appendLog(`刷入离线包失败：${msg}`);
      Alert.alert('刷入失败（请确认「车机」页 SSH 已连接）', msg);
    } finally {
      setLoading(false);
    }
  };

  const handleFlashLocalPackage = async (pkg: LocalCachedPackage) => {
    const isOfficialRepo = (pkg.repoSlug || 'chooleys/nbt-car') === 'chooleys/nbt-car';
    if (
      isOfficialRepo &&
      (pkg.tagName === 'v0.9.1' || pkg.fileName.includes('v0.9.1'))
    ) {
      Alert.alert('已拦截问题版本 v0.9.1', '请删除该缓存并刷入 v0.9.2 及以上安全版本。');
      return;
    }
    if (pkg.sigStatus === 'invalid') {
      Alert.alert(
        '⛔ 官方数字签名校验失败',
        '该离线包与官方公钥签名不匹配，文件可能已被第三方篡改或损坏！为保护车机安全，已禁止刷入，请删除后从官方源重新下载。'
      );
      return;
    }
    if (isOfficialRepo && pkg.sigStatus !== 'verified') {
      Alert.alert(
        '⚠️ 未检测到官方数字签名',
        `版本 ${pkg.tagName} 为旧版（v1.3.3 之前）或非官方签名包。如确定来源可信可继续刷入，建议优先使用带「官方原版已验签」标识的 v1.3.3+ 版本。`,
        [
          { text: '取消', style: 'cancel' },
          { text: '仍要刷入', style: 'destructive', onPress: () => void executeFlashLocalPackage(pkg) },
        ]
      );
      return;
    }
    await executeFlashLocalPackage(pkg);
  };

  const handleDeleteLocalPackage = async (pkg: LocalCachedPackage) => {
    try {
      await deleteLocalPackage(pkg.localPath);
      const cached = await listLocalPackages();
      setLocalPackages(cached);
      if (selectedLocalPkgPath === pkg.localPath) {
        setSelectedLocalPkgPath(cached[0]?.localPath || '');
      }
      const repo = pkg.repoSlug || 'chooleys/nbt-car';
      setReleasesByRepo((prev) => ({
        ...prev,
        [repo]: (prev[repo] || []).map((r) => ({
          ...r,
          assets: r.assets.map((a) =>
            a.localPath === pkg.localPath ? { ...a, isDownloaded: false, localPath: '' } : a
          ),
        })),
      }));
      appendLog(`已删除本地离线包：${pkg.tagName} (${pkg.assetName})`);
    } catch (err: unknown) {
      appendLog(`删除本地包失败：${err instanceof Error ? err.message : String(err)}`);
    }
  };

  const handlePickAndDeployArchive = async (mode: 'carlink' | 'generic') => {
    setLoading(true);
    try {
      const picked = await DocumentPicker.getDocumentAsync({
        type: ['application/gzip', 'application/x-gzip', 'application/octet-stream', '*/*'],
        copyToCacheDirectory: true,
      });
      if (picked.canceled || !picked.assets?.length) return;
      const asset = picked.assets[0];
      if (mode === 'carlink') {
        await deployCarlinkBundleUri(asset.uri, asset.name);
      } else {
        await deployGenericBundleUri(asset.uri, asset.name);
      }
    } catch (err: unknown) {
      const msg = err instanceof Error ? err.message : String(err);
      appendLog(`本地包部署失败：${msg}`);
      Alert.alert('部署失败', msg);
    } finally {
      setLoading(false);
    }
  };

  const handleFlashBuiltinBundle = async () => {
    if (!bundleInfo?.available || !bundleCompiled) {
      Alert.alert('内置包不可用', '当前 APK 未检测到已编译的内置 QNX 车机包。');
      return;
    }
    setLoading(true);
    try {
      appendLog(`正在解包 APK 内置包（${bundleVersion}）...`);
      const extracted = await extractBundledPayload();
      await deployCarlinkBundleUri(extracted.localPath, `内置离线包 ${bundleVersion}`);
    } catch (err: unknown) {
      const msg = err instanceof Error ? err.message : String(err);
      appendLog(`内置离线安装失败：${msg}`);
      Alert.alert('刷入失败', msg);
    } finally {
      setLoading(false);
    }
  };

  const handlePickSingleUploadFile = async () => {
    try {
      const picked = await DocumentPicker.getDocumentAsync({
        type: ['*/*'],
        copyToCacheDirectory: true,
      });
      if (picked.canceled || !picked.assets?.length) return;
      const a = picked.assets[0];
      setUploadLocalUri(a.uri);
      setUploadLocalName(a.name);
      if (uploadRemotePath === '/opt/' || uploadRemotePath.endsWith('/')) {
        setUploadRemotePath(`${uploadRemotePath}${a.name}`);
      }
    } catch (err: unknown) {
      appendLog(`选择文件失败：${err instanceof Error ? err.message : String(err)}`);
    }
  };

  const handleExecuteSingleUpload = async () => {
    const target = uploadRemotePath.trim();
    if (!uploadLocalUri || !target.startsWith('/')) {
      Alert.alert('参数不完整', '请先选择本地文件，并填写以 / 开头的车机目标绝对路径。');
      return;
    }
    setLoading(true);
    try {
      const dir = target.slice(0, target.lastIndexOf('/')) || '/';
      await execOverEnet(
        sshCfg(),
        `mount -o remount rw /fs/sda0 2>/dev/null || mount -uw /opt 2>/dev/null || true; mkdir -p '${dir.replace(/'/g, '')}'`
      );
      const up = await uploadFileOverEnet(sshCfg(), uploadLocalUri, target);
      if (uploadChmodExec) {
        await execOverEnet(
          sshCfg(),
          `chmod 755 '${target.replace(/'/g, '')}' 2>/dev/null || true; command -v sync >/dev/null 2>&1 && sync || true`
        );
      } else {
        await execOverEnet(sshCfg(), 'command -v sync >/dev/null 2>&1 && sync || true');
      }
      appendLog(
        `单文件上传成功：${uploadLocalName} -> ${up.remotePath} (${(up.bytes / 1024).toFixed(1)} KB, ${up.interfaceName})`
      );
      setUploadModalOpen(false);
      Alert.alert('上传成功', `已写入车机：${up.remotePath}`);
    } catch (err: unknown) {
      const msg = err instanceof Error ? err.message : String(err);
      appendLog(`单文件上传失败：${msg}`);
      Alert.alert('上传失败', msg);
    } finally {
      setLoading(false);
    }
  };

  // ---- Tab 3: Head-Unit SSH, Diagnostics & Quick Terminal Handlers ----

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
      persistSshPrefs(host, portText, username, true);
      appendLog(`已复制本机 SSH 公钥并启用本机私钥认证：${pub.slice(0, 42)}...`);
      Alert.alert(
        '公钥已复制',
        '1. 粘入授权工具「SSH from other apps → Add a key」并保存。\n2. 打开「Let other apps connect」记住端口号。\n3. 回到本 App 点「填入本机转发」→「直接连接」即可！'
      );
    } catch (err: unknown) {
      appendLog(`复制本机公钥失败：${err instanceof Error ? err.message : String(err)}`);
    }
  };

  const handleUseLocalBridgeMode = async () => {
    try {
      let priv = appPrivateKeyPath;
      if (!priv) {
        const kp = await getOrCreateAppSshKey(false);
        setAppPublicKey(kp.publicKey);
        setAppPrivateKeyPath(kp.privateKeyPath);
        priv = kp.privateKeyPath;
      }
      const savedBridge = sshProfiles.bridge || DEFAULT_SSH_PROFILES.bridge;
      const nextPort = savedBridge.portText || '2222';
      const curProf = buildCurrentModeProfile();
      const updatedBridge: SshModeProfile = {
        ...savedBridge,
        host: savedBridge.host || '127.0.0.1',
        portText: nextPort,
        useAppKey: true,
      };
      const nextProfiles: Record<SshConnMode, SshModeProfile> = {
        ...sshProfiles,
        [sshMode]: curProf,
        bridge: updatedBridge,
      };
      setSshProfiles(nextProfiles);
      setSshMode('bridge');
      applyProfileToForm(updatedBridge, priv);
      saveAllSshPrefs('bridge', nextProfiles);
      appendLog(
        `已切换本机授权转发模式（${updatedBridge.host}:${nextPort} + ECDSA 私钥），并已独立记住各模式参数。`
      );
    } catch (err: unknown) {
      appendLog(`切换本机转发失败：${err instanceof Error ? err.message : String(err)}`);
    }
  };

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
      appendLog(`已加载外部 SSH 私钥：${asset.name}`);
    } catch (err: unknown) {
      appendLog(`选择私钥失败：${err instanceof Error ? err.message : String(err)}`);
    }
  };

  const handleDirectConnect = async () => {
    setLoading(true);
    try {
      const targetHost = host.trim();
      const targetPort = parseInt(portText, 10) || 22;
      appendLog(
        `正在直连 ${username.trim() || 'root'}@${targetHost}:${targetPort}（${privateKeyPath ? 'SSH私钥' : `密码(${password.length}位)`}）...`
      );
      const hu = await checkHeadUnitStatus(sshCfg(targetHost, targetPort));
      setStatus(hu);
      setConnected(true);
      persistSshPrefs(
        targetHost,
        String(targetPort),
        username,
        Boolean(privateKeyPath && privateKeyPath === appPrivateKeyPath)
      );
      appendLog(`直连成功！通道：${hu.interfaceName} | 节点：${hu.hostname} | ${hu.uname}`);
      appendLog(
        `组件检查：NBT-AAD(${hu.nbtAadBinary && hu.nbtAadPlugin ? '已装' : '未装'}) | CarLink(${hu.carlinkBinary ? '已部署' : '未部署'}，服务${hu.carlinkRunning ? '运行中' : '未运行'})`
      );
    } catch (err: unknown) {
      setConnected(false);
      const msg = err instanceof Error ? err.message : String(err);
      appendLog(`直连失败：${msg}`);
      Alert.alert('SSH 连接失败', msg);
    } finally {
      setLoading(false);
    }
  };

  const handleAutoConnect = async () => {
    setLoading(true);
    setConnected(false);
    try {
      appendLog('正在扫描全网段宝马车机地址（支持 169.254 直连与以太网共享 /24）...');
      const disc = await discoverHeadUnitSsh(host.trim(), parseInt(portText, 10) || 22);
      if (disc.routes.length > 0) appendLog(`本机接口：${disc.routes.join(' | ')}`);
      if (disc.discoveredHosts.length > 0) {
        appendLog(`ENET 广播应答：${disc.discoveredHosts.join(', ')}`);
      }
      if (disc.bmwGatewayHosts.length > 0) {
        appendLog(`发现宝马网关(6801)：${disc.bmwGatewayHosts.join(', ')}`);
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
        let lastErr: unknown = null;
        for (const cand of candidates) {
          setHost(cand.host);
          setPortText(String(cand.port));
          try {
            const hu = await checkHeadUnitStatus(sshCfg(cand.host, cand.port));
            setStatus(hu);
            setConnected(true);
            persistSshPrefs(
              cand.host,
              String(cand.port),
              username,
              Boolean(privateKeyPath && privateKeyPath === appPrivateKeyPath)
            );
            appendLog(`自动连接成功：${hu.hostname} (${cand.host}:${cand.port})`);
            return;
          } catch (candErr: unknown) {
            lastErr = candErr;
          }
        }
        throw lastErr ?? new Error('扫描到的 SSH 节点均未通过认证');
      }
      appendLog('未扫描到开放 SSH 的车机节点，请确认 ENET 线已插紧且车机 SSH 已开启。');
    } catch (err: unknown) {
      setConnected(false);
      appendLog(`扫描连接失败：${err instanceof Error ? err.message : String(err)}`);
    } finally {
      setLoading(false);
    }
  };

  const handleOpenConfigEditor = async () => {
    setLoading(true);
    try {
      const res = await execOverEnet(
        sshCfg(),
        '[ -f /var/opt/carlink/carlink.ini ] && cat /var/opt/carlink/carlink.ini || echo "__MISSING__"'
      );
      if (res.stdout.trim() !== '__MISSING__' && res.stdout.trim().length > 0) {
        setConfigText(res.stdout);
      } else {
        setConfigText(DEFAULT_CARLINK_INI);
      }
      setConfigModalOpen(true);
    } catch (err: unknown) {
      const msg = err instanceof Error ? err.message : String(err);
      appendLog(`读取 carlink.ini 失败：${msg}`);
      Alert.alert('读取配置失败', msg);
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
      appendLog('carlink.ini 已保存写入车机。');
      setConfigModalOpen(false);
    } catch (err: unknown) {
      appendLog(`保存配置失败：${err instanceof Error ? err.message : String(err)}`);
    } finally {
      setLoading(false);
    }
  };

  const handleUninstallCarlink = () => {
    Alert.alert(
      '确认卸载 CarLink 车机端',
      '仅删除 CarLink 相关目录、插件和防火墙规则，绝不影响 NBT-AAD 或其他自装程序。',
      [
        { text: '取消', style: 'cancel' },
        {
          text: '确认卸载',
          style: 'destructive',
          onPress: async () => {
            setLoading(true);
            try {
              const res = await execOverEnet(sshCfg(), CARLINK_UNINSTALL_CMD);
              appendLog(
                res.stdout.includes('UNINSTALL_OK')
                  ? 'CarLink 卸载完成，请重启车机。'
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

  const handleRebootHu = () => {
    Alert.alert(
      '重启车机',
      '推荐先用「软重启界面」快速加载新插件；需要彻底重启再选「整机冷重启」。',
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
              appendLog(`软重启指令已下发（${err instanceof Error ? err.message : String(err)}）`);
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

  const handleCollectHuDiag = async () => {
    setLoading(true);
    try {
      appendLog('正在采集车机只读硬件/无线/插件与运行日志诊断...');
      const res = await execOverEnet(sshCfg(), CARLINK_DIAG_CMD);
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
      const wifiHotspot = (sections['WIFI_HOTSPOT'] || []).filter((l) => l.trim()).slice(-18);
      const plugins = (sections['PLUGINS'] || []).filter((l) => l.trim()).slice(0, 16);
      const hmiLog = (sections['HMI_LOG'] || []).filter((l) => l.trim()).slice(-20);
      const pfLines = (sections['PF_CHECK'] || []).filter((l) => l.trim());
      const logLines = (sections['CARLINK_LOG'] || []).filter((l) => l.trim()).slice(-45);

      const summary = [
        `[无线网卡 uap0 / wfd0]\n${wifiIf.join('\n') || '(无)'}`,
        `[宝马 5GHz 热点配置]\n${bmwWifiAp.join('\n') || '(未找到 iap2.cfg)'}`,
        `[守护进程与热点租约]\n${wifiHotspot.join('\n') || '(无)'}`,
        `[ID6 已装插件目录]\n${plugins.join('\n') || '(无)'}`,
        `[原车硬解 / USB / CarLife+ 协议快照]\n${mmrLibs.slice(0, 30).join('\n') || '(无)'}`,
        `[ID6 菜单插件日志]\n${hmiLog.join('\n') || '(无)'}`,
        `[防火墙状态]\n${pfLines.join('\n') || '(无)'}`,
        `[CarLink 实时日志（最近45行）]\n${logLines.join('\n') || '(无)'}`,
      ].join('\n\n');
      appendLog(`车机诊断完成：\n${summary}`);
      setActiveTab('logs');
    } catch (err: unknown) {
      const msg = err instanceof Error ? err.message : String(err);
      appendLog(`车机诊断失败：${msg}`);
      Alert.alert('诊断失败', msg);
    } finally {
      setLoading(false);
    }
  };

  const handleRunRemoteShell = async (overrideCmd?: string) => {
    const cmd = (overrideCmd ?? shellCmd).trim();
    if (!cmd) return;
    setLoading(true);
    try {
      const res = await execOverEnet(sshCfg(), cmd);
      const combined = [res.stdout?.trim(), res.stderr?.trim()].filter(Boolean).join('\n');
      const outText = combined || `(退出码 ${res.exitStatus}，无输出)`;
      setShellOutput(`$ ${cmd}\n${outText}`);
      appendLog(`[SSH终端] $ ${cmd}\n${outText.slice(0, 1200)}`);
    } catch (err: unknown) {
      const msg = err instanceof Error ? err.message : String(err);
      setShellOutput(`$ ${cmd}\nERROR: ${msg}`);
      appendLog(`[SSH终端失败] $ ${cmd} -> ${msg}`);
    } finally {
      setLoading(false);
    }
  };

  // ---- Tab 4: Log Handlers ----

  const handleCopyAllLogs = async () => {
    try {
      await copyToClipboard(logs.slice().reverse().join('\n'));
      Alert.alert('已复制', '全部运行日志已复制到剪贴板。');
    } catch (err: unknown) {
      appendLog(`复制失败：${err instanceof Error ? err.message : String(err)}`);
    }
  };

  const handleExportLogs = async () => {
    try {
      const saved = await writeCacheTextFile(
        `nbt-deployer-log-${Date.now()}.txt`,
        logs.slice().reverse().join('\n')
      );
      if (await Sharing.isAvailableAsync()) {
        await Sharing.shareAsync(saved.fileUri, { mimeType: 'text/plain' });
      }
    } catch (err: unknown) {
      appendLog(`导出日志失败：${err instanceof Error ? err.message : String(err)}`);
    }
  };

  // =========================================================================
  // Render Tabs
  // =========================================================================

  const renderConnectTab = () => (
    <ScrollView contentContainerStyle={styles.content} keyboardShouldPersistTaps="handled">
      <View style={styles.wirelessCard}>
        <View style={styles.sectionRow}>
          <Text style={styles.wirelessTitle}>CarLife+ 无线投屏状态</Text>
          <View
            style={[
              styles.badge,
              bridgeStatus?.state === 'bridging'
                ? styles.badgeOk
                : autoStatus?.serviceRunning
                  ? styles.badgeBlue
                  : styles.badgeIdle,
            ]}
          >
            <Text style={styles.badgeText}>
              {bridgeStatus?.state === 'bridging'
                ? `投屏中 ${bridgeStatus.activeChannels}/${bridgeStatus.totalChannels}`
                : bridgeStatus?.running
                  ? '连接中...'
                  : autoStatus?.serviceRunning
                    ? '守护中'
                    : '待机'}
            </Text>
          </View>
        </View>
        <Text style={styles.meta}>
          车联：{bridgeStatus?.vendorName || '检测中...'}
          {bridgeStatus?.vendorVersion ? ` (${bridgeStatus.vendorVersion})` : ''} | Wi-Fi：
          {bridgeStatus?.wifiIp || '未连车机热点'}
        </Text>
        <Text style={styles.meta}>
          状态：
          {bridgeStatus?.detail && bridgeStatus.detail !== '未启动'
            ? bridgeStatus.detail
            : autoStatus?.lastEvent || '开启下方自动守护后，上车连入车机热点即自动全屏投屏'}
        </Text>
        {bridgeStatus && bridgeStatus.totalBytes > 0 ? (
          <Text style={styles.meta}>
            实时流量：视频 {(bridgeStatus.videoBytes / 1048576).toFixed(2)} MB / 总计{' '}
            {(bridgeStatus.totalBytes / 1048576).toFixed(2)} MB
          </Text>
        ) : null}

        <View style={[styles.row, { marginTop: 10, gap: 8 }]}>
          <TouchableOpacity
            style={[styles.wirelessBtn, { flex: 1.5 }]}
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
              style={[styles.subBtn, { flex: 0.75 }]}
              onPress={handleLaunchCarPlusOnly}
            >
              <Text style={styles.subBtnText}>唤醒车联</Text>
            </TouchableOpacity>
          )}
        </View>
      </View>

      <View style={styles.card}>
        <View style={styles.sectionRow}>
          <Text style={[styles.cardTitle, { marginBottom: 0 }]}>上车无感自动连接守护</Text>
          <TouchableOpacity
            style={[
              styles.pkgActionBtn,
              autoStatus?.enabled ? styles.btnDanger : styles.btnSuccess,
            ]}
            onPress={handleToggleAutoConnect}
          >
            <Text style={styles.pkgActionText}>
              {autoStatus?.enabled ? '关闭守护' : '开启自连'}
            </Text>
          </TouchableOpacity>
        </View>
        <Text style={styles.hint}>
          一次性授予下方 3 项权限，手机放兜里上车即可自动连接宝马热点并拉起全屏投屏：
        </Text>
        <View style={[styles.row, { marginTop: 10, gap: 6 }]}>
          <TouchableOpacity
            style={[
              styles.subBtn,
              { flex: 1, paddingVertical: 8 },
              autoStatus?.overlayGranted && { borderColor: '#10b981' },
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
              autoStatus?.batteryUnrestricted && { borderColor: '#10b981' },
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
              autoStatus?.bluetoothGranted && { borderColor: '#10b981' },
            ]}
            onPress={() => void requestAutoRuntimePerms()}
          >
            <Text style={[styles.subBtnText, { fontSize: 11 }]}>
              {autoStatus?.bluetoothGranted ? '✓ 蓝牙已授权' : '开蓝牙唤醒'}
            </Text>
          </TouchableOpacity>
        </View>
      </View>

      <View style={styles.card}>
        <View style={styles.sectionRow}>
          <Text style={[styles.cardTitle, { marginBottom: 0 }]}>宝马 5GHz 热点自动连入</Text>
          <TouchableOpacity onPress={() => setShowAdvancedWifiIp((v) => !v)}>
            <Text style={styles.toggleText}>{showAdvancedWifiIp ? '收起高级' : '指定IP'}</Text>
          </TouchableOpacity>
        </View>
        <View style={[styles.row, { gap: 8 }]}>
          <View style={{ flex: 1 }}>
            <Text style={styles.label}>车机热点名称 (SSID)</Text>
            <TextInput
              style={styles.input}
              value={bmwWifiSsid}
              onChangeText={setBmwWifiSsid}
              autoCapitalize="none"
              autoCorrect={false}
              placeholder="DIRECT-03-BMW..."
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
        <View style={[styles.row, { marginTop: 10, gap: 6 }]}>
          <TouchableOpacity
            style={[styles.subBtn, { flex: 1 }]}
            onPress={handleReadBmwWifiAp}
            disabled={loading}
          >
            <Text style={styles.subBtnText}>从车机读取</Text>
          </TouchableOpacity>
          <TouchableOpacity
            style={[styles.keyBtn, { flex: 1.15 }]}
            onPress={() => void handleRegisterWifiAutoJoin()}
          >
            <Text style={styles.keyBtnText}>注册自动连热点</Text>
          </TouchableOpacity>
          <TouchableOpacity
            style={[styles.subBtn, { flex: 0.8 }]}
            onPress={async () => {
              if (bmwWifiPass) await copyToClipboard(bmwWifiPass);
              await openNetworkSettings();
            }}
          >
            <Text style={styles.subBtnText}>系统 Wi-Fi</Text>
          </TouchableOpacity>
        </View>

        {showAdvancedWifiIp ? (
          <View style={{ marginTop: 8 }}>
            <Text style={styles.label}>车机无线 IP（默认留空，自动识别 172.16.224.1 / 172.16.222.1）</Text>
            <TextInput
              style={styles.input}
              value={wirelessHuIp}
              onChangeText={setWirelessHuIp}
              autoCapitalize="none"
              autoCorrect={false}
              placeholder={bridgeStatus?.huIp || '留空自动识别'}
              placeholderTextColor="#64748b"
            />
          </View>
        ) : null}
      </View>
    </ScrollView>
  );

  const renderDeployTab = () => {
    const visibleReleases = showAllReleases ? activeReleases : activeReleases.slice(0, 5);
    return (
      <ScrollView contentContainerStyle={styles.content} keyboardShouldPersistTaps="handled">
        {/* Multi-program / repository switcher */}
        <ScrollView
          horizontal
          showsHorizontalScrollIndicator={false}
          style={styles.chipScroll}
        >
          {programs.map((prog) => {
            const active = prog.id === activeProgram.id;
            return (
              <TouchableOpacity
                key={prog.id}
                style={[styles.chip, active && styles.chipActive]}
                onPress={() => {
                  setActiveProgramId(prog.id);
                  setShowAllReleases(false);
                }}
              >
                <Text style={[styles.chipText, active && styles.chipTextActive]}>
                  {prog.name}
                </Text>
                {prog.id !== 'carlink' ? (
                  <TouchableOpacity onPress={() => handleRemoveProgramRepo(prog)}>
                    <Text style={styles.chipDel}>×</Text>
                  </TouchableOpacity>
                ) : null}
              </TouchableOpacity>
            );
          })}
          <TouchableOpacity
            style={[styles.chip, styles.chipAdd]}
            onPress={() => setAddRepoModalOpen(true)}
          >
            <Text style={styles.chipText}>+ 添加其他车机项目</Text>
          </TouchableOpacity>
        </ScrollView>

        {/* Active program summary + quick actions */}
        <View style={styles.card}>
          <View style={styles.sectionRow}>
            <View style={{ flex: 1 }}>
              <Text style={[styles.cardTitle, { marginBottom: 2 }]}>{activeProgram.name}</Text>
              <Text style={styles.assetMeta}>
                GitHub 源：{activeProgram.repoSlug} ·{' '}
                {activeProgram.kind === 'carlink' ? '专用部署模式' : '通用 QNX 智能部署'}
              </Text>
            </View>
            <TouchableOpacity
              style={[styles.repoFetchBtn, fetchingReleases && styles.btnDisabled]}
              onPress={() => void handleFetchReleases()}
              disabled={fetchingReleases}
            >
              {fetchingReleases ? (
                <ActivityIndicator color="#fff" size="small" />
              ) : (
                <Text style={styles.pkgActionText}>刷新版本</Text>
              )}
            </TouchableOpacity>
          </View>
          <Text style={styles.hint}>{activeProgram.description}</Text>

          {activeProgram.kind === 'carlink' ? (
            <View style={[styles.row, { marginTop: 10, gap: 6 }]}>
              <TouchableOpacity
                style={[styles.pkgSmallBtn, styles.btnPrimary, { flex: 1 }]}
                onPress={handleOpenConfigEditor}
                disabled={loading}
              >
                <Text style={styles.pkgActionText}>编辑 carlink.ini</Text>
              </TouchableOpacity>
              <TouchableOpacity
                style={[styles.pkgSmallBtn, styles.subBtn, { flex: 1 }]}
                onPress={() => void handlePickAndDeployArchive('carlink')}
                disabled={loading}
              >
                <Text style={styles.subBtnText}>手动选本地包</Text>
              </TouchableOpacity>
              <TouchableOpacity
                style={[styles.pkgSmallBtn, styles.btnDanger, { flex: 0.7 }]}
                onPress={handleUninstallCarlink}
                disabled={loading}
              >
                <Text style={styles.pkgActionText}>卸载</Text>
              </TouchableOpacity>
            </View>
          ) : (
            <View style={[styles.row, { marginTop: 10, gap: 6 }]}>
              <TouchableOpacity
                style={[styles.pkgSmallBtn, styles.btnSuccess, { flex: 1 }]}
                onPress={() => void handlePickAndDeployArchive('generic')}
                disabled={loading}
              >
                <Text style={styles.pkgActionText}>选本地 .tgz 部署</Text>
              </TouchableOpacity>
              <TouchableOpacity
                style={[styles.pkgSmallBtn, styles.btnPrimary, { flex: 1 }]}
                onPress={() => setUploadModalOpen(true)}
                disabled={loading}
              >
                <Text style={styles.pkgActionText}>单文件 SFTP 上传</Text>
              </TouchableOpacity>
            </View>
          )}
        </View>

        {/* Sub-tab segmented switcher to eliminate giant scrolling lists */}
        <View style={styles.segBar}>
          <TouchableOpacity
            style={[styles.segItem, deploySubTab === 'local' && styles.segItemActive]}
            onPress={() => setDeploySubTab('local')}
          >
            <Text style={[styles.segText, deploySubTab === 'local' && styles.segTextActive]}>
              离线缓存 ({filteredLocalPackages.length})
            </Text>
          </TouchableOpacity>
          <TouchableOpacity
            style={[styles.segItem, deploySubTab === 'online' && styles.segItemActive]}
            onPress={() => setDeploySubTab('online')}
          >
            <Text style={[styles.segText, deploySubTab === 'online' && styles.segTextActive]}>
              在线版本 ({activeReleases.length})
            </Text>
          </TouchableOpacity>
          <TouchableOpacity
            style={[styles.segItem, deploySubTab === 'tools' && styles.segItemActive]}
            onPress={() => setDeploySubTab('tools')}
          >
            <Text style={[styles.segText, deploySubTab === 'tools' && styles.segTextActive]}>
              通用包 / 内置
            </Text>
          </TouchableOpacity>
        </View>

        {deploySubTab === 'local' ? (
          <View style={styles.card}>
            <Text style={styles.cardTitle}>
              已提前下载到本机的离线包（地库断网可直接刷）
            </Text>
            {filteredLocalPackages.length === 0 ? (
              <View>
                <Text style={styles.hint}>
                  当前项目暂无离线缓存包。请切到「在线版本」提前下载，或在「通用包 / 内置」中直接使用内置包或本地文件。
                </Text>
                <TouchableOpacity
                  style={[styles.repoFetchBtn, { marginTop: 10 }]}
                  onPress={() => {
                    setDeploySubTab('online');
                    if (activeReleases.length === 0) void handleFetchReleases();
                  }}
                >
                  <Text style={styles.connectBtnText}>去在线版本下载</Text>
                </TouchableOpacity>
              </View>
            ) : (
              filteredLocalPackages.map((pkg) => {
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
                    <Text
                      style={[
                        styles.assetMeta,
                        {
                          color:
                            pkg.sigStatus === 'verified'
                              ? '#34d399'
                              : pkg.sigStatus === 'invalid'
                                ? '#f87171'
                                : '#fbbf24',
                          fontWeight: '600',
                        },
                      ]}
                    >
                      {pkg.sigStatus === 'verified'
                        ? '✓ 官方原版已验签 (ECDSA P-256)'
                        : pkg.sigStatus === 'invalid'
                          ? '⛔ 签名校验失败（疑似篡改）'
                          : '⚠ 未签名（旧版或第三方源）'}
                    </Text>
                    {pkg.sha256 ? (
                      <Text style={styles.assetMeta}>SHA256: {pkg.sha256.slice(0, 16)}...</Text>
                    ) : null}
                    <View style={[styles.row, { marginTop: 8, gap: 6 }]}>
                      <TouchableOpacity
                        style={[styles.pkgSmallBtn, styles.btnSuccess, { flex: 1.2 }]}
                        onPress={() => void handleFlashLocalPackage(pkg)}
                        disabled={loading}
                      >
                        <Text style={styles.pkgActionText}>刷入车机</Text>
                      </TouchableOpacity>
                      <TouchableOpacity
                        style={[
                          styles.pkgSmallBtn,
                          isSelected ? styles.btnPrimary : styles.subBtn,
                          { flex: 0.9 },
                        ]}
                        onPress={() => setSelectedLocalPkgPath(pkg.localPath)}
                      >
                        <Text style={styles.pkgActionText}>
                          {isSelected ? '默认包' : '设默认'}
                        </Text>
                      </TouchableOpacity>
                      <TouchableOpacity
                        style={[styles.pkgSmallBtn, styles.btnDanger, { flex: 0.55 }]}
                        onPress={() => void handleDeleteLocalPackage(pkg)}
                      >
                        <Text style={styles.pkgActionText}>删除</Text>
                      </TouchableOpacity>
                    </View>
                  </View>
                );
              })
            )}
          </View>
        ) : null}

        {deploySubTab === 'online' ? (
          <View style={styles.card}>
            <View style={styles.sectionRow}>
              <Text style={[styles.cardTitle, { marginBottom: 0 }]}>
                在线可下载版本（{activeReleases.length} 个）
              </Text>
              {activeReleases.length > 5 ? (
                <TouchableOpacity onPress={() => setShowAllReleases((v) => !v)}>
                  <Text style={styles.toggleText}>
                    {showAllReleases ? '仅看前 5 个' : `展开全部 ${activeReleases.length} 个`}
                  </Text>
                </TouchableOpacity>
              ) : null}
            </View>
            {activeReleases.length === 0 ? (
              <Text style={styles.hint}>
                暂无在线版本列表，请点击上方「刷新版本」从 GitHub 拉取。
              </Text>
            ) : (
              visibleReleases.map((rel) => (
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
                    const dlKey = `${rel.repoSlug || activeProgram.repoSlug}:${rel.tagName}:${asset.name}`;
                    const isDownloading = downloadingKey === dlKey;
                    return (
                      <View key={asset.id || asset.name} style={styles.assetRow}>
                        <View style={{ flex: 1, marginRight: 8 }}>
                          <Text style={styles.assetName} numberOfLines={1}>
                            {asset.name}
                          </Text>
                          <Text style={styles.assetMeta}>
                            {(asset.size / 1024).toFixed(1)} KB
                            {asset.hasSignature ? ' · 含官方签名' : ''}
                            {asset.isDownloaded
                              ? asset.sigStatus === 'verified'
                                ? ' · 已验签'
                                : ' · 已下载'
                              : ''}
                          </Text>
                        </View>
                        <TouchableOpacity
                          style={[
                            styles.pkgActionBtn,
                            asset.isDownloaded ? styles.btnSuccess : styles.btnPrimary,
                            isDownloading && styles.btnDisabled,
                          ]}
                          onPress={() => void handleDownloadReleaseAsset(rel, asset)}
                          disabled={Boolean(downloadingKey)}
                        >
                          <Text style={styles.pkgActionText}>
                            {isDownloading
                              ? '下载中...'
                              : asset.isDownloaded
                                ? '重下'
                                : '提前下载'}
                          </Text>
                        </TouchableOpacity>
                      </View>
                    );
                  })}
                </View>
              ))
            )}
          </View>
        ) : null}

        {deploySubTab === 'tools' ? (
          <>
            <View style={styles.card}>
              <Text style={styles.cardTitle}>通用 QNX 车机包部署（适用任意其他程序）</Text>
              <Text style={styles.hint}>
                手机端自动解包 .tar.gz / .tgz 并直传车机（无需车机 tar）：
                {'\n'}• 包内含 install.sh / deploy.sh → 自动挂载 /fs/sda0 可写并执行安装脚本
                {'\n'}• 包内含 opt/、var/、etc/ 目录树 → 自动合并写入对应车机目录
                {'\n'}• 普通散文件压缩包 → 自动解压部署至下方自定义目录
              </Text>
              <Text style={styles.label}>普通散文件压缩包默认部署目录</Text>
              <TextInput
                style={styles.input}
                value={genericTargetDir}
                onChangeText={setGenericTargetDir}
                autoCapitalize="none"
                autoCorrect={false}
                placeholder="/opt/custom-app"
                placeholderTextColor="#64748b"
              />
              <View style={[styles.row, { marginTop: 10, gap: 8 }]}>
                <TouchableOpacity
                  style={[styles.pkgSmallBtn, styles.btnSuccess, { flex: 1 }]}
                  onPress={() => void handlePickAndDeployArchive('generic')}
                  disabled={loading}
                >
                  <Text style={styles.pkgActionText}>选 .tar.gz/.tgz 智能部署</Text>
                </TouchableOpacity>
                <TouchableOpacity
                  style={[styles.pkgSmallBtn, styles.btnPrimary, { flex: 1 }]}
                  onPress={() => setUploadModalOpen(true)}
                  disabled={loading}
                >
                  <Text style={styles.pkgActionText}>单文件 SFTP 上传</Text>
                </TouchableOpacity>
              </View>
            </View>

            <View style={styles.card}>
              <Text style={styles.cardTitle}>APK 内置 CarLife+ 兜底离线包</Text>
              <Text style={styles.meta}>
                {!bundleInfo?.available
                  ? '未检测到内置包'
                  : bundleCompiled
                    ? `版本 ${bundleVersion}（${(bundleInfo.size / 1024).toFixed(1)} KB）`
                    : `未含 QNX 编译产物（${bundleVersion}）`}
              </Text>
              {bundleInfo?.available ? (
                <Text
                  style={[
                    styles.assetMeta,
                    {
                      color:
                        bundleInfo.sigStatus === 'verified'
                          ? '#34d399'
                          : bundleInfo.sigStatus === 'invalid'
                            ? '#f87171'
                            : '#fbbf24',
                      fontWeight: '600',
                    },
                  ]}
                >
                  {bundleInfo.sigStatus === 'verified'
                    ? '✓ 内置包已通过官方 ECDSA 数字验签'
                    : bundleInfo.sigStatus === 'invalid'
                      ? '⛔ 内置包签名异常（请勿使用非官方修改版 APK）'
                      : '⚠ 内置包未签名'}
                </Text>
              ) : null}
              {bundleInfo?.sha256 ? (
                <Text style={styles.assetMeta}>SHA256: {bundleInfo.sha256.slice(0, 16)}...</Text>
              ) : null}
              <TouchableOpacity
                style={[
                  styles.pkgSmallBtn,
                  styles.subBtn,
                  { marginTop: 10 },
                  (!bundleCompiled || loading) && styles.btnDisabled,
                ]}
                onPress={() => void handleFlashBuiltinBundle()}
                disabled={!bundleCompiled || loading}
              >
                <Text style={styles.subBtnText}>刷入 APK 内置 CarLife+ 包</Text>
              </TouchableOpacity>
            </View>
          </>
        ) : null}
      </ScrollView>
    );
  };

  const renderHeadUnitTab = () => (
    <ScrollView contentContainerStyle={styles.content} keyboardShouldPersistTaps="handled">
      <View style={styles.card}>
        <Text style={styles.cardTitle}>车机 SSH 连接（按连接方式自动记忆 IP 与密码）</Text>
        <View style={[styles.segBar, { marginBottom: 10 }]}>
          <TouchableOpacity
            style={[styles.segItem, sshMode === 'wifi' && styles.segItemActive]}
            onPress={() => handleSwitchSshMode('wifi')}
          >
            <Text style={[styles.segText, sshMode === 'wifi' && styles.segTextActive]}>
              车机 Wi-Fi
            </Text>
          </TouchableOpacity>
          <TouchableOpacity
            style={[styles.segItem, sshMode === 'bridge' && styles.segItemActive]}
            onPress={() => void handleUseLocalBridgeMode()}
          >
            <Text style={[styles.segText, sshMode === 'bridge' && styles.segTextActive]}>
              本机转发
            </Text>
          </TouchableOpacity>
          <TouchableOpacity
            style={[styles.segItem, sshMode === 'enet' && styles.segItemActive]}
            onPress={() => handleSwitchSshMode('enet')}
          >
            <Text style={[styles.segText, sshMode === 'enet' && styles.segTextActive]}>
              ENET 有线
            </Text>
          </TouchableOpacity>
        </View>
        {sshMode === 'wifi' ? (
          <Text style={[styles.hint, { marginTop: 0, marginBottom: 8 }]}>
            已支持开 4G/5G 流量直接走车机 Wi-Fi 通道，无需关闭移动数据（需在中控屏「CarLife+ → 设置」勾选 Wi-Fi SSH 开关）。
          </Text>
        ) : null}
        <View style={styles.row}>
          <View style={{ flex: 2, marginRight: 8 }}>
            <Text style={styles.label}>车机地址</Text>
            <TextInput
              style={styles.input}
              value={host}
              onChangeText={setHost}
              autoCapitalize="none"
              autoCorrect={false}
              placeholder="127.0.0.1 或车机 IP"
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
            <Text style={styles.label}>账号</Text>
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
              placeholder="免密模式可留空"
              placeholderTextColor="#64748b"
              autoCapitalize="none"
              autoCorrect={false}
              secureTextEntry={!showPassword}
            />
          </View>
        </View>

        <View style={styles.keyBox}>
          <View style={styles.pwdHeader}>
            <Text style={styles.keyBoxTitle}>
              认证：{privateKeyName ? privateKeyName : '密码认证'}
            </Text>
            {privateKeyPath ? (
              <TouchableOpacity
                onPress={() => {
                  setPrivateKeyPath('');
                  setPrivateKeyName('');
                  persistSshPrefs(host, portText, username, false);
                }}
              >
                <Text style={styles.toggleText}>切回密码</Text>
              </TouchableOpacity>
            ) : null}
          </View>
          <View style={[styles.row, { marginTop: 8, gap: 6 }]}>
            <TouchableOpacity style={[styles.keyBtn, { flex: 1 }]} onPress={handleCopyAppPublicKey}>
              <Text style={styles.keyBtnText}>1. 复制本机公钥</Text>
            </TouchableOpacity>
            <TouchableOpacity
              style={[styles.bridgeBtn, { flex: 1 }]}
              onPress={handleUseLocalBridgeMode}
            >
              <Text style={styles.keyBtnText}>2. 本机转发 127.0.0.1</Text>
            </TouchableOpacity>
          </View>
          <View style={[styles.row, { marginTop: 6, gap: 6 }]}>
            <TouchableOpacity style={[styles.subBtn, { flex: 1 }]} onPress={handlePickPrivateKey}>
              <Text style={styles.subBtnText}>导入外部私钥</Text>
            </TouchableOpacity>
            <TouchableOpacity
              style={[styles.subBtn, { flex: 1 }]}
              onPress={() => void openNetworkSettings()}
            >
              <Text style={styles.subBtnText}>手机网络设置</Text>
            </TouchableOpacity>
          </View>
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
              <Text style={styles.connectBtnText}>直接连接</Text>
            )}
          </TouchableOpacity>
          <TouchableOpacity
            style={[styles.scanBtn, { flex: 1 }, loading && styles.btnDisabled]}
            onPress={handleAutoConnect}
            disabled={loading}
          >
            <Text style={styles.connectBtnText}>全网段扫描</Text>
          </TouchableOpacity>
        </View>
      </View>

      {status ? (
        <View style={styles.card}>
          <Text style={styles.cardTitle}>
            已连接车机：{status.hostname} ({status.host}:{status.port})
          </Text>
          <Text style={styles.meta}>通道：{status.interfaceName}</Text>
          <Text style={styles.meta}>系统：{status.uname}</Text>
          <Text style={styles.meta}>
            CarLink：{status.carlinkBinary ? '已部署' : '未部署'}（服务
            {status.carlinkRunning ? '运行中' : '未运行'}） | NBT-AAD：
            {status.nbtAadBinary && status.nbtAadPlugin ? '已装' : '未装'}
          </Text>
          {status.optFreeRaw ? <Text style={styles.assetMeta}>/opt: {status.optFreeRaw}</Text> : null}
          {status.varFreeRaw ? <Text style={styles.assetMeta}>/var/opt: {status.varFreeRaw}</Text> : null}
          {status.installedPlugins && status.installedPlugins.length > 0 ? (
            <View style={{ marginTop: 6 }}>
              <Text style={styles.assetMeta}>已安装 ID6 菜单插件：</Text>
              <View style={styles.pluginWrap}>
                {status.installedPlugins.map((pl) => (
                  <View key={pl} style={styles.pluginPill}>
                    <Text style={styles.pluginPillText}>{pl}</Text>
                  </View>
                ))}
              </View>
            </View>
          ) : null}
        </View>
      ) : null}

      <View style={styles.card}>
        <Text style={styles.cardTitle}>车机运维工具</Text>
        <View style={styles.grid}>
          <TouchableOpacity
            style={[styles.btn, styles.btnPrimary]}
            onPress={handleDirectConnect}
            disabled={loading}
          >
            <Text style={styles.btnText}>刷新车机状态</Text>
          </TouchableOpacity>
          <TouchableOpacity style={styles.btn} onPress={handleCollectHuDiag} disabled={loading}>
            <Text style={styles.btnText}>只读硬件诊断</Text>
          </TouchableOpacity>
          <TouchableOpacity
            style={styles.btn}
            onPress={() => setUploadModalOpen(true)}
            disabled={loading}
          >
            <Text style={styles.btnText}>单文件上传</Text>
          </TouchableOpacity>
          <TouchableOpacity
            style={[styles.btn, styles.btnWarn]}
            onPress={handleRebootHu}
            disabled={loading}
          >
            <Text style={styles.btnText}>重启车机</Text>
          </TouchableOpacity>
        </View>
      </View>

      <View style={styles.card}>
        <Text style={styles.cardTitle}>QNX 快捷命令 & 远程终端</Text>
        <View style={styles.pluginWrap}>
          {QUICK_SHELL_PRESETS.map((preset) => (
            <TouchableOpacity
              key={preset.label}
              style={styles.subBtn}
              onPress={() => {
                setShellCmd(preset.cmd);
                void handleRunRemoteShell(preset.cmd);
              }}
              disabled={loading}
            >
              <Text style={[styles.subBtnText, { fontSize: 11 }]}>{preset.label}</Text>
            </TouchableOpacity>
          ))}
        </View>
        <View style={[styles.row, { marginTop: 10, gap: 6 }]}>
          <TextInput
            style={[styles.input, { flex: 1 }]}
            value={shellCmd}
            onChangeText={setShellCmd}
            autoCapitalize="none"
            autoCorrect={false}
            placeholder="输入 QNX 命令（如 ls /opt）"
            placeholderTextColor="#64748b"
          />
          <TouchableOpacity
            style={[styles.keyBtn, { paddingHorizontal: 14 }, loading && styles.btnDisabled]}
            onPress={() => void handleRunRemoteShell()}
            disabled={loading}
          >
            <Text style={styles.keyBtnText}>执行</Text>
          </TouchableOpacity>
        </View>
        {shellOutput ? (
          <ScrollView style={styles.termOutput} nestedScrollEnabled>
            <Text selectable style={styles.logLine}>
              {shellOutput}
            </Text>
          </ScrollView>
        ) : null}
      </View>
    </ScrollView>
  );

  const renderLogsTab = () => (
    <View style={{ flex: 1 }}>
      <View style={styles.logToolbar}>
        <Text style={[styles.cardTitle, { marginBottom: 0 }]}>运行日志（{logs.length} 条）</Text>
        <View style={[styles.row, { gap: 6 }]}>
          <TouchableOpacity style={styles.copyBtn} onPress={handleCopyAllLogs}>
            <Text style={styles.copyBtnText}>复制全部</Text>
          </TouchableOpacity>
          <TouchableOpacity style={styles.subBtn} onPress={handleExportLogs}>
            <Text style={styles.subBtnText}>导出</Text>
          </TouchableOpacity>
          <TouchableOpacity
            style={[styles.subBtn, { borderColor: '#7f1d1d' }]}
            onPress={() => setLogs([`[${localTimeStr()}] 日志已清空。`])}
          >
            <Text style={[styles.subBtnText, { color: '#fca5a5' }]}>清空</Text>
          </TouchableOpacity>
        </View>
      </View>
      <ScrollView style={styles.logBoxFull} contentContainerStyle={{ paddingBottom: 20 }}>
        <Text selectable style={styles.logLine}>
          {logs.join('\n')}
        </Text>
      </ScrollView>
    </View>
  );

  return (
    <View style={[styles.container, styles.topInset]}>
      <StatusBar style="light" />

      {/* Persistent Compact Top Status Bar */}
      <View style={styles.topBar}>
        <View style={styles.topTitleWrap}>
          <Text style={styles.title} numberOfLines={1}>
            宝马车机部署助手
          </Text>
          <Text style={styles.subtitle} numberOfLines={1}>
            v1.3.0 • GPL-3.0 免费开源 · 严禁倒卖 · 官方验签
          </Text>
        </View>
        <View style={styles.topPills}>
          <TouchableOpacity
            style={[styles.badge, connected ? styles.badgeOk : styles.badgeIdle]}
            onPress={() => setActiveTab('headunit')}
          >
            <Text style={styles.badgeText}>{connected ? 'SSH已连' : 'SSH未连'}</Text>
          </TouchableOpacity>
          <TouchableOpacity
            style={[
              styles.badge,
              bridgeStatus?.state === 'bridging'
                ? styles.badgeOk
                : autoStatus?.serviceRunning
                  ? styles.badgeBlue
                  : styles.badgeIdle,
            ]}
            onPress={() => setActiveTab('connect')}
          >
            <Text style={styles.badgeText}>
              {bridgeStatus?.state === 'bridging'
                ? '投屏中'
                : autoStatus?.serviceRunning
                  ? '守护中'
                  : '待机'}
            </Text>
          </TouchableOpacity>
        </View>
      </View>

      {/* Active Page Body */}
      <View style={{ flex: 1 }}>
        {activeTab === 'connect' ? renderConnectTab() : null}
        {activeTab === 'deploy' ? renderDeployTab() : null}
        {activeTab === 'headunit' ? renderHeadUnitTab() : null}
        {activeTab === 'logs' ? renderLogsTab() : null}
      </View>

      {/* 4-Tab Bottom Navigation Bar */}
      <View style={styles.tabBar}>
        {(
          [
            { id: 'connect', icon: '📡', label: '互联', dot: bridgeStatus?.state === 'bridging' },
            { id: 'deploy', icon: '📦', label: '部署', dot: localPackages.length > 0 },
            { id: 'headunit', icon: '🚗', label: '车机', dot: connected },
            { id: 'logs', icon: '📋', label: '日志', dot: false },
          ] as Array<{ id: TabId; icon: string; label: string; dot: boolean }>
        ).map((t) => {
          const active = activeTab === t.id;
          return (
            <TouchableOpacity
              key={t.id}
              style={[styles.tabItem, active && styles.tabItemActive]}
              onPress={() => setActiveTab(t.id)}
            >
              <Text style={styles.tabIconText}>{t.icon}</Text>
              <Text style={[styles.tabLabel, active && styles.tabLabelActive]}>{t.label}</Text>
              {t.dot ? <View style={styles.tabDot} /> : null}
            </TouchableOpacity>
          );
        })}
      </View>

      {/* Modal 1: carlink.ini Config Editor */}
      <Modal visible={configModalOpen} animationType="slide" transparent>
        <View style={styles.modalBackdrop}>
          <View style={styles.modalCard}>
            <Text style={styles.cardTitle}>编辑车机配置（carlink.ini）</Text>
            <TextInput
              style={styles.configEditor}
              value={configText}
              onChangeText={setConfigText}
              multiline
              autoCapitalize="none"
              autoCorrect={false}
            />
            <View style={[styles.row, { gap: 8 }]}>
              <TouchableOpacity
                style={[styles.btn, { flex: 1 }]}
                onPress={() => setConfigModalOpen(false)}
              >
                <Text style={styles.btnText}>取消</Text>
              </TouchableOpacity>
              <TouchableOpacity
                style={[styles.btn, styles.btnPrimary, { flex: 1 }]}
                onPress={handleSaveConfig}
                disabled={loading}
              >
                <Text style={styles.btnText}>保存写入</Text>
              </TouchableOpacity>
            </View>
          </View>
        </View>
      </Modal>

      {/* Modal 2: Add Custom GitHub Head-Unit Program Repo */}
      <Modal visible={addRepoModalOpen} animationType="fade" transparent>
        <View style={styles.modalBackdrop}>
          <View style={styles.modalCard}>
            <Text style={styles.cardTitle}>添加其他车机程序仓库（GitHub）</Text>
            <Text style={styles.label}>程序名称</Text>
            <TextInput
              style={styles.input}
              value={newRepoName}
              onChangeText={setNewRepoName}
              placeholder="例如：NBT-AAD / 仪表增强插件"
              placeholderTextColor="#64748b"
            />
            <Text style={styles.label}>GitHub 仓库地址（owner/repo）</Text>
            <TextInput
              style={styles.input}
              value={newRepoSlug}
              onChangeText={setNewRepoSlug}
              autoCapitalize="none"
              autoCorrect={false}
              placeholder="例如：chooleys/other-hu-app"
              placeholderTextColor="#64748b"
            />
            <Text style={styles.label}>备注说明（可选）</Text>
            <TextInput
              style={styles.input}
              value={newRepoDesc}
              onChangeText={setNewRepoDesc}
              placeholder="简短描述此车机程序用途"
              placeholderTextColor="#64748b"
            />
            <View style={[styles.row, { marginTop: 14, gap: 8 }]}>
              <TouchableOpacity
                style={[styles.btn, { flex: 1 }]}
                onPress={() => setAddRepoModalOpen(false)}
              >
                <Text style={styles.btnText}>取消</Text>
              </TouchableOpacity>
              <TouchableOpacity
                style={[styles.btn, styles.btnPrimary, { flex: 1 }]}
                onPress={() => void handleAddProgramRepo()}
              >
                <Text style={styles.btnText}>添加并拉取</Text>
              </TouchableOpacity>
            </View>
          </View>
        </View>
      </Modal>

      {/* Modal 3: Universal Single-File SFTP Upload */}
      <Modal visible={uploadModalOpen} animationType="fade" transparent>
        <View style={styles.modalBackdrop}>
          <View style={styles.modalCard}>
            <Text style={styles.cardTitle}>单文件 SFTP 上传至车机</Text>
            <TouchableOpacity style={styles.subBtn} onPress={handlePickSingleUploadFile}>
              <Text style={styles.subBtnText}>
                {uploadLocalName ? `已选文件：${uploadLocalName}` : '点击从手机选择任意文件'}
              </Text>
            </TouchableOpacity>
            <Text style={styles.label}>车机目标绝对路径（自动挂载可写并建目录）</Text>
            <TextInput
              style={styles.input}
              value={uploadRemotePath}
              onChangeText={setUploadRemotePath}
              autoCapitalize="none"
              autoCorrect={false}
              placeholder="/opt/mytool/program"
              placeholderTextColor="#64748b"
            />
            <TouchableOpacity
              style={[
                styles.subBtn,
                { marginTop: 10 },
                uploadChmodExec && { borderColor: '#10b981' },
              ]}
              onPress={() => setUploadChmodExec((v) => !v)}
            >
              <Text style={styles.subBtnText}>
                {uploadChmodExec ? '✓ 上传后赋予可执行权限 (chmod 755)' : '普通文件模式 (不改权限)'}
              </Text>
            </TouchableOpacity>
            <View style={[styles.row, { marginTop: 14, gap: 8 }]}>
              <TouchableOpacity
                style={[styles.btn, { flex: 1 }]}
                onPress={() => setUploadModalOpen(false)}
              >
                <Text style={styles.btnText}>取消</Text>
              </TouchableOpacity>
              <TouchableOpacity
                style={[styles.btn, styles.btnSuccess, { flex: 1 }]}
                onPress={() => void handleExecuteSingleUpload()}
                disabled={loading}
              >
                <Text style={styles.btnText}>立即上传</Text>
              </TouchableOpacity>
            </View>
          </View>
        </View>
      </Modal>
    </View>
  );
}
