package com.nbtcarlink.enetssh

import android.app.ActivityManager
import android.content.ComponentName
import android.content.Context
import android.content.Intent
import android.content.pm.PackageManager
import android.net.ConnectivityManager
import android.net.Network
import android.net.NetworkCapabilities
import android.os.Build
import java.io.InputStream
import java.io.OutputStream
import java.net.Inet4Address
import java.net.InetSocketAddress
import java.net.Socket
import java.util.concurrent.atomic.AtomicBoolean
import java.util.concurrent.atomic.AtomicInteger
import java.util.concurrent.atomic.AtomicLong

/**
 * Zero-Hardware Wireless CarLife+ 7-Channel Bridge & Vendor Launcher for BMW NBT EVO (ID5/ID6).
 *
 * Bridges stock OPPO Car+ (com.oplus.ocar) local CarLife+ server (127.0.0.1:7240..9440)
 * directly to BMW nbt-carlinkd (172.16.224.1 or 172.16.222.1 :17240..19440) over the
 * explicitly bound Wi-Fi Network so 4G/5G cellular data stays active for navigation & music.
 */
object CarLifeBridge {

  private data class ChannelSpec(val name: String, val localPort: Int, val huPort: Int)

  private val CHANNELS = listOf(
    ChannelSpec("CMD", 7240, 17240),
    ChannelSpec("VIDEO", 8240, 18240),
    ChannelSpec("MEDIA", 9240, 19240),
    ChannelSpec("TTS", 9241, 19241),
    ChannelSpec("VR", 9242, 19242),
    ChannelSpec("TOUCH", 9340, 19340),
    ChannelSpec("DATA", 9440, 19440)
  )

  private val running = AtomicBoolean(false)
  private val activeChannels = AtomicInteger(0)
  private val videoBytes = AtomicLong(0L)
  private val totalBytes = AtomicLong(0L)

  @Volatile private var stateText: String = "idle"
  @Volatile private var detailText: String = "未启动"
  @Volatile private var resolvedHuIp: String = ""
  @Volatile private var wifiLocalIp: String = ""
  @Volatile private var workerThread: Thread? = null
  private val openSockets = java.util.Collections.synchronizedList(mutableListOf<Socket>())

  private data class VendorCandidate(
    val vendorName: String,
    val pkg: String,
    val activity: String,
    val action: String? = null,
    val extraPkgs: List<String> = emptyList()
  )

  private val VENDORS = listOf(
    VendorCandidate(
      vendorName = "OPPO Car+ 车联",
      pkg = "com.oplus.ocar",
      activity = "com.oplus.ocar.CarlifeActivity",
      extraPkgs = listOf("com.baidu.carlife.oppo")
    ),
    VendorCandidate(
      vendorName = "小米 CarWith",
      pkg = "com.miui.carlink",
      activity = "com.miui.carlink.castfwk.usb.CarlifeAdbActivity",
      extraPkgs = listOf("com.carwith.launcher")
    ),
    VendorCandidate(
      vendorName = "vivo Jovi InCar",
      pkg = "com.vivo.carlauncher",
      activity = "com.vivo.connectguide.activity.connect.CarLifeWlanConnectActivity",
      action = "vivo.carlauncher.intent.action.CARLIFE_WLAN",
      extraPkgs = listOf("com.vivo.car.networking")
    ),
    VendorCandidate(
      vendorName = "荣耀车联",
      pkg = "com.hihonor.auto",
      activity = "com.hihonor.auto.settings.ManagerActivity",
      extraPkgs = listOf("com.baidu.carlife.honor")
    )
  )

  private fun getPkgVersion(ctx: Context, pkg: String): String? {
    return try {
      val pi = ctx.packageManager.getPackageInfo(pkg, 0)
      pi.versionName ?: "installed"
    } catch (_: Throwable) {
      null
    }
  }

