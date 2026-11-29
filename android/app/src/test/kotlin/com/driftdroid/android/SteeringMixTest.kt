package com.driftdroid.android

import com.driftdroid.android.touch.SteeringMix
import org.junit.Assert.assertEquals
import org.junit.Test

/** Tilt steering and the on-screen stick share one left-stick X axis. */
class SteeringMixTest {
    private val mix = SteeringMix()

    @Test
    fun stickSteersWhenTiltIsNotSteering() {
        assertEquals(0.5f, mix.stickMoved(0.5f), 0f)
    }

    @Test
    fun tiltSteersWhileStickRests() {
        assertEquals(-0.4f, mix.tiltChanged(true, -0.4f), 0f)
    }

    @Test
    fun aimingUpOrBackKeepsTiltSteering() {
        mix.tiltChanged(true, -0.4f)
        // Pushed up to aim an item, drifting a little sideways.
        assertEquals(-0.4f, mix.stickMoved(0.1f), 0f)
    }

    @Test
    fun stickPushedSidewaysTakesOverAndTiltReturnsOnRelease() {
        mix.tiltChanged(true, -0.4f)
        assertEquals(0.8f, mix.stickMoved(0.8f), 0f)
        // The sensor keeps reporting while the thumb is down.
        assertEquals(0.8f, mix.tiltChanged(true, -0.5f), 0f)
        assertEquals(-0.5f, mix.stickMoved(0f), 0f)
    }

    @Test
    fun tiltLettingGoInMenusKeepsTheStick() {
        mix.tiltChanged(true, -0.4f)
        mix.stickMoved(0.2f)
        assertEquals(0.2f, mix.tiltChanged(false, 0f), 0f)
    }
}
