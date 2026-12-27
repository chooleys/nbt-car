export type TabId = 'connect' | 'deploy' | 'headunit' | 'logs';

export type DeploySubTab = 'local' | 'online' | 'tools';

export type SshConnMode = 'wifi' | 'bridge' | 'enet';

export interface ProgramProfile {
  id: string;
  name: string;
  repoSlug: string;
  kind: 'carlink' | 'generic';
  description: string;
}

export interface SavedSshPrefs {
  host: string;
  portText: string;
  username: string;
  useAppKey: boolean;
}

export interface SshModeProfile {
  host: string;
  portText: string;
  username: string;
  password: string;
  useAppKey: boolean;
  privateKeyPath?: string;
  privateKeyName?: string;
}

export interface SavedSshPrefsV2 {
  activeMode: SshConnMode;
  profiles: Record<SshConnMode, SshModeProfile>;
}

export const DEFAULT_SSH_PROFILES: Record<SshConnMode, SshModeProfile> = {
  wifi: {
    host: '172.16.222.1',
    portText: '22',
    username: 'root',
    password: '',
    useAppKey: false,
  },
  bridge: {
    host: '127.0.0.1',
    portText: '2222',
    username: 'root',
    password: '',
    useAppKey: true,
  },
  enet: {
    host: '169.254.199.99',
    portText: '22',
    username: 'root',
    password: '',
    useAppKey: false,
  },
};

export const DEFAULT_PROGRAMS: ProgramProfile[] = [
  {
    id: 'carlink',
    name: 'CarLife+ 车机端',
    repoSlug: 'chooleys/nbt-car',
    kind: 'carlink',
    description: '宝马 ID5/ID6 原生无线 CarLife+、原车硬解与 6WA 仪表显示',
  },
];

export const PREFS_KEY_PROGRAMS = 'custom_programs_v1';
export const PREFS_KEY_SSH = 'ssh_last_config_v1';
export const PREFS_KEY_SSH_V2 = 'ssh_profiles_v2';
