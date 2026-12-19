import { requireOptionalNativeModule } from 'expo';

export interface EnetProbeResult {
  connected: boolean;
  interfaceName: string | null;
  ipv4Addresses: string[];
}

export interface HeadUnitDiscoveryResult {
  ethernetConnected: boolean;
  interfaceName: string | null;
  ipv4Addresses: string[];
  routes: string[];
  isLinkLocalSubnet: boolean;
  discoveredHosts: string[];
  bmwGatewayHosts: string[];
  sshFound: boolean;
  sshHost: string | null;
  sshPort: number;
  sshBanner: string;
  sshInterface: string | null;
}

export interface SshConfig {
  host: string;
  port?: number;
  username?: string;
  password: string;
  privateKeyPath?: string;
  timeoutMs?: number;
}

export interface SshExecResult {
  exitStatus: number;
  stdout: string;
  stderr: string;
  interfaceName: string;
}

export interface SftpUploadResult {
  uploaded: boolean;
  bytes: number;
  remotePath: string;
  interfaceName: string;
}

export interface BundleUploadResult {
  uploaded: boolean;
  fileCount: number;
  bytes: number;
  stageDir: string;
  interfaceName: string;
  files: string[];
}

export interface HeadUnitStatus {
  reachable: boolean;
  host: string;
  port: number;
  interfaceName: string;
  uname: string;
  hostname: string;
  nbtAadBinary: boolean;
  nbtAadPlugin: boolean;
  carlinkBinary: boolean;
  carlinkPlugin: boolean;
  carlinkConfig: boolean;
  carlinkRunning: boolean;
  optFreeRaw: string;
  varFreeRaw: string;
  rawStdout: string;
  rawStderr: string;
}

export interface BundledPayloadInfo {
  available: boolean;
  assetName: string;
  size: number;
  sha256: string;
  metaJson: string;
}

export interface ExtractedPayload {
  localPath: string;
  size: number;
}

export interface CacheFileResult {
  localPath: string;
  fileUri: string;
}

export interface AppSshKeyResult {
  privateKeyPath: string;
  publicKey: string;
  algorithm: string;
  created: boolean;
}

export interface CarLifeBridgeStatus {
  running: boolean;
  state: string;
  detail: string;
  activeChannels: number;
  totalChannels: number;
  videoBytes: number;
  totalBytes: number;
  huIp: string;
  wifiIp: string;
  vendorName: string;
  vendorVersion: string;
  carlifeComponent: string;
}

export interface CarLifeBridgeStartResult {
  started: boolean;
  state: string;
  detail: string;
  huIp: string;
  wifiIp: string;
  launch?: {
    launched?: boolean;
    vendor?: string;
    component?: string;
    detail?: string;
  };
}

export interface VendorLaunchResult {
  launched: boolean;
  vendor: string;
  component?: string;
  detail: string;
}

export interface GitHubRepoSettings {
  repoSlug: string;
  token: string;
  hasToken: boolean;
}

export interface GitHubReleaseAsset {
  id: number;
  name: string;
  size: number;
  apiUrl: string;
  browserDownloadUrl: string;
  isDownloaded: boolean;
  localPath: string;
}

export interface GitHubReleaseItem {
  tagName: string;
  name: string;
  publishedAt: string;
  prerelease: boolean;
  notes: string;
  assets: GitHubReleaseAsset[];
}

export interface LocalCachedPackage {
  localPath: string;
  fileName: string;
  assetName: string;
  tagName: string;
  releaseName: string;
  repoSlug: string;
  size: number;
  sha256: string;
  downloadedAt: number;
}

interface EnetSshNativeModule {
  copyToClipboard(text: string): Promise<boolean>;
  getOrCreateAppSshKey(regenerate: boolean): Promise<AppSshKeyResult>;
  openNetworkSettings(): Promise<boolean>;
  getCarLifeBridgeStatus(): Promise<CarLifeBridgeStatus>;
  startCarLifeWirelessBridge(huIp: string, killFirst: boolean): Promise<CarLifeBridgeStartResult>;
  stopCarLifeWirelessBridge(): Promise<{ stopped: boolean; detail: string }>;
  launchVendorCarAppOnly(killFirst: boolean): Promise<VendorLaunchResult>;
  getGitHubRepoSettings(): Promise<GitHubRepoSettings>;
  saveGitHubRepoSettings(
    repoSlug: string,
    token: string
  ): Promise<{ saved: boolean; repoSlug: string; hasToken: boolean }>;
  fetchGitHubReleases(repoSlug: string, token: string): Promise<GitHubReleaseItem[]>;
  downloadGitHubReleaseAsset(
    repoSlug: string,
    tagName: string,
    releaseName: string,
    assetName: string,
    apiUrl: string,
    browserDownloadUrl: string,
    token: string
  ): Promise<LocalCachedPackage & { downloaded: boolean }>;
  listLocalPackages(): Promise<LocalCachedPackage[]>;
  deleteLocalPackage(localPath: string): Promise<boolean>;
  getBundledPayloadInfo(): Promise<BundledPayloadInfo>;
  extractBundledPayload(): Promise<ExtractedPayload>;
  writeCacheTextFile(filename: string, content: string): Promise<CacheFileResult>;
  downloadToCache(url: string, filename: string): Promise<ExtractedPayload>;
  probeEnetInterface(): Promise<EnetProbeResult>;
  discoverHeadUnitSsh(
    preferredHost: string,
    preferredPort: number
  ): Promise<HeadUnitDiscoveryResult>;
  execOverEnet(config: SshConfig, command: string): Promise<SshExecResult>;
  uploadFileOverEnet(
    config: SshConfig,
    localFilePath: string,
    remoteFilePath: string
  ): Promise<SftpUploadResult>;
  uploadBundleFilesOverEnet(
    config: SshConfig,
    localTgzPath: string,
    remoteStageDir: string
  ): Promise<BundleUploadResult>;
  checkHeadUnitStatus(config: SshConfig): Promise<HeadUnitStatus>;
}