  private fun canStartIntent(ctx: Context, intent: Intent): Boolean {
    return try {
      val ai = intent.resolveActivityInfo(ctx.packageManager, 0)
      if (ai == null || !ai.enabled || !ai.exported) {
        false
      } else if (ai.applicationInfo != null && !ai.applicationInfo.enabled) {
        false
      } else {
        val perm = ai.permission
        perm == null || ctx.checkSelfPermission(perm) == PackageManager.PERMISSION_GRANTED
      }
    } catch (_: Throwable) {
      false
    }
  }

  private fun detectInstalledVendor(ctx: Context): Pair<VendorCandidate, String>? {
    for (v in VENDORS) {
      val ver = getPkgVersion(ctx, v.pkg)
      if (ver != null) return Pair(v, ver)
      for (ep in v.extraPkgs) {
        val ev = getPkgVersion(ctx, ep)
        if (ev != null) return Pair(v, ev)
      }
    }
    return null
  }

  fun launchVendorCarApp(ctx: Context, killFirst: Boolean): Map<String, Any?> {
    val found = detectInstalledVendor(ctx)
    if (found == null) {
      return mapOf(
        "launched" to false,
        "vendor" to "未检测到厂商车联",
        "detail" to "未检测到 OPPO Car+ / CarWith / Jovi InCar / 荣耀车联（Android 品牌：${Build.MANUFACTURER}）"
      )
    }
    val (vendor, ver) = found
    if (killFirst) {
      try {
        val am = ctx.getSystemService(Context.ACTIVITY_SERVICE) as? ActivityManager
        am?.killBackgroundProcesses(vendor.pkg)
      } catch (_: Throwable) {
      }
    }

    val candidates = mutableListOf<Intent>()
    candidates.add(Intent().apply {
      component = ComponentName(vendor.pkg, vendor.activity)
      if (vendor.action != null) action = vendor.action
      addFlags(Intent.FLAG_ACTIVITY_NEW_TASK)
    })
    if (vendor.pkg == "com.oplus.ocar") {
      candidates.add(Intent().apply {
        component = ComponentName("com.oplus.ocar", "com.oplus.ocar.settings.connect.ConnectTypeRouteActivity")
        putExtra("protocol_type", 3)
        putExtra("connect_type", 1)
        addFlags(Intent.FLAG_ACTIVITY_NEW_TASK)
      })
    }
    ctx.packageManager.getLaunchIntentForPackage(vendor.pkg)?.let {
      it.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK)
      candidates.add(it)
    }

    for (intent in candidates) {
      if (canStartIntent(ctx, intent)) {
        try {
          ctx.startActivity(intent)
          return mapOf(
            "launched" to true,
            "vendor" to "${vendor.vendorName} ($ver)",
            "component" to (intent.component?.flattenToShortString() ?: vendor.pkg),
            "detail" to "已拉起 ${vendor.vendorName} (${intent.component?.shortClassName ?: vendor.pkg})"
          )
        } catch (_: Throwable) {
        }
      }
    }

