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

  const val BEACON_PORT = 17239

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
  @Volatile var statusListener: ((state: String, detail: String, activeChannels: Int) -> Unit)? = null
  private val openSockets = java.util.Collections.synchronizedList(mutableListOf<Socket>())

  fun isRunning(): Boolean = running.get()

  private fun updateBridgeState(newState: String, newDetail: String) {
    stateText = newState
    detailText = newDetail
    try {
      statusListener?.invoke(newState, newDetail, activeChannels.get())
    } catch (_: Throwable) {
    }
  }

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
    ),
    VendorCandidate(
      vendorName = "百度 CarLife+",
      pkg = "com.baidu.carlife",
      activity = "com.baidu.carlife.CarlifeActivity"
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

  fun probeHeadUnitBeacon(net: Network, host: String, timeoutMs: Int = 550): Boolean {
    var s: Socket? = null
    return try {
      s = net.socketFactory.createSocket()
      s.connect(InetSocketAddress(host, BEACON_PORT), timeoutMs)
      s.soTimeout = timeoutMs
      val buf = ByteArray(64)
      val n = s.getInputStream().read(buf)
      n > 0 && String(buf, 0, n, Charsets.UTF_8).startsWith("NBTCARLIFE_READY")
    } catch (_: Throwable) {
      false
    } finally {
      try { s?.close() } catch (_: Throwable) {}
    }
  }

  /**
   * Non-intrusive readiness probe for CarLifeAutoService:
   * Returns (Network, localIp, huIp) ONLY when a genuine BMW nbt-carlinkd head unit is online!
   */
  fun findReadyHeadUnit(ctx: Context, hintHuIp: String = ""): Triple<Network, String, String>? {
    val cm = ctx.getSystemService(Context.CONNECTIVITY_SERVICE) as? ConnectivityManager ?: return null
    val hint = hintHuIp.trim()

    for (net in cm.allNetworks) {
      val caps = cm.getNetworkCapabilities(net) ?: continue
      val isWifi = caps.hasTransport(NetworkCapabilities.TRANSPORT_WIFI)
      val isEth = caps.hasTransport(NetworkCapabilities.TRANSPORT_ETHERNET)
      if (!isWifi && !isEth) continue

      val lp = cm.getLinkProperties(net) ?: continue
      val v4 = lp.linkAddresses.map { it.address }.filterIsInstance<Inet4Address>()
        .firstOrNull { !it.isLoopbackAddress } ?: continue
      val ipStr = v4.hostAddress ?: continue

      val candidates = linkedSetOf<String>()
      if (hint.isNotEmpty()) candidates.add(hint)
      if (ipStr.startsWith("172.16.224.")) candidates.add("172.16.224.1")
      if (ipStr.startsWith("172.16.222.")) candidates.add("172.16.222.1")
      val gw = lp.routes.mapNotNull { it.gateway as? Inet4Address }
        .firstOrNull { !it.isAnyLocalAddress && !it.isLoopbackAddress }?.hostAddress
      if (!gw.isNullOrEmpty()) candidates.add(gw)

      for (cand in candidates) {
        if (probeHeadUnitBeacon(net, cand, 550)) {
          val labelIp = if (isEth) "eth0:$ipStr" else ipStr
          return Triple(net, labelIp, cand)
        }
      }
    }
    return null
  }

  fun stop(): Map<String, Any?> {
    running.set(false)
    closeAllSockets()
    workerThread?.interrupt()
    workerThread = null
    activeChannels.set(0)
    updateBridgeState("stopped", "无线 CarLife+ 桥接已停止")
    return mapOf("stopped" to true, "detail" to detailText)
  }

  fun start(
    ctx: Context,
    targetHuIp: String,
    killFirst: Boolean,
    autoTriggered: Boolean = false
  ): Map<String, Any?> {
    val appCtx = ctx.applicationContext
    stop()

    val readyHit = findReadyHeadUnit(appCtx, targetHuIp)
    val (boundNet, localIp, huIp) = if (readyHit != null) {
      Triple(readyHit.first as Network?, readyHit.second, readyHit.third)
    } else {
      findBestNetworkAndTarget(appCtx, targetHuIp)
    }

    wifiLocalIp = localIp
    resolvedHuIp = huIp
    videoBytes.set(0L)
    totalBytes.set(0L)
    activeChannels.set(0)

    if (boundNet == null) {
      updateBridgeState(
        "error",
        "未检测到可用的 Wi-Fi 或有线网卡，请先将手机 Wi-Fi 连上宝马车机热点（172.16.224.x / 172.16.222.x）。"
      )
      return mapOf("started" to false, "state" to stateText, "detail" to detailText, "huIp" to huIp, "wifiIp" to "")
    }

    val isBmwWifi = localIp.startsWith("172.16.224.") || localIp.startsWith("172.16.222.") || localIp.startsWith("eth0:")
    val beaconVerified = (readyHit != null) || probeHeadUnitBeacon(boundNet, huIp, 650)

    // Safety guard: Do NOT launch Car+ / poison 127.0.0.1:7240 if phone is still on home Wi-Fi and HU is unreachable!
    if (!beaconVerified && !isBmwWifi) {
      updateBridgeState(
        "error",
        "当前 Wi-Fi($localIp) 非宝马车机热点且未探测到车机 $huIp:17239，已避免误拉起车联；请先连上宝马 5GHz 热点！"
      )
      return mapOf("started" to false, "state" to stateText, "detail" to detailText, "huIp" to huIp, "wifiIp" to localIp)
    }

    val launchRes = launchVendorCarApp(appCtx, killFirst)
    running.set(true)
    updateBridgeState(
      "starting",
      "${if (autoTriggered) "[自动连接] " else ""}已定位宝马车机 $huIp（本机 $localIp），正在建立 CarLife+ 7 通道…"
    )

    val t = Thread({
      bridgeSupervisorLoop(appCtx, boundNet, huIp)
    }, "nbt-carlife-bridge")
    t.isDaemon = true
    workerThread = t
    t.start()

    return mapOf(
      "started" to true,
      "state" to stateText,
      "detail" to detailText,
      "huIp" to huIp,
      "wifiIp" to localIp,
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

  private fun bridgeSupervisorLoop(appCtx: Context, wifiNet: Network, huIp: String) {
    try {
      // Phase 1: Wait up to 35s for local CarLife+ server (127.0.0.1:7240) and KEEP that live socket!
      // Auto-heal after ~7s if a stale background session kept old ports occupied.
      val deadline = System.currentTimeMillis() + 35_000L
      var cmdLocal: Socket? = null
      var attempts = 0
      var nudged = false
      while (running.get() && System.currentTimeMillis() < deadline) {
        cmdLocal = tryConnectLocal(7240, 450, false)
        if (cmdLocal != null) break
        attempts++
        if (!nudged && attempts == 14) {
          nudged = true
          updateBridgeState("waiting_carplus", "本地 7240 端口暂未响应，正在自动重置并唤醒车联服务…")
          launchVendorCarApp(appCtx, killFirst = true)
        } else {
          updateBridgeState("waiting_carplus", "正在等待手机车联组件开启本地 7240 通道…")
        }
        Thread.sleep(500)
      }

      if (!running.get()) {
        try { cmdLocal?.close() } catch (_: Throwable) {}
        return
      }
      if (cmdLocal == null) {
        updateBridgeState(
          "timeout",
          "35 秒内未检测到车联监听 127.0.0.1:7240。若后台拉起受限，请开启「悬浮窗权限」或在车联页点一次连接。"
        )
        running.set(false)
        return
      }

      // Phase 2: Connect CMD to BMW HU (huIp:17240) over bound Wi-Fi Network
      updateBridgeState("waiting_hu", "手机车联已就绪，正在通过热点连接宝马车机 $huIp:17240…")
      val cmdHu = tryConnectWifi(wifiNet, huIp, 17240, 3500, false)
      if (cmdHu == null) {
        try { cmdLocal.close() } catch (_: Throwable) {}
        updateBridgeState(
          "error",
          "连接车机 $huIp:17240 失败。请确认：① 手机已连上宝马 5GHz 热点；② 车机已刷入 v1.0.0 且服务运行中。"
        )
        running.set(false)
        return
      }

      // Phase 3: Open all 7 paired TCP channels (reusing live cmdLocal + cmdHu for ch 0!)
      updateBridgeState("connecting", "双端握手成功，正在建立 CarLife+ 7 通道全屏投屏链路…")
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
        updateBridgeState("error", "仅建立 $okPairs/7 条通道，投屏握手无法继续，已自动关闭。")
        running.set(false)
        closeAllSockets()
        return
      }

      updateBridgeState(
        "bridging",
        "无线 CarLife+ 已连通！$okPairs/7 通道运行中（车机 $huIp 已自动切全屏）"
      )

      for (pt in pipeThreads) {
        try {
          pt.join()
        } catch (_: InterruptedException) {
          break
        }
      }

      if (stateText == "bridging") {
        updateBridgeState(
          "disconnected",
          "本次 CarLife+ 会话已结束（累计传输 ${totalBytes.get() / 1024} KB）。"
        )
      }
    } catch (e: Throwable) {
      updateBridgeState("error", "无线桥接异常：${e.message ?: e.javaClass.simpleName}")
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
