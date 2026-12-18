// Copyright Citra Emulator Project / Azahar Emulator Project
// Licensed under GPLv3 or any later version
// Refer to the LICENSE.txt file included.

package org.citra.citra_emu.overlay

import android.content.Context
import android.graphics.Canvas
import android.graphics.Color
import android.graphics.Paint
import android.graphics.Typeface
import android.util.AttributeSet
import android.view.View
import org.citra.citra_emu.R

/**
 * Monster Hunter 4G only: HP and status of the monster the target camera is locked on, drawn by
 * the app over the emulation surface (not into the 3DS framebuffer, so upscaled and custom
 * textures stay as they are). The same layout as the 3gx overlay: one row of "pct% | hp/max" and
 * the timers, then the statuses in columns of [Config.maxRows] rows. Sizes are in 3DS pixels and
 * scaled to the screen the overlay is on.
 *
 * The data is NativeLibrary.getMh4gOverlayData(): [0] 1 = something to show, [1] HP, [2] max HP,
 * [3] rage (s), [4] 1 = relapse / 2 = cannot be cured, [5] its seconds, [6] size (%), [7..22]
 * eight statuses as (build-up, threshold; 0xFFFF = none): poison, sleep, paralysis, stun, exhaust,
 * mount, blast, wystone, [23..26] the top screen and [27..30] the bottom screen on the surface
 * (left, top, right, bottom).
 */
