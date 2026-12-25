import { Platform, StatusBar as RNStatusBar, StyleSheet } from 'react-native';

export const styles = StyleSheet.create({
  container: {
    flex: 1,
    backgroundColor: '#0b1120',
  },
  topInset: {
    paddingTop: Platform.OS === 'android' ? (RNStatusBar.currentHeight ?? 34) : 44,
  },
  // Persistent compact top header
  topBar: {
    paddingHorizontal: 16,
    paddingTop: 6,
    paddingBottom: 10,
    backgroundColor: '#0f172a',
    borderBottomWidth: 1,
    borderBottomColor: '#1e293b',
    flexDirection: 'row',
    alignItems: 'center',
    justifyContent: 'space-between',
  },
  topTitleWrap: {
    flex: 1,
    paddingRight: 8,
  },
  title: {
    fontSize: 18,
    fontWeight: '700',
    color: '#f8fafc',
  },
  subtitle: {
    fontSize: 11,
    color: '#94a3b8',
    marginTop: 2,
  },
  topPills: {
    flexDirection: 'row',
    alignItems: 'center',
    gap: 6,
  },
  badge: {
    paddingHorizontal: 9,
    paddingVertical: 4,
    borderRadius: 999,
  },
  badgeOk: { backgroundColor: '#065f46' },
  badgeBlue: { backgroundColor: '#0369a1' },
  badgeIdle: { backgroundColor: '#334155' },
  badgeText: { color: '#f8fafc', fontSize: 11, fontWeight: '600' },

  // Main scroll body inside each tab
  content: {
    padding: 14,
    paddingBottom: 24,
  },

  // Bottom Tab Bar
  tabBar: {
    flexDirection: 'row',
    backgroundColor: '#0f172a',
    borderTopWidth: 1,
    borderTopColor: '#1e293b',
    paddingBottom: Platform.OS === 'android' ? 10 : 20,
    paddingTop: 6,
    paddingHorizontal: 6,
  },
  tabItem: {
    flex: 1,
    alignItems: 'center',
    justifyContent: 'center',
    paddingVertical: 6,
    borderRadius: 10,
  },
  tabItemActive: {
    backgroundColor: '#172554',
  },
  tabIconText: {
    fontSize: 15,
    marginBottom: 2,
  },
  tabLabel: {
    fontSize: 11,
    fontWeight: '600',
    color: '#94a3b8',
  },
  tabLabelActive: {
    color: '#38bdf8',
  },
  tabDot: {
    position: 'absolute',
    top: 4,
    right: 18,
    width: 7,
    height: 7,
    borderRadius: 4,
    backgroundColor: '#10b981',
  },

  // Cards
  card: {
    backgroundColor: '#131c31',
    borderRadius: 14,
    padding: 14,
    marginBottom: 12,
    borderWidth: 1,
    borderColor: '#1e293b',
  },
  wirelessCard: {
    backgroundColor: '#0c243d',
    borderRadius: 14,
    padding: 14,
    marginBottom: 12,
    borderWidth: 1,
    borderColor: '#0284c7',
  },
  wirelessTitle: {
    fontSize: 15,
    fontWeight: '700',
    color: '#7dd3fc',
  },
  cardTitle: {
    fontSize: 15,
    fontWeight: '700',
    color: '#f1f5f9',
    marginBottom: 8,
  },
  sectionRow: {
    flexDirection: 'row',
    justifyContent: 'space-between',
    alignItems: 'center',
    marginBottom: 8,
  },

  // Segmented sub-tabs (for Deploy tab)
  segBar: {
    flexDirection: 'row',
    backgroundColor: '#0f172a',
    borderRadius: 10,
    padding: 3,
    marginBottom: 12,
    borderWidth: 1,
    borderColor: '#1e293b',
  },
  segItem: {
    flex: 1,
    paddingVertical: 8,
    borderRadius: 8,
    alignItems: 'center',
  },
  segItemActive: {
    backgroundColor: '#1d4ed8',
  },
  segText: {
    fontSize: 12,
    fontWeight: '600',
    color: '#94a3b8',
  },
  segTextActive: {
    color: '#ffffff',
  },

  // Program repo selector chips
  chipScroll: {
    marginBottom: 10,
  },
  chip: {
    flexDirection: 'row',
    alignItems: 'center',
    backgroundColor: '#131c31',
    borderWidth: 1,
    borderColor: '#334155',
    borderRadius: 999,
    paddingHorizontal: 12,
    paddingVertical: 7,
    marginRight: 8,
  },
  chipActive: {
    backgroundColor: '#1e3a8a',
    borderColor: '#38bdf8',
  },
  chipAdd: {
    backgroundColor: '#0f172a',
    borderStyle: 'dashed',
    borderColor: '#64748b',
  },
  chipText: {
    color: '#cbd5e1',
    fontSize: 12,
    fontWeight: '600',
  },
  chipTextActive: {
    color: '#f8fafc',
  },
  chipDel: {
    marginLeft: 6,
    color: '#94a3b8',
    fontSize: 13,
    fontWeight: '700',
  },

  // Inputs & Labels
  label: { fontSize: 12, color: '#94a3b8', marginBottom: 4, marginTop: 6 },
  pwdHeader: {
    flexDirection: 'row',
    justifyContent: 'space-between',
    alignItems: 'center',
  },
  toggleText: { fontSize: 12, color: '#38bdf8', fontWeight: '600' },
  input: {
    backgroundColor: '#090f1d',
    color: '#f8fafc',
    borderRadius: 9,
    paddingHorizontal: 10,
    paddingVertical: 9,
    borderWidth: 1,
    borderColor: '#334155',
    fontSize: 13,
  },
  row: { flexDirection: 'row' },

  // Inner subtle box
  keyBox: {
    marginTop: 10,
    backgroundColor: '#0b1325',
    borderRadius: 10,
    padding: 10,
    borderWidth: 1,
    borderColor: '#1e3a8a',
  },
  keyBoxTitle: { fontSize: 13, fontWeight: '600', color: '#93c5fd', flex: 1 },
  keyStatusText: { fontSize: 11, color: '#94a3b8', marginTop: 4 },

  // Buttons
  subBtn: {
    backgroundColor: '#0f172a',
    borderWidth: 1,
    borderColor: '#334155',
    paddingVertical: 9,
    paddingHorizontal: 10,
    borderRadius: 9,
    alignItems: 'center',
    justifyContent: 'center',
  },
  subBtnText: { color: '#cbd5e1', fontSize: 12, fontWeight: '600' },
  keyBtn: {
    backgroundColor: '#1d4ed8',
    paddingVertical: 9,
    paddingHorizontal: 10,
    borderRadius: 9,
    alignItems: 'center',
    justifyContent: 'center',
  },
  bridgeBtn: {
    backgroundColor: '#0369a1',
    paddingVertical: 9,
    paddingHorizontal: 10,
    borderRadius: 9,
    alignItems: 'center',
    justifyContent: 'center',
  },
  keyBtnText: { color: '#fff', fontSize: 12, fontWeight: '600' },
  directBtn: {
    backgroundColor: '#059669',
    paddingVertical: 12,
    borderRadius: 10,
    alignItems: 'center',
  },
  scanBtn: {
    backgroundColor: '#0284c7',
    paddingVertical: 12,
    borderRadius: 10,
    alignItems: 'center',
  },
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
    backgroundColor: '#4f46e5',
    paddingVertical: 10,
    paddingHorizontal: 14,
    borderRadius: 9,
    alignItems: 'center',
    justifyContent: 'center',
  },
  connectBtnText: { color: '#fff', fontWeight: '700', fontSize: 13 },
  btnDisabled: { opacity: 0.55 },
  hint: { color: '#94a3b8', fontSize: 11, marginTop: 6, lineHeight: 16 },
  meta: { color: '#cbd5e1', fontSize: 12.5, marginBottom: 4, lineHeight: 18 },

  // Grid buttons
  grid: {
    flexDirection: 'row',
    flexWrap: 'wrap',
    justifyContent: 'space-between',
    gap: 8,
  },
  btn: {
    width: '48.5%',
    backgroundColor: '#1e293b',
    borderWidth: 1,
    borderColor: '#334155',
    paddingVertical: 11,
    borderRadius: 10,
    alignItems: 'center',
    justifyContent: 'center',
  },
  btnPrimary: { backgroundColor: '#2563eb', borderColor: '#3b82f6' },
  btnSuccess: { backgroundColor: '#059669', borderColor: '#10b981' },
  btnWarn: { backgroundColor: '#d97706', borderColor: '#f59e0b' },
  btnDanger: { backgroundColor: '#dc2626', borderColor: '#ef4444' },
  btnText: { color: '#fff', fontWeight: '600', fontSize: 13 },

  // Package cards
  pkgItem: {
    backgroundColor: '#0b1120',
    borderRadius: 11,
    padding: 11,
    marginBottom: 8,
    borderWidth: 1,
    borderColor: '#243249',
  },
  pkgItemSelected: {
    borderColor: '#10b981',
    backgroundColor: '#06261d',
  },
  pkgTitle: { fontSize: 13, fontWeight: '700', color: '#f8fafc', flex: 1 },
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
  assetName: { fontSize: 12, color: '#e2e8f0', fontWeight: '600' },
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

  // Plugin tags
  pluginWrap: {
    flexDirection: 'row',
    flexWrap: 'wrap',
    gap: 6,
    marginTop: 6,
  },
  pluginPill: {
    backgroundColor: '#0f172a',
    borderWidth: 1,
    borderColor: '#334155',
    borderRadius: 6,
    paddingHorizontal: 8,
    paddingVertical: 3,
  },
  pluginPillText: {
    color: '#93c5fd',
    fontSize: 11,
    fontFamily: 'monospace',
  },

  // Terminal & Log styles
  termOutput: {
    backgroundColor: '#020617',
    borderRadius: 10,
    padding: 10,
    borderWidth: 1,
    borderColor: '#1e293b',
    marginTop: 8,
    maxHeight: 220,
  },
  logBoxFull: {
    flex: 1,
    backgroundColor: '#020617',
    margin: 12,
    marginTop: 6,
    borderRadius: 12,
    padding: 12,
    borderWidth: 1,
    borderColor: '#1e293b',
  },
  logToolbar: {
    flexDirection: 'row',
    alignItems: 'center',
    justifyContent: 'space-between',
    paddingHorizontal: 14,
    paddingTop: 10,
    paddingBottom: 6,
    gap: 8,
  },
  copyBtn: {
    backgroundColor: '#1d4ed8',
    paddingHorizontal: 10,
    paddingVertical: 7,
    borderRadius: 8,
  },
  copyBtnText: { color: '#fff', fontSize: 12, fontWeight: '600' },
  logLine: {
    color: '#86efac',
    fontFamily: 'monospace',
    fontSize: 11,
    lineHeight: 17,
  },

  // Modals
  modalBackdrop: {
    flex: 1,
    backgroundColor: 'rgba(0,0,0,0.78)',
    justifyContent: 'center',
    padding: 16,
  },
  modalCard: {
    backgroundColor: '#131c31',
    borderRadius: 14,
    padding: 16,
    borderWidth: 1,
    borderColor: '#334155',
  },
  configEditor: {
    backgroundColor: '#020617',
    color: '#e2e8f0',
    fontFamily: 'monospace',
    fontSize: 12,
    minHeight: 240,
    maxHeight: 380,
    borderRadius: 8,
    padding: 10,
    marginBottom: 12,
    textAlignVertical: 'top',
    borderWidth: 1,
    borderColor: '#1e293b',
  },
});
