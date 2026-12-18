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
        var textSize = 12 // 3DS pixels
        var background = 80 // %
        var maxRows = 2
        var rowGap = 0 // 3DS pixels
        var columnGap = 12 // 3DS pixels
        var showZero = true
        var timeMss = false // timers as m:ss instead of seconds
        var hp = true
        var hpMax = false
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
        fontFeatureSettings = "tnum"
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

    // A piece of the top row. A timer in seconds and the HP % have their number in [num]: it is
    // drawn right-aligned in the width of [digits] digits, so the unit after it does not move with
    // the number of digits.
    private class Segment(
        val text: String,
        val color: Int,
        val num: String = "",
        val tail: String = "",
        val digits: Int = 3
    ) {
        val isEmpty get() = text.isEmpty() && num.isEmpty()
    }

    private fun timer(label: String, seconds: Int, digits: Int): Segment {
        val s = seconds.coerceAtLeast(0)
        return if (config.timeMss) {
            Segment(label + " " + s / 60 + ":" + (s % 60).toString().padStart(2, '0'), COLOR_STATUS)
        } else {
            Segment("$label ", COLOR_STATUS, s.toString(), "s", digits)
        }
    }

    private fun widthOf(s: Segment): Float {
        if (s.isEmpty) return 0f
        if (s.num.isEmpty()) return paint.measureText(s.text)
        val box = maxOf(paint.measureText("0".repeat(s.digits)), paint.measureText(s.num))
        return paint.measureText(s.text) + box + paint.measureText(s.tail)
    }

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

        // The row of HP and timers. It is laid out on the columns of the statuses: HP in the
        // first, rage in the second, relapse / no cure in the third.
        val topRow = ArrayList<Segment>()
        val hp = d[1]
        val maxHp = d[2]
        val percent = if (maxHp > 0) (hp.toLong() * 100 / maxHp).toInt() else 0
        val hpText = when {
            c.hp && c.hpMax -> "$hp/$maxHp"
            c.hp -> "$hp"
            c.hpMax -> "/$maxHp"
            else -> ""
        }
        if (c.hpPercent) {
            val tail = if (hpText.isEmpty()) "%" else "% | $hpText"
            topRow.add(Segment("", COLOR_HP, percent.toString(), tail))
        } else if (hpText.isNotEmpty()) {
            topRow.add(Segment(hpText, COLOR_HP))
        }
        if (c.rage) {
            if (d[3] > 0 || c.showZero) {
                topRow.add(timer(label(R.string.mh4g_overlay_label_rage), d[3], 2))
            } else {
                topRow.add(Segment("", COLOR_STATUS))
            }
        }
        if (c.frenzy) {
            val id = if (d[4] == 2) {
                R.string.mh4g_overlay_label_no_cure
            } else {
                R.string.mh4g_overlay_label_relapse
            }
            if (d[4] != 0 && (d[5] > 0 || c.showZero)) {
                topRow.add(timer(label(id), d[5], 3))
            } else {
                topRow.add(Segment("", COLOR_STATUS))
            }
        }
        val hasTopRow = topRow.any { !it.isEmpty }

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
        if (!hasTopRow && statuses.isEmpty()) return

        paint.textSize = c.textSize.coerceIn(6, 24) * scale
        val metrics = paint.fontMetrics
        val textHeight = metrics.descent - metrics.ascent
        val lineHeight = textHeight + c.rowGap * scale
        val columnGap = c.columnGap.coerceAtLeast(4) * scale
        val pad = 2f * scale

        val rows = c.maxRows.coerceAtLeast(1)
        val statusColumns = (statuses.size + rows - 1) / rows
        val columns = maxOf(statusColumns, if (hasTopRow) topRow.size else 0)
        val columnWidths = FloatArray(columns)
        for ((i, s) in statuses.withIndex()) {
            columnWidths[i / rows] = maxOf(columnWidths[i / rows], paint.measureText(s))
        }
        if (hasTopRow) {
            for ((i, s) in topRow.withIndex()) {
                columnWidths[i] = maxOf(columnWidths[i], widthOf(s))
            }
        }
        val columnLeft = FloatArray(columns)
        var gridWidth = 0f
        for (i in 0 until columns) {
            // An empty column takes no room
            if (columnWidths[i] > 0f && gridWidth > 0f) gridWidth += columnGap
            columnLeft[i] = gridWidth
            gridWidth += columnWidths[i]
        }
        val statusRows = minOf(statuses.size, rows)
        val lines = (if (hasTopRow) 1 else 0) + statusRows
        val boxWidth = gridWidth + pad * 2
        val boxHeight = lines * lineHeight - c.rowGap * scale + pad * 2
        val x0 = if ((c.position and 1) != 0) right - boxWidth else left
        val y0 = if ((c.position and 2) != 0) bottom - boxHeight else top

        val alpha = (c.background.coerceIn(0, 100) * 255 / 100)
        if (alpha > 0) {
            backPaint.color = Color.argb(alpha, 0, 0, 0)
            canvas.drawRect(x0, y0, x0 + boxWidth, y0 + boxHeight, backPaint)
        }

        var y = y0 + pad - metrics.ascent
        if (hasTopRow) {
            for ((i, s) in topRow.withIndex()) {
                if (s.isEmpty) continue
                paint.color = s.color
                var x = x0 + pad + columnLeft[i]
                canvas.drawText(s.text, x, y, paint)
                if (s.num.isNotEmpty()) {
                    x += widthOf(s) - paint.measureText(s.tail)
                    canvas.drawText(s.num, x - paint.measureText(s.num), y, paint)
                    canvas.drawText(s.tail, x, y, paint)
                }
            }
            y += lineHeight
        }
        paint.color = COLOR_STATUS
        for ((i, s) in statuses.withIndex()) {
            canvas.drawText(s, x0 + pad + columnLeft[i / rows], y + (i % rows) * lineHeight, paint)
        }
    }

    private fun label(id: Int): String = context.getString(id)

    companion object {
        const val DATA_SIZE = 31
        private val COLOR_HP = Color.rgb(127, 255, 212)
        private val COLOR_STATUS = Color.rgb(255, 215, 0)
    }
}
