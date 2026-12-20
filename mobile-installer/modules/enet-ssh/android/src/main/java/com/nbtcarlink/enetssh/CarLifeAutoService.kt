package com.nbtcarlink.enetssh

import android.Manifest
import android.app.Notification
import android.app.NotificationChannel
import android.app.NotificationManager
import android.app.PendingIntent
import android.app.Service
import android.bluetooth.BluetoothDevice
import android.content.BroadcastReceiver
import android.content.Context
import android.content.Intent
import android.content.IntentFilter
import android.content.pm.PackageManager
import android.content.pm.ServiceInfo
import android.net.ConnectivityManager
import android.net.LinkProperties
import android.net.Network
import android.net.NetworkCapabilities
import android.net.NetworkRequest
import android.net.Uri
import android.net.wifi.WifiManager
import android.net.wifi.WifiNetworkSuggestion
import android.os.Build
import android.os.IBinder
import android.os.PowerManager
import android.os.SystemClock
import android.provider.Settings
import java.net.DatagramPacket
import java.net.DatagramSocket
import java.net.Inet4Address
import java.net.InetSocketAddress
import java.util.concurrent.atomic.AtomicBoolean

/**
 * Hands-Free BMW CarLife+ Auto-Connect Foreground Guard Service (Android 10 - Android 17 / SDK 37).
 *
 * Combines 3 automatic zero-touch car detection triggers:
 *  1. Wi-Fi NetworkCallback (with NET_CAPABILITY_INTERNET removed so non-internet BMW uap0/wfd0
 *     hotspots fire immediately while 5G cellular stays default for navigation & music).
 *  2. Passive UDP :17239 beacon listener ("NBTCARLIFE_BEACON:17240" broadcast every 2s by nbt-carlinkd,
 *     catching the exact moment the head unit finishes its 8-second cold-boot autostart).
 *  3. Car Bluetooth ACL_CONNECTED wakeup (polls for BMW Wi-Fi + nbt-carlinkd for 30s upon engine start).
 */
class CarLifeAutoService : Service() {

  companion object {
    private const val PREFS_NAME = "nbt_carlife_auto"
    private const val KEY_AUTO_ENABLED = "auto_enabled"
    private const val KEY_SAVED_SSID = "saved_ssid"
    private const val KEY_SAVED_PASS = "saved_pass"
    private const val KEY_PREFERRED_HU_IP = "preferred_hu_ip"

    private const val CHANNEL_ID = "nbt_carlife_auto_guard"
    private const val NOTIF_ID = 17240

    const val ACTION_START_GUARD = "com.nbtcarlink.enetssh.ACTION_START_GUARD"
    const val ACTION_RECONNECT_NOW = "com.nbtcarlink.enetssh.ACTION_RECONNECT_NOW"
    const val ACTION_STOP_GUARD = "com.nbtcarlink.enetssh.ACTION_STOP_GUARD"

    @Volatile private var serviceRunning = false
    @Volatile private var lastAutoEvent = "未开启自动连接守护"

    fun isAutoEnabled(ctx: Context): Boolean {
      return ctx.applicationContext
        .getSharedPreferences(PREFS_NAME, Context.MODE_PRIVATE)
        .getBoolean(KEY_AUTO_ENABLED, false)
    }

    fun setAutoEnabled(ctx: Context, enabled: Boolean, preferredHuIp: String = "") {
      val prefs = ctx.applicationContext.getSharedPreferences(PREFS_NAME, Context.MODE_PRIVATE)
      val ed = prefs.edit().putBoolean(KEY_AUTO_ENABLED, enabled)
      if (preferredHuIp.isNotBlank()) {
        ed.putString(KEY_PREFERRED_HU_IP, preferredHuIp.trim())
      }
      ed.apply()
      if (enabled) {
        startGuard(ctx)
      } else {
        stopGuard(ctx)
      }
    }

    fun saveBmwWifiSuggestion(ctx: Context, ssid: String, passphrase: String): Map<String, Any?> {
      val cleanSsid = ssid.trim()
      val cleanPass = passphrase.trim()
      if (cleanSsid.isEmpty()) {
        return mapOf("saved" to false, "detail" to "热点名称（SSID）不能为空")
      }
      val appCtx = ctx.applicationContext
      appCtx.getSharedPreferences(PREFS_NAME, Context.MODE_PRIVATE)
        .edit()
        .putString(KEY_SAVED_SSID, cleanSsid)
        .putString(KEY_SAVED_PASS, cleanPass)
        .apply()

      if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.Q) {
        try {
          val wm = appCtx.getSystemService(Context.WIFI_SERVICE) as? WifiManager
          if (wm != null) {
            val builder = WifiNetworkSuggestion.Builder()
              .setSsid(cleanSsid)
              .setIsAppInteractionRequired(false)
            if (cleanPass.length >= 8) {
              builder.setWpa2Passphrase(cleanPass)
            }
            val suggestion = builder.build()
            wm.removeNetworkSuggestions(listOf(suggestion))
            val status = wm.addNetworkSuggestions(listOf(suggestion))
            val ok = (status == WifiManager.STATUS_NETWORK_SUGGESTIONS_SUCCESS ||
              status == WifiManager.STATUS_NETWORK_SUGGESTIONS_ERROR_ADD_DUPLICATE)
            val msg = if (ok) {
              "已向系统注册宝马热点「$cleanSsid」自动连入建议（首次若弹出系统允许连接提示请点允许）"
            } else {
              "已保存热点「$cleanSsid」（系统建议状态码=$status，也可在系统 Wi-Fi 中连一次并勾选自动连接）"
            }
            return mapOf("saved" to true, "suggestionRegistered" to ok, "detail" to msg)
          }
        } catch (e: Throwable) {
          return mapOf(
            "saved" to true,
            "suggestionRegistered" to false,
            "detail" to "已记录热点「$cleanSsid」，系统建议注册受限(${e.javaClass.simpleName})，请在系统 Wi-Fi 中手动连接一次即可记住"
          )
        }
      }
      return mapOf("saved" to true, "suggestionRegistered" to false, "detail" to "已记录热点「$cleanSsid」")
    }

