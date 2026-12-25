export type TabId = 'connect' | 'deploy' | 'headunit' | 'logs';

export type DeploySubTab = 'local' | 'online' | 'tools';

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
