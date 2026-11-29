package com.driftdroid.android.touch

import kotlin.math.abs

/**
 * Tilt steering and the on-screen stick both drive the left stick's X axis; this decides which
 * one it follows. The stick stays on screen with tilt on, because pushing it up or back is how
 * items are aimed: tilt keeps steering then, and only a sideways push takes over. In menus tilt
 * is not steering and the stick has the axis to itself. Main thread only.
 */
internal class SteeringMix {
    private var stick = 0f
    private var tiltSteering = false
    private var tilt = 0f

    /** The stick's new X; returns what the axis should read. */
    fun stickMoved(x: Float): Float {
        stick = x
        return axis()
    }

    /** Tilt's new state and value; returns what the axis should read. */
    fun tiltChanged(steering: Boolean, value: Float): Float {
        tiltSteering = steering
        tilt = value
        return axis()
    }

    private fun axis(): Float = if (tiltSteering && abs(stick) < TAKE_OVER) tilt else stick

    private companion object {
        // The runtime's own threshold for a real controller (pad.cpp: stickX below 40 of 127).
        const val TAKE_OVER = 40f / 127f
    }
}