    fun getAutoConnectStatus(ctx: Context): Map<String, Any?> {
      val appCtx = ctx.applicationContext
      val prefs = appCtx.getSharedPreferences(PREFS_NAME, Context.MODE_PRIVATE)
      val overlayOk = if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.M) {
        Settings.canDrawOverlays(appCtx)
      } else true
      val pm = appCtx.getSystemService(Context.POWER_SERVICE) as? PowerManager
      val batteryOk = if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.M) {
        pm?.isIgnoringBatteryOptimizations(appCtx.packageName) == true
      } else true
      val btPermOk = if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.S) {
        appCtx.checkSelfPermission(Manifest.permission.BLUETOOTH_CONNECT) == PackageManager.PERMISSION_GRANTED
      } else true
      val notifPermOk = if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU) {
        appCtx.checkSelfPermission(Manifest.permission.POST_NOTIFICATIONS) == PackageManager.PERMISSION_GRANTED
      } else true

      return mapOf(
        "enabled" to prefs.getBoolean(KEY_AUTO_ENABLED, false),
        "serviceRunning" to serviceRunning,
        "lastEvent" to lastAutoEvent,
        "savedSsid" to (prefs.getString(KEY_SAVED_SSID, "") ?: ""),
        "savedPass" to (prefs.getString(KEY_SAVED_PASS, "") ?: ""),
        "overlayGranted" to overlayOk,
        "batteryUnrestricted" to batteryOk,
        "bluetoothGranted" to btPermOk,
        "notificationGranted" to notifPermOk
      )
    }

    fun requestOverlayPermission(ctx: Context): Boolean {
      return try {
        val intent = Intent(
          Settings.ACTION_MANAGE_OVERLAY_PERMISSION,
          Uri.parse("package:${ctx.packageName}")
        ).apply {
          addFlags(Intent.FLAG_ACTIVITY_NEW_TASK)
        }
        ctx.startActivity(intent)
        true
      } catch (_: Throwable) {
        false
      }
    }

    fun requestBatteryExemption(ctx: Context): Boolean {
      return try {
        val intent = Intent(
          Settings.ACTION_REQUEST_IGNORE_BATTERY_OPTIMIZATIONS,
          Uri.parse("package:${ctx.packageName}")
        ).apply {
          addFlags(Intent.FLAG_ACTIVITY_NEW_TASK)
        }
        ctx.startActivity(intent)
        true
      } catch (_: Throwable) {
        try {
          val fallback = Intent(Settings.ACTION_IGNORE_BATTERY_OPTIMIZATION_SETTINGS).apply {
            addFlags(Intent.FLAG_ACTIVITY_NEW_TASK)
          }
          ctx.startActivity(fallback)
          true
        } catch (_: Throwable) {
          false
        }
      }
    }

    fun startGuard(ctx: Context) {
      val appCtx = ctx.applicationContext
      val intent = Intent(appCtx, CarLifeAutoService::class.java).setAction(ACTION_START_GUARD)
      try {
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O) {
          appCtx.startForegroundService(intent)
        } else {
          appCtx.startService(intent)
        }
      } catch (e: Throwable) {
        lastAutoEvent = "后台拉起守护受限：${e.message ?: e.javaClass.simpleName}"
      }
    }

    fun stopGuard(ctx: Context) {
      val appCtx = ctx.applicationContext
      try {
        appCtx.stopService(Intent(appCtx, CarLifeAutoService::class.java))
      } catch (_: Throwable) {
      }
      serviceRunning = false
      lastAutoEvent = "自动连接守护已关闭"
    }
  }

  private val alive = AtomicBoolean(false)
  private val probing = AtomicBoolean(false)
  @Volatile private var foregroundStarted = false
  @Volatile private var activeBmwNetwork: Network? = null
  @Volatile private var lastTriggerElapsed = 0L

  private var networkCallback: ConnectivityManager.NetworkCallback? = null
  private var btReceiver: BroadcastReceiver? = null
  private var beaconSocket: DatagramSocket? = null
  private var beaconThread: Thread? = null

  override fun onCreate() {
    super.onCreate()
    alive.set(true)
    serviceRunning = true
    ensureNotificationChannel()
    promoteForeground("CarLife+ 上车自动连接已就绪", "正在静默监听宝马车机热点与信标…")

    CarLifeBridge.statusListener = { state, detail, activeCh ->
      if (alive.get()) {
        val title = when (state) {
          "bridging" -> "CarLife+ 无线互联运行中 ($activeCh/7 通道)"
          "starting", "waiting_carplus", "waiting_hu", "connecting" -> "正在自动连接宝马 CarLife+…"
          else -> "CarLife+ 上车自动连接已就绪"
        }
        lastAutoEvent = detail
        promoteForeground(title, detail)
      }
    }

    registerWifiWatcher()
    registerBluetoothWatcher()
    startBeaconListener()
    triggerProbeAsync("服务启动巡检", delayMs = 300L, pollSeconds = 4)
  }

  override fun onStartCommand(intent: Intent?, flags: Int, startId: Int): Int {
    when (intent?.action) {
      ACTION_STOP_GUARD -> {
        setAutoEnabled(this, false)
        CarLifeBridge.stop()
        stopSelf()
        return START_NOT_STICKY
      }
      ACTION_RECONNECT_NOW -> {
        lastTriggerElapsed = 0L
        CarLifeBridge.stop()
        triggerProbeAsync("通知栏手动重连", delayMs = 200L, pollSeconds = 10)
      }
      else -> {
        if (!isAutoEnabled(this)) {
          stopSelf()
          return START_NOT_STICKY
        }
        promoteForeground("CarLife+ 上车自动连接已就绪", lastAutoEvent)
        triggerProbeAsync("守护唤醒巡检", delayMs = 200L, pollSeconds = 4)
      }
    }
    return START_STICKY
  }

  override fun onDestroy() {
    alive.set(false)
    serviceRunning = false
    CarLifeBridge.statusListener = null
    unregisterWifiWatcher()
    unregisterBluetoothWatcher()
    stopBeaconListener()
    try {
      stopForeground(STOP_FOREGROUND_REMOVE)
      getSystemService(NotificationManager::class.java)?.cancel(NOTIF_ID)
    } catch (_: Throwable) {
    }
    super.onDestroy()
  }

  override fun onBind(intent: Intent?): IBinder? = null

  private fun ensureNotificationChannel() {
    if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O) {
      val ch = NotificationChannel(
        CHANNEL_ID,
        "CarLife+ 上车自动连接",
        NotificationManager.IMPORTANCE_LOW
      ).apply {
        description = "在连上宝马车机蓝牙/热点时自动拉起并桥接无线 CarLife+"
        setShowBadge(false)
        enableVibration(false)
      }
      getSystemService(NotificationManager::class.java)?.createNotificationChannel(ch)
    }
  }

  private fun buildNotification(title: String, detail: String): Notification {
    val launchPkgIntent = packageManager.getLaunchIntentForPackage(packageName)?.apply {
      addFlags(Intent.FLAG_ACTIVITY_CLEAR_TOP or Intent.FLAG_ACTIVITY_SINGLE_TOP)
    } ?: Intent()
    val openPi = PendingIntent.getActivity(
      this, 0, launchPkgIntent,
      PendingIntent.FLAG_UPDATE_CURRENT or PendingIntent.FLAG_IMMUTABLE
    )
    val reconnectPi = PendingIntent.getService(
      this, 1,
      Intent(this, CarLifeAutoService::class.java).setAction(ACTION_RECONNECT_NOW),
      PendingIntent.FLAG_UPDATE_CURRENT or PendingIntent.FLAG_IMMUTABLE
    )
    val stopPi = PendingIntent.getService(
      this, 2,
      Intent(this, CarLifeAutoService::class.java).setAction(ACTION_STOP_GUARD),
      PendingIntent.FLAG_UPDATE_CURRENT or PendingIntent.FLAG_IMMUTABLE
    )

    val builder = if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O) {
      Notification.Builder(this, CHANNEL_ID)
    } else {
      @Suppress("DEPRECATION")
      Notification.Builder(this)
    }

    builder
      .setSmallIcon(applicationInfo.icon.takeIf { it != 0 } ?: android.R.drawable.stat_sys_data_bluetooth)
      .setContentTitle(title)
      .setContentText(detail)
      .setContentIntent(openPi)
      .setOngoing(true)
      .setOnlyAlertOnce(true)
      .setShowWhen(false)
      .setCategory(Notification.CATEGORY_SERVICE)
      .addAction(
        Notification.Action.Builder(
          null as android.graphics.drawable.Icon?,
          "立即重连",
          reconnectPi
        ).build()
      )
      .addAction(
        Notification.Action.Builder(
          null as android.graphics.drawable.Icon?,
          "关闭守护",
          stopPi
        ).build()
      )

    if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.S) {
      builder.setForegroundServiceBehavior(Notification.FOREGROUND_SERVICE_IMMEDIATE)
    }
    return builder.build()
  }

  private fun promoteForeground(title: String, detail: String) {
    val notif = buildNotification(title, detail)
    if (!foregroundStarted) {
      try {
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.Q) {
          startForeground(NOTIF_ID, notif, ServiceInfo.FOREGROUND_SERVICE_TYPE_MEDIA_PLAYBACK)
        } else {
          startForeground(NOTIF_ID, notif)
        }
        foregroundStarted = true
      } catch (_: Throwable) {
      }
    } else {
      try {
        getSystemService(NotificationManager::class.java)?.notify(NOTIF_ID, notif)
      } catch (_: Throwable) {
      }
    }
  }

  private fun registerWifiWatcher() {
    val cm = getSystemService(Context.CONNECTIVITY_SERVICE) as? ConnectivityManager ?: return
    // CRITICAL: removeCapability(NET_CAPABILITY_INTERNET) ensures Android delivers BMW uap0/wfd0
    // Wi-Fi networks that have no internet access while keeping 5G cellular active!
    val req = NetworkRequest.Builder()
      .addTransportType(NetworkCapabilities.TRANSPORT_WIFI)
      .removeCapability(NetworkCapabilities.NET_CAPABILITY_INTERNET)
      .build()

    val cb = object : ConnectivityManager.NetworkCallback() {
      override fun onAvailable(network: Network) {
        triggerProbeAsync("Wi-Fi 网络已接入", delayMs = 600L, pollSeconds = 16)
      }

      override fun onLinkPropertiesChanged(network: Network, linkProperties: LinkProperties) {
        val v4 = linkProperties.linkAddresses.map { it.address }
          .filterIsInstance<Inet4Address>()
          .firstOrNull { !it.isLoopbackAddress }?.hostAddress ?: ""
        if (v4.startsWith("172.16.224.") || v4.startsWith("172.16.222.")) {
          activeBmwNetwork = network
          triggerProbeAsync("检测到宝马热点 IP ($v4)", delayMs = 250L, pollSeconds = 16)
        }
      }

      override fun onLost(network: Network) {
        if (activeBmwNetwork == network) {
          activeBmwNetwork = null
          if (CarLifeBridge.isRunning()) {
            CarLifeBridge.stop()
          }
          lastAutoEvent = "已离开宝马车机热点，自动回到低功耗待命"
          promoteForeground("CarLife+ 上车自动连接已就绪", lastAutoEvent)
        }
      }
    }
    try {
      cm.registerNetworkCallback(req, cb)
      networkCallback = cb
    } catch (_: Throwable) {
    }
  }

  private fun unregisterWifiWatcher() {
    val cb = networkCallback ?: return
    networkCallback = null
    try {
      val cm = getSystemService(Context.CONNECTIVITY_SERVICE) as? ConnectivityManager
      cm?.unregisterNetworkCallback(cb)
    } catch (_: Throwable) {
    }
  }

  private fun registerBluetoothWatcher() {
    if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.S &&
      checkSelfPermission(Manifest.permission.BLUETOOTH_CONNECT) != PackageManager.PERMISSION_GRANTED
    ) {
      return
    }
    val receiver = object : BroadcastReceiver() {
      override fun onReceive(context: Context, intent: Intent?) {
        if (intent?.action != BluetoothDevice.ACTION_ACL_CONNECTED) return
        val devName = try {
          @Suppress("DEPRECATION")
          val dev = intent.getParcelableExtra<BluetoothDevice>(BluetoothDevice.EXTRA_DEVICE)
          dev?.name ?: dev?.address ?: "车载蓝牙"
        } catch (_: Throwable) {
          "车载蓝牙"
        }
        lastAutoEvent = "检测到蓝牙连接 ($devName)，正在等待宝马热点就绪…"
        promoteForeground("检测到上车蓝牙连接", lastAutoEvent)
        // Poll up to 30s while BMW head unit finishes booting Wi-Fi & nbt-carlinkd
        triggerProbeAsync("蓝牙唤醒 ($devName)", delayMs = 1500L, pollSeconds = 30)
      }
    }
    val filter = IntentFilter(BluetoothDevice.ACTION_ACL_CONNECTED)
    try {
      if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU) {
        registerReceiver(receiver, filter, Context.RECEIVER_NOT_EXPORTED)
      } else {
        registerReceiver(receiver, filter)
      }
      btReceiver = receiver
    } catch (_: Throwable) {
    }
  }

  private fun unregisterBluetoothWatcher() {
    val r = btReceiver ?: return
    btReceiver = null
    try {
      unregisterReceiver(r)
    } catch (_: Throwable) {
    }
  }

  private fun startBeaconListener() {
    val t = Thread({
      var sock: DatagramSocket? = null
      try {
        sock = DatagramSocket(null).apply {
          reuseAddress = true
          bind(InetSocketAddress(CarLifeBridge.BEACON_PORT))
        }
        beaconSocket = sock
        val buf = ByteArray(256)
        while (alive.get()) {
          val pkt = DatagramPacket(buf, buf.size)
          sock.receive(pkt)
          val msg = String(pkt.data, 0, pkt.length, Charsets.UTF_8)
          val senderIp = pkt.address?.hostAddress ?: ""
          if (msg.startsWith("NBTCARLIFE_") && senderIp.isNotEmpty()) {
            if (!CarLifeBridge.isRunning()) {
              triggerProbeAsync("收到车机信标 ($senderIp)", delayMs = 100L, pollSeconds = 6, hintIp = senderIp)
            }
          }
        }
      } catch (_: Throwable) {
      } finally {
        try { sock?.close() } catch (_: Throwable) {}
      }
    }, "nbt-carlife-beacon-rx")
    t.isDaemon = true
    beaconThread = t
    t.start()
  }

  private fun stopBeaconListener() {
    try { beaconSocket?.close() } catch (_: Throwable) {}
    beaconSocket = null
    beaconThread?.interrupt()
    beaconThread = null
  }

  private fun triggerProbeAsync(
    reason: String,
    delayMs: Long,
    pollSeconds: Int,
    hintIp: String = ""
  ) {
    if (CarLifeBridge.isRunning()) return
    val now = SystemClock.elapsedRealtime()
    if (now - lastTriggerElapsed < 2500L && probing.get()) return
    if (!probing.compareAndSet(false, true)) return
    lastTriggerElapsed = now

    val t = Thread({
      try {
        if (delayMs > 0) Thread.sleep(delayMs)
        val prefIp = getSharedPreferences(PREFS_NAME, Context.MODE_PRIVATE)
          .getString(KEY_PREFERRED_HU_IP, "") ?: ""
        val targetHint = hintIp.ifEmpty { prefIp }
        val attempts = (pollSeconds / 2).coerceAtLeast(1)

        for (i in 1..attempts) {
          if (!alive.get() || CarLifeBridge.isRunning()) break
          val hit = CarLifeBridge.findReadyHeadUnit(applicationContext, targetHint)
          if (hit != null) {
            val (net, localIp, huIp) = hit
            activeBmwNetwork = net
            lastAutoEvent = "发现宝马车机 CarLife+ ($huIp，触发源：$reason)，正在自动拉起投屏…"
            promoteForeground("已发现宝马车机 ($huIp)", "正在自动启动无线 CarLife+ 投屏…")
            CarLifeBridge.start(applicationContext, huIp, killFirst = false, autoTriggered = true)
            return@Thread
          }
          if (i < attempts) {
            Thread.sleep(2000L)
          }
        }
      } catch (_: Throwable) {
      } finally {
        probing.set(false)
      }
    }, "nbt-carlife-autoprobe")
    t.isDaemon = true
    t.start()
  }
}