    return mapOf(
      "launched" to false,
      "vendor" to "${vendor.vendorName} ($ver)",
      "detail" to "检测到 ${vendor.vendorName} ($ver)，但系统限制直接拉起组件，请手动打开手机设置 -> 连接与共享 -> 车联"
    )
  }

  private fun findBestNetworkAndTarget(ctx: Context, userHuIp: String): Triple<Network?, String, String> {
    val cm = ctx.getSystemService(Context.CONNECTIVITY_SERVICE) as ConnectivityManager
    val manual = userHuIp.trim()

    var wifiNet: Network? = null
    var wifiIp = ""
    var wifiGw = ""

    var ethNet: Network? = null
    var ethIp = ""

    for (net in cm.allNetworks) {
      val caps = cm.getNetworkCapabilities(net) ?: continue
      val lp = cm.getLinkProperties(net) ?: continue
      val v4 = lp.linkAddresses.map { it.address }.filterIsInstance<Inet4Address>()
        .firstOrNull { !it.isLoopbackAddress } ?: continue
      val ipStr = v4.hostAddress ?: ""

      if (caps.hasTransport(NetworkCapabilities.TRANSPORT_WIFI) && wifiNet == null) {
        wifiNet = net
        wifiIp = ipStr
        val gw = lp.routes.mapNotNull { it.gateway as? Inet4Address }
          .firstOrNull { !it.isAnyLocalAddress && !it.isLoopbackAddress }
        wifiGw = gw?.hostAddress ?: when {
          ipStr.startsWith("172.16.224.") -> "172.16.224.1"
          ipStr.startsWith("172.16.222.") -> "172.16.222.1"
          else -> {
            val parts = ipStr.split(".")
            if (parts.size == 4) "${parts[0]}.${parts[1]}.${parts[2]}.1" else "172.16.224.1"
          }
        }
      } else if (caps.hasTransport(NetworkCapabilities.TRANSPORT_ETHERNET) && ethNet == null) {
        ethNet = net
        ethIp = ipStr
      }
    }

    // If user explicitly supplied a target IP matching eth0 subnet (e.g. 10.96.152.61 or 169.254.x.x), use Ethernet!
    if (manual.isNotEmpty() && ethNet != null) {
      val ethPrefix = ethIp.split(".").take(3).joinToString(".")
      if (manual.startsWith("169.254.") || (ethPrefix.isNotEmpty() && manual.startsWith("$ethPrefix."))) {
        return Triple(ethNet, "eth0:$ethIp", manual)
      }
    }

    // Otherwise prefer Wi-Fi (BMW uap0 172.16.224.1 or wfd0 172.16.222.1)
    if (wifiNet != null) {
      val target = manual.ifEmpty { wifiGw.ifEmpty { "172.16.224.1" } }
      return Triple(wifiNet, wifiIp, target)
    }

    if (ethNet != null && manual.isNotEmpty()) {
      return Triple(ethNet, "eth0:$ethIp", manual)
    }

    return Triple(null, "", manual.ifEmpty { "172.16.224.1" })
  }

  fun getStatus(ctx: Context): Map<String, Any?> {
    val found = detectInstalledVendor(ctx)
    val (_, wifiIp, guessedHu) = findBestNetworkAndTarget(ctx, resolvedHuIp)
    val carlifeOppoVer = getPkgVersion(ctx, "com.baidu.carlife.oppo") ?: "无"
    return mapOf(
      "running" to running.get(),
      "state" to stateText,
      "detail" to detailText,
      "activeChannels" to activeChannels.get(),
      "totalChannels" to CHANNELS.size,
      "videoBytes" to videoBytes.get(),
      "totalBytes" to totalBytes.get(),
      "huIp" to (resolvedHuIp.ifEmpty { guessedHu }),
      "wifiIp" to (wifiLocalIp.ifEmpty { wifiIp }),
      "vendorName" to (found?.first?.vendorName ?: "未检测到"),
      "vendorVersion" to (found?.second ?: ""),
      "carlifeComponent" to carlifeOppoVer
    )
  }

  fun stop(): Map<String, Any?> {
    running.set(false)
    closeAllSockets()
    workerThread?.interrupt()
    workerThread = null
    activeChannels.set(0)
    stateText = "stopped"
    detailText = "无线投屏桥接已停止"
    return mapOf("stopped" to true, "detail" to detailText)
  }

  fun start(ctx: Context, targetHuIp: String, killFirst: Boolean): Map<String, Any?> {
    val appCtx = ctx.applicationContext
    stop()

    val (boundNet, localIp, huIp) = findBestNetworkAndTarget(appCtx, targetHuIp)
    wifiLocalIp = localIp
    resolvedHuIp = huIp
    videoBytes.set(0L)
    totalBytes.set(0L)
    activeChannels.set(0)

    if (boundNet == null) {
      stateText = "error"
      detailText = "未检测到可用的 Wi-Fi 或有线网卡，请先将手机 Wi-Fi 连上宝马车机热点（172.16.224.x / 172.16.222.x）。"
      return mapOf("started" to false, "state" to stateText, "detail" to detailText, "huIp" to huIp, "wifiIp" to "")
    }

    val isBmwWifi = localIp.startsWith("172.16.224.") || localIp.startsWith("172.16.222.") || localIp.startsWith("eth0:")
    val launchRes = launchVendorCarApp(appCtx, killFirst)
    running.set(true)
    stateText = "starting"
    detailText = if (isBmwWifi) {
      "已通过通道($localIp -> 车机 $huIp) 启动桥接，正在等待 OPPO Car+ 建立本地 7240 端口..."
    } else {
      "提示：当前 Wi-Fi($localIp) 可能不是宝马热点（应为 172.16.224.x 或 172.16.222.x）；仍在尝试连接车机 $huIp..."
    }

    val t = Thread({
      bridgeSupervisorLoop(boundNet, huIp)
    }, "nbt-carlife-bridge")
    t.isDaemon = true
    workerThread = t
    t.start()

    return mapOf(
      "started" to true,
      "state" to stateText,
      "detail" to detailText,
      "huIp" to huIp,
      "wifiIp" to wifiIp,
      "launch" to launchRes
    )
  }

  private fun closeAllSockets() {
    synchronized(openSockets) {
      for (s in openSockets) {
        try {
          s.close()
        } catch (_: Throwable) {
        }
      }
      openSockets.clear()
    }
  }

  private fun tryConnectLocal(port: Int, timeoutMs: Int, isVideo: Boolean): Socket? {
    return try {
      val s = Socket()
      s.tcpNoDelay = true
      s.keepAlive = true
      if (isVideo) s.receiveBufferSize = 2 * 1024 * 1024
      s.connect(InetSocketAddress("127.0.0.1", port), timeoutMs)
      s
    } catch (_: Throwable) {
      null
    }
  }

  private fun tryConnectWifi(wifiNet: Network, host: String, port: Int, timeoutMs: Int, isVideo: Boolean): Socket? {
    return try {
      val s = wifiNet.socketFactory.createSocket()
      s.tcpNoDelay = true
      s.keepAlive = true
      if (isVideo) s.sendBufferSize = 2 * 1024 * 1024
      s.connect(InetSocketAddress(host, port), timeoutMs)
      s
    } catch (_: Throwable) {
      null
    }
  }

  private fun bridgeSupervisorLoop(wifiNet: Network, huIp: String) {
    try {
      // Phase 1: Wait up to 30s for OPPO Car+ (127.0.0.1:7240) and KEEP that live socket!
      // Never probe-and-close 7240, otherwise com.oplus.ocar may end the CarLife session early.
      val deadline = System.currentTimeMillis() + 30_000L
      var cmdLocal: Socket? = null
      while (running.get() && System.currentTimeMillis() < deadline) {
        cmdLocal = tryConnectLocal(7240, 450, false)
        if (cmdLocal != null) break
        stateText = "waiting_carplus"
        detailText = "正在等待 OPPO Car+ 拉起本地 7240 通道（若弹出车联页请保持前台）..."
        Thread.sleep(500)
      }

      if (!running.get()) {
        try { cmdLocal?.close() } catch (_: Throwable) {}
        return
      }
      if (cmdLocal == null) {
        stateText = "timeout"
        detailText = "30 秒内未检测到 OPPO Car+ 监听 127.0.0.1:7240。请在 OPPO Car+ 页面点击「连接 / CarLife」后重试。"
        running.set(false)
        return
      }

      // Phase 2: Connect CMD to BMW HU (huIp:17240) over bound Wi-Fi Network
      stateText = "waiting_hu"
      detailText = "OPPO Car+ 已就绪，正在通过 Wi-Fi 连接宝马车机 $huIp:17240..."
      val cmdHu = tryConnectWifi(wifiNet, huIp, 17240, 3500, false)
      if (cmdHu == null) {
        try { cmdLocal.close() } catch (_: Throwable) {}
        stateText = "error"
        detailText = "连接车机 $huIp:17240 失败。请确认：① 手机已连上宝马车机 Wi-Fi 热点（172.16.224.x 或 172.16.222.x）；② 车机已刷入 v0.8.0 并放行防火墙。"
        running.set(false)
        return
      }

      // Phase 3: Open all 7 paired TCP channels (reusing live cmdLocal + cmdHu for ch 0!)
      stateText = "connecting"
      detailText = "双端就绪，正在建立 7 通道无线投屏链路..."
      val pipeThreads = mutableListOf<Thread>()
      var okPairs = 0

      for ((idx, ch) in CHANNELS.withIndex()) {
        if (!running.get()) break
        try {
          val isVideo = (ch.name == "VIDEO")
          val localSock = if (idx == 0) cmdLocal else tryConnectLocal(ch.localPort, 2000, isVideo)
          if (localSock == null) continue
          val huSock = if (idx == 0) cmdHu else tryConnectWifi(wifiNet, huIp, ch.huPort, 2500, isVideo)
          if (huSock == null) {
            try { localSock.close() } catch (_: Throwable) {}
            continue
          }

          openSockets.add(localSock)
          openSockets.add(huSock)
          okPairs++
          activeChannels.set(okPairs)

          val t1 = Thread({
            pumpStream(localSock.getInputStream(), huSock.getOutputStream(), isVideo)
            try { huSock.shutdownOutput() } catch (_: Throwable) {}
            if (ch.name == "CMD" || ch.name == "VIDEO") {
              running.set(false)
              closeAllSockets()
            }
          }, "cl-p2hu-${ch.name}")
          val t2 = Thread({
            pumpStream(huSock.getInputStream(), localSock.getOutputStream(), false)
            try { localSock.shutdownOutput() } catch (_: Throwable) {}
            if (ch.name == "CMD" || ch.name == "VIDEO") {
              running.set(false)
              closeAllSockets()
            }
          }, "cl-hu2p-${ch.name}")
          t1.isDaemon = true
          t2.isDaemon = true
          t1.start()
          t2.start()
          pipeThreads.add(t1)
          pipeThreads.add(t2)
        } catch (_: Throwable) {
        }
      }

      if (okPairs < 2) {
        stateText = "error"
        detailText = "仅建立 $okPairs/7 条通道，投屏握手无法继续，已自动关闭。"
        running.set(false)
        closeAllSockets()
        return
      }

      stateText = "bridging"
      detailText = "无线投屏已连通！$okPairs/7 通道运行中（OPPO Car+ <-> 宝马 $huIp），请查看中控屏！"

      for (pt in pipeThreads) {
        try {
          pt.join()
        } catch (_: InterruptedException) {
          break
        }
      }

      if (stateText == "bridging") {
        stateText = "disconnected"
        detailText = "本次投屏会话已结束（累计传输 ${totalBytes.get() / 1024} KB）。"
      }
    } catch (e: Throwable) {
      stateText = "error"
      detailText = "无线桥接异常：${e.message ?: e.javaClass.simpleName}"
    } finally {
      running.set(false)
      activeChannels.set(0)
      closeAllSockets()
    }
  }

  private fun pumpStream(src: InputStream, dst: OutputStream, isVideo: Boolean) {
    val buf = ByteArray(if (isVideo) 65536 else 16384)
    try {
      while (running.get()) {
        val n = src.read(buf)
        if (n <= 0) break
        dst.write(buf, 0, n)
        dst.flush()
        totalBytes.addAndGet(n.toLong())
        if (isVideo) {
          videoBytes.addAndGet(n.toLong())
        }
      }
    } catch (_: Throwable) {
    }
  }
}