function ensureModule(): EnetSshNativeModule {
  const mod = requireOptionalNativeModule<EnetSshNativeModule>('EnetSsh');
  if (!mod) {
    throw new Error('底层有线网络模块未加载，请使用正式打包安装的 APK。');
  }
  return mod;
}

export function copyToClipboard(text: string): Promise<boolean> {
  return ensureModule().copyToClipboard(text);
}

export function getOrCreateAppSshKey(regenerate = false): Promise<AppSshKeyResult> {
  return ensureModule().getOrCreateAppSshKey(regenerate);
}

export function openNetworkSettings(): Promise<boolean> {
  return ensureModule().openNetworkSettings();
}

export function getBundledPayloadInfo(): Promise<BundledPayloadInfo> {
  return ensureModule().getBundledPayloadInfo();
}

export function extractBundledPayload(): Promise<ExtractedPayload> {
  return ensureModule().extractBundledPayload();
}

export function writeCacheTextFile(filename: string, content: string): Promise<CacheFileResult> {
  return ensureModule().writeCacheTextFile(filename, content);
}

export function downloadToCache(url: string, filename: string): Promise<ExtractedPayload> {
  return ensureModule().downloadToCache(url, filename);
}

export function probeEnetInterface(): Promise<EnetProbeResult> {
  return ensureModule().probeEnetInterface();
}

export function discoverHeadUnitSsh(
  preferredHost: string,
  preferredPort: number
): Promise<HeadUnitDiscoveryResult> {
  return ensureModule().discoverHeadUnitSsh(preferredHost, preferredPort);
}

export function execOverEnet(config: SshConfig, command: string): Promise<SshExecResult> {
  return ensureModule().execOverEnet(config, command);
}

export function uploadFileOverEnet(
  config: SshConfig,
  localFilePath: string,
  remoteFilePath: string
): Promise<SftpUploadResult> {
  return ensureModule().uploadFileOverEnet(config, localFilePath, remoteFilePath);
}

export function uploadBundleFilesOverEnet(
  config: SshConfig,
  localTgzPath: string,
  remoteStageDir: string
): Promise<BundleUploadResult> {
  return ensureModule().uploadBundleFilesOverEnet(config, localTgzPath, remoteStageDir);
}

export function checkHeadUnitStatus(config: SshConfig): Promise<HeadUnitStatus> {
  return ensureModule().checkHeadUnitStatus(config);
}

export function getCarLifeBridgeStatus(): Promise<CarLifeBridgeStatus> {
  return ensureModule().getCarLifeBridgeStatus();
}

export function startCarLifeWirelessBridge(
  huIp = '',
  killFirst = false
): Promise<CarLifeBridgeStartResult> {
  return ensureModule().startCarLifeWirelessBridge(huIp, killFirst);
}

export function stopCarLifeWirelessBridge(): Promise<{ stopped: boolean; detail: string }> {
  return ensureModule().stopCarLifeWirelessBridge();
}

export function launchVendorCarAppOnly(killFirst = false): Promise<VendorLaunchResult> {
  return ensureModule().launchVendorCarAppOnly(killFirst);
}

export function getGitHubRepoSettings(): Promise<GitHubRepoSettings> {
  return ensureModule().getGitHubRepoSettings();
}

export function saveGitHubRepoSettings(
  repoSlug: string,
  token: string
): Promise<{ saved: boolean; repoSlug: string; hasToken: boolean }> {
  return ensureModule().saveGitHubRepoSettings(repoSlug, token);
}

export function fetchGitHubReleases(
  repoSlug: string,
  token: string
): Promise<GitHubReleaseItem[]> {
  return ensureModule().fetchGitHubReleases(repoSlug, token);
}

export function downloadGitHubReleaseAsset(
  repoSlug: string,
  tagName: string,
  releaseName: string,
  assetName: string,
  apiUrl: string,
  browserDownloadUrl: string,
  token: string
): Promise<LocalCachedPackage & { downloaded: boolean }> {
  return ensureModule().downloadGitHubReleaseAsset(
    repoSlug,
    tagName,
    releaseName,
    assetName,
    apiUrl,
    browserDownloadUrl,
    token
  );
}

export function listLocalPackages(): Promise<LocalCachedPackage[]> {
  return ensureModule().listLocalPackages();
}

export function deleteLocalPackage(localPath: string): Promise<boolean> {
  return ensureModule().deleteLocalPackage(localPath);
}
