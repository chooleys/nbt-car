package com.nbtcarlink.enetssh

import android.content.BroadcastReceiver
import android.content.Context
import android.content.Intent

/**
 * Automatically resumes CarLifeAutoService after phone reboot or app update
 * if the user enabled "上车自动连接 CarLife+".
 */
class BootAutoReceiver : BroadcastReceiver() {
  override fun onReceive(context: Context, intent: Intent?) {
    val act = intent?.action ?: return
    if (act == Intent.ACTION_BOOT_COMPLETED || act == Intent.ACTION_MY_PACKAGE_REPLACED) {
      if (CarLifeAutoService.isAutoEnabled(context)) {
        CarLifeAutoService.startGuard(context)
      }
    }
  }
}