class Mh4gOverlayView @JvmOverloads constructor(
    context: Context,
    attrs: AttributeSet? = null,
    defStyleAttr: Int = 0
) : View(context, attrs, defStyleAttr) {
    class Config {
        var screen = 1 // 0 top / 1 bottom
        var position = 0 // 0 top left / 1 top right / 2 bottom left / 3 bottom right
        var textSize = 0 // 0 small / 1 medium / 2 large
        var background = 60 // %
        var maxRows = 4
        var rowGap = 0 // 3DS pixels
        var columnGap = 6 // 3DS pixels
        var showZero = false
        var hp = true
        var hpMax = true
        var hpPercent = true
        var rage = true
        var frenzy = true
        var size = false

        // poison, sleep, paralysis, stun, exhaust, mount, blast, wystone
        val status = BooleanArray(8) { true }
    }

    var config = Config()
        set(value) {
            field = value
            invalidate()
        }

    private var data: IntArray? = null
    private val paint = Paint(Paint.ANTI_ALIAS_FLAG).apply {
        typeface = Typeface.DEFAULT_BOLD
    }
    private val backPaint = Paint()
    private val statusLabels = intArrayOf(
        R.string.mh4g_overlay_label_poison,
        R.string.mh4g_overlay_label_sleep,
        R.string.mh4g_overlay_label_paralysis,
        R.string.mh4g_overlay_label_stun,
        R.string.mh4g_overlay_label_exhaust,
        R.string.mh4g_overlay_label_mount,
        R.string.mh4g_overlay_label_blast,
        R.string.mh4g_overlay_label_wystone
    )

    fun setData(newData: IntArray) {
        if (data == null || !newData.contentEquals(data)) {
            data = newData
            invalidate()
        }
    }

    private class Segment(val text: String, val color: Int)

    override fun onDraw(canvas: Canvas) {
        super.onDraw(canvas)
        val d = data ?: return
        if (d.size < DATA_SIZE || d[0] == 0) return
        val c = config

        // The screen the overlay is on (the whole view when the layout does not show that screen)
        val o = if (c.screen == 0) 23 else 27
        var left = d[o].toFloat()
        var top = d[o + 1].toFloat()
        var right = d[o + 2].toFloat()
        var bottom = d[o + 3].toFloat()
        if (right - left < 16f || bottom - top < 16f) {
            left = 0f
            top = 0f
            right = width.toFloat()
            bottom = height.toFloat()
        }
        val scale = (bottom - top) / 240f

        // The row of HP and timers
        val topRow = ArrayList<Segment>()
        val hp = d[1]
        val maxHp = d[2]
        val percent = if (maxHp > 0) (hp.toLong() * 100 / maxHp).toInt() else 0
        val hpText = when {
            c.hp && c.hpMax && c.hpPercent -> "$percent% | $hp/$maxHp"
            c.hp && c.hpMax -> "$hp/$maxHp"
            c.hp && c.hpPercent -> "$percent% | $hp"
            c.hp -> "$hp"
            c.hpMax && c.hpPercent -> "$percent% | /$maxHp"
            c.hpMax -> "/$maxHp"
            c.hpPercent -> "$percent%"
            else -> ""
        }
        if (hpText.isNotEmpty()) topRow.add(Segment(hpText, COLOR_HP))
        if (c.rage && (d[3] > 0 || c.showZero)) {
            val rage = label(R.string.mh4g_overlay_label_rage) + " " + d[3] + "s"
            topRow.add(Segment(rage, COLOR_STATUS))
        }
        if (c.frenzy && d[4] != 0 && (d[5] > 0 || c.showZero)) {
            val id = if (d[4] == 2) {
                R.string.mh4g_overlay_label_no_cure
            } else {
                R.string.mh4g_overlay_label_relapse
            }
            topRow.add(Segment(label(id) + " " + d[5] + "s", COLOR_STATUS))
        }

        // The statuses, in columns
        val statuses = ArrayList<String>()
        for (i in 0 until 8) {
            val current = d[7 + 2 * i]
            val threshold = d[8 + 2 * i]
            if (!c.status[i] || threshold == 0xFFFF) continue
            if (current == 0 && !c.showZero) continue
            statuses.add(label(statusLabels[i]) + " " + current + "/" + threshold)
        }
        if (c.size) statuses.add(label(R.string.mh4g_overlay_label_size) + " " + d[6] + "%")
        if (topRow.isEmpty() && statuses.isEmpty()) return

        paint.textSize = TEXT_SIZES[c.textSize.coerceIn(0, 2)] * scale
        val metrics = paint.fontMetrics
        val textHeight = metrics.descent - metrics.ascent
        val lineHeight = textHeight + c.rowGap * scale
        val columnGap = c.columnGap * scale
        val pad = 2f * scale

        var topWidth = 0f
        for ((i, s) in topRow.withIndex()) {
            topWidth += paint.measureText(s.text) + if (i > 0) columnGap else 0f
        }
        val rows = c.maxRows.coerceAtLeast(1)
        val columns = (statuses.size + rows - 1) / rows
        val columnWidths = FloatArray(columns)
        for ((i, s) in statuses.withIndex()) {
            columnWidths[i / rows] = maxOf(columnWidths[i / rows], paint.measureText(s))
        }
        var statusWidth = 0f
        for ((i, w) in columnWidths.withIndex()) {
            statusWidth += w + if (i > 0) columnGap else 0f
        }
        val statusRows = minOf(statuses.size, rows)
        val lines = (if (topRow.isEmpty()) 0 else 1) + statusRows
        val boxWidth = maxOf(topWidth, statusWidth) + pad * 2
        val boxHeight = lines * lineHeight - c.rowGap * scale + pad * 2
        val x0 = if ((c.position and 1) != 0) right - boxWidth else left
        val y0 = if ((c.position and 2) != 0) bottom - boxHeight else top

        val alpha = (c.background.coerceIn(0, 100) * 255 / 100)
        if (alpha > 0) {
            backPaint.color = Color.argb(alpha, 0, 0, 0)
            canvas.drawRect(x0, y0, x0 + boxWidth, y0 + boxHeight, backPaint)
        }

        var y = y0 + pad - metrics.ascent
        if (topRow.isNotEmpty()) {
            var x = x0 + pad
            for (s in topRow) {
                paint.color = s.color
                canvas.drawText(s.text, x, y, paint)
                x += paint.measureText(s.text) + columnGap
            }
            y += lineHeight
        }
        paint.color = COLOR_STATUS
        var x = x0 + pad
        for ((i, s) in statuses.withIndex()) {
            val column = i / rows
            val row = i % rows
            if (row == 0 && column > 0) x += columnWidths[column - 1] + columnGap
            canvas.drawText(s, x, y + row * lineHeight, paint)
        }
    }

    private fun label(id: Int): String = context.getString(id)

    companion object {
        const val DATA_SIZE = 31
        private val TEXT_SIZES = floatArrayOf(10f, 12f, 16f) // 3DS pixels
        private val COLOR_HP = Color.rgb(127, 255, 212)
        private val COLOR_STATUS = Color.rgb(255, 215, 0)
    }
}
